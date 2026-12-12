#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>
#include <stdlib.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <sys/errno.h>
//muda
#include "scheduler.h"
#include "virtmem.h"
#include "msg.h"
#include "queue.h"

int parse_uint_arg(const char *name, const char *val, int min, int *out) {
    char *endptr;
    errno = 0;
    long v = strtol(val, &endptr, 10);
    if (errno != 0 || endptr == val || *endptr != '\0' || v < min || v > INT_MAX) {
        fprintf(stderr, "Error: invalid number for %s: %s\n", name, val);
        return -1;
    }
    *out = (int)v;
    return 0;
}

int parse_args(int argc, char *argv[], int *vpages,
               int *pframes, int *threshold, int *cores) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--vpages") == 0) {
            if (i + 1 >= argc ||
                parse_uint_arg("--vpages", argv[++i], 1, vpages) < 0) {
                return -1;
            }
        } else if (strcmp(argv[i], "--pframes") == 0) {
            if (i + 1 >= argc ||
                parse_uint_arg("--pframes", argv[++i], 1, pframes) < 0) {
                return -1;
            }
        } else if (strcmp(argv[i], "--threshold") == 0) {
            if (i + 1 >= argc ||
                parse_uint_arg("--threshold", argv[++i], 0, threshold) < 0) {
                return -1;
            }
        } else if (strcmp(argv[i], "--cores") == 0) {
            if (i + 1 >= argc ||
                parse_uint_arg("--cores", argv[++i], 1, cores) < 0) {
                return -1;
            }
        } else if (strcmp(argv[i], "--vm") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr,
                        "Error: --vm requires FIFO, RANDOM, LRU, NRU or CLOCK\n");
                return -1;
            }

            if (set_eviction_algo(argv[++i]) < 0) {
                fprintf(stderr,
                        "Error: invalid eviction algorithm: %s\n", argv[i]);
                return -1;
            }
        } else if (strcmp(argv[i], "--sched") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr,
                        "Error: --sched requires FIFO, RR or MLFQ\n");
                return -1;
            }

            if (set_sched_algo(argv[++i]) < 0) {
                fprintf(stderr,
                        "Error: invalid scheduler: %s\n", argv[i]);
                return -1;
            }
        } else if (strcmp(argv[i], "--help") == 0) {
            printf(
                "Usage: %s [--cores N] [--sched FIFO|RR|MLFQ] "
                "[--vpages N] [--pframes N] [--threshold N] "
                "[--vm FIFO|RANDOM|LRU|NRU|CLOCK]\n",
                argv[0]
            );
            return 1;
        } else {
            fprintf(stderr,
                    "Unknown option: %s\nTry --help\n", argv[i]);
            return -1;
        }
    }
    return 0;
}
/**
 * Serve the page list of the burst that was just placed on the CPU: for each
 * virtual page, evict if needed and then request it. A negative page id means a
 * write (dirty).
 */
void handle_pages(pcb_t *task, frame_table_t *frame_table, swap_hash_t *swap,
                         int threshold) {
    for (uint32_t i = 0; i < task->requested_pages.count; i++) {
        int vpn = task->requested_pages.ids[i];
        int is_write = 0;
        if (vpn < 0) { is_write = 1; vpn = -vpn; }

        page_eviction(frame_table, swap, threshold);
        pte_t *pte = page_request(task, frame_table, swap, vpn);
        if (!pte) continue;
        pte->present = 1;
        pte->referenced = 1;
        pte->last_accessed = now_ms();
        if (is_write) pte->dirty = 1;
    }
}

/*
 * O mutex protege TODAS as filas, PCBs, estado do escalonador e memoria.
 * Cada core tem o seu cpu_task. A espera do tempo de CPU fica fora do lock.
 */
typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t ready_changed;
    bool stopping;
    int server_fd;
    int num_vpages;
    int threshold;
    queue_t command_queue;
    queue_t ready_queue;
    queue_t blocked_queue;
    frame_table_t *frame_table;
    swap_hash_t swap;
} simulator_t;

typedef struct {
    simulator_t *sim;
    int id;
    pcb_t *cpu_task;
} core_context_t;

