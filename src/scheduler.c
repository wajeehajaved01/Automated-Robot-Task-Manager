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

static int select_index_for_algo(const WsOrderQueue *q, WsSchedAlgo algo) {
    if (q->count <= 0) return -1;
    if (algo == WS_ALGO_FCFS || algo == WS_ALGO_RR) {
        return 0;
    }

    int best = 0;
    if (algo == WS_ALGO_SJF) {
        for (int i = 1; i < q->count; i++) {
            if (q->items[i].remaining_ms < q->items[best].remaining_ms) {
                best = i;
            } else if (q->items[i].remaining_ms == q->items[best].remaining_ms &&
                       q->items[i].arrival_ms < q->items[best].arrival_ms) {
                best = i;
            }
        }
        return best;
    }

    if (algo == WS_ALGO_PRIORITY) {
        for (int i = 1; i < q->count; i++) {
            if (q->items[i].priority > q->items[best].priority) {
                best = i;
            } else if (q->items[i].priority == q->items[best].priority &&
                       q->items[i].arrival_ms < q->items[best].arrival_ms) {
                best = i;
            }
        }
        return best;
    }

    return 0;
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

    int idx = select_index_for_algo(q, algo);
    *out_order = q->items[idx];
    for (int i = idx; i < q->count - 1; i++) {
        q->items[i] = q->items[i + 1];
    }
    q->count--;

    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
    return true;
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

void ws_queue_wake_all(WsOrderQueue *q) {
    if (!q) return;
    pthread_mutex_lock(&q->mutex);
    pthread_cond_broadcast(&q->not_empty);
    pthread_cond_broadcast(&q->not_full);
    pthread_mutex_unlock(&q->mutex);
}
