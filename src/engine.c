#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static void sleep_ms(long ms) {
    if (ms <= 0) return;
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&req, NULL);
}

static void record_order_locked(WsWarehouse *wh, const WsOrder *order) {
    for (int i = 0; i < wh->order_count; i++) {
        if (wh->orders[i].id == order->id) {
            wh->orders[i] = *order;
            return;
        }
    }
    if (wh->order_count >= wh->order_capacity) {
        if (wh->order_capacity < WS_MAX_ORDER_HISTORY) {
            int new_cap = wh->order_capacity * 2;
            if (new_cap > WS_MAX_ORDER_HISTORY) new_cap = WS_MAX_ORDER_HISTORY;
            WsOrder *resized = (WsOrder *)realloc(wh->orders, (size_t)new_cap * sizeof(WsOrder));
            if (!resized) return;
            wh->orders = resized;
            wh->order_capacity = new_cap;
        } else {
            /* Sliding window: drop oldest entry to cap memory */
            memmove(&wh->orders[0], &wh->orders[1],
                    (size_t)(wh->order_capacity - 1) * sizeof(WsOrder));
            wh->order_count = wh->order_capacity - 1;
        }
    }
    wh->orders[wh->order_count++] = *order;
}

static void update_order_state(WsWarehouse *wh, const WsOrder *order) {
    pthread_mutex_lock(&wh->orders_mutex);
    record_order_locked(wh, order);
    pthread_mutex_unlock(&wh->orders_mutex);
}

static void *aging_worker(void *arg) {
    WsWarehouse *wh = (WsWarehouse *)arg;
    while (!atomic_load(&wh->stop_requested)) {
        ws_queue_apply_aging(&wh->queue, waresync_now_ms());
        sleep_ms(200);
    }
    return NULL;
}

static void set_robot_status(WsWarehouse *wh,
                             WsRobot *robot,
                             WsRobotState state,
                             int order_id,
                             const char *item_name,
                             double qty_kg,
                             int progress_pct) {
    pthread_mutex_lock(&wh->robot_mutex);
    robot->state = state;
    robot->current_order_id = order_id;
    if (item_name) {
        snprintf(robot->current_item, WS_MAX_NAME_LEN, "%s", item_name);
    } else {
        robot->current_item[0] = '\0';
    }
    robot->current_qty_kg = qty_kg;
    robot->progress_pct = progress_pct;
    pthread_mutex_unlock(&wh->robot_mutex);
}

