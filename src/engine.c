#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static void sleep_ms(long ms) {
    if (ms <= 0) return;
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&req, NULL);
}

static double clamp_speed(double speed) {
    if (!isfinite(speed) || speed < WS_MIN_SIM_SPEED) return WS_MIN_SIM_SPEED;
    if (speed > WS_MAX_SIM_SPEED) return WS_MAX_SIM_SPEED;
    return speed;
}

static double snap_near_int(double v) {
    if (!isfinite(v)) return 0.0;
    double r = round(v);
    return (fabs(v - r) <= 1e-6) ? r : v;
}

double waresync_effective_pick_rate(const WsRobot *robot, double sim_speed_multiplier) {
    if (!robot || !isfinite(robot->base_pick_rate) || robot->base_pick_rate <= 0.0) {
        return 0.0;
    }
    return robot->base_pick_rate * clamp_speed(sim_speed_multiplier);
}

double waresync_clamp_pick_delta(double remaining_qty,
                                 const WsRobot *robot,
                                 double sim_speed_multiplier,
                                 double dt_sec) {
    if (!isfinite(remaining_qty) || remaining_qty <= 0.0 || !isfinite(dt_sec) || dt_sec <= 0.0) {
        return 0.0;
    }
    double delta = waresync_effective_pick_rate(robot, sim_speed_multiplier) * dt_sec;
    if (!isfinite(delta) || delta < 0.0) return 0.0;
    if (delta > remaining_qty) return remaining_qty;
    return delta;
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
            memmove(&wh->orders[0], &wh->orders[1],
                    (size_t)(wh->order_capacity - 1) * sizeof(WsOrder));
            wh->order_count = wh->order_capacity - 1;
        }
    }
    wh->orders[wh->order_count++] = *order;
}

static void pcb_sync_locks(WsPCB *pcb, const WsOrder *order, const char *waiting_item) {
    if (!pcb || !order) return;
    pcb->held_locks[0] = '\0';
    size_t off = 0;
    for (int i = 0; i < order->line_count; i++) {
        if (order->lines[i].locked) {
            int w = snprintf(pcb->held_locks + off, sizeof(pcb->held_locks) - off,
                             "%s%s", (off > 0) ? "," : "", order->lines[i].item_name);
            if (w <= 0 || (size_t)w >= sizeof(pcb->held_locks) - off) break;
            off += (size_t)w;
        }
    }
    if (waiting_item && waiting_item[0] != '\0') {
        snprintf(pcb->waiting_lock, sizeof(pcb->waiting_lock), "%s", waiting_item);
    } else {
        pcb->waiting_lock[0] = '\0';
    }
}

static void pcb_sync_pc(WsOrder *order) {
    if (!order) return;
    order->pcb.pid = order->id;
    order->pcb.total_lines = order->line_count;
    int line_idx = order->line_count > 0 ? order->line_count - 1 : 0;
    double unit_done = 0.0;
    for (int i = 0; i < order->line_count; i++) {
        if (order->lines[i].picked_qty + 1e-6 < order->lines[i].qty) {
            line_idx = i;
            unit_done = order->lines[i].picked_qty;
            break;
        }
        unit_done = order->lines[i].picked_qty;
    }
    order->pcb.pc_line = line_idx;
    order->pcb.pc_unit = unit_done;
}

static void pcb_format_saved_ctx(WsOrder *order, const char *reason) {
    if (!order) return;
    pcb_sync_pc(order);
    if (reason) {
        snprintf(order->pcb.last_save_reason, sizeof(order->pcb.last_save_reason), "%s", reason);
    }
    double rem = order->total_qty - order->picked_qty;
    if (rem < 0.0) rem = 0.0;
    snprintf(order->pcb.saved_ctx, sizeof(order->pcb.saved_ctx),
             "L%d:U%.0f/%.0f rem=%.0f",
             order->pcb.pc_line, order->pcb.pc_unit,
             (order->pcb.pc_line < order->line_count) ? order->lines[order->pcb.pc_line].qty : 0.0,
             rem);
}

static void update_order_state(WsWarehouse *wh, const WsOrder *order) {
    pthread_mutex_lock(&wh->orders_mutex);
    record_order_locked(wh, order);
    pthread_mutex_unlock(&wh->orders_mutex);
}

static double current_sim_time(WsWarehouse *wh) {
    pthread_mutex_lock(&wh->sim_mutex);
    double t = wh->sim_time_sec;
    pthread_mutex_unlock(&wh->sim_mutex);
    return t;
}

static void summarize_order_items(const WsOrder *order, char *buf, size_t sz) {
    if (!buf || sz == 0) return;
    buf[0] = '\0';
    size_t off = 0;
    for (int i = 0; i < order->line_count; i++) {
        int wrote = snprintf(buf + off, sz - off, "%s%s x%.1f",
                             (i > 0) ? ", " : "",
                             order->lines[i].item_name,
                             order->lines[i].qty);
        if (wrote <= 0 || (size_t)wrote >= sz - off) break;
        off += (size_t)wrote;
    }
}

static void recompute_order_progress(WsOrder *order) {
    double req = 0.0;
    double picked = 0.0;
    for (int i = 0; i < order->line_count; i++) {
        req += order->lines[i].qty;
        picked += order->lines[i].picked_qty;
    }
    order->total_qty = req;
    order->picked_qty = picked;
    if (req > 1e-9) {
        double pct = (picked / req) * 100.0;
        if (pct < 0.0) pct = 0.0;
        if (pct > 100.0) pct = 100.0;
        order->progress_pct = pct;
        order->remaining_ms = (int)(((req - picked) / req) * (double)order->burst_ms);
        if (order->remaining_ms < 0) order->remaining_ms = 0;
    } else {
        order->progress_pct = 100.0;
        order->remaining_ms = 0;
    }
}

static void sync_robot_held_locked(WsWarehouse *wh, WsRobot *robot, const WsOrder *order) {
    robot->held_count = 0;
    if (!order) return;
    for (int i = 0; i < order->line_count; i++) {
        if (order->lines[i].locked && robot->held_count < WS_MAX_ORDER_LINES) {
            int idx = robot->held_count++;
            robot->held_item_ids[idx] = order->lines[i].item_id;
            snprintf(robot->held_item_names[idx], WS_MAX_NAME_LEN,
                     "%s", order->lines[i].item_name);
        }
    }
    (void)wh;
}

static void set_robot_status(WsWarehouse *wh,
                             WsRobot *robot,
                             WsRobotState state,
                             int order_id,
                             const char *item_name,
                             double qty_kg,
                             double progress_exact_pct) {
    pthread_mutex_lock(&wh->robot_mutex);
    robot->state = state;
    robot->current_order_id = order_id;
    if (item_name) {
        snprintf(robot->current_item, WS_MAX_NAME_LEN, "%s", item_name);
    } else {
        robot->current_item[0] = '\0';
    }
    robot->current_qty_kg = qty_kg;
    if (progress_exact_pct < 0.0) progress_exact_pct = 0.0;
    if (progress_exact_pct > 100.0) progress_exact_pct = 100.0;
    robot->progress_exact_pct = progress_exact_pct;
    robot->progress_pct = (int)lround(progress_exact_pct);
    pthread_mutex_unlock(&wh->robot_mutex);
}

