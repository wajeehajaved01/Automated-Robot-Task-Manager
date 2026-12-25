#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static void make_abs_timeout_ms(struct timespec *ts, long timeout_ms) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += timeout_ms / 1000;
    ts->tv_nsec += (timeout_ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

static void sem_wait_retry(sem_t *sem) {
    while (sem_wait(sem) != 0) {
        if (errno != EINTR) break;
    }
}

static void sleep_brief_ms(long ms) {
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&req, NULL);
}

WsStatus ws_res_init(WsResourceMgr *rm, int pathway_cap, int packing_cap) {
    if (!rm) return WS_ERR_INVALID_ARG;
    if (pathway_cap <= 0) pathway_cap = 2;
    if (packing_cap <= 0) packing_cap = 2;

    for (int i = 0; i < WS_MAX_SHELF_LOCKS; i++) {
        pthread_mutex_init(&rm->shelf_mutexes[i], NULL);
    }
    pthread_mutex_init(&rm->pathway_mutex, NULL);
    pthread_mutex_init(&rm->packing_mutex, NULL);
    if (sem_init(&rm->pathway_slots, 0, (unsigned int)pathway_cap) != 0) {
        pthread_mutex_destroy(&rm->pathway_mutex);
        pthread_mutex_destroy(&rm->packing_mutex);
        return WS_ERR_NOMEM;
    }
    if (sem_init(&rm->packing_slots, 0, (unsigned int)packing_cap) != 0) {
        sem_destroy(&rm->pathway_slots);
        pthread_mutex_destroy(&rm->pathway_mutex);
        pthread_mutex_destroy(&rm->packing_mutex);
        return WS_ERR_NOMEM;
    }

    rm->pathway_capacity = pathway_cap;
    rm->packing_capacity = packing_cap;
    atomic_init(&rm->pathway_used, 0);
    atomic_init(&rm->packing_used, 0);
    atomic_init(&rm->pathway_waiters, 0);
    atomic_init(&rm->packing_waiters, 0);
    /* Default ON: Strict Canonical Lock Ordering (Deadlock Prevention) */
    atomic_init(&rm->prevent_deadlock, true);
    atomic_init(&rm->deadlock_detected, false);
    atomic_init(&rm->deadlock_events, 0);
    rm->cycle_chain[0] = '\0';
    rm->cycle_robot_count = 0;
    rm->cycle_item_count = 0;
    return WS_OK;
}

void ws_res_destroy(WsResourceMgr *rm) {
    if (!rm) return;
    sem_destroy(&rm->pathway_slots);
    sem_destroy(&rm->packing_slots);
    pthread_mutex_destroy(&rm->pathway_mutex);
    pthread_mutex_destroy(&rm->packing_mutex);
    for (int i = 0; i < WS_MAX_SHELF_LOCKS; i++) {
        pthread_mutex_destroy(&rm->shelf_mutexes[i]);
    }
}

int ws_res_shelf_index(const char *item_name) {
    if (!item_name) return 0;
    unsigned int h = 5381U;
    for (const unsigned char *p = (const unsigned char *)item_name; *p; p++) {
        unsigned char c = (*p >= 'A' && *p <= 'Z') ? (unsigned char)(*p + 32) : *p;
        h = ((h << 5) + h) + c;
    }
    return (int)(h % WS_MAX_SHELF_LOCKS);
}