static void *robot_worker(void *arg) {
    WsRobot *robot = (WsRobot *)arg;
    WsWarehouse *wh = (WsWarehouse *)robot->system_ptr;

    while (!atomic_load(&wh->stop_requested)) {
        pthread_mutex_lock(&wh->robot_mutex);
        WsSchedAlgo effective_algo = wh->use_global_algo ? wh->global_algo : robot->algo;
        pthread_mutex_unlock(&wh->robot_mutex);

        WsOrder order;
        if (!ws_queue_pop_for_algo(&wh->queue, effective_algo, &order, &wh->stop_requested)) {
            break;
        }

        order.assigned_robot_id = robot->id;
        order.state = WS_ORDER_IN_PROGRESS;

        /* First time this order runs: reserve inventory atomically */
        if (!order.started) {
            order.started = true;
            order.start_ms = waresync_now_ms();

            set_robot_status(wh, robot, WS_ROBOT_MOVING_TO_SHELF,
                             order.id, order.item_name, order.quantity_kg, 10);

            WsStatus inv_st = ws_inventory_reserve(wh, order.item_name, order.quantity_kg);
            if (inv_st != WS_OK) {
                order.state = WS_ORDER_FAILED_STOCK;
                order.finish_ms = waresync_now_ms();
                update_order_state(wh, &order);

                pthread_mutex_lock(&wh->metrics_mutex);
                wh->metrics.orders_failed_stock++;
                pthread_mutex_unlock(&wh->metrics_mutex);

                set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0);
                continue;
            }
        }

        update_order_state(wh, &order);
        set_robot_status(wh, robot, WS_ROBOT_WAITING_RESOURCE,
                         order.id, order.item_name, order.quantity_kg,
                         100 - (order.remaining_ms * 100) / (order.burst_ms > 0 ? order.burst_ms : 1));

        /* Acquire shelf + pathway + packing station resources (mutexes + semaphores) */
        int shelf_idx = ws_res_shelf_index(order.item_name);
        bool shelf_locked = false;
        bool reverse_demo = !atomic_load(&wh->resources.prevent_deadlock);
        WsStatus res_st = ws_res_acquire(&wh->resources, robot->id, shelf_idx,
                                         reverse_demo, &shelf_locked);
        if (res_st == WS_ERR_DEADLOCK_DETECTED) {
            order.state = WS_ORDER_FAILED_DEADLOCK;
            order.finish_ms = waresync_now_ms();
            update_order_state(wh, &order);

            pthread_mutex_lock(&wh->metrics_mutex);
            wh->metrics.orders_failed_deadlock++;
            pthread_mutex_unlock(&wh->metrics_mutex);

            set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0);
            continue;
        }

        int slice_ms = order.remaining_ms;
        if (effective_algo == WS_ALGO_RR && slice_ms > wh->rr_quantum_ms) {
            slice_ms = wh->rr_quantum_ms;
        }

        set_robot_status(wh, robot, WS_ROBOT_PICKING,
                         order.id, order.item_name, order.quantity_kg, 40);
        sleep_ms(slice_ms / 3);

        set_robot_status(wh, robot, WS_ROBOT_PACKING,
                         order.id, order.item_name, order.quantity_kg, 70);
        sleep_ms(slice_ms / 3);

        set_robot_status(wh, robot, WS_ROBOT_DELIVERING,
                         order.id, order.item_name, order.quantity_kg, 90);
        sleep_ms(slice_ms - 2 * (slice_ms / 3));

        ws_res_release(&wh->resources, shelf_idx, shelf_locked);

        order.remaining_ms -= slice_ms;
        if (order.remaining_ms > 0 && !atomic_load(&wh->stop_requested)) {
            /* Round Robin preemption -> context switch */
            pthread_mutex_lock(&wh->robot_mutex);
            robot->context_switches++;
            robot->state = WS_ROBOT_PREEMPTED;
            pthread_mutex_unlock(&wh->robot_mutex);

            pthread_mutex_lock(&wh->metrics_mutex);
            wh->metrics.total_context_switches++;
            pthread_mutex_unlock(&wh->metrics_mutex);

            order.state = WS_ORDER_PENDING;
            update_order_state(wh, &order);
            ws_queue_push(&wh->queue, &order, &wh->stop_requested);
            set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0);
            continue;
        }

        /* Completed */
        order.remaining_ms = 0;
        order.state = WS_ORDER_COMPLETED;
        order.finish_ms = waresync_now_ms();
        update_order_state(wh, &order);

        double wait_ms = (double)(order.start_ms - order.arrival_ms);
        double turn_ms = (double)(order.finish_ms - order.arrival_ms);

        pthread_mutex_lock(&wh->metrics_mutex);
        wh->metrics.orders_completed++;
        wh->metrics.completed_for_metrics++;
        wh->metrics.total_waiting_ms += wait_ms;
        wh->metrics.total_turnaround_ms += turn_ms;
        wh->metrics.avg_waiting_ms =
            wh->metrics.total_waiting_ms / wh->metrics.completed_for_metrics;
        wh->metrics.avg_turnaround_ms =
            wh->metrics.total_turnaround_ms / wh->metrics.completed_for_metrics;
        pthread_mutex_unlock(&wh->metrics_mutex);

        pthread_mutex_lock(&wh->robot_mutex);
        robot->tasks_completed++;
        pthread_mutex_unlock(&wh->robot_mutex);

        set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 100);
    }

    set_robot_status(wh, robot, WS_ROBOT_STOPPED, -1, NULL, 0.0, 0);
    return NULL;
}

WsStatus waresync_set_robot_algo(WsWarehouse *wh, int robot_id, WsSchedAlgo algo) {
    if (!wh || robot_id < 1 || robot_id > wh->robot_count) {
        return WS_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&wh->robot_mutex);
    wh->robots[robot_id - 1].algo = algo;
    pthread_mutex_unlock(&wh->robot_mutex);
    return WS_OK;
}

WsStatus waresync_set_global_algo(WsWarehouse *wh, bool enable, WsSchedAlgo algo) {
    if (!wh) return WS_ERR_INVALID_ARG;
    pthread_mutex_lock(&wh->robot_mutex);
    wh->use_global_algo = enable;
    wh->global_algo = algo;
    pthread_mutex_unlock(&wh->robot_mutex);
    return WS_OK;
}

WsStatus waresync_set_rr_quantum(WsWarehouse *wh, int quantum_ms) {
    if (!wh || quantum_ms <= 0) return WS_ERR_INVALID_ARG;
    wh->rr_quantum_ms = quantum_ms;
    return WS_OK;
}

WsStatus waresync_set_deadlock_prevention(WsWarehouse *wh, bool enable) {
    if (!wh) return WS_ERR_INVALID_ARG;
    atomic_store(&wh->resources.prevent_deadlock, enable);
    if (enable) {
        atomic_store(&wh->resources.deadlock_detected, false);
    }
    return WS_OK;
}