static void *core_worker(void *arg) {
    core_context_t *core = arg;
    simulator_t *sim = core->sim;
    printf("[core_worker %d] thread=%lu started\n",
           core->id, (unsigned long)pthread_self());

    pthread_mutex_lock(&sim->mutex);
    while (!sim->stopping) {
        while (!sim->stopping && core->cpu_task == NULL &&
               !scheduler_has_ready(&sim->ready_queue)) {
            printf("[core %d] WAIT_READY\n", core->id);
            /* Liberta o mutex durante a espera e recupera-o ao acordar. */
            pthread_cond_wait(&sim->ready_changed, &sim->mutex);
        }
        if (sim->stopping) break;

        int placed = scheduler(now_ms(), &sim->ready_queue,
                               &sim->command_queue, &core->cpu_task, core->id);
        if (placed && core->cpu_task != NULL) {
            handle_pages(core->cpu_task, sim->frame_table,
                         &sim->swap, sim->threshold);
            /* Os acessos pertencem ao burst, nao a cada retoma do CPU. */
            core->cpu_task->requested_pages.count = 0;
            core->cpu_task->last_update_time_ms = now_ms();
        }

        /* Um processo preemptado pode ter ficado disponivel para outro core. */
        if (scheduler_has_ready(&sim->ready_queue)) {
            pthread_cond_broadcast(&sim->ready_changed);
        }

        pthread_mutex_unlock(&sim->mutex);
        usleep(TICKS_MS * 1000);
        pthread_mutex_lock(&sim->mutex);
    }
    pthread_mutex_unlock(&sim->mutex);
    printf("[core_worker %d] stopped\n", core->id);
    return NULL;
}

static void *command_worker(void *arg) {
    simulator_t *sim = arg;
    printf("[command_worker] thread=%lu started\n", (unsigned long)pthread_self());
    pthread_mutex_lock(&sim->mutex);
    while (!sim->stopping) {
        check_new_commands(&sim->command_queue, &sim->blocked_queue,
                           &sim->ready_queue, sim->server_fd, now_ms(),
                           sim->frame_table, &sim->swap, sim->num_vpages);
        if (scheduler_has_ready(&sim->ready_queue)) {
            pthread_cond_broadcast(&sim->ready_changed);
        }
        pthread_mutex_unlock(&sim->mutex);
        usleep(TICKS_MS * 1000);
        pthread_mutex_lock(&sim->mutex);
    }
    pthread_mutex_unlock(&sim->mutex);
    return NULL;
}

static void *block_worker(void *arg) {
    simulator_t *sim = arg;
    printf("[block_worker] thread=%lu started\n", (unsigned long)pthread_self());
    pthread_mutex_lock(&sim->mutex);
    while (!sim->stopping) {
        check_blocked_queue(&sim->blocked_queue, &sim->command_queue, now_ms());
        pthread_mutex_unlock(&sim->mutex);
        usleep(TICKS_MS * 1000);
        pthread_mutex_lock(&sim->mutex);
    }
    pthread_mutex_unlock(&sim->mutex);
    return NULL;
}

static void destroy_task(simulator_t *sim, pcb_t *task) {
    free_pages(sim->frame_table, &sim->swap, task);
    close(task->sockfd);
    free(task->page_table.ptes);
    free(task);
}

static void destroy_queue(simulator_t *sim, queue_t *queue) {
    pcb_t *task;
    while ((task = dequeue_pcb(queue)) != NULL) {
        destroy_task(sim, task);
    }
}