static void add_item_waiter(WsWarehouse *wh, int item_id, int robot_id) {
    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_by_id_locked(wh, item_id);
    if (idx >= 0) {
        WsItem *item = &wh->inventory[idx];
        bool exists = false;
        for (int i = 0; i < item->waiting_count; i++) {
            if (item->waiting_robot_ids[i] == robot_id) {
                exists = true;
                break;
            }
        }
        if (!exists && item->waiting_count < WS_MAX_ROBOTS_TRACKED) {
            item->waiting_robot_ids[item->waiting_count++] = robot_id;
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
}

static void remove_item_waiter(WsWarehouse *wh, int item_id, int robot_id) {
    if (item_id < 0) return;
    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_by_id_locked(wh, item_id);
    if (idx >= 0) {
        WsItem *item = &wh->inventory[idx];
        for (int i = 0; i < item->waiting_count; i++) {
            if (item->waiting_robot_ids[i] == robot_id) {
                for (int j = i; j < item->waiting_count - 1; j++) {
                    item->waiting_robot_ids[j] = item->waiting_robot_ids[j + 1];
                }
                item->waiting_count--;
                break;
            }
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
}

static void set_item_holder_ui(WsWarehouse *wh, int item_id, int holder_robot_id) {
    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_by_id_locked(wh, item_id);
    if (idx >= 0) {
        wh->inventory[idx].lock_holder_robot_id = holder_robot_id;
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
}

typedef enum {
    WS_REL_COMMIT = 0,      /* Normal completion: clear tiny leftover reservation epsilon */
    WS_REL_ROLLBACK = 1,    /* Failure / abort / defer: restore uncommitted reserved_qty */
    WS_REL_KEEP_RESERVE = 2 /* RR preemption / partial defer: keep reserved_qty intact! */
} WsLockReleaseMode;

static double current_sim_time(WsWarehouse *wh);
static unsigned int ws_rand_u32(unsigned int *state);
static void wait_brief_on_lock_cv(WsWarehouse *wh, long ms);
static void wait_while_paused_or_halted(WsWarehouse *wh, WsRobot *robot);
static void sync_item_wait_meta_ui(WsWarehouse *wh, int item_id, int turn_order_id, int queued_waiters);
static bool pop_next_waiter_locked(WsWarehouse *wh,
                                   int item_id,
                                   double sim_t,
                                   WsOrder *out_order,
                                   int *out_turn_id,
                                   int *out_qlen);

/* Called without robot_mutex to push a woken waiter back to READY cleanly. */
static void enqueue_woken_order(WsWarehouse *wh,
                                WsOrder *woken,
                                int item_id,
                                const char *item_name,
                                int sender_robot_id,
                                const char *reason) {
    woken->state = WS_ORDER_PENDING;
    woken->has_waiter_turn = true;
    woken->waiting_item_id = -1;
    woken->waiting_item_name[0] = '\0';
    woken->wait_queue_pos = 0;
    woken->pcb.state = WS_PROC_READY;
    woken->pcb.assigned_cpu = -1;
    pcb_sync_locks(&woken->pcb, woken, NULL);
    pcb_format_saved_ctx(woken, reason ? reason : "LOCK_SIGNAL");
    update_order_state(wh, woken);

    pthread_mutex_lock(&wh->metrics_mutex);
    wh->metrics.total_signals++;
    pthread_mutex_unlock(&wh->metrics_mutex);

    if (sender_robot_id > 0) {
        ws_trace_log(wh, "MUTEX_SIGNAL",
                     "R%d signaled '%s' unlock -> woke O#%d (WAITING -> READY, turn granted)",
                     sender_robot_id, item_name ? item_name : "item", woken->id);
    } else {
        ws_trace_log(wh, "MUTEX_SIGNAL",
                     "Turn released on '%s' -> woke O#%d (WAITING -> READY, turn granted)",
                     item_name ? item_name : "item", woken->id);
    }
    if (!atomic_load(&wh->stop_requested)) {
        ws_queue_push(&wh->queue, woken, &wh->stop_requested);
    }
    (void)item_id;
}

/* Release any unconsumed waiter-turn tokens held by order->id (e.g. if it failed
 * fast on another line's shortage) and wake the next FIFO waiter on those items. */
static void release_order_turn_tokens(WsWarehouse *wh, const WsOrder *order) {
    if (!wh || !order || !order->has_waiter_turn) return;
    double sim_t = current_sim_time(wh);

    for (int i = 0; i < order->line_count; i++) {
        int iid = order->lines[i].item_id;
        if (iid < 0 || iid >= WS_MAX_ITEMS) continue;

        WsOrder woken;
        bool did_wake = false;
        int new_turn = -1;
        int new_qlen = 0;

        pthread_mutex_lock(&wh->robot_mutex);
        WsItemLock *il = &wh->item_locks[iid];
        if (il->turn_order_id == order->id) {
            il->turn_order_id = -1;
            il->turn_expires_sim_sec = 0.0;
            if (il->holder_robot_id <= 0) {
                did_wake = pop_next_waiter_locked(wh, iid, sim_t, &woken, &new_turn, &new_qlen);
            } else {
                new_qlen = il->waiter_count;
            }
            pthread_mutex_unlock(&wh->robot_mutex);
            sync_item_wait_meta_ui(wh, iid, new_turn, new_qlen);
            if (did_wake) {
                enqueue_woken_order(wh, &woken, iid, order->lines[i].item_name, 0, "TURN_RELEASE");
            }
        } else {
            pthread_mutex_unlock(&wh->robot_mutex);
        }
    }
}

static void record_robot_event_locked(WsRobot *robot, const char *kind, int order_id, int item_id) {
    if (!robot) return;
    robot->last_event_seq++;
    snprintf(robot->last_event_kind, sizeof(robot->last_event_kind), "%s", kind ? kind : "");
    robot->last_event_order_id = order_id;
    robot->last_event_item_id = item_id;
}

static void sync_item_wait_meta_ui(WsWarehouse *wh, int item_id, int turn_order_id, int queued_waiters) {
    if (item_id < 0 || item_id >= WS_MAX_ITEMS) return;
    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_by_id_locked(wh, item_id);
    if (idx >= 0) {
        wh->inventory[idx].turn_order_id = turn_order_id;
        wh->inventory[idx].queued_waiter_count = queued_waiters;
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
}

static void build_lock_avail_table_locked(WsWarehouse *wh,
                                          double sim_t,
                                          bool expire_stale,
                                          WsLockAvailTable *tbl) {
    tbl->enabled = atomic_load(&wh->resources.prevent_deadlock);
    for (int i = 0; i < WS_MAX_ITEMS; i++) {
        WsItemLock *il = &wh->item_locks[i];
        if (expire_stale && il->turn_order_id > 0 && il->turn_expires_sim_sec <= sim_t + 1e-6) {
            il->turn_order_id = -1;
            il->turn_expires_sim_sec = 0.0;
        }
        tbl->holder_robot_id[i] = il->holder_robot_id;
        tbl->turn_order_id[i] = il->turn_order_id;
        tbl->turn_expires_sim_sec[i] = il->turn_expires_sim_sec;
    }
}

/* Reclaim any expired turn tokens when a robot polls for work, waking parked waiters. */
static void reclaim_expired_turns(WsWarehouse *wh, double sim_t) {
    for (int iid = 0; iid < WS_MAX_ITEMS; iid++) {
        WsOrder woken;
        bool did_wake = false;
        int new_turn = -1;
        int new_qlen = 0;
        char iname[WS_MAX_NAME_LEN];
        iname[0] = '\0';

        pthread_mutex_lock(&wh->robot_mutex);
        WsItemLock *il = &wh->item_locks[iid];
        if (il->turn_order_id > 0 && il->turn_expires_sim_sec <= sim_t + 1e-6) {
            il->turn_order_id = -1;
            il->turn_expires_sim_sec = 0.0;
            if (il->holder_robot_id <= 0 && il->waiter_count > 0) {
                did_wake = pop_next_waiter_locked(wh, iid, sim_t, &woken, &new_turn, &new_qlen);
                if (did_wake) {
                    snprintf(iname, sizeof(iname), "%s", woken.waiting_item_name);
                }
            }
            pthread_mutex_unlock(&wh->robot_mutex);
            sync_item_wait_meta_ui(wh, iid, new_turn, new_qlen);
            if (did_wake) {
                enqueue_woken_order(wh, &woken, iid, iname, 0, "TURN_LEASE");
            }
        } else {
            pthread_mutex_unlock(&wh->robot_mutex);
        }
    }
}

/* Caller holds wh->robot_mutex. Pops the oldest parked order waiting on item_id
 * and grants it a logical baton-pass turn token so newcomers cannot barge ahead. */
static bool pop_next_waiter_locked(WsWarehouse *wh,
                                   int item_id,
                                   double sim_t,
                                   WsOrder *out_order,
                                   int *out_turn_id,
                                   int *out_qlen) {
    *out_turn_id = -1;
    *out_qlen = 0;
    if (item_id < 0 || item_id >= WS_MAX_ITEMS) return false;
    WsItemLock *il = &wh->item_locks[item_id];

    while (il->waiter_count > 0) {
        int oid = il->waiter_order_ids[0];
        for (int j = 0; j < il->waiter_count - 1; j++) {
            il->waiter_order_ids[j] = il->waiter_order_ids[j + 1];
        }
        il->waiter_count--;

        for (int w = 0; w < wh->waiting_count; w++) {
            if (wh->waiting_orders[w].id == oid) {
                *out_order = wh->waiting_orders[w];
                for (int j = w; j < wh->waiting_count - 1; j++) {
                    wh->waiting_orders[j] = wh->waiting_orders[j + 1];
                }
                wh->waiting_count--;

                il->turn_order_id = oid;
                il->turn_expires_sim_sec = sim_t + WS_WAIT_TURN_LEASE_SEC;
                *out_turn_id = oid;
                *out_qlen = il->waiter_count;
                return true;
            }
        }
    }
    *out_qlen = il->waiter_count;
    return false;
}

static bool acquire_sem_interruptible(WsWarehouse *wh,
                                      WsRobot *robot,
                                      sem_t *sem,
                                      atomic_int *used_ctr,
                                      atomic_int *wait_ctr,
                                      bool *robot_flag,
                                      const char *label) {
    if (*robot_flag) return true;
    bool logged_wait = false;
    for (;;) {
        if (atomic_load(&wh->stop_requested) || atomic_load(&robot->abort_for_recovery)) {
            if (logged_wait) atomic_fetch_sub(wait_ctr, 1);
            return false;
        }
        pthread_mutex_lock(&wh->sim_mutex);
        bool halted = wh->paused || wh->deadlock_halted;
        pthread_mutex_unlock(&wh->sim_mutex);
        if (halted) {
            if (logged_wait) {
                atomic_fetch_sub(wait_ctr, 1);
                logged_wait = false;
            }
            wait_while_paused_or_halted(wh, robot);
            continue;
        }
        if (sem_trywait(sem) == 0) {
            if (logged_wait) atomic_fetch_sub(wait_ctr, 1);
            int cur = atomic_fetch_add(used_ctr, 1) + 1;
            pthread_mutex_lock(&wh->robot_mutex);
            *robot_flag = true;
            pthread_mutex_unlock(&wh->robot_mutex);
            if (logged_wait) {
                ws_trace_log(wh, "SEM_ACQUIRE", "R%d acquired %s slot (%d in use)",
                             robot->id, label, cur);
            }
            return true;
        }
        if (!logged_wait) {
            logged_wait = true;
            atomic_fetch_add(wait_ctr, 1);
            pthread_mutex_lock(&wh->metrics_mutex);
            wh->metrics.total_sem_waits++;
            pthread_mutex_unlock(&wh->metrics_mutex);
            ws_trace_log(wh, "SEM_WAIT", "R%d waiting for %s counting semaphore slot",
                         robot->id, label);
        }
        wait_brief_on_lock_cv(wh, 20);
    }
}

static void release_sem_slot(WsWarehouse *wh,
                             WsRobot *robot,
                             sem_t *sem,
                             atomic_int *used_ctr,
                             bool *robot_flag) {
    bool held = false;
    pthread_mutex_lock(&wh->robot_mutex);
    if (*robot_flag) {
        *robot_flag = false;
        held = true;
    }
    pthread_mutex_unlock(&wh->robot_mutex);
    if (!held) return;

    atomic_fetch_sub(used_ctr, 1);
    sem_post(sem);

    /* Wake oldest order parked in WAITING for this semaphore (non-blocking defer) */
    if (!atomic_load(&wh->stop_requested)) {
        int wait_tag = (sem == &wh->resources.pathway_slots) ? -2 : -3;
        const char *label = (wait_tag == -2) ? "Pathway" : "Packing";
        WsOrder woken;
        bool has_woken = false;
        double sim_t = current_sim_time(wh);

        pthread_mutex_lock(&wh->robot_mutex);
        for (int w = 0; w < wh->waiting_count; w++) {
            if (wh->waiting_orders[w].waiting_item_id == wait_tag) {
                woken = wh->waiting_orders[w];
                for (int j = w; j < wh->waiting_count - 1; j++) {
                    wh->waiting_orders[j] = wh->waiting_orders[j + 1];
                }
                wh->waiting_count--;
                if (sim_t > woken.wait_started_sim_sec) {
                    woken.pcb.wait_time_ms += (sim_t - woken.wait_started_sim_sec) * 1000.0;
                }
                woken.waiting_item_id = -1;
                woken.waiting_item_name[0] = '\0';
                woken.wait_queue_pos = 0;
                woken.pcb.state = WS_PROC_READY;
                woken.pcb.waiting_lock[0] = '\0';
                pcb_format_saved_ctx(&woken, "SEM_SIGNAL");
                if (robot) {
                    robot->signals_sent++;
                    record_robot_event_locked(robot, "SIGNAL", woken.id, wait_tag);
                }
                has_woken = true;
                break;
            }
        }
        pthread_mutex_unlock(&wh->robot_mutex);

        if (has_woken) {
            update_order_state(wh, &woken);
            ws_trace_log(wh, "SEM_SIGNAL",
                         "R%d freed %s slot -> woke O#%d to READY",
                         robot ? robot->id : 0, label, woken.id);
            ws_queue_push(&wh->queue, &woken, &wh->stop_requested);
        }
    }

    pthread_mutex_lock(&wh->sim_mutex);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);
}

/* Non-blocking semaphore acquisition for Prevention ON:
 * If a counting semaphore slot is free, acquire it immediately.
 * If full, park the Order (Process) in WAITING and free the Robot (CPU)! */
static bool try_acquire_sem_or_defer(WsWarehouse *wh,
                                     WsRobot *robot,
                                     WsOrder *order,
                                     sem_t *sem,
                                     atomic_int *used_ctr,
                                     atomic_int *wait_ctr,
                                     bool *robot_flag,
                                     int wait_tag,
                                     const char *label) {
    if (*robot_flag) return true;

    if (sem_trywait(sem) == 0) {
        atomic_fetch_add(used_ctr, 1);
        pthread_mutex_lock(&wh->robot_mutex);
        *robot_flag = true;
        pthread_mutex_unlock(&wh->robot_mutex);
        return true;
    }

    double park_t = current_sim_time(wh);
    bool parked = false;
    int qpos = 0;

    pthread_mutex_lock(&wh->robot_mutex);
    /* Re-check inside robot_mutex to prevent lost wakeup with release_sem_slot() */
    if (sem_trywait(sem) == 0) {
        atomic_fetch_add(used_ctr, 1);
        *robot_flag = true;
        pthread_mutex_unlock(&wh->robot_mutex);
        return true;
    }

    if (wh->waiting_count < wh->waiting_capacity) {
        order->defer_count++;
        order->waiting_item_id = wait_tag;
        snprintf(order->waiting_item_name, WS_MAX_NAME_LEN, "%s", label);
        order->wait_started_sim_sec = park_t;
        order->assigned_robot_id = -1;
        order->pcb.state = WS_PROC_WAITING;
        order->pcb.assigned_cpu = -1;
        order->pcb.quantum_used_ms = 0.0;
        order->pcb.context_switches++;
        snprintf(order->pcb.waiting_lock, sizeof(order->pcb.waiting_lock), "%s", label);
        pcb_format_saved_ctx(order, "SEM_DEFER");

        for (int k = 0; k < wh->waiting_count; k++) {
            if (wh->waiting_orders[k].waiting_item_id == wait_tag) qpos++;
        }
        order->wait_queue_pos = qpos + 1;
        wh->waiting_orders[wh->waiting_count++] = *order;

        robot->defer_count++;
        robot->context_switches++;
        robot->target_item_id = -1;
        robot->target_item_name[0] = '\0';
        record_robot_event_locked(robot, "DEFER", order->id, wait_tag);
        parked = true;
    }
    pthread_mutex_unlock(&wh->robot_mutex);

    if (parked) {
        pthread_mutex_lock(&wh->metrics_mutex);
        wh->metrics.total_context_switches++;
        wh->metrics.total_defers++;
        pthread_mutex_unlock(&wh->metrics_mutex);

        update_order_state(wh, order);
        ws_trace_log(wh, "DEFER",
                     "O#%d deferred to WAITING (%s full, pos=%d) — R%d stays free!",
                     order->id, label, qpos + 1, robot->id);
        set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0.0);
        return false;
    }

    /* Fallback only if waiting_orders array is completely full */
    return acquire_sem_interruptible(wh, robot, sem, used_ctr, wait_ctr, robot_flag, label);
}

/* Release a single order line's physical box mutex, signal its oldest FIFO waiter,
 * and settle its reservation according to mode (COMMIT / ROLLBACK / KEEP_RESERVE). */
static void release_single_line_lock(WsWarehouse *wh,
                                     WsRobot *robot,
                                     WsOrder *order,
                                     WsOrderLine *line,
                                     WsLockReleaseMode mode,
                                     double sim_t,
                                     bool log_releases) {
    if (!line) return;
    if (line->reserved && mode == WS_REL_ROLLBACK && line->item_id >= 0) {
        double uncomm = line->reserved_qty;
        if (uncomm > 0.0) {
            pthread_mutex_lock(&wh->inventory_mutex);
            int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
            if (idx >= 0) {
                WsItem *item = &wh->inventory[idx];
                item->reserved_qty = snap_near_int(item->reserved_qty - uncomm);
                if (item->reserved_qty < 0.0) item->reserved_qty = 0.0;
                item->total_qty = snap_near_int(item->total_qty);
                item->available_qty = snap_near_int(item->total_qty - item->reserved_qty);
                if (item->available_qty < 0.0) item->available_qty = 0.0;
                item->quantity_kg = item->available_qty;
            }
            pthread_mutex_unlock(&wh->inventory_mutex);
        }
        line->reserved_qty = 0.0;
        line->reserved = false;
    } else if (line->reserved && mode == WS_REL_COMMIT) {
        double leftover = line->reserved_qty;
        if (leftover > 0.0 && line->item_id >= 0) {
            pthread_mutex_lock(&wh->inventory_mutex);
            int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
            if (idx >= 0) {
                WsItem *item = &wh->inventory[idx];
                double take = (leftover < item->reserved_qty) ? leftover : item->reserved_qty;
                if (take > item->total_qty) take = item->total_qty;
                if (take < 0.0) take = 0.0;
                item->total_qty = snap_near_int(item->total_qty - take);
                item->reserved_qty = snap_near_int(item->reserved_qty - take);
                if (item->total_qty < 0.0) item->total_qty = 0.0;
                if (item->reserved_qty < 0.0) item->reserved_qty = 0.0;
                item->available_qty = snap_near_int(item->total_qty - item->reserved_qty);
                if (item->available_qty < 0.0) item->available_qty = 0.0;
                item->quantity_kg = item->available_qty;
            }
            pthread_mutex_unlock(&wh->inventory_mutex);
        }
        line->reserved_qty = 0.0;
        line->reserved = false;
    }

    if (line->locked && line->item_id >= 0 && line->item_id < WS_MAX_ITEMS) {
        int iid = line->item_id;
        line->locked = false;

        WsOrder woken;
        bool did_wake = false;
        int turn_id = -1;
        int qlen = 0;

        pthread_mutex_lock(&wh->robot_mutex);
        wh->item_locks[iid].holder_robot_id = -1;
        wh->item_locks[iid].holder_order_id = -1;
        if (wh->item_locks[iid].turn_order_id == order->id) {
            wh->item_locks[iid].turn_order_id = -1;
            wh->item_locks[iid].turn_expires_sim_sec = 0.0;
        }
        sync_robot_held_locked(wh, robot, order);
        did_wake = pop_next_waiter_locked(wh, iid, sim_t, &woken, &turn_id, &qlen);
        if (did_wake) {
            robot->signals_sent++;
            record_robot_event_locked(robot, "SIGNAL", woken.id, iid);
        }
        pthread_mutex_unlock(&wh->robot_mutex);

        set_item_holder_ui(wh, iid, -1);
        sync_item_wait_meta_ui(wh, iid, turn_id, qlen);
        pthread_mutex_unlock(&wh->item_locks[iid].mutex);

        if (log_releases) {
            ws_trace_log(wh, "MUTEX_RELEASE", "R%d released box lock on '%s' (O#%d)",
                         robot->id, line->item_name, order->id);
        }
        if (did_wake) {
            enqueue_woken_order(wh, &woken, iid, line->item_name, robot->id, "LOCK_SIGNAL");
        }
    }
}

/* Atomically verify and reserve stock for ALL unpicked lines under inventory_mutex.
 * This prevents overselling and partial-order failures while allowing each robot
 * to hold strictly ONE physical item box lock at a time during picking! */
static bool reserve_all_lines_atomic(WsWarehouse *wh,
                                     WsOrder *order,
                                     char *failed_reason,
                                     size_t reason_sz) {
    pthread_mutex_lock(&wh->inventory_mutex);
    for (int i = 0; i < order->line_count; i++) {
        WsOrderLine *line = &order->lines[i];
        double needed = line->qty - line->picked_qty;
        if (needed <= 1e-9 || line->reserved) continue;
        if (line->item_id < 0 || line->item_id >= WS_MAX_ITEMS) {
            pthread_mutex_unlock(&wh->inventory_mutex);
            if (failed_reason && reason_sz > 0) {
                snprintf(failed_reason, reason_sz,
                         "Item '%s' not found in inventory", line->item_name);
            }
            return false;
        }
        int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
        if (idx < 0) {
            pthread_mutex_unlock(&wh->inventory_mutex);
            if (failed_reason && reason_sz > 0) {
                snprintf(failed_reason, reason_sz, "Item '%s' removed", line->item_name);
            }
            return false;
        }
        if (wh->inventory[idx].available_qty + 1e-9 < needed) {
            double avail = wh->inventory[idx].available_qty;
            pthread_mutex_unlock(&wh->inventory_mutex);
            if (failed_reason && reason_sz > 0) {
                snprintf(failed_reason, reason_sz,
                         "O#%d shortage on '%s': need %.2f %s, avail %.2f %s (atomic upfront reserve, 0 box lock needed)",
                         order->id, line->item_name, needed, line->unit, avail, line->unit);
            }
            return false;
        }
    }

    /* All lines verified -> reserve atomically in the same critical section */
    for (int i = 0; i < order->line_count; i++) {
        WsOrderLine *line = &order->lines[i];
        double needed = line->qty - line->picked_qty;
        if (needed <= 1e-9 || line->reserved) continue;
        int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
        if (idx >= 0) {
            WsItem *item = &wh->inventory[idx];
            item->reserved_qty = snap_near_int(item->reserved_qty + needed);
            item->available_qty = snap_near_int(item->total_qty - item->reserved_qty);
            if (item->available_qty < 0.0) item->available_qty = 0.0;
            item->quantity_kg = item->available_qty;
            line->reserved_qty = needed;
            line->reserved = true;
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
    order->preempt_reserved = true;
    return true;
}

/* Release all item locks held by this order, signal FIFO waiters (baton pass),
 * and handle uncommitted reservations per mode (COMMIT / ROLLBACK / KEEP_RESERVE). */
static void release_order_locks_ex(WsWarehouse *wh,
                                   WsRobot *robot,
                                   WsOrder *order,
                                   WsLockReleaseMode mode,
                                   bool log_releases) {
    double sim_t = current_sim_time(wh);

    for (int i = order->line_count - 1; i >= 0; i--) {
        release_single_line_lock(wh, robot, order, &order->lines[i], mode, sim_t, log_releases);
    }

    pthread_mutex_lock(&wh->robot_mutex);
    if (robot->waiting_item_id >= 0) {
        int wid = robot->waiting_item_id;
        robot->waiting_item_id = -1;
        robot->waiting_item_name[0] = '\0';
        pthread_mutex_unlock(&wh->robot_mutex);
        remove_item_waiter(wh, wid, robot->id);
    } else {
        pthread_mutex_unlock(&wh->robot_mutex);
    }

    pthread_mutex_lock(&wh->sim_mutex);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);
}

static void mark_deadlock_state(WsWarehouse *wh,
                                const int *cycle_robots,
                                int cycle_robot_count,
                                const int *cycle_items,
                                int cycle_item_count,
                                const char *chain) {
    pthread_mutex_lock(&wh->robot_mutex);
    for (int i = 0; i < wh->robot_count; i++) {
        wh->robots[i].in_deadlock_cycle = false;
    }
    for (int k = 0; k < cycle_robot_count; k++) {
        int rid = cycle_robots[k];
        if (rid >= 1 && rid <= wh->robot_count) {
            wh->robots[rid - 1].in_deadlock_cycle = true;
            wh->robots[rid - 1].state = WS_ROBOT_DEADLOCKED;
        }
    }
    wh->resources.cycle_robot_count = cycle_robot_count;
    for (int k = 0; k < cycle_robot_count; k++) {
        wh->resources.cycle_robot_ids[k] = cycle_robots[k];
    }
    wh->resources.cycle_item_count = cycle_item_count;
    for (int k = 0; k < cycle_item_count; k++) {
        wh->resources.cycle_item_ids[k] = cycle_items[k];
    }
    snprintf(wh->resources.cycle_chain, WS_MAX_CYCLE_TEXT, "%s", chain);
    pthread_mutex_unlock(&wh->robot_mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    for (int i = 0; i < wh->item_count; i++) {
        wh->inventory[i].in_deadlock_cycle = false;
        for (int k = 0; k < cycle_item_count; k++) {
            if (wh->inventory[i].id == cycle_items[k]) {
                wh->inventory[i].in_deadlock_cycle = true;
                break;
            }
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    atomic_store(&wh->resources.deadlock_detected, true);
    atomic_fetch_add(&wh->resources.deadlock_events, 1);

    pthread_mutex_lock(&wh->metrics_mutex);
    wh->metrics.deadlock_count++;
    pthread_mutex_unlock(&wh->metrics_mutex);

    pthread_mutex_lock(&wh->sim_mutex);
    wh->deadlock_halted = true;
    pthread_cond_broadcast(&wh->sim_cv);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);

    ws_trace_log(wh, "DEADLOCK_DETECTED", "WFG cycle detected: %s", chain);
}

static void clear_deadlock_highlights(WsWarehouse *wh) {
    pthread_mutex_lock(&wh->robot_mutex);
    for (int i = 0; i < wh->robot_count; i++) {
        wh->robots[i].in_deadlock_cycle = false;
        if (wh->robots[i].state == WS_ROBOT_DEADLOCKED) {
            wh->robots[i].state = WS_ROBOT_WAITING_RESOURCE;
        }
    }
    wh->resources.cycle_robot_count = 0;
    wh->resources.cycle_item_count = 0;
    wh->resources.cycle_chain[0] = '\0';
    pthread_mutex_unlock(&wh->robot_mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    for (int i = 0; i < wh->item_count; i++) {
        wh->inventory[i].in_deadlock_cycle = false;
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
}

static void wait_brief_on_lock_cv(WsWarehouse *wh, long ms) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    pthread_mutex_lock(&wh->sim_mutex);
    if (!atomic_load(&wh->stop_requested)) {
        pthread_cond_timedwait(&wh->lock_cv, &wh->sim_mutex, &ts);
    }
    pthread_mutex_unlock(&wh->sim_mutex);
}

static void wait_while_paused_or_halted(WsWarehouse *wh, WsRobot *robot) {
    pthread_mutex_lock(&wh->sim_mutex);
    while (!atomic_load(&wh->stop_requested) &&
           !atomic_load(&robot->abort_for_recovery) &&
           (wh->paused || wh->deadlock_halted)) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 50000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        pthread_cond_timedwait(&wh->sim_cv, &wh->sim_mutex, &ts);
    }
    pthread_mutex_unlock(&wh->sim_mutex);
}

static void *aging_worker(void *arg) {
    WsWarehouse *wh = (WsWarehouse *)arg;
    while (!atomic_load(&wh->stop_requested)) {
        pthread_mutex_lock(&wh->sim_mutex);
        bool active = !wh->paused && !wh->deadlock_halted;
        double sim_t = wh->sim_time_sec;
        pthread_mutex_unlock(&wh->sim_mutex);
        if (active) {
            ws_queue_apply_aging_sim(&wh->queue, sim_t);
        }
        sleep_ms(200);
    }
    return NULL;
}

/* Promote any scheduled orders whose scheduled_arrival_sec <= sim_time_sec */
static void promote_due_scheduled_orders(WsWarehouse *wh, double sim_t) {
    WsOrder due[32];
    int due_count = 0;

    pthread_mutex_lock(&wh->scheduled_mutex);
    int i = 0;
    while (i < wh->scheduled_count && due_count < 32) {
        if (wh->scheduled_orders[i].scheduled_arrival_sec <= sim_t + 1e-6) {
            due[due_count++] = wh->scheduled_orders[i];
            for (int j = i; j < wh->scheduled_count - 1; j++) {
                wh->scheduled_orders[j] = wh->scheduled_orders[j + 1];
            }
            wh->scheduled_count--;
        } else {
            i++;
        }
    }
    pthread_mutex_unlock(&wh->scheduled_mutex);

    for (int k = 0; k < due_count; k++) {
        due[k].state = WS_ORDER_PENDING;
        due[k].arrival_ms = waresync_now_ms();
        due[k].arrival_sim_sec = sim_t;
        due[k].pcb.pid = due[k].id;
        due[k].pcb.state = WS_PROC_READY;
        due[k].pcb.assigned_cpu = -1;
        due[k].pcb.quantum_limit_ms = wh->rr_quantum_ms;
        snprintf(due[k].pcb.last_save_reason, sizeof(due[k].pcb.last_save_reason), "ARRIVED");
        update_order_state(wh, &due[k]);
        ws_queue_push(&wh->queue, &due[k], &wh->stop_requested);
        char items_buf[128];
        summarize_order_items(&due[k], items_buf, sizeof(items_buf));
        ws_trace_log(wh, "ORDER_ARRIVED", "O#%d arrived at t=%.2fs -> Ready Queue (%s)",
                     due[k].id, sim_t, items_buf);
    }
}

/* Dedicated Simulation Clock thread: delta-time advances ONLY when running & !paused & !deadlock_halted */
static void *clock_worker(void *arg) {
    WsWarehouse *wh = (WsWarehouse *)arg;
    uint64_t last_ms = waresync_now_ms();

    while (!atomic_load(&wh->stop_requested)) {
        sleep_ms(25);
        uint64_t now_ms = waresync_now_ms();
        double real_dt = (double)(now_ms - last_ms) / 1000.0;
        last_ms = now_ms;
        if (real_dt > 0.1) real_dt = 0.1;

        double sim_t = 0.0;
        bool should_promote = false;
        pthread_mutex_lock(&wh->sim_mutex);
        if (!wh->paused && !wh->deadlock_halted && !atomic_load(&wh->stop_requested)) {
            wh->sim_time_sec += real_dt * wh->sim_speed;
            sim_t = wh->sim_time_sec;
            should_promote = true;
        }
        pthread_mutex_unlock(&wh->sim_mutex);

        if (should_promote) {
            promote_due_scheduled_orders(wh, sim_t);
        }
    }
    return NULL;
}

static void handle_victim_abort(WsWarehouse *wh, WsRobot *robot, WsOrder *order) {
    char held_desc[128];
    held_desc[0] = '\0';
    size_t off = 0;
    for (int i = 0; i < order->line_count; i++) {
        if (order->lines[i].locked) {
            int w = snprintf(held_desc + off, sizeof(held_desc) - off, "%s%s",
                             (off > 0) ? ", " : "", order->lines[i].item_name);
            if (w > 0 && (size_t)w < sizeof(held_desc) - off) off += (size_t)w;
        }
    }
    if (off == 0) snprintf(held_desc, sizeof(held_desc), "none");

    /* Release any held semaphores, roll back uncommitted reservations & unlock mutexes */
    release_order_locks_ex(wh, robot, order, WS_REL_ROLLBACK, true);
    release_order_turn_tokens(wh, order);
    release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                     &wh->resources.pathway_used, &robot->in_pathway);
    release_sem_slot(wh, robot, &wh->resources.packing_slots,
                     &wh->resources.packing_used, &robot->in_packing);

    /* Save PCB & reset order with exponential backoff + jitter (prevents livelock!) */
    double sim_t = current_sim_time(wh);
    order->rollback_count++;
    int shift = (order->rollback_count > 3) ? 3 : order->rollback_count;
    double backoff = 0.28 * (double)(1 << shift);
    if (backoff > 2.4) backoff = 2.4;
    double jitter = (double)(ws_rand_u32(&wh->rng_state) % 240U) / 1000.0;
    order->assigned_robot_id = -1;
    order->preempt_reserved = false;
    order->has_waiter_turn = false;
    order->waiting_item_id = -1;
    order->waiting_item_name[0] = '\0';
    order->retry_after_sec = sim_t + backoff + jitter;
    order->state = WS_ORDER_PENDING;
    order->pcb.state = WS_PROC_READY;
    order->pcb.assigned_cpu = -1;
    order->pcb.quantum_used_ms = 0.0;
    order->pcb.context_switches++;
    pcb_sync_locks(&order->pcb, order, NULL);
    pcb_format_saved_ctx(order, "DEADLOCK_ROLLBACK");
    update_order_state(wh, order);

    ws_trace_log(wh, "PCB_SAVE",
                 "PID=%d saved (DEADLOCK_ROLLBACK, state=READY, %s, CS=%d)",
                 order->pcb.pid, order->pcb.saved_ctx, order->pcb.context_switches);

    pthread_mutex_lock(&wh->metrics_mutex);
    wh->metrics.rollback_count++;
    pthread_mutex_unlock(&wh->metrics_mutex);

    pthread_mutex_lock(&wh->robot_mutex);
    robot->rollback_count++;
    robot->in_deadlock_cycle = false;
    robot->held_count = 0;
    robot->waiting_item_id = -1;
    robot->waiting_item_name[0] = '\0';
    robot->target_item_id = -1;
    robot->target_item_name[0] = '\0';
    record_robot_event_locked(robot, "PREEMPT", order->id, -1);
    pthread_mutex_unlock(&wh->robot_mutex);

    ws_queue_push(&wh->queue, order, &wh->stop_requested);
    set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0.0);

    ws_trace_log(wh, "DEADLOCK_RECOVERY",
                 "Victim R%d aborted O#%d (progress %.0f%%, released [%s], rollbacks=%d, retry@%.2fs)",
                 robot->id, order->id, order->progress_pct, held_desc,
                 order->rollback_count, order->retry_after_sec);

    atomic_store(&robot->abort_for_recovery, false);
    pthread_mutex_lock(&wh->sim_mutex);
    pthread_cond_broadcast(&wh->sim_cv);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);
}

static void *robot_worker(void *arg) {
    WsRobot *robot = (WsRobot *)arg;
    WsWarehouse *wh = (WsWarehouse *)robot->system_ptr;

    while (!atomic_load(&wh->stop_requested)) {
        wait_while_paused_or_halted(wh, robot);
        if (atomic_load(&wh->stop_requested)) break;

        if (atomic_load(&robot->abort_for_recovery)) {
            atomic_store(&robot->abort_for_recovery, false);
            continue;
        }

        double sim_t = current_sim_time(wh);
        reclaim_expired_turns(wh, sim_t);
        WsLockAvailTable lock_tbl;
        pthread_mutex_lock(&wh->robot_mutex);
        WsSchedAlgo effective_algo = wh->use_global_algo ? wh->global_algo : robot->algo;
        build_lock_avail_table_locked(wh, sim_t, false, &lock_tbl);
        pthread_mutex_unlock(&wh->robot_mutex);

        WsOrder order;
        if (!ws_queue_pop_eligible_ex(&wh->queue, effective_algo, sim_t, &lock_tbl, &order)) {
            wait_brief_on_lock_cv(wh, 25);
            continue;
        }

        /* Re-resolve item IDs under inventory_mutex in case items were added dynamically */
        pthread_mutex_lock(&wh->inventory_mutex);
        for (int i = 0; i < order.line_count; i++) {
            int idx = ws_find_item_idx_locked(wh, order.lines[i].item_name);
            if (idx >= 0) {
                order.lines[i].item_id = wh->inventory[idx].id;
                snprintf(order.lines[i].unit, WS_MAX_UNIT_LEN, "%s", wh->inventory[idx].unit);
            } else {
                order.lines[i].item_id = -1;
            }
        }
        pthread_mutex_unlock(&wh->inventory_mutex);

        order.assigned_robot_id = robot->id;
        order.state = WS_ORDER_IN_PROGRESS;
        order.waiting_item_id = -1;
        order.waiting_item_name[0] = '\0';
        order.wait_queue_pos = 0;
        if (!order.started) {
            order.started = true;
            order.start_ms = waresync_now_ms();
        }
        recompute_order_progress(&order);
        order.pcb.pid = order.id;
        order.pcb.state = WS_PROC_RUNNING;
        order.pcb.assigned_cpu = robot->id;
        order.pcb.quantum_used_ms = 0.0;
        order.pcb.quantum_limit_ms = wh->rr_quantum_ms;
        pcb_sync_pc(&order);
        pcb_sync_locks(&order.pcb, &order, NULL);
        if (order.pcb.context_switches > 0) {
            ws_trace_log(wh, "PCB_RESTORE",
                         "PID=%d restored on R%d (PC=L%d:U%.0f, CS=%d, cpu=%.0fms%s)",
                         order.pcb.pid, robot->id, order.pcb.pc_line, order.pcb.pc_unit,
                         order.pcb.context_switches, order.pcb.cpu_time_ms,
                         order.has_waiter_turn ? ", turn-token" : "");
        } else {
            snprintf(order.pcb.last_save_reason, sizeof(order.pcb.last_save_reason), "DISPATCH");
        }
        update_order_state(wh, &order);

        char summary[WS_MAX_NAME_LEN];
        summarize_order_items(&order, summary, sizeof(summary));
        ws_trace_log(wh, "DISPATCH", "R%d dispatched O#%d [%s] (algo=%s, prio=%d%s)",
                     robot->id, order.id, summary,
                     waresync_algo_to_str(effective_algo), order.priority,
                     order.has_waiter_turn ? ", TURN" : "");

        pthread_mutex_lock(&wh->robot_mutex);
        robot->target_item_id = (order.line_count > 0) ? order.lines[0].item_id : -1;
        if (order.line_count > 0) {
            snprintf(robot->target_item_name, WS_MAX_NAME_LEN, "%s", order.lines[0].item_name);
        } else {
            robot->target_item_name[0] = '\0';
        }
        pthread_mutex_unlock(&wh->robot_mutex);

        set_robot_status(wh, robot, WS_ROBOT_MOVING_TO_SHELF,
                         order.id, summary, order.total_qty, order.progress_pct);

        /* Determine lock strategy:
         *   Prevention ON : STRICTLY AT MOST 1 PHYSICAL BOX LOCK PER ROBOT!
         *                   Upfront atomic all-or-nothing reservation under inventory_mutex,
         *                   then lock(line[i]) -> pick -> unlock(line[i]) one box at a time.
         *                   Breaks Hold & Wait physically AND avoids blocking other boxes.
         *   Prevention OFF: Multi-lock Hold & Wait in raw order-line sequence so WFG DFS
         *                   reliably detects and demonstrates Circular Wait deadlocks. */
        int acq_order[WS_MAX_ORDER_LINES];
        for (int i = 0; i < order.line_count; i++) acq_order[i] = i;
        bool prevent = atomic_load(&wh->resources.prevent_deadlock);

        /* If all lines are already picked (woken from Packing semaphore defer), skip to Phase 3 */
        bool all_lines_picked = (order.line_count > 0);
        for (int i = 0; i < order.line_count; i++) {
            if (order.lines[i].qty - order.lines[i].picked_qty > 1e-9) {
                all_lines_picked = false;
                break;
            }
        }
        if (all_lines_picked) {
            goto phase_packing;
        }

        /* Counting Semaphore: Pathway Gate (strict global hierarchy: Pathway -> Box -> Packing) */
        if (prevent) {
            if (!try_acquire_sem_or_defer(wh, robot, &order,
                                          &wh->resources.pathway_slots,
                                          &wh->resources.pathway_used,
                                          &wh->resources.pathway_waiters,
                                          &robot->in_pathway,
                                          -2, "Pathway")) {
                if (atomic_load(&wh->stop_requested)) break;
                if (atomic_load(&robot->abort_for_recovery)) {
                    handle_victim_abort(wh, robot, &order);
                }
                continue;
            }
        } else if (!acquire_sem_interruptible(wh, robot,
                                              &wh->resources.pathway_slots,
                                              &wh->resources.pathway_used,
                                              &wh->resources.pathway_waiters,
                                              &robot->in_pathway,
                                              "Pathway")) {
            if (atomic_load(&wh->stop_requested)) break;
            if (atomic_load(&robot->abort_for_recovery)) {
                handle_victim_abort(wh, robot, &order);
                continue;
            }
        }

        /* Common loop state */
        bool aborted_victim = false;
        bool deferred_order = false;
        bool preempted_rr = false;
        int deferred_item_id = -1;
        char deferred_item_name[WS_MAX_NAME_LEN];
        deferred_item_name[0] = '\0';
        bool failed_stock = false;
        char failed_reason[128];
        failed_reason[0] = '\0';
        double quantum_elapsed_ms = 0.0;
        double units_picked_this_slice = 0.0;
        uint64_t last_tick_ms = waresync_now_ms();

        if (prevent) {
            /* Step 1 (Prevention ON): Atomic upfront reservation across ALL lines (microseconds) */
            if (!reserve_all_lines_atomic(wh, &order, failed_reason, sizeof(failed_reason))) {
                failed_stock = true;
            } else {
                /* Step 2 (Prevention ON): Visit ONE box at a time (held_count <= 1 ALWAYS!) */
                for (int i = 0; i < order.line_count; i++) {
                    WsOrderLine *line = &order.lines[i];
                    if (line->picked_qty + 1e-9 >= line->qty) continue;
                    if (line->item_id < 0 || line->item_id >= WS_MAX_ITEMS) {
                        failed_stock = true;
                        snprintf(failed_reason, sizeof(failed_reason),
                                 "Item '%s' not found in inventory", line->item_name);
                        break;
                    }

                    pthread_mutex_lock(&wh->robot_mutex);
                    robot->target_item_id = line->item_id;
                    snprintf(robot->target_item_name, WS_MAX_NAME_LEN, "%s", line->item_name);
                    pthread_mutex_unlock(&wh->robot_mutex);

                    set_robot_status(wh, robot, WS_ROBOT_MOVING_TO_SHELF,
                                     order.id, line->item_name, line->qty, order.progress_pct);

                    /* Acquire ONLY this single box's mutex */
                    for (;;) {
                        if (atomic_load(&wh->stop_requested)) break;
                        if (atomic_load(&robot->abort_for_recovery)) {
                            aborted_victim = true;
                            break;
                        }
                        pthread_mutex_lock(&wh->sim_mutex);
                        bool halted = wh->paused || wh->deadlock_halted;
                        double cur_t = wh->sim_time_sec;
                        pthread_mutex_unlock(&wh->sim_mutex);
                        if (halted) {
                            wait_while_paused_or_halted(wh, robot);
                            continue;
                        }

                        bool turn_blocked = false;
                        pthread_mutex_lock(&wh->robot_mutex);
                        WsItemLock *il = &wh->item_locks[line->item_id];
                        if (il->turn_order_id > 0 && il->turn_expires_sim_sec <= cur_t + 1e-6) {
                            il->turn_order_id = -1;
                            il->turn_expires_sim_sec = 0.0;
                        }
                        if (il->turn_order_id > 0 && il->turn_order_id != order.id) {
                            turn_blocked = true;
                        }
                        pthread_mutex_unlock(&wh->robot_mutex);

                        int tr = turn_blocked ? EBUSY : pthread_mutex_trylock(&wh->item_locks[line->item_id].mutex);
                        if (tr == 0) {
                            line->locked = true;
                            int new_turn = -1;
                            int new_qlen = 0;
                            pthread_mutex_lock(&wh->robot_mutex);
                            WsItemLock *lk = &wh->item_locks[line->item_id];
                            lk->holder_robot_id = robot->id;
                            lk->holder_order_id = order.id;
                            if (lk->turn_order_id == order.id) {
                                lk->turn_order_id = -1;
                                lk->turn_expires_sim_sec = 0.0;
                                order.has_waiter_turn = false;
                            }
                            new_turn = lk->turn_order_id;
                            new_qlen = lk->waiter_count;
                            if (robot->waiting_item_id == line->item_id) {
                                robot->waiting_item_id = -1;
                                robot->waiting_item_name[0] = '\0';
                            }
                            sync_robot_held_locked(wh, robot, &order);
                            robot->state = WS_ROBOT_MOVING_TO_SHELF;
                            pthread_mutex_unlock(&wh->robot_mutex);

                            remove_item_waiter(wh, line->item_id, robot->id);
                            set_item_holder_ui(wh, line->item_id, robot->id);
                            sync_item_wait_meta_ui(wh, line->item_id, new_turn, new_qlen);
                            order.pcb.state = WS_PROC_RUNNING;
                            pcb_sync_locks(&order.pcb, &order, NULL);
                            update_order_state(wh, &order);

                            ws_trace_log(wh, "MUTEX_ACQUIRE",
                                         "R%d locked box '%s' (O#%d, 1-lock max)",
                                         robot->id, line->item_name, order.id);
                            break;
                        }

                        /* Prevention ON: NEVER hold robot idle (even if escalated)!
                         * Park order in item's FIFO WAITING queue; scheduler VIP + turn token
                         * handle anti-starvation without blocking the Robot (CPU). */
                        deferred_order = true;
                        deferred_item_id = line->item_id;
                        snprintf(deferred_item_name, WS_MAX_NAME_LEN, "%s", line->item_name);
                        break;
                    }

                    if (atomic_load(&wh->stop_requested) || aborted_victim || deferred_order || failed_stock) {
                        break;
                    }

                    /* Pick ONLY this box's quantity while holding strictly this 1 lock */
                    set_robot_status(wh, robot, WS_ROBOT_PICKING,
                                     order.id, line->item_name, line->qty, order.progress_pct);
                    double pick_accum = 0.0;
                    last_tick_ms = waresync_now_ms();
                    while (line->picked_qty + 1e-9 < line->qty) {
                        if (atomic_load(&wh->stop_requested)) break;
                        if (atomic_load(&robot->abort_for_recovery)) {
                            aborted_victim = true;
                            break;
                        }
                        pthread_mutex_lock(&wh->sim_mutex);
                        bool halted = wh->paused || wh->deadlock_halted;
                        double speed = wh->sim_speed;
                        pthread_mutex_unlock(&wh->sim_mutex);
                        if (halted) {
                            wait_while_paused_or_halted(wh, robot);
                            last_tick_ms = waresync_now_ms();
                            continue;
                        }

                        sleep_ms(25);
                        uint64_t now_ms = waresync_now_ms();
                        double real_dt = (double)(now_ms - last_tick_ms) / 1000.0;
                        last_tick_ms = now_ms;
                        if (real_dt > 0.1) real_dt = 0.1;

                        double remaining = line->qty - line->picked_qty;
                        double uncomm_rem = remaining - pick_accum;
                        if (uncomm_rem < 0.0) uncomm_rem = 0.0;
                        double step_qty = waresync_clamp_pick_delta(uncomm_rem, robot, speed, real_dt);
                        pick_accum += step_qty;

                        double deduct = 0.0;
                        if (pick_accum >= remaining - 1e-9) {
                            deduct = remaining;
                            pick_accum = 0.0;
                        } else if (pick_accum >= 1.0 - 1e-9) {
                            deduct = floor(pick_accum + 1e-9);
                            if (deduct > remaining) deduct = remaining;
                            pick_accum -= deduct;
                        }

                        if (deduct > 0.0) {
                            pthread_mutex_lock(&wh->inventory_mutex);
                            int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
                            if (idx >= 0) {
                                WsItem *item = &wh->inventory[idx];
                                if (deduct > item->reserved_qty) deduct = item->reserved_qty;
                                if (deduct > item->total_qty) deduct = item->total_qty;
                                if (deduct < 0.0) deduct = 0.0;
                                item->total_qty = snap_near_int(item->total_qty - deduct);
                                item->reserved_qty = snap_near_int(item->reserved_qty - deduct);
                                if (item->total_qty < 0.0) item->total_qty = 0.0;
                                if (item->reserved_qty < 0.0) item->reserved_qty = 0.0;
                                item->available_qty = snap_near_int(item->total_qty - item->reserved_qty);
                                if (item->available_qty < 0.0) item->available_qty = 0.0;
                                item->quantity_kg = item->available_qty;
                            }
                            pthread_mutex_unlock(&wh->inventory_mutex);

                            line->picked_qty = snap_near_int(line->picked_qty + deduct);
                            if (line->picked_qty > line->qty) line->picked_qty = line->qty;
                            line->reserved_qty = snap_near_int(line->reserved_qty - deduct);
                            if (line->reserved_qty < 0.0) line->reserved_qty = 0.0;
                            if (line->reserved_qty <= 1e-9) {
                                line->reserved_qty = 0.0;
                                line->reserved = false;
                            }
                            units_picked_this_slice += deduct;
                            pthread_mutex_lock(&wh->robot_mutex);
                            robot->last_pick_seq++;
                            pthread_mutex_unlock(&wh->robot_mutex);
                        }

                        recompute_order_progress(&order);
                        double smooth_pct = order.progress_pct;
                        if (order.total_qty > 1e-9 && pick_accum > 0.0) {
                            smooth_pct = ((order.picked_qty + pick_accum) / order.total_qty) * 100.0;
                            if (smooth_pct > 99.5) smooth_pct = 99.5;
                        }
                        set_robot_status(wh, robot, WS_ROBOT_PICKING,
                                         order.id, line->item_name, line->qty, smooth_pct);

                        quantum_elapsed_ms += real_dt * 1000.0 * speed;
                        order.pcb.cpu_time_ms += real_dt * 1000.0 * speed;
                        order.pcb.quantum_used_ms = quantum_elapsed_ms;
                        order.pcb.quantum_limit_ms = wh->rr_quantum_ms;
                        order.pcb.state = WS_PROC_RUNNING;
                        pcb_sync_pc(&order);
                        if (deduct > 0.0) {
                            update_order_state(wh, &order);
                        }
                        if (effective_algo == WS_ALGO_RR &&
                            deduct > 0.0 &&
                            quantum_elapsed_ms >= (double)wh->rr_quantum_ms &&
                            units_picked_this_slice >= 1.0 - 1e-6 &&
                            order.progress_pct < 99.9) {
                            preempted_rr = true;
                            break;
                        }
                    }

                    /* Immediately RELEASE this single box lock and signal its FIFO waiter
                     * BEFORE moving to the next box (so robot NEVER holds 2 locks!). */
                    WsLockReleaseMode rel_mode =
                        (atomic_load(&wh->stop_requested) || aborted_victim)
                            ? WS_REL_ROLLBACK
                            : (preempted_rr ? WS_REL_KEEP_RESERVE : WS_REL_COMMIT);
                    if (line->picked_qty + 1e-9 >= line->qty && rel_mode == WS_REL_KEEP_RESERVE) {
                        rel_mode = WS_REL_COMMIT;
                    }
                    release_single_line_lock(wh, robot, &order, line, rel_mode,
                                             current_sim_time(wh),
                                             !atomic_load(&wh->stop_requested));
                    if (atomic_load(&wh->stop_requested) || aborted_victim || preempted_rr) {
                        break;
                    }
                }
            }
        } else {
        /* Phase 1 (Prevention OFF — Unprotected WFG Deadlock Demo): ACQUIRE ALL in raw order */
        for (int step = 0; step < order.line_count; step++) {
            int li = acq_order[step];
            WsOrderLine *line = &order.lines[li];
            double needed = line->qty - line->picked_qty;
            if (needed <= 1e-9) {
                continue;
            }
            if (line->item_id < 0 || line->item_id >= WS_MAX_ITEMS) {
                failed_stock = true;
                snprintf(failed_reason, sizeof(failed_reason),
                         "Item '%s' not found in inventory", line->item_name);
                break;
            }

            pthread_mutex_lock(&wh->robot_mutex);
            robot->target_item_id = line->item_id;
            snprintf(robot->target_item_name, WS_MAX_NAME_LEN, "%s", line->item_name);
            pthread_mutex_unlock(&wh->robot_mutex);

            /* Fast-fail stock shortage check (Prevention ON only; avoids parking an
             * unfulfillable order behind a long picker for 50+ seconds). Final authoritative
             * check still happens inside the item mutex critical section! */
            if (prevent && !line->reserved) {
                pthread_mutex_lock(&wh->inventory_mutex);
                int qidx = ws_find_item_idx_by_id_locked(wh, line->item_id);
                if (qidx < 0) {
                    pthread_mutex_unlock(&wh->inventory_mutex);
                    failed_stock = true;
                    snprintf(failed_reason, sizeof(failed_reason),
                             "Item '%s' removed", line->item_name);
                    break;
                } else if (wh->inventory[qidx].available_qty + 1e-9 < needed) {
                    double avail = wh->inventory[qidx].available_qty;
                    pthread_mutex_unlock(&wh->inventory_mutex);
                    failed_stock = true;
                    snprintf(failed_reason, sizeof(failed_reason),
                             "O#%d shortage on '%s': need %.2f %s, avail %.2f %s (fast-fail, 0 wasted wait)",
                             order.id, line->item_name, needed, line->unit, avail, line->unit);
                    break;
                }
                pthread_mutex_unlock(&wh->inventory_mutex);
            }

            /* Try acquiring this item's mutex (non-blocking defer in Prevention ON;
             * hold-and-wait blocking with WFG cycle detection in Prevention OFF). */
            for (;;) {
                if (atomic_load(&wh->stop_requested)) break;
                if (atomic_load(&robot->abort_for_recovery)) {
                    aborted_victim = true;
                    break;
                }
                pthread_mutex_lock(&wh->sim_mutex);
                bool halted = wh->paused || wh->deadlock_halted;
                double cur_t = wh->sim_time_sec;
                pthread_mutex_unlock(&wh->sim_mutex);
                if (halted) {
                    wait_while_paused_or_halted(wh, robot);
                    continue;
                }

                /* Respect logical waiter-turn tokens so newcomers cannot hijack a woken waiter */
                bool turn_blocked = false;
                if (prevent) {
                    pthread_mutex_lock(&wh->robot_mutex);
                    WsItemLock *il = &wh->item_locks[line->item_id];
                    if (il->turn_order_id > 0 && il->turn_expires_sim_sec <= cur_t + 1e-6) {
                        il->turn_order_id = -1;
                        il->turn_expires_sim_sec = 0.0;
                    }
                    if (il->turn_order_id > 0 && il->turn_order_id != order.id) {
                        turn_blocked = true;
                    }
                    pthread_mutex_unlock(&wh->robot_mutex);
                }

                int tr = turn_blocked ? EBUSY : pthread_mutex_trylock(&wh->item_locks[line->item_id].mutex);
                if (tr == 0) {
                    /* Mutex acquired! */
                    line->locked = true;
                    int new_turn = -1;
                    int new_qlen = 0;
                    pthread_mutex_lock(&wh->robot_mutex);
                    WsItemLock *il = &wh->item_locks[line->item_id];
                    il->holder_robot_id = robot->id;
                    il->holder_order_id = order.id;
                    if (il->turn_order_id == order.id) {
                        il->turn_order_id = -1;
                        il->turn_expires_sim_sec = 0.0;
                        order.has_waiter_turn = false;
                    }
                    new_turn = il->turn_order_id;
                    new_qlen = il->waiter_count;
                    if (robot->waiting_item_id == line->item_id) {
                        robot->waiting_item_id = -1;
                        robot->waiting_item_name[0] = '\0';
                    }
                    sync_robot_held_locked(wh, robot, &order);
                    robot->state = WS_ROBOT_MOVING_TO_SHELF;
                    pthread_mutex_unlock(&wh->robot_mutex);

                    remove_item_waiter(wh, line->item_id, robot->id);
                    set_item_holder_ui(wh, line->item_id, robot->id);
                    sync_item_wait_meta_ui(wh, line->item_id, new_turn, new_qlen);
                    order.pcb.state = WS_PROC_RUNNING;
                    pcb_sync_locks(&order.pcb, &order, NULL);
                    update_order_state(wh, &order);

                    ws_trace_log(wh, "MUTEX_ACQUIRE",
                                 "R%d locked '%s' (O#%d%s)",
                                 robot->id, line->item_name, order.id,
                                 prevent ? ", canonical" : ", raw");

                    /* Authoritative All-or-Nothing stock check & reservation inside critical section.
                     * If this order already retained its reservation across an RR preemption,
                     * line->reserved is true and we keep using it directly! */
                    if (!line->reserved) {
                        pthread_mutex_lock(&wh->inventory_mutex);
                        int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
                        if (idx < 0) {
                            pthread_mutex_unlock(&wh->inventory_mutex);
                            failed_stock = true;
                            snprintf(failed_reason, sizeof(failed_reason),
                                     "Item '%s' removed", line->item_name);
                        } else {
                            WsItem *item = &wh->inventory[idx];
                            if (item->available_qty + 1e-9 < needed) {
                                double avail = item->available_qty;
                                pthread_mutex_unlock(&wh->inventory_mutex);
                                failed_stock = true;
                                snprintf(failed_reason, sizeof(failed_reason),
                                         "O#%d shortage on '%s': need %.2f %s, avail %.2f %s (mutex prevented oversell)",
                                         order.id, line->item_name, needed, line->unit, avail, line->unit);
                            } else {
                                item->reserved_qty = snap_near_int(item->reserved_qty + needed);
                                item->available_qty = snap_near_int(item->total_qty - item->reserved_qty);
                                if (item->available_qty < 0.0) item->available_qty = 0.0;
                                item->quantity_kg = item->available_qty;
                                line->reserved_qty = needed;
                                line->reserved = true;
                                pthread_mutex_unlock(&wh->inventory_mutex);
                            }
                        }
                    }
                    break;
                }

                /* Mutex contended (EBUSY):
                 * - Prevention ON (including escalated orders): DO NOT HOLD ROBOT IDLE!
                 *   Release held locks + pathway slot, save PCB, park order in item's FIFO
                 *   WAITING queue, and immediately switch robot to another READY order!
                 *   Anti-starvation is handled by scheduler VIP (escalated) + turn tokens.
                 * - Prevention OFF: hold-and-wait blocking + WFG DFS cycle detection. */
                if (prevent) {
                    deferred_order = true;
                    deferred_item_id = line->item_id;
                    snprintf(deferred_item_name, WS_MAX_NAME_LEN, "%s", line->item_name);
                    break;
                }

                bool newly_waiting = false;
                pthread_mutex_lock(&wh->robot_mutex);
                if (robot->waiting_item_id != line->item_id) {
                    robot->waiting_item_id = line->item_id;
                    snprintf(robot->waiting_item_name, WS_MAX_NAME_LEN, "%s", line->item_name);
                    newly_waiting = true;
                }
                robot->state = WS_ROBOT_WAITING_RESOURCE;
                int cycle_robots[WS_MAX_ROBOTS_TRACKED];
                int cycle_rc = 0;
                int cycle_items[WS_MAX_ITEMS];
                int cycle_ic = 0;
                char chain[WS_MAX_CYCLE_TEXT];
                bool cycle_found = false;
                if (!prevent) {
                    cycle_found = ws_wfg_detect_cycle(wh, cycle_robots, &cycle_rc,
                                                       cycle_items, &cycle_ic,
                                                       chain, sizeof(chain));
                }
                pthread_mutex_unlock(&wh->robot_mutex);

                add_item_waiter(wh, line->item_id, robot->id);
                if (newly_waiting) {
                    order.pcb.state = WS_PROC_WAITING;
                    pcb_sync_locks(&order.pcb, &order, line->item_name);
                    pcb_format_saved_ctx(&order, "WAITING_MUTEX");
                    update_order_state(wh, &order);
                    ws_trace_log(wh, "MUTEX_WAIT", "R%d BLOCKED waiting for '%s' (O#%d)",
                                 robot->id, line->item_name, order.id);
                }

                if (cycle_found) {
                    mark_deadlock_state(wh, cycle_robots, cycle_rc,
                                        cycle_items, cycle_ic, chain);
                    wait_while_paused_or_halted(wh, robot);
                    continue;
                }

                wait_brief_on_lock_cv(wh, 20);
            }

            if (atomic_load(&wh->stop_requested) || aborted_victim || failed_stock || deferred_order) {
                break;
            }

            /* In Unprotected Mode, give competing robots holding lock #1 a brief travel window
             * before attempting lock #2 so inverted multi-item pairs reliably demonstrate circular wait. */
            if (!prevent && step + 1 < order.line_count && wh->unsafe_lock_gap_ms > 0) {
                int remaining_gap = wh->unsafe_lock_gap_ms;
                while (remaining_gap > 0 && !atomic_load(&wh->stop_requested) &&
                       !atomic_load(&robot->abort_for_recovery)) {
                    pthread_mutex_lock(&wh->sim_mutex);
                    bool halted = wh->paused || wh->deadlock_halted;
                    pthread_mutex_unlock(&wh->sim_mutex);
                    if (halted) {
                        wait_while_paused_or_halted(wh, robot);
                        continue;
                    }
                    int chunk = (remaining_gap > 15) ? 15 : remaining_gap;
                    sleep_ms(chunk);
                    remaining_gap -= chunk;
                }
                if (atomic_load(&robot->abort_for_recovery)) {
                    aborted_victim = true;
                    break;
                }
            }
        }
        } /* end Phase 1 (!prevent) */

        if (atomic_load(&wh->stop_requested)) {
            release_order_locks_ex(wh, robot, &order, WS_REL_ROLLBACK, false);
            release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                             &wh->resources.pathway_used, &robot->in_pathway);
            break;
        }
        if (aborted_victim) {
            handle_victim_abort(wh, robot, &order);
            continue;
        }
        if (deferred_order) {
            /* Release any locks already grabbed for this order (breaks Hold & Wait).
             * Keep reservations if upfront atomic reservation or RR preemption already ran! */
            release_order_locks_ex(wh, robot, &order,
                                   order.preempt_reserved ? WS_REL_KEEP_RESERVE : WS_REL_ROLLBACK,
                                   true);
            release_order_turn_tokens(wh, &order);
            release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                             &wh->resources.pathway_used, &robot->in_pathway);

            double park_t = current_sim_time(wh);
            bool parked = false;
            int qpos = 0;
            int qlen = 0;
            int turn_id = -1;

            pthread_mutex_lock(&wh->robot_mutex);
            WsItemLock *il = &wh->item_locks[deferred_item_id];
            bool still_busy = (il->holder_robot_id > 0) ||
                              (il->turn_order_id > 0 && il->turn_order_id != order.id &&
                               il->turn_expires_sim_sec > park_t + 1e-6);
            if (still_busy && wh->waiting_count < wh->waiting_capacity &&
                il->waiter_count < WS_MAX_WAITING_ORDERS) {
                order.defer_count++;
                order.has_waiter_turn = false;
                if (order.line_count >= 2 && order.defer_count >= 3) {
                    order.escalated = true;
                }
                order.waiting_item_id = deferred_item_id;
                snprintf(order.waiting_item_name, WS_MAX_NAME_LEN, "%s", deferred_item_name);
                order.wait_started_sim_sec = park_t;
                order.assigned_robot_id = -1;
                order.pcb.state = WS_PROC_WAITING;
                order.pcb.assigned_cpu = -1;
                order.pcb.quantum_used_ms = 0.0;
                order.pcb.context_switches++;
                pcb_sync_locks(&order.pcb, &order, deferred_item_name);
                pcb_format_saved_ctx(&order, "MUTEX_DEFER");

                /* Enqueue FIFO under robot_mutex (same mutex as unlock -> zero lost wakeup!) */
                bool already_in = false;
                for (int k = 0; k < il->waiter_count; k++) {
                    if (il->waiter_order_ids[k] == order.id) {
                        already_in = true;
                        qpos = k + 1;
                        break;
                    }
                }
                if (!already_in) {
                    il->waiter_order_ids[il->waiter_count++] = order.id;
                    qpos = il->waiter_count;
                }
                order.wait_queue_pos = qpos;
                wh->waiting_orders[wh->waiting_count++] = order;
                qlen = il->waiter_count;
                turn_id = il->turn_order_id;

                robot->defer_count++;
                robot->context_switches++;
                robot->target_item_id = -1;
                robot->target_item_name[0] = '\0';
                record_robot_event_locked(robot, "DEFER", order.id, deferred_item_id);
                parked = true;
            } else {
                robot->target_item_id = -1;
                robot->target_item_name[0] = '\0';
            }
            pthread_mutex_unlock(&wh->robot_mutex);

            if (parked) {
                sync_item_wait_meta_ui(wh, deferred_item_id, turn_id, qlen);
                update_order_state(wh, &order);

                pthread_mutex_lock(&wh->metrics_mutex);
                wh->metrics.total_defers++;
                wh->metrics.total_context_switches++;
                pthread_mutex_unlock(&wh->metrics_mutex);

                ws_trace_log(wh, "ORDER_PARKED",
                             "R%d deferred O#%d -> WAITING['%s' #%d] (defer=%d%s); switching to next READY order",
                             robot->id, order.id, deferred_item_name, qpos, order.defer_count,
                             order.escalated ? ", ESCALATED" : "");
                ws_trace_log(wh, "PCB_SAVE",
                             "PID=%d parked (MUTEX_DEFER, state=WAITING, %s, CS=%d)",
                             order.pcb.pid, order.pcb.saved_ctx, order.pcb.context_switches);
            } else {
                /* Holder released right as we checked -> return straight to READY (no lost wakeup!) */
                order.state = WS_ORDER_PENDING;
                order.assigned_robot_id = -1;
                order.pcb.state = WS_PROC_READY;
                order.pcb.assigned_cpu = -1;
                pcb_sync_locks(&order.pcb, &order, NULL);
                update_order_state(wh, &order);
                ws_queue_push(&wh->queue, &order, &wh->stop_requested);
            }

            set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0.0);
            continue;
        }
        if (failed_stock) {
            /* All-or-Nothing: release all held locks & pathway slot, restore uncommitted reserve */
            release_order_locks_ex(wh, robot, &order, WS_REL_ROLLBACK, true);
            release_order_turn_tokens(wh, &order);
            release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                             &wh->resources.pathway_used, &robot->in_pathway);
            order.preempt_reserved = false;
            order.state = WS_ORDER_FAILED_STOCK;
            snprintf(order.fail_reason, sizeof(order.fail_reason), "%s", "INSUFFICIENT_STOCK");
            order.finish_ms = waresync_now_ms();
            order.finish_sim_sec = current_sim_time(wh);
            order.pcb.state = WS_PROC_TERMINATED;
            order.pcb.assigned_cpu = -1;
            order.pcb.quantum_used_ms = 0.0;
            order.pcb.turnaround_ms = (order.finish_ms >= order.arrival_ms)
                                          ? (double)(order.finish_ms - order.arrival_ms)
                                          : 0.0;
            pcb_sync_locks(&order.pcb, &order, NULL);
            pcb_format_saved_ctx(&order, "SHORTAGE_ABORT");
            update_order_state(wh, &order);

            pthread_mutex_lock(&wh->robot_mutex);
            robot->target_item_id = -1;
            robot->target_item_name[0] = '\0';
            record_robot_event_locked(robot, "SHORTAGE", order.id, -1);
            pthread_mutex_unlock(&wh->robot_mutex);

            pthread_mutex_lock(&wh->metrics_mutex);
            wh->metrics.orders_failed_stock++;
            pthread_mutex_unlock(&wh->metrics_mutex);

            ws_trace_log(wh, "STOCK_SHORTAGE", "%s (all-or-nothing, 0 partial deduction)",
                         failed_reason[0] ? failed_reason : "INSUFFICIENT_STOCK");
            set_robot_status(wh, robot, WS_ROBOT_FAILED, order.id, summary, order.total_qty, 0.0);
            sleep_ms(120);
            set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0.0);
            continue;
        }

        /* Phase 2 (!prevent only — Prevention ON already picked box-by-box above!) */
        if (!prevent) {
        set_robot_status(wh, robot, WS_ROBOT_PICKING,
                         order.id, summary, order.total_qty, order.progress_pct);

        last_tick_ms = waresync_now_ms();

        for (int i = 0; i < order.line_count; i++) {
            WsOrderLine *line = &order.lines[i];
            double pick_accum = 0.0;

            if (line->picked_qty + 1e-9 < line->qty) {
                pthread_mutex_lock(&wh->robot_mutex);
                robot->target_item_id = line->item_id;
                snprintf(robot->target_item_name, WS_MAX_NAME_LEN, "%s", line->item_name);
                pthread_mutex_unlock(&wh->robot_mutex);
            }

            while (line->picked_qty + 1e-9 < line->qty) {
                if (atomic_load(&wh->stop_requested)) break;
                if (atomic_load(&robot->abort_for_recovery)) {
                    aborted_victim = true;
                    break;
                }
                pthread_mutex_lock(&wh->sim_mutex);
                bool halted = wh->paused || wh->deadlock_halted;
                double speed = wh->sim_speed;
                pthread_mutex_unlock(&wh->sim_mutex);
                if (halted) {
                    wait_while_paused_or_halted(wh, robot);
                    last_tick_ms = waresync_now_ms();
                    continue;
                }

                sleep_ms(25);
                uint64_t now_ms = waresync_now_ms();
                double real_dt = (double)(now_ms - last_tick_ms) / 1000.0;
                last_tick_ms = now_ms;
                if (real_dt > 0.1) real_dt = 0.1;

                double remaining = line->qty - line->picked_qty;
                double uncomm_rem = remaining - pick_accum;
                if (uncomm_rem < 0.0) uncomm_rem = 0.0;
                double step_qty = waresync_clamp_pick_delta(uncomm_rem, robot, speed, real_dt);
                pick_accum += step_qty;

                /* Commit whole units only (or exact remaining amount at end of line) */
                double deduct = 0.0;
                if (pick_accum >= remaining - 1e-9) {
                    deduct = remaining;
                    pick_accum = 0.0;
                } else if (pick_accum >= 1.0 - 1e-9) {
                    deduct = floor(pick_accum + 1e-9);
                    if (deduct > remaining) deduct = remaining;
                    pick_accum -= deduct;
                }

                if (deduct > 0.0) {
                    /* Deduct discrete units from BOTH total_qty and reserved_qty atomically */
                    pthread_mutex_lock(&wh->inventory_mutex);
                    int idx = ws_find_item_idx_by_id_locked(wh, line->item_id);
                    if (idx >= 0) {
                        WsItem *item = &wh->inventory[idx];
                        if (deduct > item->reserved_qty) deduct = item->reserved_qty;
                        if (deduct > item->total_qty) deduct = item->total_qty;
                        if (deduct < 0.0) deduct = 0.0;
                        item->total_qty = snap_near_int(item->total_qty - deduct);
                        item->reserved_qty = snap_near_int(item->reserved_qty - deduct);
                        if (item->total_qty < 0.0) item->total_qty = 0.0;
                        if (item->reserved_qty < 0.0) item->reserved_qty = 0.0;
                        item->available_qty = snap_near_int(item->total_qty - item->reserved_qty);
                        if (item->available_qty < 0.0) item->available_qty = 0.0;
                        item->quantity_kg = item->available_qty;
                    }
                    pthread_mutex_unlock(&wh->inventory_mutex);

                    line->picked_qty = snap_near_int(line->picked_qty + deduct);
                    if (line->picked_qty > line->qty) line->picked_qty = line->qty;
                    line->reserved_qty = snap_near_int(line->reserved_qty - deduct);
                    if (line->reserved_qty < 0.0) line->reserved_qty = 0.0;
                    if (line->reserved_qty <= 1e-9) {
                        line->reserved_qty = 0.0;
                        line->reserved = false;
                    }
                    units_picked_this_slice += deduct;
                    pthread_mutex_lock(&wh->robot_mutex);
                    robot->last_pick_seq++;
                    pthread_mutex_unlock(&wh->robot_mutex);
                }

                recompute_order_progress(&order);
                double smooth_pct = order.progress_pct;
                if (order.total_qty > 1e-9 && pick_accum > 0.0) {
                    smooth_pct = ((order.picked_qty + pick_accum) / order.total_qty) * 100.0;
                    if (smooth_pct > 99.5) smooth_pct = 99.5;
                }
                set_robot_status(wh, robot, WS_ROBOT_PICKING,
                                 order.id, line->item_name, line->qty, smooth_pct);

                quantum_elapsed_ms += real_dt * 1000.0 * speed;
                order.pcb.cpu_time_ms += real_dt * 1000.0 * speed;
                order.pcb.quantum_used_ms = quantum_elapsed_ms;
                order.pcb.quantum_limit_ms = wh->rr_quantum_ms;
                order.pcb.state = WS_PROC_RUNNING;
                pcb_sync_pc(&order);
                if (deduct > 0.0) {
                    update_order_state(wh, &order);
                }
                /* Under RR, only preempt right after committing a whole unit
                 * (so pick_accum == 0 or we just completed the line), and never
                 * before picking at least 1 full unit in this slice. */
                if (effective_algo == WS_ALGO_RR &&
                    deduct > 0.0 &&
                    quantum_elapsed_ms >= (double)wh->rr_quantum_ms &&
                    units_picked_this_slice >= 1.0 - 1e-6 &&
                    order.progress_pct < 99.9) {
                    preempted_rr = true;
                    break;
                }
            }
            if (atomic_load(&wh->stop_requested) || aborted_victim || preempted_rr) {
                break;
            }
        }
        } /* end Phase 2 (!prevent) */

        if (atomic_load(&wh->stop_requested)) {
            release_order_locks_ex(wh, robot, &order, WS_REL_ROLLBACK, false);
            release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                             &wh->resources.pathway_used, &robot->in_pathway);
            break;
        }
        if (aborted_victim) {
            handle_victim_abort(wh, robot, &order);
            continue;
        }

        /* Picking done (or RR slice ended): release all held item mutexes & pathway slot.
         * Under RR preemption, KEEP remaining reserved_qty logically reserved so no other
         * order can steal stock mid-order and break All-or-Nothing atomicity! */
        release_order_locks_ex(wh, robot, &order,
                               preempted_rr ? WS_REL_KEEP_RESERVE : WS_REL_COMMIT,
                               true);
        release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                         &wh->resources.pathway_used, &robot->in_pathway);

        if (preempted_rr) {
            order.preempt_reserved = true;
            pthread_mutex_lock(&wh->robot_mutex);
            robot->context_switches++;
            robot->state = WS_ROBOT_PREEMPTED;
            robot->target_item_id = -1;
            robot->target_item_name[0] = '\0';
            record_robot_event_locked(robot, "PREEMPT", order.id, -1);
            pthread_mutex_unlock(&wh->robot_mutex);

            pthread_mutex_lock(&wh->metrics_mutex);
            wh->metrics.total_context_switches++;
            pthread_mutex_unlock(&wh->metrics_mutex);

            order.state = WS_ORDER_PENDING;
            order.assigned_robot_id = -1;
            order.pcb.state = WS_PROC_READY;
            order.pcb.assigned_cpu = -1;
            order.pcb.context_switches++;
            order.pcb.quantum_used_ms = 0.0;
            pcb_sync_locks(&order.pcb, &order, NULL);
            pcb_format_saved_ctx(&order, "RR_PREEMPT");
            update_order_state(wh, &order);
            ws_queue_push(&wh->queue, &order, &wh->stop_requested);
            ws_trace_log(wh, "PCB_SAVE",
                         "PID=%d preempted by R%d (state=READY, %s, cpu=%.0fms, CS=%d)",
                         order.pcb.pid, robot->id, order.pcb.saved_ctx,
                         order.pcb.cpu_time_ms, order.pcb.context_switches);
            set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0.0);
            continue;
        }

        /* Phase 3: PACKAGING (bounded by packing_slots counting semaphore) */
    phase_packing:
        order.preempt_reserved = false;
        pthread_mutex_lock(&wh->robot_mutex);
        robot->target_item_id = -1;
        robot->target_item_name[0] = '\0';
        pthread_mutex_unlock(&wh->robot_mutex);

        if (prevent) {
            if (!try_acquire_sem_or_defer(wh, robot, &order,
                                          &wh->resources.packing_slots,
                                          &wh->resources.packing_used,
                                          &wh->resources.packing_waiters,
                                          &robot->in_packing,
                                          -3, "Packing")) {
                if (atomic_load(&wh->stop_requested)) break;
                continue;
            }
        } else if (!acquire_sem_interruptible(wh, robot,
                                              &wh->resources.packing_slots,
                                              &wh->resources.packing_used,
                                              &wh->resources.packing_waiters,
                                              &robot->in_packing,
                                              "Packing")) {
            if (atomic_load(&wh->stop_requested)) break;
        }
        set_robot_status(wh, robot, WS_ROBOT_PACKING,
                         order.id, summary, order.total_qty, 95.0);
        int pack_remaining = 180;
        while (pack_remaining > 0 && !atomic_load(&wh->stop_requested)) {
            pthread_mutex_lock(&wh->sim_mutex);
            bool halted = wh->paused || wh->deadlock_halted;
            double speed = wh->sim_speed;
            pthread_mutex_unlock(&wh->sim_mutex);
            if (halted) {
                wait_while_paused_or_halted(wh, robot);
                continue;
            }
            sleep_ms(20);
            pack_remaining -= (int)ceil(20.0 * clamp_speed(speed));
        }
        release_sem_slot(wh, robot, &wh->resources.packing_slots,
                         &wh->resources.packing_used, &robot->in_packing);
        if (atomic_load(&wh->stop_requested)) break;

        /* Completed */
        order.progress_pct = 100.0;
        order.remaining_ms = 0;
        order.state = WS_ORDER_COMPLETED;
        order.finish_ms = waresync_now_ms();
        order.finish_sim_sec = current_sim_time(wh);

        double wait_ms = (order.start_ms >= order.arrival_ms)
                             ? (double)(order.start_ms - order.arrival_ms)
                             : 0.0;
        double turn_ms = (order.finish_ms >= order.arrival_ms)
                             ? (double)(order.finish_ms - order.arrival_ms)
                             : 0.0;

        order.pcb.state = WS_PROC_TERMINATED;
        order.pcb.assigned_cpu = -1;
        order.pcb.quantum_used_ms = 0.0;
        order.pcb.wait_time_ms = wait_ms;
        order.pcb.turnaround_ms = turn_ms;
        pcb_sync_locks(&order.pcb, &order, NULL);
        pcb_format_saved_ctx(&order, "COMPLETE");
        update_order_state(wh, &order);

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
        record_robot_event_locked(robot, "COMPLETE", order.id, -1);
        pthread_mutex_unlock(&wh->robot_mutex);

        ws_trace_log(wh, "ORDER_COMPLETED", "R%d completed O#%d [%s] at t=%.2fs",
                     robot->id, order.id, summary, order.finish_sim_sec);

        /* Atomically persist updated warehouse inventory to linked .txt file */
        ws_warehouse_persist_if_linked(wh, "order_completed");

        set_robot_status(wh, robot, WS_ROBOT_IDLE, -1, NULL, 0.0, 0.0);
    }

    release_sem_slot(wh, robot, &wh->resources.pathway_slots,
                     &wh->resources.pathway_used, &robot->in_pathway);
    release_sem_slot(wh, robot, &wh->resources.packing_slots,
                     &wh->resources.packing_used, &robot->in_packing);
    set_robot_status(wh, robot, WS_ROBOT_STOPPED, -1, NULL, 0.0, 0.0);
    return NULL;
}

