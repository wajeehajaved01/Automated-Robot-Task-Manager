#define _POSIX_C_SOURCE 200809L
#include "waresync.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void sleep_ms(long ms) {
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&req, NULL);
}

static void wait_until_idle(WsWarehouse *wh, int expected_total_done_or_failed, int timeout_ms) {
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        WsSnapshot snap;
        assert(waresync_get_snapshot(wh, &snap) == WS_OK);
        int finished = snap.metrics.orders_completed +
                       snap.metrics.orders_failed_stock +
                       snap.metrics.orders_failed_deadlock;
        int q = snap.pending_queue_count;
        waresync_free_snapshot(&snap);
        if (finished >= expected_total_done_or_failed && q == 0) {
            return;
        }
        sleep_ms(30);
        elapsed += 30;
    }
    assert(!"Timed out waiting for warehouse orders to finish");
}

static void test_create_save_load_and_inventory(void) {
    printf("[TEST] Create, Inventory CRUD, Save & Load .txt...\n");
    WsSchedAlgo algos[3] = {WS_ALGO_FCFS, WS_ALGO_SJF, WS_ALGO_RR};
    WsWarehouse *wh = waresync_create("AlphaHub", 3, algos, 2, 2);
    assert(wh != NULL);

    assert(waresync_add_item(wh, "White Sugar", 50.0) == WS_OK);
    assert(waresync_add_item(wh, "Basmati Rice", 120.5) == WS_OK);
    assert(waresync_add_item(wh, "White Sugar", 10.0) == WS_ERR_DUPLICATE);
    assert(waresync_add_item(wh, "BadItem", -5.0) == WS_ERR_INVALID_ARG);

    assert(waresync_update_item(wh, "White Sugar", 75.0) == WS_OK);
    double qty = 0.0;
    assert(waresync_get_item_qty(wh, "White Sugar", &qty) == WS_OK);
    assert(fabs(qty - 75.0) < 1e-6);

    assert(waresync_add_item(wh, "TempItem", 10.0) == WS_OK);
    assert(waresync_remove_item(wh, "TempItem") == WS_OK);
    assert(waresync_remove_item(wh, "TempItem") == WS_ERR_NOT_FOUND);
    assert(waresync_add_item(wh, "NaNItem", NAN) == WS_ERR_INVALID_ARG);
    assert(waresync_add_item(wh, "InfItem", INFINITY) == WS_ERR_INVALID_ARG);

    const char *tmp_file = "/tmp/waresync_test_wh.txt";
    assert(waresync_save_file(wh, tmp_file) == WS_OK);
    waresync_destroy(wh);

    WsStatus st = WS_OK;
    WsWarehouse *loaded = waresync_load_file(tmp_file, &st);
    assert(loaded != NULL && st == WS_OK);
    assert(strcmp(loaded->name, "AlphaHub") == 0);
    assert(loaded->robot_count == 3);
    assert(loaded->robots[0].algo == WS_ALGO_FCFS);
    assert(loaded->robots[1].algo == WS_ALGO_SJF);
    assert(loaded->robots[2].algo == WS_ALGO_RR);
    assert(loaded->item_count == 2);
    assert(waresync_get_item_qty(loaded, "White Sugar", &qty) == WS_OK);
    assert(fabs(qty - 75.0) < 1e-6);
    assert(waresync_get_item_qty(loaded, "Basmati Rice", &qty) == WS_OK);
    assert(fabs(qty - 120.5) < 1e-6);

    waresync_destroy(loaded);
    printf("  PASS\n");
}