WsStatus waresync_start(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    if (wh->running) return WS_ERR_ALREADY_RUNNING;

    atomic_store(&wh->stop_requested, false);
    wh->running = true;
    wh->sim_start_ms = waresync_now_ms();

    if (pthread_create(&wh->aging_thread, NULL, aging_worker, wh) != 0) {
        wh->running = false;
        return WS_ERR_NOMEM;
    }

    for (int i = 0; i < wh->robot_count; i++) {
        wh->robots[i].active = true;
        wh->robots[i].state = WS_ROBOT_IDLE;
        if (pthread_create(&wh->robots[i].thread, NULL, robot_worker, &wh->robots[i]) != 0) {
            atomic_store(&wh->stop_requested, true);
            ws_queue_wake_all(&wh->queue);
            for (int j = 0; j < i; j++) {
                pthread_join(wh->robots[j].thread, NULL);
                wh->robots[j].active = false;
            }
            pthread_join(wh->aging_thread, NULL);
            wh->running = false;
            return WS_ERR_NOMEM;
        }
    }
    return WS_OK;
}

WsStatus waresync_stop(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    atomic_store(&wh->stop_requested, true);
    ws_queue_wake_all(&wh->queue);

    for (int i = 0; i < wh->robot_count; i++) {
        if (wh->robots[i].active) {
            pthread_join(wh->robots[i].thread, NULL);
            wh->robots[i].active = false;
        }
    }
    pthread_join(wh->aging_thread, NULL);
    wh->running = false;
    return WS_OK;
}

WsStatus waresync_submit_order(WsWarehouse *wh,
                               const char *item_name,
                               double quantity_kg,
                               int priority,
                               int *out_order_id) {
    if (!wh || !item_name || item_name[0] == '\0' ||
        !isfinite(quantity_kg) || quantity_kg <= 0.0) {
        return WS_ERR_INVALID_ARG;
    }
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    if (priority < 1) priority = 1;
    if (priority > 10) priority = 10;

    WsOrder order;
    memset(&order, 0, sizeof(order));
    snprintf(order.item_name, WS_MAX_NAME_LEN, "%s", item_name);
    order.quantity_kg = quantity_kg;
    order.priority = priority;
    order.base_priority = priority;
    /* Burst proportional to quantity (clamped 120..900 ms) */
    int burst = (int)(120.0 + quantity_kg * 25.0);
    if (burst < 120) burst = 120;
    if (burst > 900) burst = 900;
    order.burst_ms = burst;
    order.remaining_ms = burst;
    order.arrival_ms = waresync_now_ms();
    order.assigned_robot_id = -1;
    order.state = WS_ORDER_PENDING;
    order.started = false;

    pthread_mutex_lock(&wh->orders_mutex);
    order.id = wh->next_order_id++;
    record_order_locked(wh, &order);
    pthread_mutex_unlock(&wh->orders_mutex);

    pthread_mutex_lock(&wh->metrics_mutex);
    wh->metrics.total_orders_submitted++;
    pthread_mutex_unlock(&wh->metrics_mutex);

    if (out_order_id) *out_order_id = order.id;

    return ws_queue_push(&wh->queue, &order, &wh->stop_requested);
}

static int cmp_batch_delay(const void *a, const void *b) {
    const WsBatchOrderSpec *sa = (const WsBatchOrderSpec *)a;
    const WsBatchOrderSpec *sb = (const WsBatchOrderSpec *)b;
    if (sa->delay_ms < sb->delay_ms) return -1;
    if (sa->delay_ms > sb->delay_ms) return 1;
    return 0;
}

WsStatus waresync_submit_batch_orders(WsWarehouse *wh,
                                      const WsBatchOrderSpec *specs,
                                      int count) {
    if (!wh || !specs || count <= 0) return WS_ERR_INVALID_ARG;
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    WsBatchOrderSpec *sorted = (WsBatchOrderSpec *)malloc((size_t)count * sizeof(WsBatchOrderSpec));
    if (!sorted) return WS_ERR_NOMEM;
    memcpy(sorted, specs, (size_t)count * sizeof(WsBatchOrderSpec));
    qsort(sorted, (size_t)count, sizeof(WsBatchOrderSpec), cmp_batch_delay);

    uint32_t prev_delay = 0;
    for (int i = 0; i < count; i++) {
        if (sorted[i].delay_ms > prev_delay) {
            sleep_ms((long)(sorted[i].delay_ms - prev_delay));
            prev_delay = sorted[i].delay_ms;
        }
        WsStatus st = waresync_submit_order(wh,
                                            sorted[i].item_name,
                                            sorted[i].quantity_kg,
                                            sorted[i].priority,
                                            NULL);
        if (st != WS_OK) {
            free(sorted);
            return st;
        }
    }

    free(sorted);
    return WS_OK;
}