/* Deterministic Deadlock Recovery: picks lowest-progress victim in cycle until WFG is acyclic */
WsStatus waresync_resolve_deadlock(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;

    int resolved_victims = 0;
    for (int iter = 0; iter < wh->robot_count + 2; iter++) {
        int cycle_robots[WS_MAX_ROBOTS_TRACKED];
        int cycle_rc = 0;
        int cycle_items[WS_MAX_ITEMS];
        int cycle_ic = 0;
        char chain[WS_MAX_CYCLE_TEXT];

        pthread_mutex_lock(&wh->robot_mutex);
        bool has_cycle = ws_wfg_detect_cycle(wh, cycle_robots, &cycle_rc,
                                             cycle_items, &cycle_ic,
                                             chain, sizeof(chain));
        if (!has_cycle || cycle_rc == 0) {
            pthread_mutex_unlock(&wh->robot_mutex);
            break;
        }

        /* Deterministic victim selection inside cycle (anti-starvation!):
         *   1. Fewest prior rollbacks (never repeatedly kill the same order!)
         *   2. Lowest % progress completed
         *   3. Tie-break: fewest held locks
         *   4. Tie-break: latest arrival (highest created_at_sec, then highest order id) */
        int victim_rid = cycle_robots[0];
        WsRobot *vr = &wh->robots[victim_rid - 1];
        double best_pct = vr->progress_exact_pct;
        int best_held = vr->held_count;
        int best_oid = vr->current_order_id;
        int best_rb = 0;
        double best_arr = -1.0;

        pthread_mutex_lock(&wh->orders_mutex);
        for (int i = 0; i < wh->order_count; i++) {
            if (wh->orders[i].id == best_oid) {
                best_arr = wh->orders[i].created_at_sec;
                best_rb = wh->orders[i].rollback_count;
                break;
            }
        }
        for (int k = 1; k < cycle_rc; k++) {
            int rid = cycle_robots[k];
            WsRobot *r = &wh->robots[rid - 1];
            double r_pct = r->progress_exact_pct;
            int r_held = r->held_count;
            int r_oid = r->current_order_id;
            int r_rb = 0;
            double r_arr = -1.0;
            for (int i = 0; i < wh->order_count; i++) {
                if (wh->orders[i].id == r_oid) {
                    r_arr = wh->orders[i].created_at_sec;
                    r_rb = wh->orders[i].rollback_count;
                    break;
                }
            }
            bool better = false;
            if (r_rb < best_rb) {
                better = true;
            } else if (r_rb == best_rb) {
                if (r_pct + 1e-6 < best_pct) {
                    better = true;
                } else if (fabs(r_pct - best_pct) <= 1e-6) {
                    if (r_held < best_held) {
                        better = true;
                    } else if (r_held == best_held) {
                        if (r_arr > best_arr + 1e-6) {
                            better = true;
                        } else if (fabs(r_arr - best_arr) <= 1e-6 && r_oid > best_oid) {
                            better = true;
                        }
                    }
                }
            }
            if (better) {
                victim_rid = rid;
                best_rb = r_rb;
                best_pct = r_pct;
                best_held = r_held;
                best_oid = r_oid;
                best_arr = r_arr;
            }
        }
        pthread_mutex_unlock(&wh->orders_mutex);

        WsRobot *victim = &wh->robots[victim_rid - 1];
        atomic_store(&victim->abort_for_recovery, true);
        pthread_mutex_unlock(&wh->robot_mutex);

        pthread_mutex_lock(&wh->sim_mutex);
        pthread_cond_broadcast(&wh->sim_cv);
        pthread_cond_broadcast(&wh->lock_cv);
        pthread_mutex_unlock(&wh->sim_mutex);

        /* Wait for victim thread to roll back reservations & unlock all mutexes */
        for (int wait_i = 0; wait_i < 200; wait_i++) {
            if (!atomic_load(&victim->abort_for_recovery)) {
                break;
            }
            sleep_ms(10);
        }
        resolved_victims++;
    }

    clear_deadlock_highlights(wh);
    atomic_store(&wh->resources.deadlock_detected, false);

    pthread_mutex_lock(&wh->sim_mutex);
    wh->deadlock_halted = false;
    wh->paused = false;
    pthread_cond_broadcast(&wh->sim_cv);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);

    ws_trace_log(wh, "DEADLOCK_RECOVERY",
                 "WFG acyclic after %d victim rollback(s); simulation automatically resumed.",
                 resolved_victims);
    return WS_OK;
}