int main(int argc, char *argv[]) {
    int num_vpages = 16;
    int num_pframes = 10;
    int threshold = 3;
    int num_cores = 1;

    int res = parse_args(argc, argv, &num_vpages, &num_pframes,
                         &threshold, &num_cores);
    if (res > 0) return EXIT_SUCCESS;
    if (res < 0) return EXIT_FAILURE;
    if (threshold > num_pframes) {
        fprintf(stderr, "Error: threshold must not exceed pframes\n");
        return EXIT_FAILURE;
    }

    setvbuf(stdout, NULL, _IOLBF, 0);
    /* Apenas a main recebe estes sinais, atraves de sigwait(). */
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    int error = pthread_sigmask(SIG_BLOCK, &signals, NULL);
    if (error != 0) {
        fprintf(stderr, "pthread_sigmask: %s\n", strerror(error));
        return EXIT_FAILURE;
    }
    signal(SIGPIPE, SIG_IGN);

    simulator_t sim = {
        .mutex = PTHREAD_MUTEX_INITIALIZER,
        .ready_changed = PTHREAD_COND_INITIALIZER,
        .num_vpages = num_vpages,
        .threshold = threshold
    };
    core_context_t *cores = calloc((size_t)num_cores, sizeof(*cores));
    pthread_t *threads = calloc((size_t)num_cores + 2, sizeof(*threads));
    sim.frame_table = create_frame_table(num_pframes);
    if (cores == NULL || threads == NULL || sim.frame_table == NULL) {
        fprintf(stderr, "Failed to allocate simulator\n");
        free(cores);
        free(threads);
        if (sim.frame_table != NULL) {
            free(sim.frame_table->eviction_order.ids);
            free(sim.frame_table->free_stack.ids);
            free(sim.frame_table->frames);
            free(sim.frame_table);
        }
        return EXIT_FAILURE;
    }

    sim.server_fd = setup_server_socket(SOCKET_PATH);
    if (sim.server_fd < 0) {
        free(cores);
        free(threads);
        free(sim.frame_table->eviction_order.ids);
        free(sim.frame_table->free_stack.ids);
        free(sim.frame_table->frames);
        free(sim.frame_table);
        return EXIT_FAILURE;
    }
    reset_time();
    printf("OSSIM: cores=%d scheduler=%s eviction=%s vpages=%d pframes=%d threshold=%d\n",
           num_cores, get_sched_algo_str(), get_eviction_algo_str(),
           num_vpages, num_pframes, threshold);
    printf("Scheduler server listening on %s...\n", SOCKET_PATH);

    int started = 0;
    error = pthread_create(&threads[started], NULL, command_worker, &sim);
    if (error == 0) {
        started++;
        error = pthread_create(&threads[started], NULL, block_worker, &sim);
    }
    if (error == 0) {
        started++;
        for (int i = 0; i < num_cores; i++) {
            cores[i].sim = &sim;
            cores[i].id = i;
            error = pthread_create(&threads[started], NULL, core_worker, &cores[i]);
            if (error != 0) break;
            started++;
        }
    }

    int exit_status = EXIT_SUCCESS;
    if (error != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(error));
        exit_status = EXIT_FAILURE;
    } else {
        int received;
        error = sigwait(&signals, &received);
        if (error != 0) {
            fprintf(stderr, "sigwait: %s\n", strerror(error));
            exit_status = EXIT_FAILURE;
        }
    }

    pthread_mutex_lock(&sim.mutex);
    sim.stopping = true;
    /* Acorda os cores que estao parados para poderem terminar. */
    pthread_cond_broadcast(&sim.ready_changed);
    pthread_mutex_unlock(&sim.mutex);

    for (int i = 0; i < started; i++) pthread_join(threads[i], NULL);

    /* Apos os joins nenhuma thread usa as estruturas partilhadas. */
    for (int i = 0; i < num_cores; i++) {
        if (cores[i].cpu_task != NULL) destroy_task(&sim, cores[i].cpu_task);
    }
    scheduler_drain(&sim.ready_queue);
    destroy_queue(&sim, &sim.ready_queue);
    destroy_queue(&sim, &sim.blocked_queue);
    destroy_queue(&sim, &sim.command_queue);
    close(sim.server_fd);
    unlink(SOCKET_PATH);
    destroy_swap(&sim.swap);
    free(sim.frame_table->eviction_order.ids);
    free(sim.frame_table->free_stack.ids);
    free(sim.frame_table->frames);
    free(sim.frame_table);
    free(cores);
    free(threads);
    pthread_cond_destroy(&sim.ready_changed);
    pthread_mutex_destroy(&sim.mutex);
    printf("[main] All worker threads joined. Shutdown complete.\n");
    return exit_status;
}