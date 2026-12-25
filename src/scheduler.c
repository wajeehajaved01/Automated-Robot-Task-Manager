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

static int effective_priority(const WsOrder *o) {
    int eff = o->base_priority + o->aging_boost;
    if (eff > 60) eff = 60;
    if (eff < 1) eff = 1;
    return eff;
}

static bool order_is_lock_eligible(const WsOrder *order,
                                   const WsLockAvailTable *lock_tbl,
                                   double sim_time_sec) {
    if (!lock_tbl || !lock_tbl->enabled || !order) return true;
    /* In Prevention ON mode a robot locks strictly ONE box at a time (the next
     * unpicked line), so check only that box — never block on later lines! */
    for (int i = 0; i < order->line_count; i++) {
        const WsOrderLine *ol = &order->lines[i];
        if (ol->picked_qty + 1e-9 >= ol->qty) continue;
        int iid = ol->item_id;
        if (iid < 0 || iid >= WS_MAX_ITEMS) return true;
        /* Box physically locked by another robot right now */
        if (lock_tbl->holder_robot_id[iid] > 0) return false;
        /* Box reserved by another woken waiter's baton-pass turn token */
        int turn_oid = lock_tbl->turn_order_id[iid];
        if (turn_oid > 0 && turn_oid != order->id &&
            lock_tbl->turn_expires_sim_sec[iid] > sim_time_sec + 1e-6) {
            return false;
        }
        return true;
    }
    return true;
}

static bool order_beats_ex(const WsOrder *a,
                           const WsOrder *b,
                           WsSchedAlgo algo,
                           double sim_time_sec) {
    /* 1. Woken waiter-turn holders & escalated multi-item orders always jump ahead
     *    so they claim their turn token before lease expiry (zero hijacking/starvation). */
    bool a_vip = (a->has_waiter_turn || a->escalated);
    bool b_vip = (b->has_waiter_turn || b->escalated);
    if (a_vip != b_vip) return a_vip;
    if (a_vip && b_vip && a->has_waiter_turn != b->has_waiter_turn) {
        return a->has_waiter_turn;
    }

    if (algo == WS_ALGO_SJF) {
        /* Anti-starvation HRRN blend: once an order waits >= 3.0 sim seconds,
         * score by Highest Response Ratio Next = (wait_ms + rem_ms) / rem_ms
         * so floods of short orders can never starve long orders forever. */
        double wait_a = (sim_time_sec > a->arrival_sim_sec)
                            ? (sim_time_sec - a->arrival_sim_sec) * 1000.0
                            : 0.0;
        double wait_b = (sim_time_sec > b->arrival_sim_sec)
                            ? (sim_time_sec - b->arrival_sim_sec) * 1000.0
                            : 0.0;
        if (wait_a >= 3000.0 || wait_b >= 3000.0) {
            double rem_a = (a->remaining_ms > 100) ? (double)a->remaining_ms : 100.0;
            double rem_b = (b->remaining_ms > 100) ? (double)b->remaining_ms : 100.0;
            double rr_a = (wait_a + rem_a) / rem_a;
            double rr_b = (wait_b + rem_b) / rem_b;
            if (rr_a != rr_b) return rr_a > rr_b;
        }
        if (a->remaining_ms != b->remaining_ms) {
            return a->remaining_ms < b->remaining_ms;
        }
        if (a->arrival_sim_sec != b->arrival_sim_sec) {
            return a->arrival_sim_sec < b->arrival_sim_sec;
        }
        return a->id < b->id;
    }

    if (algo == WS_ALGO_PRIORITY) {
        int pa = effective_priority(a);
        int pb = effective_priority(b);
        if (pa != pb) {
            return pa > pb;
        }
        if (a->arrival_sim_sec != b->arrival_sim_sec) {
            return a->arrival_sim_sec < b->arrival_sim_sec;
        }
        return a->id < b->id;
    }

    /* FCFS and RR preserve FIFO queue order (except VIP turn holders above) */
    return false;
}