bool waresync_has_held_locks(WsWarehouse *wh) {
    if (!wh) return false;
    int held = 0;
    pthread_mutex_lock(&wh->robot_mutex);
    for (int i = 0; i < wh->robot_count; i++) {
        held += wh->robots[i].held_count;
    }
    pthread_mutex_unlock(&wh->robot_mutex);
    return held > 0;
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
    ws_trace_log(wh, "SIM_STATE", "Scheduling algorithm set to %s%s",
                 waresync_algo_to_str(algo), enable ? " (global)" : " (per-robot)");
    ws_warehouse_persist_if_linked(wh, "algo_change");
    return WS_OK;
}

WsStatus waresync_set_rr_quantum(WsWarehouse *wh, int quantum_ms) {
    if (!wh || quantum_ms <= 0) return WS_ERR_INVALID_ARG;
    wh->rr_quantum_ms = quantum_ms;
    ws_warehouse_persist_if_linked(wh, "quantum_change");
    return WS_OK;
}

WsStatus waresync_set_deadlock_prevention(WsWarehouse *wh, bool enable) {
    if (!wh) return WS_ERR_INVALID_ARG;
    atomic_store(&wh->resources.prevent_deadlock, enable);
    if (enable) {
        atomic_store(&wh->resources.deadlock_detected, false);
        clear_deadlock_highlights(wh);
    }
    ws_trace_log(wh, "SIM_STATE", "Deadlock Prevention mode: %s (%s)",
                 enable ? "ON" : "OFF",
                 enable ? "Canonical Lock Ordering - breaks Circular Wait" : "Raw order sequence - WFG active");
    ws_warehouse_persist_if_linked(wh, "deadlock_mode");
    return WS_OK;
}