WsStatus ws_res_acquire(WsResourceMgr *rm,
                        int robot_id,
                        int shelf_idx,
                        bool reverse_for_demo,
                        bool *out_shelf_locked) {
    if (!rm) return WS_ERR_INVALID_ARG;
    if (shelf_idx < 0 || shelf_idx >= WS_MAX_SHELF_LOCKS) shelf_idx = 0;
    if (out_shelf_locked) *out_shelf_locked = false;

    bool prevent = atomic_load(&rm->prevent_deadlock);
    if (prevent || !reverse_for_demo || (robot_id % 2 == 1)) {
        /* Safe strict total ordering: Shelf -> Pathway -> Packing */
        if (prevent) {
            pthread_mutex_lock(&rm->shelf_mutexes[shelf_idx]);
            if (out_shelf_locked) *out_shelf_locked = true;
        }
        sem_wait_retry(&rm->pathway_slots);
        pthread_mutex_lock(&rm->pathway_mutex);

        if (!prevent && reverse_for_demo) {
            sleep_brief_ms(40);
            struct timespec ts;
            make_abs_timeout_ms(&ts, 250);
            if (pthread_mutex_timedlock(&rm->packing_mutex, &ts) != 0) {
                atomic_store(&rm->deadlock_detected, true);
                atomic_fetch_add(&rm->deadlock_events, 1);
                pthread_mutex_unlock(&rm->pathway_mutex);
                sem_post(&rm->pathway_slots);
                return WS_ERR_DEADLOCK_DETECTED;
            }
            sem_wait_retry(&rm->packing_slots);
            return WS_OK;
        }

        sem_wait_retry(&rm->packing_slots);
        pthread_mutex_lock(&rm->packing_mutex);
        return WS_OK;
    } else {
        /* Unsafe circular-wait demo: Packing -> Pathway */
        sem_wait_retry(&rm->packing_slots);
        pthread_mutex_lock(&rm->packing_mutex);

        sleep_brief_ms(40);
        struct timespec ts;
        make_abs_timeout_ms(&ts, 250);
        if (pthread_mutex_timedlock(&rm->pathway_mutex, &ts) != 0) {
            atomic_store(&rm->deadlock_detected, true);
            atomic_fetch_add(&rm->deadlock_events, 1);
            pthread_mutex_unlock(&rm->packing_mutex);
            sem_post(&rm->packing_slots);
            return WS_ERR_DEADLOCK_DETECTED;
        }

        sem_wait_retry(&rm->pathway_slots);
        return WS_OK;
    }
}

void ws_res_release(WsResourceMgr *rm, int shelf_idx, bool shelf_locked) {
    if (!rm) return;
    if (shelf_idx < 0 || shelf_idx >= WS_MAX_SHELF_LOCKS) shelf_idx = 0;
    pthread_mutex_unlock(&rm->packing_mutex);
    sem_post(&rm->packing_slots);
    pthread_mutex_unlock(&rm->pathway_mutex);
    sem_post(&rm->pathway_slots);
    if (shelf_locked) {
        pthread_mutex_unlock(&rm->shelf_mutexes[shelf_idx]);
    }
}

/* ============================================================================
 * Wait-For Graph (WFG) DFS Cycle Detector
 *
 * Caller MUST hold wh->robot_mutex (or call when robot/item lock metadata is
 * synchronized under wh->robot_mutex).
 *
 * Directed edge: R_a -> R_b exists iff R_a is BLOCKED waiting on item_id X
 * currently held by R_b (R_a != R_b).
 *
 * Uses 3-color DFS (0=unvisited, 1=visiting/on-stack, 2=visited):
 *   - Acyclic waiting (holder is actively picking, waits on nothing) => false
 *   - True directed cycle (Circular Wait) => true + exact cycle chain string
 * ============================================================================ */
static void append_item_unique(int *arr, int *count, int max_count, int item_id) {
    if (item_id < 0) return;
    for (int i = 0; i < *count; i++) {
        if (arr[i] == item_id) return;
    }
    if (*count < max_count) {
        arr[(*count)++] = item_id;
    }
}

static void format_cycle_chain(const WsWarehouse *wh,
                               const int *cycle_indices,
                               int cycle_len,
                               char *out_chain,
                               size_t chain_sz) {
    if (!out_chain || chain_sz == 0) return;
    out_chain[0] = '\0';
    size_t off = 0;

    for (int i = 0; i < cycle_len; i++) {
        const WsRobot *r = &wh->robots[cycle_indices[i]];
        char held_buf[96];
        held_buf[0] = '\0';
        size_t hoff = 0;
        if (r->held_count == 0) {
            snprintf(held_buf, sizeof(held_buf), "none");
        } else {
            for (int h = 0; h < r->held_count; h++) {
                int wrote = snprintf(held_buf + hoff, sizeof(held_buf) - hoff,
                                     "%s%s", (h > 0) ? ", " : "", r->held_item_names[h]);
                if (wrote <= 0 || (size_t)wrote >= sizeof(held_buf) - hoff) break;
                hoff += (size_t)wrote;
            }
        }
        const char *waits = (r->waiting_item_name[0] != '\0') ? r->waiting_item_name : "?";
        int wrote = snprintf(out_chain + off, chain_sz - off,
                             "%sR%d (holds %s -> waits %s)",
                             (i > 0) ? " -> " : "",
                             r->id, held_buf, waits);
        if (wrote <= 0 || (size_t)wrote >= chain_sz - off) break;
        off += (size_t)wrote;
    }
}

