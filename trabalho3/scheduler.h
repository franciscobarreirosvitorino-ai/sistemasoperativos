#ifndef SCHEDULER_H
#define SCHEDULER_H

#include "queue.h"

#define TIME_SLICE_MS 500

typedef enum {
    OSSIM_FIFO = 0,
    OSSIM_RR,
    OSSIM_MLFQ
} sched_algo_en;

int set_sched_algo(const char *name);
const char *get_sched_algo_str(void);

/* Chamadas protegidas pelo mutex do simulador. */
int scheduler(uint32_t current_time_ms, queue_t *rq,
              queue_t *cq, pcb_t **cpu_task, int core_id);
int scheduler_has_ready(const queue_t *rq);
void scheduler_drain(queue_t *rq);

#endif