WsStatus waresync_set_deadlock_prevention_strict(WsWarehouse *wh, bool enable) {
    if (!wh) return WS_ERR_INVALID_ARG;
    if (wh->running && !wh->paused && waresync_has_held_locks(wh)) {
        return WS_ERR_CONFIG_LOCKED;
    }
    return waresync_set_deadlock_prevention(wh, enable);
}

WsStatus waresync_set_resource_caps(WsWarehouse *wh, int pathway_cap, int packing_cap) {
    if (!wh) return WS_ERR_INVALID_ARG;
    if (pathway_cap < WS_MIN_RESOURCE_CAP || pathway_cap > WS_MAX_RESOURCE_CAP ||
        packing_cap < WS_MIN_RESOURCE_CAP || packing_cap > WS_MAX_RESOURCE_CAP) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->sim_mutex);
    bool active_run = wh->running && !wh->paused;
    pthread_mutex_unlock(&wh->sim_mutex);

    if (active_run ||
        atomic_load(&wh->resources.pathway_used) > 0 ||
        atomic_load(&wh->resources.packing_used) > 0) {
        return WS_ERR_CONFIG_LOCKED;
    }

    pthread_mutex_lock(&wh->robot_mutex);
    if (atomic_load(&wh->resources.pathway_used) > 0 ||
        atomic_load(&wh->resources.packing_used) > 0) {
        pthread_mutex_unlock(&wh->robot_mutex);
        return WS_ERR_CONFIG_LOCKED;
    }

    if (wh->resources.pathway_capacity != pathway_cap) {
        sem_destroy(&wh->resources.pathway_slots);
        if (sem_init(&wh->resources.pathway_slots, 0, (unsigned int)pathway_cap) != 0) {
            sem_init(&wh->resources.pathway_slots, 0, (unsigned int)wh->resources.pathway_capacity);
            pthread_mutex_unlock(&wh->robot_mutex);
            return WS_ERR_NOMEM;
        }
        wh->resources.pathway_capacity = pathway_cap;
    }

    if (wh->resources.packing_capacity != packing_cap) {
        sem_destroy(&wh->resources.packing_slots);
        if (sem_init(&wh->resources.packing_slots, 0, (unsigned int)packing_cap) != 0) {
            sem_init(&wh->resources.packing_slots, 0, (unsigned int)wh->resources.packing_capacity);
            pthread_mutex_unlock(&wh->robot_mutex);
            return WS_ERR_NOMEM;
        }
        wh->resources.packing_capacity = packing_cap;
    }
    pthread_mutex_unlock(&wh->robot_mutex);

    ws_trace_log(wh, "SIM_STATE",
                 "Resource capacities set to Pathway=%d, Packing=%d (sem_t)",
                 pathway_cap, packing_cap);
    ws_warehouse_persist_if_linked(wh, "config_update");
    return WS_OK;
}

