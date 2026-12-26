#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

/* ============================================================================
 * Heap-Allocated Open-Addressing Hash Table (FNV-1a, case-insensitive)
 * Provides O(1) average-time lookup from item name -> wh->inventory[] index
 * ============================================================================ */

static uint32_t fnv1a_lower(const char *s) {
    uint32_t h = 2166136261U;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = (unsigned char)tolower(*p);
        h ^= (uint32_t)c;
        h *= 16777619U;
    }
    return h;
}

static bool item_hash_init_locked(WsWarehouse *wh, int cap) {
    int p = 32;
    while (p < cap) p <<= 1;
    WsItemHashSlot *tbl = (WsItemHashSlot *)malloc((size_t)p * sizeof(WsItemHashSlot));
    if (!tbl) return false;
    for (int i = 0; i < p; i++) {
        tbl[i].item_idx = -1;
        tbl[i].hash = 0;
    }
    free(wh->item_index);
    wh->item_index = tbl;
    wh->item_index_cap = p;
    wh->item_index_used = 0;
    return true;
}

static void item_hash_insert_raw_locked(WsWarehouse *wh, const char *name, int item_idx) {
    if (!wh->item_index || wh->item_index_cap <= 0) return;
    uint32_t h = fnv1a_lower(name);
    int mask = wh->item_index_cap - 1;
    int pos = (int)(h & (uint32_t)mask);
    int first_tomb = -1;

    for (int probe = 0; probe < wh->item_index_cap; probe++) {
        WsItemHashSlot *slot = &wh->item_index[pos];
        if (slot->item_idx == -1) {
            int target = (first_tomb >= 0) ? first_tomb : pos;
            wh->item_index[target].item_idx = item_idx;
            wh->item_index[target].hash = h;
            if (first_tomb < 0) wh->item_index_used++;
            return;
        }
        if (slot->item_idx == -2 && first_tomb < 0) {
            first_tomb = pos;
        } else if (slot->item_idx >= 0 && slot->hash == h &&
                   strcasecmp(wh->inventory[slot->item_idx].name, name) == 0) {
            slot->item_idx = item_idx;
            return;
        }
        pos = (pos + 1) & mask;
    }
}

static void item_hash_rebuild_locked(WsWarehouse *wh, int min_cap) {
    int needed = wh->item_count * 2 + 8;
    if (needed < min_cap) needed = min_cap;
    if (!item_hash_init_locked(wh, needed)) return;
    for (int i = 0; i < wh->item_count; i++) {
        item_hash_insert_raw_locked(wh, wh->inventory[i].name, i);
    }
}

static void item_hash_ensure_capacity_locked(WsWarehouse *wh) {
    if (!wh->item_index || wh->item_index_cap <= 0) {
        item_hash_rebuild_locked(wh, 32);
        return;
    }
    /* Rehash when load factor (including tombstones) exceeds 65% */
    if ((wh->item_index_used + 1) * 20 >= wh->item_index_cap * 13) {
        item_hash_rebuild_locked(wh, wh->item_index_cap * 2);
    }
}

static void ensure_parent_dir(const char *filepath) {
    if (!filepath || filepath[0] == '\0') return;
    char dir[WS_MAX_PATH_LEN];
    snprintf(dir, sizeof(dir), "%s", filepath);
    for (char *p = dir; *p; p++) {
        if (*p == '/' || *p == '\\') {
            if (p == dir) continue;
#ifdef _WIN32
            if ((p - dir) == 2 && dir[1] == ':') continue;
#endif
            char saved = *p;
            *p = '\0';
#ifdef _WIN32
            _mkdir(dir);
#else
            mkdir(dir, 0755);
#endif
            *p = saved;
        }
    }
}

static void trim_newline_and_spaces(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       isspace((unsigned char)s[len - 1]))) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start])) {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, strlen(s + start) + 1);
    }
}

uint64_t waresync_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

const char *waresync_algo_to_str(WsSchedAlgo algo) {
    switch (algo) {
        case WS_ALGO_FCFS:     return "FCFS";
        case WS_ALGO_SJF:      return "SJF";
        case WS_ALGO_PRIORITY: return "PRIORITY";
        case WS_ALGO_RR:       return "RR";
        default:               return "UNKNOWN";
    }
}

bool waresync_str_to_algo(const char *str, WsSchedAlgo *out_algo) {
    if (!str || !out_algo) return false;
    if (strcasecmp(str, "FCFS") == 0) {
        *out_algo = WS_ALGO_FCFS;
        return true;
    }
    if (strcasecmp(str, "SJF") == 0) {
        *out_algo = WS_ALGO_SJF;
        return true;
    }
    if (strcasecmp(str, "PRIORITY") == 0 || strcasecmp(str, "PRIO") == 0) {
        *out_algo = WS_ALGO_PRIORITY;
        return true;
    }
    if (strcasecmp(str, "RR") == 0 || strcasecmp(str, "ROUND_ROBIN") == 0) {
        *out_algo = WS_ALGO_RR;
        return true;
    }
    return false;
}

const char *waresync_robot_state_to_str(WsRobotState state) {
    switch (state) {
        case WS_ROBOT_IDLE:             return "IDLE";
        case WS_ROBOT_MOVING_TO_SHELF:  return "ACQUIRING LOCK";
        case WS_ROBOT_PICKING:          return "PICKING";
        case WS_ROBOT_WAITING_RESOURCE: return "BLOCKED";
        case WS_ROBOT_PACKING:          return "PACKAGING";
        case WS_ROBOT_DELIVERING:       return "PACKAGING";
        case WS_ROBOT_PREEMPTED:        return "IDLE";
        case WS_ROBOT_STOPPED:          return "IDLE";
        case WS_ROBOT_DEADLOCKED:       return "DEADLOCKED";
        case WS_ROBOT_FAILED:           return "FAILED";
        default:                        return "UNKNOWN";
    }
}