static void test_race_condition_exact_stock(void) {
    printf("[TEST] Concurrent Stock Race Condition (Mutex Protection)...\n");
    WsSchedAlgo algos[4] = {WS_ALGO_FCFS, WS_ALGO_FCFS, WS_ALGO_FCFS, WS_ALGO_FCFS};
    WsWarehouse *wh = waresync_create("RaceTestWH", 4, algos, 4, 4);
    assert(wh != NULL);
    assert(waresync_add_item(wh, "Sugar", 5.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    /* Two orders each requesting 5.0 kg when only 5.0 kg exists */
    assert(waresync_submit_order(wh, "Sugar", 5.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Sugar", 5.0, 5, NULL) == WS_OK);

    wait_until_idle(wh, 2, 5000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 1);
    assert(snap.metrics.orders_failed_stock == 1);
    assert(fabs(snap.items[0].quantity_kg - 0.0) < 1e-6);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

static void test_round_robin_and_scheduling_metrics(void) {
    printf("[TEST] Round Robin Preemption & Scheduling Metrics...\n");
    WsSchedAlgo algos[2] = {WS_ALGO_RR, WS_ALGO_RR};
    WsWarehouse *wh = waresync_create("RRTestWH", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_set_rr_quantum(wh, 80) == WS_OK);
    assert(waresync_add_item(wh, "Flour", 500.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    for (int i = 0; i < 4; i++) {
        assert(waresync_submit_order(wh, "Flour", 15.0, 5, NULL) == WS_OK);
    }

    wait_until_idle(wh, 4, 8000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 4);
    assert(snap.metrics.total_context_switches > 0);
    assert(snap.metrics.avg_turnaround_ms >= snap.metrics.avg_waiting_ms);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

static void test_ipc_and_batch_orders(void) {
    printf("[TEST] IPC (fork + pipe + waitpid) & Batch Timestamped Orders...\n");
    WsSchedAlgo algos[3] = {WS_ALGO_PRIORITY, WS_ALGO_SJF, WS_ALGO_FCFS};
    WsWarehouse *wh = waresync_create("IPCBatchWH", 3, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_add_item(wh, "Rice", 200.0) == WS_OK);
    assert(waresync_add_item(wh, "Salt", 200.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    WsBatchOrderSpec ipc_orders[4] = {
        {"Rice", 2.0, 2, 0},
        {"Salt", 3.0, 8, 0},
        {"Rice", 1.0, 5, 0},
        {"Salt", 2.0, 9, 0}
    };
    assert(waresync_run_ipc_order_generator(wh, ipc_orders, 4) == WS_OK);

    WsBatchOrderSpec batch_orders[4] = {
        {"Rice", 1.0, 1, 60},
        {"Salt", 1.0, 10, 20},
        {"Rice", 2.0, 4, 0},
        {"Salt", 2.0, 7, 40}
    };
    assert(waresync_submit_batch_orders(wh, batch_orders, 4) == WS_OK);

    wait_until_idle(wh, 8, 8000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 8);
    assert(snap.order_count == 8);
    assert(snap.orders != NULL);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

static void test_deadlock_demo_and_prevention(void) {
    printf("[TEST] Deadlock Detection (Unsafe) vs. Prevention (Strict Ordering)...\n");
    WsSchedAlgo algos[2] = {WS_ALGO_FCFS, WS_ALGO_FCFS};
    WsWarehouse *wh = waresync_create("DeadlockWH", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_add_item(wh, "Oil", 100.0) == WS_OK);
    assert(waresync_set_deadlock_prevention(wh, false) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    /* Submit simultaneous orders so Robot 1 (A->B) and Robot 2 (B->A) collide */
    assert(waresync_submit_order(wh, "Oil", 1.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Oil", 1.0, 5, NULL) == WS_OK);
    wait_until_idle(wh, 2, 6000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.deadlock_detected == true);
    assert(snap.metrics.orders_failed_deadlock >= 1);
    waresync_free_snapshot(&snap);

    /* Now enable deadlock prevention and verify zero deadlock failures */
    assert(waresync_set_deadlock_prevention(wh, true) == WS_OK);
    assert(waresync_submit_order(wh, "Oil", 1.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Oil", 1.0, 5, NULL) == WS_OK);
    wait_until_idle(wh, 4, 6000);

    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.deadlock_detected == false);
    assert(snap.metrics.orders_completed >= 2);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

int main(void) {
    test_create_save_load_and_inventory();
    test_race_condition_exact_stock();
    test_round_robin_and_scheduling_metrics();
    test_ipc_and_batch_orders();
    test_deadlock_demo_and_prevention();
    printf("\nALL WARESYNC CORE TESTS PASSED!\n");
    return 0;
}