WsStatus waresync_set_sim_speed(WsWarehouse *wh, double speed_multiplier) {
    if (!wh || !isfinite(speed_multiplier)) return WS_ERR_INVALID_ARG;
    double clamped = clamp_speed(speed_multiplier);
    pthread_mutex_lock(&wh->sim_mutex);
    wh->sim_speed = clamped;
    pthread_mutex_unlock(&wh->sim_mutex);
    return WS_OK;
}

double waresync_get_sim_speed(WsWarehouse *wh) {
    if (!wh) return 1.0;
    pthread_mutex_lock(&wh->sim_mutex);
    double s = wh->sim_speed;
    pthread_mutex_unlock(&wh->sim_mutex);
    return s;
}

double waresync_get_sim_time(WsWarehouse *wh) {
    if (!wh) return 0.0;
    return current_sim_time(wh);
}

WsStatus waresync_set_robot_count(WsWarehouse *wh, int robot_count) {
    if (!wh || robot_count <= 0 || robot_count > WS_MAX_ROBOTS_TRACKED) {
        return WS_ERR_INVALID_ARG;
    }
    if (wh->running) {
        return WS_ERR_ALREADY_RUNNING;
    }
    WsRobot *new_robots = (WsRobot *)calloc((size_t)robot_count, sizeof(WsRobot));
    if (!new_robots) return WS_ERR_NOMEM;

    WsSchedAlgo default_algo = wh->use_global_algo ? wh->global_algo
                                                   : (wh->robot_count > 0 ? wh->robots[0].algo : WS_ALGO_FCFS);
    for (int i = 0; i < robot_count; i++) {
        new_robots[i].id = i + 1;
        new_robots[i].algo = (i < wh->robot_count) ? wh->robots[i].algo : default_algo;
        new_robots[i].state = WS_ROBOT_IDLE;
        new_robots[i].base_pick_rate = (i < wh->robot_count) ? wh->robots[i].base_pick_rate
                                                             : (2.0 + (double)(i % 4) * 0.5);
        new_robots[i].current_order_id = -1;
        new_robots[i].waiting_item_id = -1;
        new_robots[i].target_item_id = -1;
        atomic_init(&new_robots[i].abort_for_recovery, false);
        new_robots[i].system_ptr = wh;
    }
    free(wh->robots);
    wh->robots = new_robots;
    wh->robot_count = robot_count;
    ws_warehouse_persist_if_linked(wh, "robot_count");
    return WS_OK;
}

