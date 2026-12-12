#include "scheduler.h"

#include <stdio.h>
#include <strings.h>
#include <unistd.h>

#include "msg.h"

static const char *SCHED_NAMES[] = {
    "FIFO", "RR", "MLFQ", NULL
};

static sched_algo_en sched_algo = OSSIM_FIFO;

#define MLFQ_LEVELS 3
#define MLFQ_BOOST_MS 5000

static queue_t mlfq_queues[MLFQ_LEVELS] = {0};
static uint32_t mlfq_last_boost_ms = 0;

int set_sched_algo(const char *name) {
    for (int i = 0; SCHED_NAMES[i] != NULL; i++) {
        if (strcasecmp(SCHED_NAMES[i], name) == 0) {
            sched_algo = (sched_algo_en)i;
            return sched_algo;
        }
    }

    return -1;
}

const char *get_sched_algo_str(void) {
    return SCHED_NAMES[sched_algo];
}

static void finish_burst(uint32_t current_time_ms,
                         queue_t *cq, pcb_t *task) {
    task->status = TASK_COMMAND;
    msg_t msg = {
        .pid = task->pid,
        .request = PROCESS_REQUEST_DONE,
        .time_ms = current_time_ms
    };

    if (write(task->sockfd, &msg, sizeof(msg)) != sizeof(msg)) {
        perror("write");
    }

    enqueue_pcb(cq, task);
}

static void mlfq_admit_new_arrivals(queue_t *rq) {
    pcb_t *task;

    while ((task = dequeue_pcb(rq)) != NULL) {
        if (task->mlfq_level < 0 ||
            task->mlfq_level >= MLFQ_LEVELS) {
            task->mlfq_level = 0;
        }

        enqueue_pcb(&mlfq_queues[task->mlfq_level], task);
    }
}

static pcb_t *mlfq_pick_next(void) {
    for (int level = 0; level < MLFQ_LEVELS; level++) {
        pcb_t *task = dequeue_pcb(&mlfq_queues[level]);

        if (task != NULL) {
            return task;
        }
    }

    return NULL;
}

static void mlfq_priority_boost(uint32_t current_time_ms) {
    if (current_time_ms - mlfq_last_boost_ms < MLFQ_BOOST_MS) {
        return;
    }

    mlfq_last_boost_ms = current_time_ms;
    printf("[scheduler] t=%u MLFQ_BOOST waiting processes -> level 0\n",
           current_time_ms);

    for (int level = 1; level < MLFQ_LEVELS; level++) {
        pcb_t *task;

        while ((task = dequeue_pcb(&mlfq_queues[level])) != NULL) {
            task->mlfq_level = 0;
            enqueue_pcb(&mlfq_queues[0], task);
        }
    }
}

int scheduler(uint32_t current_time_ms, queue_t *rq,
              queue_t *cq, pcb_t **cpu_task, int core_id) {
    if (sched_algo == OSSIM_MLFQ) {
        mlfq_admit_new_arrivals(rq);
        mlfq_priority_boost(current_time_ms);
    }

    if (*cpu_task != NULL) {
        (*cpu_task)->ellapsed_time_ms +=
            current_time_ms - (*cpu_task)->last_update_time_ms;
        (*cpu_task)->last_update_time_ms = current_time_ms;

        if ((*cpu_task)->ellapsed_time_ms >= (*cpu_task)->time_ms) {
            printf("[core %d] t=%u pid=%d STOP_RUNNING\n",
                   core_id, current_time_ms, (*cpu_task)->pid);

            finish_burst(current_time_ms, cq, *cpu_task);
            *cpu_task = NULL;
        } else if (sched_algo != OSSIM_FIFO &&
                   current_time_ms - (*cpu_task)->slice_start_ms
                       >= TIME_SLICE_MS) {
            if (sched_algo == OSSIM_MLFQ) {
                if ((*cpu_task)->mlfq_level < MLFQ_LEVELS - 1) {
                    (*cpu_task)->mlfq_level++;
                }

                printf("[core %d] t=%u pid=%d PREEMPTED level=%d\n",
                       core_id, current_time_ms, (*cpu_task)->pid,
                       (*cpu_task)->mlfq_level);

                enqueue_pcb(
                    &mlfq_queues[(*cpu_task)->mlfq_level],
                    *cpu_task
                );
            } else {
                printf("[core %d] t=%u pid=%d PREEMPTED\n",
                       core_id, current_time_ms, (*cpu_task)->pid);

                enqueue_pcb(rq, *cpu_task);
            }

            *cpu_task = NULL;
        }
    }

    if (*cpu_task == NULL) {
        if (sched_algo == OSSIM_MLFQ) {
            *cpu_task = mlfq_pick_next();
        } else {
            *cpu_task = dequeue_pcb(rq);
        }

        if (*cpu_task != NULL) {
            (*cpu_task)->slice_start_ms = current_time_ms;
            (*cpu_task)->last_update_time_ms = current_time_ms;

            printf("[core %d] t=%u pid=%d START_RUNNING",
                   core_id, current_time_ms, (*cpu_task)->pid);

            if (sched_algo == OSSIM_MLFQ) {
                printf(" level=%d", (*cpu_task)->mlfq_level);
            }

            printf("\n");
            return 1;
        }
    }

    return 0;
}

int scheduler_has_ready(const queue_t *rq) {
    if (rq->head != NULL) return 1;
    for (int level = 0; level < MLFQ_LEVELS; level++) {
        if (mlfq_queues[level].head != NULL) return 1;
    }
    return 0;
}

void scheduler_drain(queue_t *rq) {
    for (int level = 0; level < MLFQ_LEVELS; level++) {
        pcb_t *task;
        while ((task = dequeue_pcb(&mlfq_queues[level])) != NULL) {
            enqueue_pcb(rq, task);
        }
    }
}
