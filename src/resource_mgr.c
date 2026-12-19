#define _POSIX_C_SOURCE 200809L
#include "ws_internal.h"

#include <errno.h>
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
    atomic_init(&rm->prevent_deadlock, true);
    atomic_init(&rm->deadlock_detected, false);
    atomic_init(&rm->deadlock_events, 0);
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
            /* Small hold window so circular-wait demo reliably collides */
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