WsStatus waresync_start(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    if (wh->running) return WS_ERR_ALREADY_RUNNING;

    atomic_store(&wh->stop_requested, false);
    wh->running = true;
    wh->deadlock_halted = false;
    wh->sim_start_ms = waresync_now_ms();

    /* Snapshot initial inventory for Reset */
    pthread_mutex_lock(&wh->inventory_mutex);
    wh->initial_item_count = (wh->item_count <= WS_MAX_ITEMS) ? wh->item_count : WS_MAX_ITEMS;
    for (int i = 0; i < wh->initial_item_count; i++) {
        wh->initial_inventory[i] = wh->inventory[i];
        wh->initial_inventory[i].reserved_qty = 0.0;
        wh->initial_inventory[i].available_qty = wh->initial_inventory[i].total_qty;
        wh->initial_inventory[i].quantity_kg = wh->initial_inventory[i].total_qty;
        wh->initial_inventory[i].lock_holder_robot_id = -1;
        wh->initial_inventory[i].waiting_count = 0;
        wh->initial_inventory[i].in_deadlock_cycle = false;
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    if (pthread_create(&wh->aging_thread, NULL, aging_worker, wh) != 0) {
        wh->running = false;
        return WS_ERR_NOMEM;
    }
    if (pthread_create(&wh->clock_thread, NULL, clock_worker, wh) != 0) {
        atomic_store(&wh->stop_requested, true);
        pthread_join(wh->aging_thread, NULL);
        wh->running = false;
        return WS_ERR_NOMEM;
    }

    for (int i = 0; i < wh->robot_count; i++) {
        wh->robots[i].active = true;
        wh->robots[i].state = WS_ROBOT_IDLE;
        wh->robots[i].waiting_item_id = -1;
        wh->robots[i].held_count = 0;
        wh->robots[i].in_deadlock_cycle = false;
        atomic_store(&wh->robots[i].abort_for_recovery, false);
        if (pthread_create(&wh->robots[i].thread, NULL, robot_worker, &wh->robots[i]) != 0) {
            atomic_store(&wh->stop_requested, true);
            ws_queue_wake_all(&wh->queue);
            pthread_cond_broadcast(&wh->sim_cv);
            pthread_cond_broadcast(&wh->lock_cv);
            for (int j = 0; j < i; j++) {
                pthread_join(wh->robots[j].thread, NULL);
                wh->robots[j].active = false;
            }
            pthread_join(wh->clock_thread, NULL);
            pthread_join(wh->aging_thread, NULL);
            wh->running = false;
            return WS_ERR_NOMEM;
        }
    }

    ws_trace_log(wh, "SIM_STATE", "Simulation started (%d robots, Deadlock Prevention %s)",
                 wh->robot_count, atomic_load(&wh->resources.prevent_deadlock) ? "ON" : "OFF");
    return WS_OK;
}

WsStatus waresync_stop(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    atomic_store(&wh->stop_requested, true);
    ws_queue_wake_all(&wh->queue);
    pthread_mutex_lock(&wh->sim_mutex);
    wh->paused = false;
    wh->deadlock_halted = false;
    pthread_cond_broadcast(&wh->sim_cv);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);

    for (int i = 0; i < wh->robot_count; i++) {
        if (wh->robots[i].active) {
            pthread_join(wh->robots[i].thread, NULL);
            wh->robots[i].active = false;
        }
    }
    pthread_join(wh->clock_thread, NULL);
    pthread_join(wh->aging_thread, NULL);
    wh->running = false;
    ws_warehouse_persist_if_linked(wh, "shutdown");
    return WS_OK;
}

WsStatus waresync_pause(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    pthread_mutex_lock(&wh->sim_mutex);
    wh->paused = true;
    pthread_cond_broadcast(&wh->sim_cv);
    pthread_mutex_unlock(&wh->sim_mutex);
    ws_trace_log(wh, "SIM_STATE", "Simulation PAUSED at t=%.2fs", current_sim_time(wh));
    return WS_OK;
}

WsStatus waresync_resume(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    pthread_mutex_lock(&wh->sim_mutex);
    if (!wh->deadlock_halted) {
        wh->paused = false;
    }
    pthread_cond_broadcast(&wh->sim_cv);
    pthread_cond_broadcast(&wh->lock_cv);
    pthread_mutex_unlock(&wh->sim_mutex);
    ws_trace_log(wh, "SIM_STATE", "Simulation RESUMED at t=%.2fs", current_sim_time(wh));
    return WS_OK;
}