const char *waresync_order_state_to_str(WsOrderState state) {
    switch (state) {
        case WS_ORDER_PENDING:         return "PENDING";
        case WS_ORDER_IN_PROGRESS:     return "IN_PROGRESS";
        case WS_ORDER_COMPLETED:       return "COMPLETED";
        case WS_ORDER_FAILED_STOCK:    return "INSUFFICIENT_STOCK";
        case WS_ORDER_FAILED_DEADLOCK: return "DEADLOCK_ABORT";
        case WS_ORDER_SCHEDULED:       return "SCHEDULED";
        default:                       return "UNKNOWN";
    }
}

const char *waresync_proc_state_to_str(WsProcState state) {
    switch (state) {
        case WS_PROC_NEW:        return "NEW";
        case WS_PROC_READY:      return "READY";
        case WS_PROC_RUNNING:    return "RUNNING";
        case WS_PROC_WAITING:    return "WAITING";
        case WS_PROC_TERMINATED: return "TERMINATED";
        default:                 return "UNKNOWN";
    }
}

const char *waresync_status_to_str(WsStatus status) {
    switch (status) {
        case WS_OK:                     return "OK";
        case WS_ERR_INVALID_ARG:        return "Invalid argument";
        case WS_ERR_NOMEM:              return "Out of memory";
        case WS_ERR_IO:                 return "File I/O error";
        case WS_ERR_PARSE:              return "File parse error";
        case WS_ERR_NOT_FOUND:          return "Item or robot not found";
        case WS_ERR_DUPLICATE:          return "Duplicate item";
        case WS_ERR_INSUFFICIENT_STOCK: return "INSUFFICIENT_STOCK";
        case WS_ERR_QUEUE_FULL:         return "Order queue full";
        case WS_ERR_ALREADY_RUNNING:    return "Simulation already running";
        case WS_ERR_NOT_RUNNING:        return "Simulation not running";
        case WS_ERR_DEADLOCK_DETECTED:  return "Deadlock detected";
        case WS_ERR_IPC:                return "IPC error";
        case WS_ERR_LOCKED_STOCK:       return "New total cannot be less than currently locked/reserved quantity";
        case WS_ERR_CONFIG_LOCKED:      return "Deadlock Prevention mode can only be changed while Stopped/Reset";
        default:                        return "Unknown error";
    }
}

/* Sanitize single-line # LOG field: replace '|', '\r', '\n' in one O(L) pass */
static void sanitize_log_text(char *s) {
    if (!s) return;
    for (; *s; s++) {
        if (*s == '|' || *s == '\n' || *s == '\r') {
            *s = (*s == '|') ? '/' : ' ';
        }
    }
}

/* O(1) push into heap-allocated power-of-2 ring buffer (caller holds trace_mutex) */
static WsTraceEvent *trace_ring_push_locked(WsWarehouse *wh,
                                            uint64_t seq,
                                            double sim_time_sec,
                                            const char *category,
                                            const char *msg) {
    if (!wh->trace_log || wh->trace_cap <= 0) return NULL;
    WsTraceEvent *ev = &wh->trace_log[wh->trace_head];
    ev->seq = seq;
    ev->sim_time_sec = sim_time_sec;
    snprintf(ev->category, sizeof(ev->category), "%.*s", (int)sizeof(ev->category) - 1, category);
    snprintf(ev->message, sizeof(ev->message), "%.*s", (int)sizeof(ev->message) - 1, msg);
    sanitize_log_text(ev->category);
    sanitize_log_text(ev->message);

    wh->trace_head = (wh->trace_head + 1) & (wh->trace_cap - 1);
    if (wh->trace_count < wh->trace_cap) {
        wh->trace_count++;
    }
    if (seq > wh->trace_next_seq) {
        wh->trace_next_seq = seq;
    }
    return ev;
}

/* O(1) append-only durable write of a single # LOG line (caller holds file_mutex) */
static void append_trace_line_fast_locked(const WsWarehouse *wh, const WsTraceEvent *ev) {
    if (!wh->auto_save || wh->filepath[0] == '\0' || !ev) return;
    FILE *fp = fopen(wh->filepath, "a");
    if (!fp) return;
    fprintf(fp, "# LOG %llu|%.2f|%s|%s\n",
            (unsigned long long)ev->seq, ev->sim_time_sec, ev->category, ev->message);
    fclose(fp);
}