bool ws_wfg_detect_cycle(WsWarehouse *wh,
                         int *out_cycle_robots,
                         int *out_cycle_robot_count,
                         int *out_cycle_items,
                         int *out_cycle_item_count,
                         char *out_chain,
                         size_t chain_sz) {
    if (!wh || wh->robot_count <= 0) return false;
    if (out_cycle_robot_count) *out_cycle_robot_count = 0;
    if (out_cycle_item_count) *out_cycle_item_count = 0;
    if (out_chain && chain_sz > 0) out_chain[0] = '\0';

    int n = wh->robot_count;
    if (n > WS_MAX_ROBOTS_TRACKED) n = WS_MAX_ROBOTS_TRACKED;

    /* wait_for[i] = index j of robot holding the item robot i waits on, or -1 */
    int wait_for[WS_MAX_ROBOTS_TRACKED];
    for (int i = 0; i < n; i++) {
        wait_for[i] = -1;
        int witem = wh->robots[i].waiting_item_id;
        if (witem >= 0 && witem < WS_MAX_ITEMS) {
            int holder_id = wh->item_locks[witem].holder_robot_id;
            if (holder_id >= 1 && holder_id <= n && holder_id != wh->robots[i].id) {
                wait_for[i] = holder_id - 1;
            }
        }
    }

    int color[WS_MAX_ROBOTS_TRACKED];
    int stack[WS_MAX_ROBOTS_TRACKED];
    int stack_pos[WS_MAX_ROBOTS_TRACKED];
    memset(color, 0, sizeof(color));
    for (int i = 0; i < n; i++) stack_pos[i] = -1;

    for (int start = 0; start < n; start++) {
        if (color[start] != 0) continue;

        int sp = 0;
        int cur = start;
        while (cur >= 0) {
            if (color[cur] == 0) {
                color[cur] = 1;
                stack_pos[cur] = sp;
                stack[sp++] = cur;
                cur = wait_for[cur];
                continue;
            }
            if (color[cur] == 1) {
                /* Cycle found: stack[stack_pos[cur] .. sp - 1] */
                int cstart = stack_pos[cur];
                int clen = sp - cstart;
                int cycle_indices[WS_MAX_ROBOTS_TRACKED];
                for (int k = 0; k < clen; k++) {
                    cycle_indices[k] = stack[cstart + k];
                }
                if (out_cycle_robots && out_cycle_robot_count) {
                    for (int k = 0; k < clen; k++) {
                        out_cycle_robots[k] = wh->robots[cycle_indices[k]].id;
                    }
                    *out_cycle_robot_count = clen;
                }
                if (out_cycle_items && out_cycle_item_count) {
                    for (int k = 0; k < clen; k++) {
                        const WsRobot *r = &wh->robots[cycle_indices[k]];
                        append_item_unique(out_cycle_items, out_cycle_item_count,
                                           WS_MAX_ITEMS, r->waiting_item_id);
                        for (int h = 0; h < r->held_count; h++) {
                            append_item_unique(out_cycle_items, out_cycle_item_count,
                                               WS_MAX_ITEMS, r->held_item_ids[h]);
                        }
                    }
                }
                format_cycle_chain(wh, cycle_indices, clen, out_chain, chain_sz);
                return true;
            }
            break;
        }
        for (int k = 0; k < sp; k++) {
            color[stack[k]] = 2;
            stack_pos[stack[k]] = -1;
        }
    }

    return false;
}
