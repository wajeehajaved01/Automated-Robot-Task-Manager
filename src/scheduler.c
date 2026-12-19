#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <stdlib.h>
#include <string.h>

WsStatus ws_queue_init(WsOrderQueue *q, int capacity) {
    if (!q || capacity <= 0 || capacity > WS_MAX_QUEUE_CAP) {
        return WS_ERR_INVALID_ARG;
    }

    q->items = (WsOrder *)calloc((size_t)capacity, sizeof(WsOrder));
    if (!q->items) return WS_ERR_NOMEM;

    q->capacity = capacity;
    q->count = 0;
    pthread_mutex_init(&q->mutex, NULL);
    pthread_cond_init(&q->not_empty, NULL);
    pthread_cond_init(&q->not_full, NULL);
    return WS_OK;
}

void ws_queue_destroy(WsOrderQueue *q) {
    if (!q) return;
    pthread_mutex_destroy(&q->mutex);
    pthread_cond_destroy(&q->not_empty);
    pthread_cond_destroy(&q->not_full);
    free(q->items);
    q->items = NULL;
    q->capacity = 0;
    q->count = 0;
}

WsStatus ws_queue_push(WsOrderQueue *q, const WsOrder *order, const atomic_bool *stop_flag) {
    if (!q || !order) return WS_ERR_INVALID_ARG;

    pthread_mutex_lock(&q->mutex);
    while (q->count >= q->capacity) {
        if (stop_flag && atomic_load(stop_flag)) {
            pthread_mutex_unlock(&q->mutex);
            return WS_ERR_NOT_RUNNING;
        }
        pthread_cond_wait(&q->not_full, &q->mutex);
    }

    q->items[q->count++] = *order;
    pthread_cond_broadcast(&q->not_empty);
    pthread_mutex_unlock(&q->mutex);
    return WS_OK;
}

static bool order_beats(const WsOrder *a, const WsOrder *b, WsSchedAlgo algo) {
    if (algo == WS_ALGO_SJF) {
        if (a->remaining_ms != b->remaining_ms) {
            return a->remaining_ms < b->remaining_ms;
        }
        if (a->arrival_ms != b->arrival_ms) {
            return a->arrival_ms < b->arrival_ms;
        }
        return a->id < b->id;
    }

    if (algo == WS_ALGO_PRIORITY) {
        if (a->priority != b->priority) {
            return a->priority > b->priority;
        }
        if (a->arrival_ms != b->arrival_ms) {
            return a->arrival_ms < b->arrival_ms;
        }
        return a->id < b->id;
    }

    /* FCFS and RR preserve FIFO queue order */
    return false;
}

static int select_index_eligible(const WsOrderQueue *q,
                                 WsSchedAlgo algo,
                                 double sim_time_sec,
                                 bool check_backoff) {
    int best = -1;
    for (int i = 0; i < q->count; i++) {
        if (check_backoff && q->items[i].retry_after_sec > sim_time_sec + 1e-6) {
            continue;
        }
        if (best < 0) {
            best = i;
            if (algo == WS_ALGO_FCFS || algo == WS_ALGO_RR) {
                return best;
            }
            continue;
        }
        if (order_beats(&q->items[i], &q->items[best], algo)) {
            best = i;
        }
    }
    return best;
}

bool ws_queue_pop_for_algo(WsOrderQueue *q,
                           WsSchedAlgo algo,
                           WsOrder *out_order,
                           const atomic_bool *stop_flag) {
    if (!q || !out_order) return false;

    pthread_mutex_lock(&q->mutex);
    while (q->count == 0) {
        if (stop_flag && atomic_load(stop_flag)) {
            pthread_mutex_unlock(&q->mutex);
            return false;
        }
        pthread_cond_wait(&q->not_empty, &q->mutex);
    }

    int idx = select_index_eligible(q, algo, 0.0, false);
    if (idx < 0) {
        pthread_mutex_unlock(&q->mutex);
        return false;
    }
    *out_order = q->items[idx];
    for (int i = idx; i < q->count - 1; i++) {
        q->items[i] = q->items[i + 1];
    }
    q->count--;

    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
    return true;
}

bool ws_queue_pop_eligible(WsOrderQueue *q,
                           WsSchedAlgo algo,
                           double sim_time_sec,
                           WsOrder *out_order) {
    if (!q || !out_order) return false;

    pthread_mutex_lock(&q->mutex);
    int idx = select_index_eligible(q, algo, sim_time_sec, true);
    if (idx < 0) {
        pthread_mutex_unlock(&q->mutex);
        return false;
    }

    *out_order = q->items[idx];
    for (int i = idx; i < q->count - 1; i++) {
        q->items[i] = q->items[i + 1];
    }
    q->count--;

    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
    return true;
}

int ws_queue_snapshot_ordered(WsOrderQueue *q,
                              WsSchedAlgo algo,
                              WsOrder *out_orders,
                              int max_orders) {
    if (!q || !out_orders || max_orders <= 0) return 0;

    pthread_mutex_lock(&q->mutex);
    int n = (q->count < max_orders) ? q->count : max_orders;
    if (n <= 0) {
        pthread_mutex_unlock(&q->mutex);
        return 0;
    }

    /* Copy items then selection-sort into exact dispatch order */
    for (int i = 0; i < n; i++) {
        out_orders[i] = q->items[i];
    }
    pthread_mutex_unlock(&q->mutex);

    if (algo == WS_ALGO_SJF || algo == WS_ALGO_PRIORITY) {
        for (int i = 0; i < n - 1; i++) {
            int best = i;
            for (int j = i + 1; j < n; j++) {
                if (order_beats(&out_orders[j], &out_orders[best], algo)) {
                    best = j;
                }
            }
            if (best != i) {
                WsOrder tmp = out_orders[i];
                out_orders[i] = out_orders[best];
                out_orders[best] = tmp;
            }
        }
    }
    return n;
}

void ws_queue_apply_aging(WsOrderQueue *q, uint64_t now_ms) {
    if (!q) return;

    pthread_mutex_lock(&q->mutex);
    for (int i = 0; i < q->count; i++) {
        uint64_t waited = (now_ms > q->items[i].arrival_ms)
                              ? (now_ms - q->items[i].arrival_ms)
                              : 0;
        int boost = (int)(waited / 400ULL);
        int aged = q->items[i].base_priority + boost;
        if (aged > 10) aged = 10;
        if (aged > q->items[i].priority) {
            q->items[i].priority = aged;
        }
    }
    pthread_mutex_unlock(&q->mutex);
}

void ws_queue_clear(WsOrderQueue *q) {
    if (!q) return;
    pthread_mutex_lock(&q->mutex);
    q->count = 0;
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
}

void ws_queue_wake_all(WsOrderQueue *q) {
    if (!q) return;
    pthread_mutex_lock(&q->mutex);
    pthread_cond_broadcast(&q->not_empty);
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
}
