#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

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
        case WS_ROBOT_MOVING_TO_SHELF:  return "MOVING_TO_SHELF";
        case WS_ROBOT_PICKING:          return "PICKING";
        case WS_ROBOT_WAITING_RESOURCE: return "WAITING_RESOURCE";
        case WS_ROBOT_PACKING:          return "PACKING";
        case WS_ROBOT_DELIVERING:       return "DELIVERING";
        case WS_ROBOT_PREEMPTED:        return "PREEMPTED";
        case WS_ROBOT_STOPPED:          return "STOPPED";
        default:                        return "UNKNOWN";
    }
}

const char *waresync_order_state_to_str(WsOrderState state) {
    switch (state) {
        case WS_ORDER_PENDING:         return "PENDING";
        case WS_ORDER_IN_PROGRESS:     return "IN_PROGRESS";
        case WS_ORDER_COMPLETED:       return "COMPLETED";
        case WS_ORDER_FAILED_STOCK:    return "FAILED_STOCK";
        case WS_ORDER_FAILED_DEADLOCK: return "FAILED_DEADLOCK";
        default:                       return "UNKNOWN";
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
        case WS_ERR_INSUFFICIENT_STOCK: return "Insufficient stock";
        case WS_ERR_QUEUE_FULL:         return "Order queue full";
        case WS_ERR_ALREADY_RUNNING:    return "Simulation already running";
        case WS_ERR_NOT_RUNNING:        return "Simulation not running";
        case WS_ERR_DEADLOCK_DETECTED:  return "Deadlock detected";
        case WS_ERR_IPC:                return "IPC error";
        default:                        return "Unknown error";
    }
}

WsWarehouse *waresync_create(const char *name,
                             int robot_count,
                             const WsSchedAlgo *robot_algos,
                             int pathway_cap,
                             int packing_cap) {
    if (!name || name[0] == '\0' || robot_count <= 0) {
        return NULL;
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
        wh->robots[i].current_order_id = -1;
        wh->robots[i].system_ptr = wh;
    }

    wh->item_capacity = 16;
    wh->inventory = (WsItem *)calloc((size_t)wh->item_capacity, sizeof(WsItem));
    wh->order_capacity = 64;
    wh->orders = (WsOrder *)calloc((size_t)wh->order_capacity, sizeof(WsOrder));
    if (!wh->inventory || !wh->orders) {
        free(wh->inventory);
        free(wh->orders);
        free(wh->robots);
        free(wh);
        return NULL;
    }

    wh->next_order_id = 1;
    wh->rr_quantum_ms = WS_DEFAULT_QUANTUM_MS;
    wh->global_algo = WS_ALGO_FCFS;
    wh->use_global_algo = false;

    if (ws_queue_init(&wh->queue, WS_DEFAULT_QUEUE_CAP) != WS_OK) {
        free(wh->inventory);
        free(wh->orders);
        free(wh->robots);
        free(wh);
        return NULL;
    }

    if (ws_res_init(&wh->resources, pathway_cap, packing_cap) != WS_OK) {
        ws_queue_destroy(&wh->queue);
        free(wh->inventory);
        free(wh->orders);
        free(wh->robots);
        free(wh);
        return NULL;
    }

    pthread_mutex_init(&wh->inventory_mutex, NULL);
    pthread_mutex_init(&wh->robot_mutex, NULL);
    pthread_mutex_init(&wh->orders_mutex, NULL);
    pthread_mutex_init(&wh->metrics_mutex, NULL);

    return wh;
}

void waresync_destroy(WsWarehouse *wh) {
    if (!wh) return;
    if (wh->running) {
        waresync_stop(wh);
    }

    ws_res_destroy(&wh->resources);
    ws_queue_destroy(&wh->queue);

    pthread_mutex_destroy(&wh->inventory_mutex);
    pthread_mutex_destroy(&wh->robot_mutex);
    pthread_mutex_destroy(&wh->orders_mutex);
    pthread_mutex_destroy(&wh->metrics_mutex);

    free(wh->inventory);
    free(wh->orders);
    free(wh->robots);
    free(wh);
}