void ws_trace_log(WsWarehouse *wh, const char *category, const char *fmt, ...) {
    if (!wh || !category || !fmt) return;

    char msg[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    double sim_t = 0.0;
    pthread_mutex_lock(&wh->sim_mutex);
    sim_t = wh->sim_time_sec;
    pthread_mutex_unlock(&wh->sim_mutex);

    WsTraceEvent ev_copy;
    bool have_ev = false;
    pthread_mutex_lock(&wh->trace_mutex);
    uint64_t next_seq = wh->trace_next_seq + 1;
    WsTraceEvent *ev = trace_ring_push_locked(wh, next_seq, sim_t, category, msg);
    if (ev) {
        ev_copy = *ev;
        have_ev = true;
    }
    pthread_mutex_unlock(&wh->trace_mutex);

    /* Fast O(1) append into THIS warehouse's .txt file (skip FILE_SYNC to avoid noise) */
    if (have_ev && strcmp(category, "FILE_SYNC") != 0) {
        pthread_mutex_lock(&wh->file_mutex);
        append_trace_line_fast_locked(wh, &ev_copy);
        pthread_mutex_unlock(&wh->file_mutex);
    }
}

static double default_robot_pick_rate(int idx) {
    /* Varied realistic base pick rates (unit/s at 1.0x speed) */
    static const double rates[] = { 2.5, 3.0, 2.0, 3.5, 2.8, 2.2 };
    return rates[idx % (int)(sizeof(rates) / sizeof(rates[0]))];
}

WsWarehouse *waresync_create(const char *name,
                             int robot_count,
                             const WsSchedAlgo *robot_algos,
                             int pathway_cap,
                             int packing_cap) {
    if (!name || name[0] == '\0' || robot_count <= 0) {
        return NULL;
    }
    if (robot_count > WS_MAX_ROBOTS_TRACKED) {
        robot_count = WS_MAX_ROBOTS_TRACKED;
    }

    WsWarehouse *wh = (WsWarehouse *)calloc(1, sizeof(WsWarehouse));
    if (!wh) return NULL;

    snprintf(wh->name, WS_MAX_NAME_LEN, "%s", name);
    wh->robot_count = robot_count;
    wh->robots = (WsRobot *)calloc((size_t)robot_count, sizeof(WsRobot));
    if (!wh->robots) {
        free(wh);
        return NULL;
    }

    for (int i = 0; i < robot_count; i++) {
        wh->robots[i].id = i + 1;
        wh->robots[i].algo = robot_algos ? robot_algos[i] : WS_ALGO_FCFS;
        wh->robots[i].state = WS_ROBOT_IDLE;
        wh->robots[i].base_pick_rate = default_robot_pick_rate(i);
        wh->robots[i].current_order_id = -1;
        wh->robots[i].waiting_item_id = -1;
        wh->robots[i].target_item_id = -1;
        atomic_init(&wh->robots[i].abort_for_recovery, false);
        wh->robots[i].system_ptr = wh;
    }

    wh->item_capacity = 32;
    wh->inventory = (WsItem *)calloc((size_t)wh->item_capacity, sizeof(WsItem));
    wh->order_capacity = 128;
    wh->orders = (WsOrder *)calloc((size_t)wh->order_capacity, sizeof(WsOrder));
    wh->waiting_capacity = WS_MAX_WAITING_ORDERS;
    wh->waiting_orders = (WsOrder *)calloc((size_t)wh->waiting_capacity, sizeof(WsOrder));
    wh->scheduled_capacity = WS_MAX_SCHEDULED_ORDERS;
    wh->scheduled_orders = (WsOrder *)calloc((size_t)wh->scheduled_capacity, sizeof(WsOrder));
    wh->trace_cap = WS_MAX_TRACE_LOG;
    wh->trace_log = (WsTraceEvent *)calloc((size_t)wh->trace_cap, sizeof(WsTraceEvent));
    if (!wh->inventory || !wh->orders || !wh->waiting_orders || !wh->scheduled_orders ||
        !wh->trace_log || !item_hash_init_locked(wh, 32)) {
        free(wh->trace_log);
        free(wh->item_index);
        free(wh->inventory);
        free(wh->orders);
        free(wh->waiting_orders);
        free(wh->scheduled_orders);
        free(wh->robots);
        free(wh);
        return NULL;
    }

    for (int i = 0; i < WS_MAX_ITEMS; i++) {
        wh->item_locks[i].active = false;
        wh->item_locks[i].item_id = i;
        wh->item_locks[i].holder_robot_id = -1;
        wh->item_locks[i].holder_order_id = -1;
        wh->item_locks[i].turn_order_id = -1;
        wh->item_locks[i].turn_expires_sim_sec = 0.0;
        wh->item_locks[i].waiter_count = 0;
        pthread_mutex_init(&wh->item_locks[i].mutex, NULL);
    }

    wh->next_order_id = 1;
    wh->next_item_id = 0;
    wh->filepath[0] = '\0';
    wh->auto_save = false;
    wh->save_count = 0;
    wh->rr_quantum_ms = WS_DEFAULT_QUANTUM_MS;
    wh->global_algo = robot_algos ? robot_algos[0] : WS_ALGO_FCFS;
    wh->use_global_algo = false;
    wh->sim_speed = 1.0;
    wh->sim_time_sec = 0.0;
    wh->paused = false;
    wh->deadlock_halted = false;
    wh->unsafe_lock_gap_ms = 65;
    wh->rng_state = (unsigned int)(waresync_now_ms() ^ 0x9E3779B9U);
    if (wh->rng_state == 0) wh->rng_state = 123456789U;

    if (ws_queue_init(&wh->queue, WS_DEFAULT_QUEUE_CAP) != WS_OK) {
        for (int i = 0; i < WS_MAX_ITEMS; i++) {
            pthread_mutex_destroy(&wh->item_locks[i].mutex);
        }
        free(wh->trace_log);
        free(wh->item_index);
        free(wh->inventory);
        free(wh->orders);
        free(wh->waiting_orders);
        free(wh->scheduled_orders);
        free(wh->robots);
        free(wh);
        return NULL;
    }

    if (ws_res_init(&wh->resources, pathway_cap, packing_cap) != WS_OK) {
        ws_queue_destroy(&wh->queue);
        for (int i = 0; i < WS_MAX_ITEMS; i++) {
            pthread_mutex_destroy(&wh->item_locks[i].mutex);
        }
        free(wh->trace_log);
        free(wh->item_index);
        free(wh->inventory);
        free(wh->orders);
        free(wh->waiting_orders);
        free(wh->scheduled_orders);
        free(wh->robots);
        free(wh);
        return NULL;
    }

    pthread_mutex_init(&wh->file_mutex, NULL);
    pthread_mutex_init(&wh->inventory_mutex, NULL);
    pthread_mutex_init(&wh->robot_mutex, NULL);
    pthread_mutex_init(&wh->orders_mutex, NULL);
    pthread_mutex_init(&wh->scheduled_mutex, NULL);
    pthread_mutex_init(&wh->trace_mutex, NULL);
    pthread_mutex_init(&wh->metrics_mutex, NULL);
    pthread_mutex_init(&wh->sim_mutex, NULL);
    pthread_cond_init(&wh->sim_cv, NULL);
    pthread_cond_init(&wh->lock_cv, NULL);

    return wh;
}

void waresync_destroy(WsWarehouse *wh) {
    if (!wh) return;
    if (wh->running) {
        waresync_stop(wh);
    }

    ws_res_destroy(&wh->resources);
    ws_queue_destroy(&wh->queue);

    for (int i = 0; i < WS_MAX_ITEMS; i++) {
        pthread_mutex_destroy(&wh->item_locks[i].mutex);
    }

    pthread_mutex_destroy(&wh->file_mutex);
    pthread_mutex_destroy(&wh->inventory_mutex);
    pthread_mutex_destroy(&wh->robot_mutex);
    pthread_mutex_destroy(&wh->orders_mutex);
    pthread_mutex_destroy(&wh->scheduled_mutex);
    pthread_mutex_destroy(&wh->trace_mutex);
    pthread_mutex_destroy(&wh->metrics_mutex);
    pthread_mutex_destroy(&wh->sim_mutex);
    pthread_cond_destroy(&wh->sim_cv);
    pthread_cond_destroy(&wh->lock_cv);

    free(wh->trace_log);
    free(wh->item_index);
    free(wh->inventory);
    free(wh->orders);
    free(wh->waiting_orders);
    free(wh->scheduled_orders);
    free(wh->robots);
    free(wh);
}

int ws_find_item_idx_locked(const WsWarehouse *wh, const char *name) {
    if (!wh || !name) return -1;
    if (wh->item_index && wh->item_index_cap > 0) {
        uint32_t h = fnv1a_lower(name);
        int mask = wh->item_index_cap - 1;
        int pos = (int)(h & (uint32_t)mask);
        for (int probe = 0; probe < wh->item_index_cap; probe++) {
            const WsItemHashSlot *slot = &wh->item_index[pos];
            if (slot->item_idx == -1) return -1;
            if (slot->item_idx >= 0 && slot->hash == h &&
                strcasecmp(wh->inventory[slot->item_idx].name, name) == 0) {
                return slot->item_idx;
            }
            pos = (pos + 1) & mask;
        }
        return -1;
    }
    for (int i = 0; i < wh->item_count; i++) {
        if (strcasecmp(wh->inventory[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

int ws_find_item_idx_by_id_locked(const WsWarehouse *wh, int item_id) {
    for (int i = 0; i < wh->item_count; i++) {
        if (wh->inventory[i].id == item_id) {
            return i;
        }
    }
    return -1;
}

static void sync_initial_snapshot_locked(WsWarehouse *wh) {
    if (wh->running) return;
    wh->initial_item_count = (wh->item_count <= WS_MAX_ITEMS) ? wh->item_count : WS_MAX_ITEMS;
    for (int i = 0; i < wh->initial_item_count; i++) {
        wh->initial_inventory[i] = wh->inventory[i];
        wh->initial_inventory[i].reserved_qty = 0.0;
        wh->initial_inventory[i].available_qty = wh->initial_inventory[i].total_qty;
        wh->initial_inventory[i].quantity_kg = wh->initial_inventory[i].total_qty;
        wh->initial_inventory[i].lock_holder_robot_id = -1;
        wh->initial_inventory[i].turn_order_id = -1;
        wh->initial_inventory[i].waiting_count = 0;
        wh->initial_inventory[i].queued_waiter_count = 0;
        wh->initial_inventory[i].in_deadlock_cycle = false;
    }
}

WsStatus waresync_admin_add_item(WsWarehouse *wh,
                                 const char *item_name,
                                 const char *unit,
                                 double quantity,
                                 double low_stock_threshold) {
    if (!wh || !item_name || item_name[0] == '\0' ||
        !isfinite(quantity) || quantity < 0.0) {
        return WS_ERR_INVALID_ARG;
    }
    if (!isfinite(low_stock_threshold) || low_stock_threshold < 0.0) {
        low_stock_threshold = WS_DEFAULT_THRESHOLD;
    }

    char clean_name[WS_MAX_NAME_LEN];
    snprintf(clean_name, sizeof(clean_name), "%s", item_name);
    trim_newline_and_spaces(clean_name);
    if (clean_name[0] == '\0') {
        return WS_ERR_INVALID_ARG;
    }

    char clean_unit[WS_MAX_UNIT_LEN];
    if (unit && unit[0] != '\0') {
        snprintf(clean_unit, sizeof(clean_unit), "%s", unit);
        trim_newline_and_spaces(clean_unit);
        if (clean_unit[0] == '\0') snprintf(clean_unit, sizeof(clean_unit), "kg");
    } else {
        snprintf(clean_unit, sizeof(clean_unit), "kg");
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    if (ws_find_item_idx_locked(wh, clean_name) >= 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_DUPLICATE;
    }
    if (wh->next_item_id >= WS_MAX_ITEMS) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_QUEUE_FULL;
    }

    if (wh->item_count >= wh->item_capacity) {
        int new_cap = wh->item_capacity * 2;
        if (new_cap > WS_MAX_ITEMS) new_cap = WS_MAX_ITEMS;
        WsItem *resized = (WsItem *)realloc(wh->inventory, (size_t)new_cap * sizeof(WsItem));
        if (!resized) {
            pthread_mutex_unlock(&wh->inventory_mutex);
            return WS_ERR_NOMEM;
        }
        wh->inventory = resized;
        wh->item_capacity = new_cap;
    }

    int id = wh->next_item_id++;
    int new_idx = wh->item_count++;
    WsItem *slot = &wh->inventory[new_idx];
    memset(slot, 0, sizeof(*slot));
    slot->id = id;
    snprintf(slot->name, WS_MAX_NAME_LEN, "%s", clean_name);
    snprintf(slot->unit, WS_MAX_UNIT_LEN, "%s", clean_unit);
    slot->total_qty = quantity;
    slot->reserved_qty = 0.0;
    slot->available_qty = quantity;
    slot->quantity_kg = quantity;
    slot->low_stock_threshold = low_stock_threshold;
    slot->lock_holder_robot_id = -1;
    slot->turn_order_id = -1;
    slot->queued_waiter_count = 0;

    item_hash_ensure_capacity_locked(wh);
    item_hash_insert_raw_locked(wh, clean_name, new_idx);

    wh->item_locks[id].active = true;
    wh->item_locks[id].item_id = id;
    wh->item_locks[id].holder_robot_id = -1;
    wh->item_locks[id].holder_order_id = -1;
    wh->item_locks[id].turn_order_id = -1;
    wh->item_locks[id].turn_expires_sim_sec = 0.0;
    wh->item_locks[id].waiter_count = 0;

    sync_initial_snapshot_locked(wh);
    pthread_mutex_unlock(&wh->inventory_mutex);

    ws_trace_log(wh, "ADMIN_UPDATE", "Added item '%s' (%.2f %s, low threshold %.1f)",
                 clean_name, quantity, clean_unit, low_stock_threshold);
    ws_warehouse_persist_if_linked(wh, "admin_add");
    return WS_OK;
}

WsStatus waresync_add_item(WsWarehouse *wh, const char *item_name, double quantity_kg) {
    return waresync_admin_add_item(wh, item_name, "kg", quantity_kg, WS_DEFAULT_THRESHOLD);
}

WsStatus waresync_admin_update_item(WsWarehouse *wh,
                                    const char *item_name,
                                    double new_total_or_delta,
                                    bool is_delta,
                                    double low_stock_threshold,
                                    bool update_threshold) {
    if (!wh || !item_name || !isfinite(new_total_or_delta)) {
        return WS_ERR_INVALID_ARG;
    }
    if (!is_delta && new_total_or_delta < 0.0) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }

    WsItem *item = &wh->inventory[idx];
    double old_total = item->total_qty;
    double new_total = is_delta ? (old_total + new_total_or_delta) : new_total_or_delta;

    /* Concurrency guardrail: strictly forbid setting newTotal < currentlyLockedQty */
    if (!isfinite(new_total) || new_total < 0.0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_INVALID_ARG;
    }
    if (new_total + 1e-9 < item->reserved_qty) {
        double locked_q = item->reserved_qty;
        char unit_copy[WS_MAX_UNIT_LEN];
        snprintf(unit_copy, sizeof(unit_copy), "%s", item->unit);
        pthread_mutex_unlock(&wh->inventory_mutex);
        ws_trace_log(wh, "ADMIN_UPDATE",
                     "REJECTED update on '%s': new total %.2f %s < locked %.2f %s",
                     item_name, new_total, unit_copy, locked_q, unit_copy);
        return WS_ERR_LOCKED_STOCK;
    }

    item->total_qty = new_total;
    item->available_qty = item->total_qty - item->reserved_qty;
    if (item->available_qty < 0.0) item->available_qty = 0.0;
    item->quantity_kg = item->available_qty;
    if (update_threshold && isfinite(low_stock_threshold) && low_stock_threshold >= 0.0) {
        item->low_stock_threshold = low_stock_threshold;
    }

    char unit_copy[WS_MAX_UNIT_LEN];
    double avail_copy = item->available_qty;
    snprintf(unit_copy, sizeof(unit_copy), "%s", item->unit);
    sync_initial_snapshot_locked(wh);
    pthread_mutex_unlock(&wh->inventory_mutex);

    if (new_total > old_total + 1e-9) {
        ws_trace_log(wh, "ADMIN_RESTOCK",
                     "Restocked '%s': %.2f -> %.2f %s (+%.2f %s, avail %.2f)",
                     item_name, old_total, new_total, unit_copy,
                     new_total - old_total, unit_copy, avail_copy);
    } else {
        ws_trace_log(wh, "ADMIN_UPDATE",
                     "Updated '%s': %.2f -> %.2f %s (avail %.2f)",
                     item_name, old_total, new_total, unit_copy, avail_copy);
    }
    ws_warehouse_persist_if_linked(wh, "admin_update");
    return WS_OK;
}

WsStatus waresync_update_item(WsWarehouse *wh, const char *item_name, double new_quantity_kg) {
    return waresync_admin_update_item(wh, item_name, new_quantity_kg, false, 0.0, false);
}

WsStatus waresync_remove_item(WsWarehouse *wh, const char *item_name) {
    if (!wh || !item_name) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    if (wh->inventory[idx].reserved_qty > 1e-9 ||
        wh->inventory[idx].lock_holder_robot_id > 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_LOCKED_STOCK;
    }
    int id = wh->inventory[idx].id;
    wh->item_locks[id].active = false;
    wh->item_locks[id].holder_robot_id = -1;
    wh->item_locks[id].holder_order_id = -1;
    wh->item_locks[id].turn_order_id = -1;
    wh->item_locks[id].waiter_count = 0;
    for (int i = idx; i < wh->item_count - 1; i++) {
        wh->inventory[i] = wh->inventory[i + 1];
    }
    wh->item_count--;
    item_hash_rebuild_locked(wh, 32);
    sync_initial_snapshot_locked(wh);
    pthread_mutex_unlock(&wh->inventory_mutex);
    ws_trace_log(wh, "ADMIN_UPDATE", "Removed item '%s'", item_name);
    ws_warehouse_persist_if_linked(wh, "admin_remove");
    return WS_OK;
}

WsStatus waresync_get_item_qty(WsWarehouse *wh, const char *item_name, double *out_qty) {
    if (!wh || !item_name || !out_qty) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    *out_qty = wh->inventory[idx].available_qty;
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus waresync_get_item_state(WsWarehouse *wh, const char *item_name, WsItem *out_item) {
    if (!wh || !item_name || !out_item) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    *out_item = wh->inventory[idx];
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus ws_inventory_reserve(WsWarehouse *wh, const char *item_name, double qty_kg) {
    if (!wh || !item_name || !isfinite(qty_kg) || qty_kg <= 0.0) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = ws_find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    WsItem *item = &wh->inventory[idx];
    if (item->available_qty + 1e-9 < qty_kg) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_INSUFFICIENT_STOCK;
    }
    item->reserved_qty += qty_kg;
    item->available_qty = item->total_qty - item->reserved_qty;
    if (item->available_qty < 0.0) item->available_qty = 0.0;
    item->quantity_kg = item->available_qty;
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus waresync_build_warehouse_path(const char *name, char *out_path, size_t out_sz) {
    if (!name || name[0] == '\0' || !out_path || out_sz < 16) {
        return WS_ERR_INVALID_ARG;
    }
    char slug[WS_MAX_NAME_LEN];
    size_t j = 0;
    bool prev_us = false;
    for (size_t i = 0; name[i] != '\0' && j < sizeof(slug) - 1; i++) {
        unsigned char c = (unsigned char)name[i];
        if (isalnum(c)) {
            slug[j++] = (char)tolower(c);
            prev_us = false;
        } else if (!prev_us && j > 0) {
            slug[j++] = '_';
            prev_us = true;
        }
    }
    while (j > 0 && slug[j - 1] == '_') j--;
    slug[j] = '\0';
    if (j == 0) snprintf(slug, sizeof(slug), "warehouse");

    int wrote = snprintf(out_path, out_sz, "data/%s.txt", slug);
    if (wrote <= 0 || (size_t)wrote >= out_sz) return WS_ERR_INVALID_ARG;
    return WS_OK;
}

WsStatus waresync_set_filepath(WsWarehouse *wh, const char *filepath, bool auto_save) {
    if (!wh || !filepath || filepath[0] == '\0') return WS_ERR_INVALID_ARG;
    pthread_mutex_lock(&wh->file_mutex);
    snprintf(wh->filepath, WS_MAX_PATH_LEN, "%s", filepath);
    wh->auto_save = auto_save;
    pthread_mutex_unlock(&wh->file_mutex);
    return WS_OK;
}

const char *waresync_get_filepath(const WsWarehouse *wh) {
    if (!wh) return "";
    return wh->filepath;
}

static WsStatus atomic_save_locked(WsWarehouse *wh, const char *filepath) {
    ensure_parent_dir(filepath);

    char tmp_path[WS_MAX_PATH_LEN + 16];
    int tw = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", filepath);
    if (tw <= 0 || (size_t)tw >= sizeof(tmp_path)) {
        return WS_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(tmp_path, "w");
    if (!fp) return WS_ERR_IO;

    /* 64 KiB stream buffer for fast single-syscall compacted write of items + logs */
    char io_buf[65536];
    setvbuf(fp, io_buf, _IOFBF, sizeof(io_buf));

    bool prevent_dl = atomic_load(&wh->resources.prevent_deadlock);
    int quantum_ms = wh->rr_quantum_ms;

    pthread_mutex_lock(&wh->robot_mutex);
    fprintf(fp, "%s\n", wh->name);
    fprintf(fp, "%d\n", wh->robot_count);
    for (int i = 0; i < wh->robot_count; i++) {
        fprintf(fp, "%s%s",
                waresync_algo_to_str(wh->robots[i].algo),
                (i + 1 < wh->robot_count) ? " " : "\n");
    }
    fprintf(fp, "# WARESYNC_META prevent_deadlock=%d global_algo=%s use_global=%d rr_quantum_ms=%d pathway_cap=%d packing_cap=%d\n",
            prevent_dl ? 1 : 0,
            waresync_algo_to_str(wh->global_algo),
            wh->use_global_algo ? 1 : 0,
            quantum_ms,
            wh->resources.pathway_capacity,
            wh->resources.packing_capacity);
    pthread_mutex_unlock(&wh->robot_mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    for (int i = 0; i < wh->item_count; i++) {
        const WsItem *it = &wh->inventory[i];
        fprintf(fp, "# ITEM_META %s|%s|%.2f\n",
                it->name,
                it->unit[0] ? it->unit : "kg",
                it->low_stock_threshold);
        fprintf(fp, "%s %.2f\n", it->name, it->total_qty);
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    /* Compacted chronological Activity Log belonging strictly to this warehouse */
    pthread_mutex_lock(&wh->trace_mutex);
    if (wh->trace_log && wh->trace_count > 0 && wh->trace_cap > 0) {
        int mask = wh->trace_cap - 1;
        int start = (wh->trace_count == wh->trace_cap) ? wh->trace_head : 0;
        for (int i = 0; i < wh->trace_count; i++) {
            const WsTraceEvent *ev = &wh->trace_log[(start + i) & mask];
            fprintf(fp, "# LOG %llu|%.2f|%s|%s\n",
                    (unsigned long long)ev->seq, ev->sim_time_sec, ev->category, ev->message);
        }
    }
    pthread_mutex_unlock(&wh->trace_mutex);

    if (fflush(fp) != 0) {
        fclose(fp);
        remove(tmp_path);
        return WS_ERR_IO;
    }
#ifdef _WIN32
    _commit(_fileno(fp));
#else
    fsync(fileno(fp));
#endif
    if (fclose(fp) != 0) {
        remove(tmp_path);
        return WS_ERR_IO;
    }

#ifdef _WIN32
    if (!MoveFileExA(tmp_path, filepath, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        remove(tmp_path);
        return WS_ERR_IO;
    }
#else
    if (rename(tmp_path, filepath) != 0) {
        remove(tmp_path);
        return WS_ERR_IO;
    }
#endif

    wh->save_count++;
    return WS_OK;
}

WsStatus waresync_save_file(WsWarehouse *wh, const char *filepath) {
    if (!wh || !filepath || filepath[0] == '\0') {
        return WS_ERR_INVALID_ARG;
    }
    pthread_mutex_lock(&wh->file_mutex);
    WsStatus st = atomic_save_locked(wh, filepath);
    if (st == WS_OK) {
        snprintf(wh->filepath, WS_MAX_PATH_LEN, "%s", filepath);
    }
    pthread_mutex_unlock(&wh->file_mutex);
    if (st == WS_OK) {
        ws_trace_log(wh, "FILE_SYNC", "Saved warehouse to '%s' (write #%llu)",
                     filepath, (unsigned long long)wh->save_count);
    }
    return st;
}

WsStatus waresync_persist(WsWarehouse *wh) {
    if (!wh) return WS_ERR_INVALID_ARG;
    pthread_mutex_lock(&wh->file_mutex);
    if (wh->filepath[0] == '\0') {
        pthread_mutex_unlock(&wh->file_mutex);
        return WS_ERR_NOT_FOUND;
    }
    char path_copy[WS_MAX_PATH_LEN];
    snprintf(path_copy, sizeof(path_copy), "%s", wh->filepath);
    WsStatus st = atomic_save_locked(wh, path_copy);
    uint64_t sc = wh->save_count;
    pthread_mutex_unlock(&wh->file_mutex);
    if (st == WS_OK) {
        ws_trace_log(wh, "FILE_SYNC", "Synced '%s' (save #%llu)",
                     path_copy, (unsigned long long)sc);
    }
    return st;
}

WsStatus ws_warehouse_persist_if_linked(WsWarehouse *wh, const char *reason) {
    if (!wh) return WS_ERR_INVALID_ARG;
    pthread_mutex_lock(&wh->file_mutex);
    if (!wh->auto_save || wh->filepath[0] == '\0') {
        pthread_mutex_unlock(&wh->file_mutex);
        return WS_OK;
    }
    char path_copy[WS_MAX_PATH_LEN];
    snprintf(path_copy, sizeof(path_copy), "%s", wh->filepath);
    WsStatus st = atomic_save_locked(wh, path_copy);
    uint64_t sc = wh->save_count;
    pthread_mutex_unlock(&wh->file_mutex);

    if (st == WS_OK) {
        ws_trace_log(wh, "FILE_SYNC", "Auto-saved '%s' (%s, #%llu)",
                     path_copy, reason ? reason : "update", (unsigned long long)sc);
    }
    return st;
}

WsStatus waresync_create_and_save(const char *name,
                                  int robot_count,
                                  const WsSchedAlgo *robot_algos,
                                  int pathway_cap,
                                  int packing_cap,
                                  const char *filepath,
                                  WsWarehouse **out_wh) {
    if (!name || !out_wh) return WS_ERR_INVALID_ARG;
    *out_wh = NULL;

    char resolved_path[WS_MAX_PATH_LEN];
    if (filepath && filepath[0] != '\0') {
        snprintf(resolved_path, sizeof(resolved_path), "%s", filepath);
    } else {
        WsStatus pst = waresync_build_warehouse_path(name, resolved_path, sizeof(resolved_path));
        if (pst != WS_OK) return pst;
    }

    WsWarehouse *wh = waresync_create(name, robot_count, robot_algos, pathway_cap, packing_cap);
    if (!wh) return WS_ERR_NOMEM;

    WsStatus sst = waresync_save_file(wh, resolved_path);
    if (sst != WS_OK) {
        waresync_destroy(wh);
        return sst;
    }
    waresync_set_filepath(wh, resolved_path, true);
    *out_wh = wh;
    return WS_OK;
}

static bool read_next_nonempty_line(FILE *fp, char *buf, size_t sz) {
    while (fgets(buf, (int)sz, fp)) {
        trim_newline_and_spaces(buf);
        if (buf[0] != '\0' && buf[0] != '#') {
            return true;
        }
    }
    return false;
}

/* Pending item metadata parsed from '# ITEM_META name|unit|low_threshold' */
typedef struct {
    char name[WS_MAX_NAME_LEN];
    char unit[WS_MAX_UNIT_LEN];
    double threshold;
} WsParsedItemMeta;

WsWarehouse *waresync_load_file(const char *filepath, WsStatus *out_status) {
    if (!filepath || filepath[0] == '\0') {
        if (out_status) *out_status = WS_ERR_INVALID_ARG;
        return NULL;
    }

    FILE *fp = fopen(filepath, "r");
    if (!fp) {
        if (out_status) *out_status = WS_ERR_IO;
        return NULL;
    }

    char line[512];
    char wh_name[WS_MAX_NAME_LEN];

    /* Line 1: Warehouse name */
    if (!read_next_nonempty_line(fp, line, sizeof(line))) {
        fclose(fp);
        if (out_status) *out_status = WS_ERR_PARSE;
        return NULL;
    }
    snprintf(wh_name, WS_MAX_NAME_LEN, "%.*s", WS_MAX_NAME_LEN - 1, line);

    /* Line 2: Robot count */
    if (!read_next_nonempty_line(fp, line, sizeof(line))) {
        fclose(fp);
        if (out_status) *out_status = WS_ERR_PARSE;
        return NULL;
    }
    char *endptr = NULL;
    long rcount = strtol(line, &endptr, 10);
    if (endptr == line || *endptr != '\0' || rcount <= 0 || rcount > WS_MAX_ROBOTS_TRACKED) {
        fclose(fp);
        if (out_status) *out_status = WS_ERR_PARSE;
        return NULL;
    }

    /* Line 3: Per-robot scheduling algorithms */
    if (!read_next_nonempty_line(fp, line, sizeof(line))) {
        fclose(fp);
        if (out_status) *out_status = WS_ERR_PARSE;
        return NULL;
    }

    WsSchedAlgo *algos = (WsSchedAlgo *)calloc((size_t)rcount, sizeof(WsSchedAlgo));
    if (!algos) {
        fclose(fp);
        if (out_status) *out_status = WS_ERR_NOMEM;
        return NULL;
    }

    char *saveptr = NULL;
    char *tok = strtok_r(line, " \t", &saveptr);
    for (int i = 0; i < (int)rcount; i++) {
        if (!tok || !waresync_str_to_algo(tok, &algos[i])) {
            free(algos);
            fclose(fp);
            if (out_status) *out_status = WS_ERR_PARSE;
            return NULL;
        }
        tok = strtok_r(NULL, " \t", &saveptr);
    }

    WsWarehouse *wh = waresync_create(wh_name, (int)rcount, algos, 2, 2);
    free(algos);
    if (!wh) {
        fclose(fp);
        if (out_status) *out_status = WS_ERR_NOMEM;
        return NULL;
    }

    /* Heap-allocated temporary metadata table while loading */
    WsParsedItemMeta *meta_list = (WsParsedItemMeta *)calloc(WS_MAX_ITEMS, sizeof(WsParsedItemMeta));
    int meta_count = 0;

    /* Remaining lines: optional '# WARESYNC_META' / '# ITEM_META' + '<item_name> <qty>' */
    while (fgets(line, sizeof(line), fp)) {
        trim_newline_and_spaces(line);
        if (line[0] == '\0') continue;
        if (line[0] == '#') {
            if (strncmp(line, "# WARESYNC_META ", 16) == 0) {
                char *ms = line + 16;
                int prevent_val = 1, use_glob = 0, qms = WS_DEFAULT_QUANTUM_MS;
                int path_cap = 2, pack_cap = 2;
                char algo_tok[32] = "FCFS";
                char *p = strstr(ms, "prevent_deadlock=");
                if (p) prevent_val = atoi(p + 17);
                p = strstr(ms, "use_global=");
                if (p) use_glob = atoi(p + 11);
                p = strstr(ms, "rr_quantum_ms=");
                if (p) qms = atoi(p + 14);
                p = strstr(ms, "pathway_cap=");
                if (p) path_cap = atoi(p + 12);
                p = strstr(ms, "packing_cap=");
                if (p) pack_cap = atoi(p + 12);
                p = strstr(ms, "global_algo=");
                if (p) {
                    size_t k = 0;
                    p += 12;
                    while (p[k] && !isspace((unsigned char)p[k]) && k < sizeof(algo_tok) - 1) {
                        algo_tok[k] = p[k];
                        k++;
                    }
                    algo_tok[k] = '\0';
                    WsSchedAlgo ga;
                    if (waresync_str_to_algo(algo_tok, &ga)) {
                        wh->global_algo = ga;
                    }
                }
                atomic_store(&wh->resources.prevent_deadlock, prevent_val != 0);
                wh->use_global_algo = (use_glob != 0);
                if (qms > 0) wh->rr_quantum_ms = qms;
                if (path_cap >= WS_MIN_RESOURCE_CAP && path_cap <= WS_MAX_RESOURCE_CAP &&
                    pack_cap >= WS_MIN_RESOURCE_CAP && pack_cap <= WS_MAX_RESOURCE_CAP &&
                    (path_cap != wh->resources.pathway_capacity ||
                     pack_cap != wh->resources.packing_capacity)) {
                    ws_res_destroy(&wh->resources);
                    ws_res_init(&wh->resources, path_cap, pack_cap);
                    atomic_store(&wh->resources.prevent_deadlock, prevent_val != 0);
                }
            } else if (strncmp(line, "# LOG ", 6) == 0) {
                /* Fast single-pass O(L) parser: '# LOG seq|sim_t|CATEGORY|message' */
                char *p1 = line + 6;
                char *b1 = strchr(p1, '|');
                char *b2 = b1 ? strchr(b1 + 1, '|') : NULL;
                char *b3 = b2 ? strchr(b2 + 1, '|') : NULL;
                if (b1 && b2 && b3) {
                    *b1 = '\0';
                    *b2 = '\0';
                    *b3 = '\0';
                    uint64_t seq = (uint64_t)strtoull(p1, NULL, 10);
                    double sim_t = strtod(b1 + 1, NULL);
                    if (!isfinite(sim_t) || sim_t < 0.0) sim_t = 0.0;
                    pthread_mutex_lock(&wh->trace_mutex);
                    trace_ring_push_locked(wh, seq, sim_t, b2 + 1, b3 + 1);
                    pthread_mutex_unlock(&wh->trace_mutex);
                }
            } else if (strncmp(line, "# ITEM_META ", 12) == 0 && meta_list && meta_count < WS_MAX_ITEMS) {
                char *body = line + 12;
                char *bar1 = strchr(body, '|');
                char *bar2 = bar1 ? strchr(bar1 + 1, '|') : NULL;
                if (bar1 && bar2) {
                    *bar1 = '\0';
                    *bar2 = '\0';
                    WsParsedItemMeta *m = &meta_list[meta_count++];
                    snprintf(m->name, WS_MAX_NAME_LEN, "%.*s", WS_MAX_NAME_LEN - 1, body);
                    snprintf(m->unit, WS_MAX_UNIT_LEN, "%.*s", WS_MAX_UNIT_LEN - 1, bar1 + 1);
                    m->threshold = strtod(bar2 + 1, NULL);
                    if (!isfinite(m->threshold) || m->threshold < 0.0) m->threshold = WS_DEFAULT_THRESHOLD;
                }
            }
            continue;
        }

        char *last_space = strrchr(line, ' ');
        char *last_tab = strrchr(line, '\t');
        char *sep = (last_tab && (!last_space || last_tab > last_space)) ? last_tab : last_space;
        if (!sep) {
            free(meta_list);
            waresync_destroy(wh);
            fclose(fp);
            if (out_status) *out_status = WS_ERR_PARSE;
            return NULL;
        }

        *sep = '\0';
        char *qty_str = sep + 1;
        trim_newline_and_spaces(line);
        trim_newline_and_spaces(qty_str);

        char *qend = NULL;
        double qty = strtod(qty_str, &qend);
        if (qend == qty_str || *qend != '\0' || !isfinite(qty) || qty < 0.0 || line[0] == '\0') {
            free(meta_list);
            waresync_destroy(wh);
            fclose(fp);
            if (out_status) *out_status = WS_ERR_PARSE;
            return NULL;
        }

        const char *unit = "kg";
        double threshold = WS_DEFAULT_THRESHOLD;
        if (meta_list) {
            for (int m = 0; m < meta_count; m++) {
                if (strcasecmp(meta_list[m].name, line) == 0) {
                    unit = meta_list[m].unit;
                    threshold = meta_list[m].threshold;
                    break;
                }
            }
        }

        WsStatus add_st = waresync_admin_add_item(wh, line, unit, qty, threshold);
        if (add_st != WS_OK) {
            free(meta_list);
            waresync_destroy(wh);
            fclose(fp);
            if (out_status) *out_status = add_st;
            return NULL;
        }
    }

    free(meta_list);
    fclose(fp);

    /* Link loaded file to heap object so future orders/edits auto-persist atomically */
    waresync_set_filepath(wh, filepath, true);
    ws_trace_log(wh, "FILE_SYNC", "Loaded '%s' into heap (%d items, %d robots, hash cap %d)",
                 filepath, wh->item_count, wh->robot_count, wh->item_index_cap);

    if (out_status) *out_status = WS_OK;
    return wh;
}