static bool write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        off += (size_t)n;
    }
    return true;
}

static ssize_t read_exact(int fd, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            return (off == 0) ? 0 : -1;
        }
        off += (size_t)n;
    }
    return (ssize_t)off;
}

WsStatus waresync_run_ipc_order_generator(WsWarehouse *wh,
                                          const WsBatchOrderSpec *specs,
                                          int count) {
    if (!wh || !specs || count <= 0) return WS_ERR_INVALID_ARG;
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return WS_ERR_IPC;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return WS_ERR_IPC;
    }

    if (pid == 0) {
        /* Child process: Order Generator */
        close(pipefd[0]);
        uint32_t prev_delay = 0;
        for (int i = 0; i < count; i++) {
            if (specs[i].delay_ms > prev_delay) {
                sleep_ms((long)(specs[i].delay_ms - prev_delay));
                prev_delay = specs[i].delay_ms;
            }
            if (!write_exact(pipefd[1], &specs[i], sizeof(WsBatchOrderSpec))) {
                close(pipefd[1]);
                _exit(1);
            }
        }
        close(pipefd[1]);
        _exit(0);
    }

    /* Parent process: Main Warehouse Process reads from pipe */
    close(pipefd[1]);
    WsBatchOrderSpec incoming;
    ssize_t nread;
    while ((nread = read_exact(pipefd[0], &incoming, sizeof(incoming))) == (ssize_t)sizeof(incoming)) {
        waresync_submit_order(wh, incoming.item_name, incoming.quantity_kg, incoming.priority, NULL);
    }
    close(pipefd[0]);

    int child_status = 0;
    if (waitpid(pid, &child_status, 0) < 0) {
        return WS_ERR_IPC;
    }
    if (nread < 0 || !WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) {
        return WS_ERR_IPC;
    }
    return WS_OK;
}

WsStatus waresync_get_snapshot(WsWarehouse *wh, WsSnapshot *out_snap) {
    if (!wh || !out_snap) return WS_ERR_INVALID_ARG;
    memset(out_snap, 0, sizeof(*out_snap));

    snprintf(out_snap->warehouse_name, WS_MAX_NAME_LEN, "%s", wh->name);
    out_snap->running = wh->running;
    out_snap->prevent_deadlock = atomic_load(&wh->resources.prevent_deadlock);
    out_snap->deadlock_detected = atomic_load(&wh->resources.deadlock_detected);

    pthread_mutex_lock(&wh->queue.mutex);
    out_snap->pending_queue_count = wh->queue.count;
    pthread_mutex_unlock(&wh->queue.mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    out_snap->item_count = wh->item_count;
    if (wh->item_count > 0) {
        out_snap->items = (WsItem *)calloc((size_t)wh->item_count, sizeof(WsItem));
        if (out_snap->items) {
            memcpy(out_snap->items, wh->inventory, (size_t)wh->item_count * sizeof(WsItem));
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    pthread_mutex_lock(&wh->robot_mutex);
    out_snap->use_global_algo = wh->use_global_algo;
    out_snap->global_algo = wh->global_algo;
    out_snap->robot_count = wh->robot_count;
    if (wh->robot_count > 0) {
        out_snap->robots = (WsRobot *)calloc((size_t)wh->robot_count, sizeof(WsRobot));
        if (out_snap->robots) {
            memcpy(out_snap->robots, wh->robots, (size_t)wh->robot_count * sizeof(WsRobot));
        }
    }
    pthread_mutex_unlock(&wh->robot_mutex);

    pthread_mutex_lock(&wh->orders_mutex);
    out_snap->order_count = wh->order_count;
    if (wh->order_count > 0) {
        out_snap->orders = (WsOrder *)calloc((size_t)wh->order_count, sizeof(WsOrder));
        if (out_snap->orders) {
            memcpy(out_snap->orders, wh->orders, (size_t)wh->order_count * sizeof(WsOrder));
        }
    }
    pthread_mutex_unlock(&wh->orders_mutex);

    pthread_mutex_lock(&wh->metrics_mutex);
    out_snap->metrics = wh->metrics;
    pthread_mutex_unlock(&wh->metrics_mutex);

    return WS_OK;
}

void waresync_free_snapshot(WsSnapshot *snap) {
    if (!snap) return;
    free(snap->items);
    free(snap->robots);
    free(snap->orders);
    snap->items = NULL;
    snap->robots = NULL;
    snap->orders = NULL;
    snap->item_count = 0;
    snap->robot_count = 0;
    snap->order_count = 0;
}