static int find_item_idx_locked(const WsWarehouse *wh, const char *name) {
    for (int i = 0; i < wh->item_count; i++) {
        if (strcasecmp(wh->inventory[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

WsStatus waresync_add_item(WsWarehouse *wh, const char *item_name, double quantity_kg) {
    if (!wh || !item_name || item_name[0] == '\0' ||
        !isfinite(quantity_kg) || quantity_kg < 0.0) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    if (find_item_idx_locked(wh, item_name) >= 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_DUPLICATE;
    }

    if (wh->item_count >= wh->item_capacity) {
        int new_cap = wh->item_capacity * 2;
        WsItem *resized = (WsItem *)realloc(wh->inventory, (size_t)new_cap * sizeof(WsItem));
        if (!resized) {
            pthread_mutex_unlock(&wh->inventory_mutex);
            return WS_ERR_NOMEM;
        }
        wh->inventory = resized;
        wh->item_capacity = new_cap;
    }

    WsItem *slot = &wh->inventory[wh->item_count++];
    snprintf(slot->name, WS_MAX_NAME_LEN, "%s", item_name);
    slot->quantity_kg = quantity_kg;

    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus waresync_update_item(WsWarehouse *wh, const char *item_name, double new_quantity_kg) {
    if (!wh || !item_name || !isfinite(new_quantity_kg) || new_quantity_kg < 0.0) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    wh->inventory[idx].quantity_kg = new_quantity_kg;
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus waresync_remove_item(WsWarehouse *wh, const char *item_name) {
    if (!wh || !item_name) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    for (int i = idx; i < wh->item_count - 1; i++) {
        wh->inventory[i] = wh->inventory[i + 1];
    }
    wh->item_count--;
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus waresync_get_item_qty(WsWarehouse *wh, const char *item_name, double *out_qty) {
    if (!wh || !item_name || !out_qty) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    *out_qty = wh->inventory[idx].quantity_kg;
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus ws_inventory_reserve(WsWarehouse *wh, const char *item_name, double qty_kg) {
    if (!wh || !item_name || !isfinite(qty_kg) || qty_kg <= 0.0) {
        return WS_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&wh->inventory_mutex);
    int idx = find_item_idx_locked(wh, item_name);
    if (idx < 0) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_NOT_FOUND;
    }
    if (wh->inventory[idx].quantity_kg + 1e-9 < qty_kg) {
        pthread_mutex_unlock(&wh->inventory_mutex);
        return WS_ERR_INSUFFICIENT_STOCK;
    }
    wh->inventory[idx].quantity_kg -= qty_kg;
    if (wh->inventory[idx].quantity_kg < 0.0) {
        wh->inventory[idx].quantity_kg = 0.0;
    }
    pthread_mutex_unlock(&wh->inventory_mutex);
    return WS_OK;
}

WsStatus waresync_save_file(WsWarehouse *wh, const char *filepath) {
    if (!wh || !filepath || filepath[0] == '\0') {
        return WS_ERR_INVALID_ARG;
    }

    FILE *fp = fopen(filepath, "w");
    if (!fp) return WS_ERR_IO;

    pthread_mutex_lock(&wh->robot_mutex);
    fprintf(fp, "%s\n", wh->name);
    fprintf(fp, "%d\n", wh->robot_count);
    for (int i = 0; i < wh->robot_count; i++) {
        fprintf(fp, "%s%s",
                waresync_algo_to_str(wh->robots[i].algo),
                (i + 1 < wh->robot_count) ? " " : "\n");
    }
    pthread_mutex_unlock(&wh->robot_mutex);

    pthread_mutex_lock(&wh->inventory_mutex);
    for (int i = 0; i < wh->item_count; i++) {
        fprintf(fp, "%s %.2f\n", wh->inventory[i].name, wh->inventory[i].quantity_kg);
    }
    pthread_mutex_unlock(&wh->inventory_mutex);

    fclose(fp);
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
    if (endptr == line || *endptr != '\0' || rcount <= 0 || rcount > 1024) {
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

    /* Remaining lines: <item_name> <quantity_kg> (supports spaces in item_name) */
    while (fgets(line, sizeof(line), fp)) {
        trim_newline_and_spaces(line);
        if (line[0] == '\0' || line[0] == '#') continue;

        char *last_space = strrchr(line, ' ');
        char *last_tab = strrchr(line, '\t');
        char *sep = (last_tab && (!last_space || last_tab > last_space)) ? last_tab : last_space;
        if (!sep) {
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
            waresync_destroy(wh);
            fclose(fp);
            if (out_status) *out_status = WS_ERR_PARSE;
            return NULL;
        }

        WsStatus add_st = waresync_add_item(wh, line, qty);
        if (add_st != WS_OK) {
            waresync_destroy(wh);
            fclose(fp);
            if (out_status) *out_status = add_st;
            return NULL;
        }
    }

    fclose(fp);
    if (out_status) *out_status = WS_OK;
    return wh;
}