static int select_index_eligible(const WsOrderQueue *q,
                                 WsSchedAlgo algo,
                                 double sim_time_sec,
                                 bool check_backoff,
                                 const WsLockAvailTable *lock_tbl) {
    int best = -1;
    for (int i = 0; i < q->count; i++) {
        if (check_backoff && q->items[i].retry_after_sec > sim_time_sec + 1e-6) {
            continue;
        }
        if (lock_tbl && lock_tbl->enabled &&
            !order_is_lock_eligible(&q->items[i], lock_tbl, sim_time_sec)) {
            continue;
        }
        if (best < 0) {
            best = i;
            continue;
        }
        if (order_beats_ex(&q->items[i], &q->items[best], algo, sim_time_sec)) {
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

    int idx = select_index_eligible(q, algo, 0.0, false, NULL);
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

bool ws_queue_pop_eligible_ex(WsOrderQueue *q,
                              WsSchedAlgo algo,
                              double sim_time_sec,
                              const WsLockAvailTable *lock_tbl,
                              WsOrder *out_order) {
    if (!q || !out_order) return false;

    pthread_mutex_lock(&q->mutex);
    int idx = select_index_eligible(q, algo, sim_time_sec, true, lock_tbl);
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
    return ws_queue_pop_eligible_ex(q, algo, sim_time_sec, NULL, out_order);
}

int ws_queue_snapshot_ordered_ex(WsOrderQueue *q,
                                 WsSchedAlgo algo,
                                 double sim_time_sec,
                                 const WsLockAvailTable *lock_tbl,
                                 WsOrder *out_orders,
                                 int max_orders) {
    if (!q || !out_orders || max_orders <= 0) return 0;

    pthread_mutex_lock(&q->mutex);
    int n = (q->count < max_orders) ? q->count : max_orders;
    if (n <= 0) {
        pthread_mutex_unlock(&q->mutex);
        return 0;
    }

    for (int i = 0; i < n; i++) {
        out_orders[i] = q->items[i];
    }
    pthread_mutex_unlock(&q->mutex);

    /* Selection-sort into exact dispatch order (lock-eligible first when enabled,
     * then VIP turn/escalated, then SJF/HRRN or PRIORITY+aging or FCFS/RR). */
    for (int i = 0; i < n - 1; i++) {
        int best = i;
        for (int j = i + 1; j < n; j++) {
            bool j_elig = (!lock_tbl || !lock_tbl->enabled)
                              ? true
                              : order_is_lock_eligible(&out_orders[j], lock_tbl, sim_time_sec);
            bool b_elig = (!lock_tbl || !lock_tbl->enabled)
                              ? true
                              : order_is_lock_eligible(&out_orders[best], lock_tbl, sim_time_sec);
            if (j_elig != b_elig) {
                if (j_elig) best = j;
                continue;
            }
            if (order_beats_ex(&out_orders[j], &out_orders[best], algo, sim_time_sec)) {
                best = j;
            }
        }
        if (best != i) {
            WsOrder tmp = out_orders[i];
            out_orders[i] = out_orders[best];
            out_orders[best] = tmp;
        }
    }
    return n;
}

int ws_queue_snapshot_ordered(WsOrderQueue *q,
                              WsSchedAlgo algo,
                              WsOrder *out_orders,
                              int max_orders) {
    return ws_queue_snapshot_ordered_ex(q, algo, 0.0, NULL, out_orders, max_orders);
}

/* Sim-time aging: freezes cleanly while paused, never collapses all orders to prio 10 */
void ws_queue_apply_aging_sim(WsOrderQueue *q, double sim_time_sec) {
    if (!q) return;

    pthread_mutex_lock(&q->mutex);
    for (int i = 0; i < q->count; i++) {
        double waited_sec = (sim_time_sec > q->items[i].arrival_sim_sec)
                                ? (sim_time_sec - q->items[i].arrival_sim_sec)
                                : 0.0;
        int boost = (int)(waited_sec / 2.0);
        if (boost > 40) boost = 40;
        if (boost > q->items[i].aging_boost) {
            q->items[i].aging_boost = boost;
        }
        int disp = q->items[i].base_priority + q->items[i].aging_boost;
        if (disp > 10) disp = 10;
        q->items[i].priority = disp;
    }
    pthread_mutex_unlock(&q->mutex);
}

void ws_queue_apply_aging(WsOrderQueue *q, uint64_t now_ms) {
    if (!q) return;

    pthread_mutex_lock(&q->mutex);
    for (int i = 0; i < q->count; i++) {
        uint64_t waited = (now_ms > q->items[i].arrival_ms)
                              ? (now_ms - q->items[i].arrival_ms)
                              : 0;
        int boost = (int)(waited / 400ULL);
        if (boost > 40) boost = 40;
        if (boost > q->items[i].aging_boost) {
            q->items[i].aging_boost = boost;
        }
        int aged = q->items[i].base_priority + q->items[i].aging_boost;
        if (aged > 10) aged = 10;
        q->items[i].priority = aged;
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