WsStatus waresync_reset(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    bool was_running = wh->running;
    if (was_running) {
        waresync_stop(wh);
    }

    ws_queue_clear(&wh->queue);

    pthread_mutex_lock(&wh->scheduled_mutex);
    wh->scheduled_count = 0;
    pthread_mutex_unlock(&wh->scheduled_mutex);

    pthread_mutex_lock(&wh->orders_mutex);
    wh->order_count = 0;
    wh->next_order_id = 1;
    pthread_mutex_unlock(&wh->orders_mutex);

    pthread_mutex_lock(&wh->metrics_mutex);
    memset(&wh->metrics, 0, sizeof(wh->metrics));
    pthread_mutex_unlock(&wh->metrics_mutex);

    pthread_mutex_lock(&wh->trace_mutex);
    wh->trace_head = 0;
    wh->trace_count = 0;
    wh->trace_next_seq = 0;
    pthread_mutex_unlock(&wh->trace_mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    if (wh->initial_item_count > 0) {
        wh->item_count = wh->initial_item_count;
        for (int i = 0; i < wh->item_count; i++) {
            wh->inventory[i] = wh->initial_inventory[i];
            wh->inventory[i].reserved_qty = 0.0;
            wh->inventory[i].available_qty = wh->inventory[i].total_qty;
            wh->inventory[i].quantity_kg = wh->inventory[i].total_qty;
            wh->inventory[i].lock_holder_robot_id = -1;
            wh->inventory[i].turn_order_id = -1;
            wh->inventory[i].waiting_count = 0;
            wh->inventory[i].queued_waiter_count = 0;
            wh->inventory[i].in_deadlock_cycle = false;
        }
    } else {
        for (int i = 0; i < wh->item_count; i++) {
            wh->inventory[i].reserved_qty = 0.0;
            wh->inventory[i].available_qty = wh->inventory[i].total_qty;
            wh->inventory[i].quantity_kg = wh->inventory[i].total_qty;
            wh->inventory[i].lock_holder_robot_id = -1;
            wh->inventory[i].turn_order_id = -1;
            wh->inventory[i].waiting_count = 0;
            wh->inventory[i].queued_waiter_count = 0;
            wh->inventory[i].in_deadlock_cycle = false;
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    pthread_mutex_lock(&wh->robot_mutex);
    wh->waiting_count = 0;
    for (int i = 0; i < WS_MAX_ITEMS; i++) {
        wh->item_locks[i].holder_robot_id = -1;
        wh->item_locks[i].holder_order_id = -1;
        wh->item_locks[i].turn_order_id = -1;
        wh->item_locks[i].turn_expires_sim_sec = 0.0;
        wh->item_locks[i].waiter_count = 0;
    }
    for (int i = 0; i < wh->robot_count; i++) {
        wh->robots[i].state = WS_ROBOT_IDLE;
        wh->robots[i].current_order_id = -1;
        wh->robots[i].current_item[0] = '\0';
        wh->robots[i].current_qty_kg = 0.0;
        wh->robots[i].progress_pct = 0;
        wh->robots[i].progress_exact_pct = 0.0;
        wh->robots[i].tasks_completed = 0;
        wh->robots[i].context_switches = 0;
        wh->robots[i].rollback_count = 0;
        wh->robots[i].defer_count = 0;
        wh->robots[i].signals_sent = 0;
        wh->robots[i].held_count = 0;
        wh->robots[i].waiting_item_id = -1;
        wh->robots[i].waiting_item_name[0] = '\0';
        wh->robots[i].target_item_id = -1;
        wh->robots[i].target_item_name[0] = '\0';
        wh->robots[i].in_pathway = false;
        wh->robots[i].in_packing = false;
        wh->robots[i].in_deadlock_cycle = false;
        wh->robots[i].last_pick_seq = 0;
        wh->robots[i].last_event_seq = 0;
        wh->robots[i].last_event_kind[0] = '\0';
        wh->robots[i].last_event_order_id = -1;
        wh->robots[i].last_event_item_id = -1;
        atomic_store(&wh->robots[i].abort_for_recovery, false);
    }
    wh->resources.cycle_robot_count = 0;
    wh->resources.cycle_item_count = 0;
    wh->resources.cycle_chain[0] = '\0';
    atomic_store(&wh->resources.pathway_used, 0);
    atomic_store(&wh->resources.packing_used, 0);
    atomic_store(&wh->resources.pathway_waiters, 0);
    atomic_store(&wh->resources.packing_waiters, 0);
    pthread_mutex_unlock(&wh->robot_mutex);

    atomic_store(&wh->resources.deadlock_detected, false);
    pthread_mutex_lock(&wh->sim_mutex);
    wh->sim_time_sec = 0.0;
    wh->paused = true; /* Reset lands cleanly at t=0.00s paused so user can configure/start */
    wh->deadlock_halted = false;
    pthread_mutex_unlock(&wh->sim_mutex);

    if (was_running) {
        waresync_start(wh);
    }
    ws_warehouse_persist_if_linked(wh, "reset");
    ws_trace_log(wh, "SIM_STATE", "Simulation RESET to t=0.00s (paused)");
    return WS_OK;
}

WsStatus waresync_submit_multi_order(WsWarehouse *wh,
                                     const WsOrderLineSpec *lines,
                                     int line_count,
                                     int priority,
                                     double scheduled_delay_sec,
                                     int *out_order_id) {
    if (!wh || !lines || line_count <= 0 || line_count > WS_MAX_ORDER_LINES) {
        return WS_ERR_INVALID_ARG;
    }
    if (!wh->running) return WS_ERR_NOT_RUNNING;
    if (!isfinite(scheduled_delay_sec) || scheduled_delay_sec < 0.0) {
        scheduled_delay_sec = 0.0;
    }

    if (priority < 1) priority = 1;
    if (priority > 10) priority = 10;

    WsOrder order;
    memset(&order, 0, sizeof(order));
    order.line_count = 0;
    order.priority = priority;
    order.base_priority = priority;
    order.assigned_robot_id = -1;

    /* Validate lines & prevent duplicate items inside the same order */
    pthread_mutex_lock(&wh->inventory_mutex);
    double total_q = 0.0;
    for (int i = 0; i < line_count; i++) {
        if (lines[i].item_name[0] == '\0' || !isfinite(lines[i].qty) || lines[i].qty <= 0.0) {
            pthread_mutex_unlock(&wh->inventory_mutex);
            return WS_ERR_INVALID_ARG;
        }
        /* Duplicate check (case-insensitive) */
        for (int j = 0; j < order.line_count; j++) {
            if (strcasecmp(order.lines[j].item_name, lines[i].item_name) == 0) {
                pthread_mutex_unlock(&wh->inventory_mutex);
                return WS_ERR_DUPLICATE;
            }
        }
        WsOrderLine *ol = &order.lines[order.line_count++];
        int idx = ws_find_item_idx_locked(wh, lines[i].item_name);
        if (idx >= 0) {
            ol->item_id = wh->inventory[idx].id;
            snprintf(ol->item_name, WS_MAX_NAME_LEN, "%s", wh->inventory[idx].name);
            snprintf(ol->unit, WS_MAX_UNIT_LEN, "%s", wh->inventory[idx].unit);
        } else {
            ol->item_id = -1;
            snprintf(ol->item_name, WS_MAX_NAME_LEN, "%s", lines[i].item_name);
            snprintf(ol->unit, WS_MAX_UNIT_LEN, "kg");
        }
        ol->qty = lines[i].qty;
        ol->picked_qty = 0.0;
        ol->reserved_qty = 0.0;
        ol->locked = false;
        ol->reserved = false;
        total_q += ol->qty;
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    snprintf(order.item_name, WS_MAX_NAME_LEN, "%s", order.lines[0].item_name);
    order.quantity_kg = order.lines[0].qty;
    order.total_qty = total_q;
    order.picked_qty = 0.0;
    order.progress_pct = 0.0;

    int burst = (int)(120.0 + total_q * 35.0);
    if (burst < 120) burst = 120;
    if (burst > WS_MAX_BURST_MS) burst = WS_MAX_BURST_MS;
    order.burst_ms = burst;
    order.remaining_ms = burst;

    double sim_t = current_sim_time(wh);
    order.created_at_sec = sim_t;
    order.arrival_sim_sec = sim_t;
    order.scheduled_arrival_sec = sim_t + scheduled_delay_sec;
    order.arrival_ms = waresync_now_ms();
    order.waiting_item_id = -1;

    bool is_future = (scheduled_delay_sec > 1e-6);
    order.state = is_future ? WS_ORDER_SCHEDULED : WS_ORDER_PENDING;

    pthread_mutex_lock(&wh->orders_mutex);
    order.id = wh->next_order_id++;
    order.pcb.pid = order.id;
    order.pcb.state = is_future ? WS_PROC_NEW : WS_PROC_READY;
    order.pcb.assigned_cpu = -1;
    order.pcb.pc_line = 0;
    order.pcb.pc_unit = 0.0;
    order.pcb.total_lines = order.line_count;
    order.pcb.quantum_limit_ms = wh->rr_quantum_ms;
    snprintf(order.pcb.last_save_reason, sizeof(order.pcb.last_save_reason),
             is_future ? "SCHEDULED" : "ENQUEUED");
    snprintf(order.pcb.saved_ctx, sizeof(order.pcb.saved_ctx),
             "L0:U0/%.0f rem=%.0f", order.lines[0].qty, order.total_qty);
    record_order_locked(wh, &order);
    pthread_mutex_unlock(&wh->orders_mutex);

    pthread_mutex_lock(&wh->metrics_mutex);
    wh->metrics.total_orders_submitted++;
    pthread_mutex_unlock(&wh->metrics_mutex);

    if (out_order_id) *out_order_id = order.id;

    char summary[128];
    summarize_order_items(&order, summary, sizeof(summary));

    if (is_future) {
        pthread_mutex_lock(&wh->scheduled_mutex);
        if (wh->scheduled_count >= wh->scheduled_capacity) {
            pthread_mutex_unlock(&wh->scheduled_mutex);
            return WS_ERR_QUEUE_FULL;
        }
        wh->scheduled_orders[wh->scheduled_count++] = order;
        pthread_mutex_unlock(&wh->scheduled_mutex);

        ws_trace_log(wh, "ORDER_CREATED", "O#%d scheduled for t=%.2fs (%s, prio=%d)",
                     order.id, order.scheduled_arrival_sec, summary, order.priority);
        return WS_OK;
    }

    ws_trace_log(wh, "ORDER_CREATED", "O#%d created at t=%.2fs -> Ready Queue (%s, prio=%d)",
                 order.id, order.created_at_sec, summary, order.priority);
    return ws_queue_push(&wh->queue, &order, &wh->stop_requested);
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
    WsOrderLineSpec line;
    snprintf(line.item_name, WS_MAX_NAME_LEN, "%s", item_name);
    line.qty = quantity_kg;
    return waresync_submit_multi_order(wh, &line, 1, priority, 0.0, out_order_id);
}

static unsigned int ws_rand_u32(unsigned int *state) {
    unsigned int x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

WsStatus waresync_generate_random_orders(WsWarehouse *wh, int count) {
    if (!wh || count <= 0 || count > 50) return WS_ERR_INVALID_ARG;
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    WsItem snap_items[WS_MAX_ITEMS];
    int item_count = 0;
    pthread_mutex_lock(&wh->inventory_mutex);
    item_count = (wh->item_count <= WS_MAX_ITEMS) ? wh->item_count : WS_MAX_ITEMS;
    for (int i = 0; i < item_count; i++) {
        snap_items[i] = wh->inventory[i];
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    if (item_count == 0) return WS_ERR_NOT_FOUND;

    int contention_count = (int)lround((double)count * 0.30);
    if (contention_count < 2) contention_count = 2;
    if (contention_count > count) contention_count = count;

    int hot_items = (item_count >= 3) ? 3 : item_count;
    int pair_count = (item_count >= 2) ? (count >= 10 ? 2 : 1) : 0;
    if (pair_count * 2 > count) pair_count = 0;

    double last_delay = 0.0;
    int created = 0;

    /* 1. Seed inverted multi-item pairs (e.g. [A, B] and [B, A]) so circular wait
     *    reliably triggers when Deadlock Prevention is OFF. */
    for (int p = 0; p < pair_count && created + 1 < count; p++) {
        int a = p % item_count;
        int b = (p + 1) % item_count;
        double qa = fmax(1.0, round(fmin(3.0, snap_items[a].available_qty > 2.0 ? snap_items[a].available_qty * 0.15 : 2.0)));
        double qb = fmax(1.0, round(fmin(3.0, snap_items[b].available_qty > 2.0 ? snap_items[b].available_qty * 0.15 : 2.0)));

        /* Share exact arrival timestamp (burst arrival) so both robots collide */
        double burst_delay = 0.3 + (double)(p * 2.2);
        WsOrderLineSpec pair1[2], pair2[2];
        snprintf(pair1[0].item_name, WS_MAX_NAME_LEN, "%s", snap_items[a].name);
        pair1[0].qty = qa;
        snprintf(pair1[1].item_name, WS_MAX_NAME_LEN, "%s", snap_items[b].name);
        pair1[1].qty = qb;

        snprintf(pair2[0].item_name, WS_MAX_NAME_LEN, "%s", snap_items[b].name);
        pair2[0].qty = qb;
        snprintf(pair2[1].item_name, WS_MAX_NAME_LEN, "%s", snap_items[a].name);
        pair2[1].qty = qa;

        int prio = 8 + (p % 3);
        waresync_submit_multi_order(wh, pair1, 2, prio, burst_delay, NULL);
        waresync_submit_multi_order(wh, pair2, 2, prio, burst_delay, NULL);
        created += 2;
        last_delay = burst_delay;
    }

    /* 2. Seed stock contention subset (~30% of generated orders) on hot items so
     *    combined demand exceeds available stock and demonstrates mutex oversell protection. */
    for (int i = 0; i < contention_count && created < count; i++) {
        int hi = (int)(ws_rand_u32(&wh->rng_state) % (unsigned int)hot_items);
        double avail = snap_items[hi].available_qty;
        double q = (avail > 1.0) ? ceil(avail * (0.45 + 0.35 * (double)(ws_rand_u32(&wh->rng_state) % 100) / 100.0))
                                 : (2.0 + (double)(ws_rand_u32(&wh->rng_state) % 5));
        if (q < 1.0) q = 1.0;

        /* Occasional burst sharing last_delay */
        double delay = ((ws_rand_u32(&wh->rng_state) % 3) == 0)
                           ? last_delay
                           : last_delay + 0.4 + 0.6 * (double)(ws_rand_u32(&wh->rng_state) % 4);
        if (delay > 12.0) delay = 0.5 + (double)(ws_rand_u32(&wh->rng_state) % 8);
        last_delay = delay;

        WsOrderLineSpec line;
        snprintf(line.item_name, WS_MAX_NAME_LEN, "%s", snap_items[hi].name);
        line.qty = q;
        int prio = 3 + (int)(ws_rand_u32(&wh->rng_state) % 7);
        waresync_submit_multi_order(wh, &line, 1, prio, delay, NULL);
        created++;
    }

    /* 3. Remaining orders: mixed single- and multi-item orders with staggered arrivals */
    while (created < count) {
        int nlines = (item_count >= 2 && (ws_rand_u32(&wh->rng_state) % 3) == 0) ? 2 : 1;
        WsOrderLineSpec lines[2];
        int first = (int)(ws_rand_u32(&wh->rng_state) % (unsigned int)item_count);
        snprintf(lines[0].item_name, WS_MAX_NAME_LEN, "%s", snap_items[first].name);
        lines[0].qty = 1.0 + (double)(ws_rand_u32(&wh->rng_state) % 5);
        if (nlines == 2) {
            int second = (first + 1 + (int)(ws_rand_u32(&wh->rng_state) % (unsigned int)(item_count - 1))) % item_count;
            snprintf(lines[1].item_name, WS_MAX_NAME_LEN, "%s", snap_items[second].name);
            lines[1].qty = 1.0 + (double)(ws_rand_u32(&wh->rng_state) % 4);
        }

        double delay = ((ws_rand_u32(&wh->rng_state) % 4) == 0)
                           ? last_delay
                           : last_delay + 0.35 + 0.25 * (double)(ws_rand_u32(&wh->rng_state) % 5);
        if (delay > 15.0) delay = 0.2 + 0.5 * (double)(ws_rand_u32(&wh->rng_state) % 10);
        last_delay = delay;

        int prio = 1 + (int)(ws_rand_u32(&wh->rng_state) % 10);
        waresync_submit_multi_order(wh, lines, nlines, prio, delay, NULL);
        created++;
    }

    ws_trace_log(wh, "ORDER_CREATED",
                 "Generated %d contention-aware orders (%d stock contention, %d inverted pairs)",
                 created, contention_count, pair_count);
    return WS_OK;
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

#ifndef _WIN32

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
    if (pipe(pipefd) != 0) return WS_ERR_IPC;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return WS_ERR_IPC;
    }

    if (pid == 0) {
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

    close(pipefd[1]);
    WsBatchOrderSpec incoming;
    ssize_t nread;
    while ((nread = read_exact(pipefd[0], &incoming, sizeof(incoming))) == (ssize_t)sizeof(incoming)) {
        waresync_submit_order(wh, incoming.item_name, incoming.quantity_kg, incoming.priority, NULL);
    }
    close(pipefd[0]);

    int child_status = 0;
    if (waitpid(pid, &child_status, 0) < 0) return WS_ERR_IPC;
    if (nread < 0 || !WIFEXITED(child_status) || WEXITSTATUS(child_status) != 0) return WS_ERR_IPC;
    return WS_OK;
}

#else

/* Windows UCRT64 fallback: anonymous _pipe() + producer pthread (no POSIX fork on Win32) */
typedef struct {
    int write_fd;
    const WsBatchOrderSpec *specs;
    int count;
    int ok;
} WsWin32PipeArgs;

static bool write_exact(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < len) {
        int chunk = (len - off > 65536u) ? 65536 : (int)(len - off);
        int n = _write(fd, p + off, (unsigned int)chunk);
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
        int chunk = (len - off > 65536u) ? 65536 : (int)(len - off);
        int n = _read(fd, p + off, (unsigned int)chunk);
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

static void *win32_pipe_producer(void *arg) {
    WsWin32PipeArgs *a = (WsWin32PipeArgs *)arg;
    uint32_t prev_delay = 0;
    a->ok = 1;
    for (int i = 0; i < a->count; i++) {
        if (a->specs[i].delay_ms > prev_delay) {
            sleep_ms((long)(a->specs[i].delay_ms - prev_delay));
            prev_delay = a->specs[i].delay_ms;
        }
        if (!write_exact(a->write_fd, &a->specs[i], sizeof(WsBatchOrderSpec))) {
            a->ok = 0;
            break;
        }
    }
    _close(a->write_fd);
    return NULL;
}

WsStatus waresync_run_ipc_order_generator(WsWarehouse *wh,
                                          const WsBatchOrderSpec *specs,
                                          int count) {
    if (!wh || !specs || count <= 0) return WS_ERR_INVALID_ARG;
    if (!wh->running) return WS_ERR_NOT_RUNNING;

    int pipefd[2];
    if (_pipe(pipefd, 65536, _O_BINARY) != 0) return WS_ERR_IPC;

    WsWin32PipeArgs args = { pipefd[1], specs, count, 0 };
    pthread_t prod;
    if (pthread_create(&prod, NULL, win32_pipe_producer, &args) != 0) {
        _close(pipefd[0]);
        _close(pipefd[1]);
        return WS_ERR_IPC;
    }

    WsBatchOrderSpec incoming;
    ssize_t nread;
    while ((nread = read_exact(pipefd[0], &incoming, sizeof(incoming))) == (ssize_t)sizeof(incoming)) {
        waresync_submit_order(wh, incoming.item_name, incoming.quantity_kg, incoming.priority, NULL);
    }
    _close(pipefd[0]);
    pthread_join(prod, NULL);

    if (nread < 0 || !args.ok) return WS_ERR_IPC;
    return WS_OK;
}

#endif

static int cmp_scheduled_arrival(const void *a, const void *b) {
    const WsOrder *oa = (const WsOrder *)a;
    const WsOrder *ob = (const WsOrder *)b;
    if (oa->scheduled_arrival_sec < ob->scheduled_arrival_sec) return -1;
    if (oa->scheduled_arrival_sec > ob->scheduled_arrival_sec) return 1;
    return oa->id - ob->id;
}

WsStatus waresync_get_snapshot(WsWarehouse *wh, WsSnapshot *out_snap) {
    if (!wh || !out_snap) return WS_ERR_INVALID_ARG;
    memset(out_snap, 0, sizeof(*out_snap));

    snprintf(out_snap->warehouse_name, WS_MAX_NAME_LEN, "%s", wh->name);
    pthread_mutex_lock(&wh->file_mutex);
    snprintf(out_snap->filepath, WS_MAX_PATH_LEN, "%s", wh->filepath);
    out_snap->save_count = wh->save_count;
    pthread_mutex_unlock(&wh->file_mutex);
    out_snap->running = wh->running;
    out_snap->prevent_deadlock = atomic_load(&wh->resources.prevent_deadlock);
    out_snap->deadlock_detected = atomic_load(&wh->resources.deadlock_detected);
    out_snap->rr_quantum_ms = wh->rr_quantum_ms;

    pthread_mutex_lock(&wh->sim_mutex);
    out_snap->paused = wh->paused;
    out_snap->deadlock_halted = wh->deadlock_halted;
    out_snap->sim_time_sec = wh->sim_time_sec;
    out_snap->sim_speed = wh->sim_speed;
    pthread_mutex_unlock(&wh->sim_mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    out_snap->item_count = wh->item_count;
    if (wh->item_count > 0) {
        out_snap->items = (WsItem *)calloc((size_t)wh->item_count, sizeof(WsItem));
        if (out_snap->items) {
            memcpy(out_snap->items, wh->inventory, (size_t)wh->item_count * sizeof(WsItem));
        }
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    int held_total = 0;
    WsLockAvailTable lock_tbl;
    pthread_mutex_lock(&wh->robot_mutex);
    out_snap->use_global_algo = wh->use_global_algo;
    out_snap->global_algo = wh->global_algo;
    out_snap->active_algo = wh->use_global_algo
                                ? wh->global_algo
                                : (wh->robot_count > 0 ? wh->robots[0].algo : WS_ALGO_FCFS);
    snprintf(out_snap->cycle_chain, WS_MAX_CYCLE_TEXT, "%s", wh->resources.cycle_chain);
    out_snap->pathway_capacity = wh->resources.pathway_capacity;
    out_snap->packing_capacity = wh->resources.packing_capacity;
    out_snap->pathway_used = atomic_load(&wh->resources.pathway_used);
    out_snap->packing_used = atomic_load(&wh->resources.packing_used);
    out_snap->pathway_waiters = atomic_load(&wh->resources.pathway_waiters);
    out_snap->packing_waiters = atomic_load(&wh->resources.packing_waiters);
    out_snap->robot_count = wh->robot_count;
    if (wh->robot_count > 0) {
        out_snap->robots = (WsRobot *)calloc((size_t)wh->robot_count, sizeof(WsRobot));
        if (out_snap->robots) {
            memcpy(out_snap->robots, wh->robots, (size_t)wh->robot_count * sizeof(WsRobot));
        }
    }
    for (int i = 0; i < wh->robot_count; i++) {
        held_total += wh->robots[i].held_count;
    }

    /* Copy parked WAITING orders (protected by robot_mutex) */
    out_snap->waiting_order_count = wh->waiting_count;
    if (wh->waiting_count > 0 && wh->waiting_orders) {
        out_snap->waiting_orders = (WsOrder *)calloc((size_t)wh->waiting_count, sizeof(WsOrder));
        if (out_snap->waiting_orders) {
            memcpy(out_snap->waiting_orders, wh->waiting_orders,
                   (size_t)wh->waiting_count * sizeof(WsOrder));
            for (int wi = 0; wi < wh->waiting_count; wi++) {
                int iid = out_snap->waiting_orders[wi].waiting_item_id;
                if (iid >= 0 && iid < WS_MAX_ITEMS) {
                    const WsItemLock *il = &wh->item_locks[iid];
                    for (int k = 0; k < il->waiter_count; k++) {
                        if (il->waiter_order_ids[k] == out_snap->waiting_orders[wi].id) {
                            out_snap->waiting_orders[wi].wait_queue_pos = k + 1;
                            break;
                        }
                    }
                }
            }
        }
    }
    build_lock_avail_table_locked(wh, out_snap->sim_time_sec, false, &lock_tbl);
    pthread_mutex_unlock(&wh->robot_mutex);

    out_snap->held_lock_count = held_total;
    out_snap->can_edit_deadlock_mode = (!wh->running || wh->paused || held_total == 0);

    /* Ready Queue copy sorted in exact TRUE lock-aware dispatch order */
    WsOrder *ready_buf = (WsOrder *)calloc(WS_DEFAULT_QUEUE_CAP, sizeof(WsOrder));
    if (ready_buf) {
        int rc = ws_queue_snapshot_ordered_ex(&wh->queue, out_snap->active_algo,
                                              out_snap->sim_time_sec, &lock_tbl,
                                              ready_buf, WS_DEFAULT_QUEUE_CAP);
        out_snap->pending_queue_count = rc;
        out_snap->ready_count = rc;
        out_snap->ready_orders = ready_buf;
    }

    /* Scheduled / Future Arrivals sorted by arrival time */
    pthread_mutex_lock(&wh->scheduled_mutex);
    out_snap->scheduled_count = wh->scheduled_count;
    out_snap->scheduled_order_count = wh->scheduled_count;
    if (wh->scheduled_count > 0) {
        out_snap->scheduled_orders = (WsOrder *)calloc((size_t)wh->scheduled_count, sizeof(WsOrder));
        if (out_snap->scheduled_orders) {
            memcpy(out_snap->scheduled_orders, wh->scheduled_orders,
                   (size_t)wh->scheduled_count * sizeof(WsOrder));
            qsort(out_snap->scheduled_orders, (size_t)wh->scheduled_count,
                  sizeof(WsOrder), cmp_scheduled_arrival);
        }
    }
    pthread_mutex_unlock(&wh->scheduled_mutex);

    /* Order history */
    pthread_mutex_lock(&wh->orders_mutex);
    out_snap->order_count = wh->order_count;
    if (wh->order_count > 0) {
        out_snap->orders = (WsOrder *)calloc((size_t)wh->order_count, sizeof(WsOrder));
        if (out_snap->orders) {
            memcpy(out_snap->orders, wh->orders, (size_t)wh->order_count * sizeof(WsOrder));
        }
    }
    pthread_mutex_unlock(&wh->orders_mutex);

    /* Trace log chronological copy using fast 2-slice contiguous memcpy (cache-friendly O(n)) */
    pthread_mutex_lock(&wh->trace_mutex);
    out_snap->trace_count = wh->trace_count;
    if (wh->trace_log && wh->trace_count > 0 && wh->trace_cap > 0) {
        out_snap->trace_events = (WsTraceEvent *)malloc((size_t)wh->trace_count * sizeof(WsTraceEvent));
        if (out_snap->trace_events) {
            if (wh->trace_count < wh->trace_cap) {
                /* Contiguous slice [0 .. trace_count - 1] */
                memcpy(out_snap->trace_events, wh->trace_log,
                       (size_t)wh->trace_count * sizeof(WsTraceEvent));
            } else {
                /* Wrapped ring: slice 1 = [head .. cap - 1], slice 2 = [0 .. head - 1] */
                int first = wh->trace_cap - wh->trace_head;
                memcpy(out_snap->trace_events, &wh->trace_log[wh->trace_head],
                       (size_t)first * sizeof(WsTraceEvent));
                if (wh->trace_head > 0) {
                    memcpy(&out_snap->trace_events[first], wh->trace_log,
                           (size_t)wh->trace_head * sizeof(WsTraceEvent));
                }
            }
        }
    }
    pthread_mutex_unlock(&wh->trace_mutex);

    pthread_mutex_lock(&wh->metrics_mutex);
    out_snap->metrics = wh->metrics;
    pthread_mutex_unlock(&wh->metrics_mutex);

    return WS_OK;
}

void waresync_free_snapshot(WsSnapshot *snap) {
    if (!snap) return;
    free(snap->items);
    free(snap->robots);
    free(snap->ready_orders);
    free(snap->waiting_orders);
    free(snap->scheduled_orders);
    free(snap->orders);
    free(snap->trace_events);
    snap->items = NULL;
    snap->robots = NULL;
    snap->ready_orders = NULL;
    snap->waiting_orders = NULL;
    snap->scheduled_orders = NULL;
    snap->orders = NULL;
    snap->trace_events = NULL;
    snap->item_count = 0;
    snap->robot_count = 0;
    snap->ready_count = 0;
    snap->waiting_order_count = 0;
    snap->scheduled_order_count = 0;
    snap->order_count = 0;
    snap->trace_count = 0;
}
