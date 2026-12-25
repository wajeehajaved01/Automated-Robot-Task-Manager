#define _POSIX_C_SOURCE 200809L
#include "waresync.h"
#include "ws_internal.h"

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

static const char *get_tmp_wh_path(void) {
#ifdef _WIN32
    return "build/waresync_test_wh.txt";
#else
    return "/tmp/waresync_test_wh.txt";
#endif
}

static void wait_until_finished(WsWarehouse *wh, int expected_done_or_failed, int timeout_ms) {
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        WsSnapshot snap;
        assert(waresync_get_snapshot(wh, &snap) == WS_OK);
        int finished = snap.metrics.orders_completed +
                       snap.metrics.orders_failed_stock +
                       snap.metrics.orders_failed_deadlock;
        int q = snap.pending_queue_count + snap.scheduled_count;
        waresync_free_snapshot(&snap);
        if (finished >= expected_done_or_failed && q == 0) {
            return;
        }
        sleep_ms(25);
        elapsed += 25;
    }
    assert(!"Timed out waiting for warehouse orders to finish");
}

static void wait_until_deadlock(WsWarehouse *wh, int timeout_ms) {
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        WsSnapshot snap;
        assert(waresync_get_snapshot(wh, &snap) == WS_OK);
        bool dl = snap.deadlock_detected && snap.deadlock_halted;
        waresync_free_snapshot(&snap);
        if (dl) return;
        sleep_ms(20);
        elapsed += 20;
    }
    assert(!"Timed out waiting for WFG deadlock detection");
}

/* 1. Legacy Save/Load & Inventory Admin Guardrail Test */
static void test_inventory_guard_and_save_load(void) {
    printf("[TEST 1] Inventory Guardrail, Unique Names, Save/Load & Trace...\n");
    WsSchedAlgo algos[3] = { WS_ALGO_FCFS, WS_ALGO_SJF, WS_ALGO_RR };
    WsWarehouse *wh = waresync_create("AlphaHub", 3, algos, 2, 2);
    assert(wh != NULL);

    assert(waresync_admin_add_item(wh, "Basmati Rice", "kg", 50.0, 10.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "basmati rice", "kg", 5.0, 10.0) == WS_ERR_DUPLICATE);
    assert(waresync_admin_add_item(wh, "BadItem", "kg", -5.0, 5.0) == WS_ERR_INVALID_ARG);
    assert(waresync_admin_add_item(wh, "White Sugar", "kg", 40.0, 8.0) == WS_OK);

    /* Simulate 15 kg currently locked/reserved by an active robot */
    pthread_mutex_lock(&wh->inventory_mutex);
    wh->inventory[0].reserved_qty = 15.0;
    wh->inventory[0].available_qty = 35.0;
    pthread_mutex_unlock(&wh->inventory_mutex);

    /* Strictly forbid newTotal < lockedQty */
    assert(waresync_admin_update_item(wh, "Basmati Rice", 10.0, false, 0.0, false) == WS_ERR_LOCKED_STOCK);
    /* Allow valid update >= lockedQty */
    assert(waresync_admin_update_item(wh, "Basmati Rice", 20.0, false, 12.0, true) == WS_OK);
    /* Allow restock delta */
    assert(waresync_admin_update_item(wh, "Basmati Rice", 10.0, true, 0.0, false) == WS_OK);

    WsItem it;
    assert(waresync_get_item_state(wh, "Basmati Rice", &it) == WS_OK);
    assert(fabs(it.total_qty - 30.0) < 1e-6);
    assert(fabs(it.reserved_qty - 15.0) < 1e-6);
    assert(fabs(it.available_qty - 15.0) < 1e-6);
    assert(fabs(it.low_stock_threshold - 12.0) < 1e-6);

    /* Check ADMIN_RESTOCK trace logged */
    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    bool saw_restock = false;
    for (int i = 0; i < snap.trace_count; i++) {
        if (strcmp(snap.trace_events[i].category, "ADMIN_RESTOCK") == 0) saw_restock = true;
    }
    assert(saw_restock);
    waresync_free_snapshot(&snap);

    /* Release synthetic reservation before save/load check */
    pthread_mutex_lock(&wh->inventory_mutex);
    wh->inventory[0].reserved_qty = 0.0;
    wh->inventory[0].available_qty = 30.0;
    pthread_mutex_unlock(&wh->inventory_mutex);

    const char *tmp_file = get_tmp_wh_path();
    assert(waresync_save_file(wh, tmp_file) == WS_OK);
    waresync_destroy(wh);

    WsStatus st = WS_OK;
    WsWarehouse *loaded = waresync_load_file(tmp_file, &st);
    assert(loaded != NULL && st == WS_OK);
    assert(strcmp(loaded->name, "AlphaHub") == 0);
    assert(loaded->robot_count == 3);
    double qty = 0.0;
    assert(waresync_get_item_qty(loaded, "Basmati Rice", &qty) == WS_OK);
    assert(fabs(qty - 30.0) < 1e-6);
    waresync_destroy(loaded);
    printf("  PASS\n");
}

/* 2. Mutex Oversell Test (10 kg Rice vs 8 kg and 4 kg orders) */
static void test_mutex_oversell_protection(void) {
    printf("[TEST 2] Mutex Oversell Protection (10 kg Rice vs 8 kg & 4 kg)...\n");
    WsSchedAlgo algos[2] = { WS_ALGO_FCFS, WS_ALGO_FCFS };
    WsWarehouse *wh = waresync_create("OversellWH", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Rice", "kg", 10.0, 2.0) == WS_OK);
    assert(waresync_set_sim_speed(wh, 8.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    assert(waresync_submit_order(wh, "Rice", 8.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Rice", 4.0, 5, NULL) == WS_OK);

    wait_until_finished(wh, 2, 6000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 1);
    assert(snap.metrics.orders_failed_stock == 1);
    assert(snap.items[0].total_qty >= 0.0);
    assert(snap.items[0].available_qty >= 0.0);
    assert(fabs(snap.items[0].reserved_qty) < 1e-6);
    /* Winner took either 8 kg (2 kg left) or 4 kg (6 kg left) */
    assert(fabs(snap.items[0].total_qty - 2.0) < 1e-5 ||
           fabs(snap.items[0].total_qty - 6.0) < 1e-5);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 3. Prevention ON Test: 50 high-contention inverted multi-item orders -> 0 deadlocks */
static void test_prevention_on_50_inverted_orders(void) {
    printf("[TEST 3] Prevention ON: 50 high-contention inverted multi-item orders (0 deadlocks)...\n");
    WsSchedAlgo algos[4] = { WS_ALGO_FCFS, WS_ALGO_FCFS, WS_ALGO_FCFS, WS_ALGO_FCFS };
    WsWarehouse *wh = waresync_create("PrevOnWH", 4, algos, 4, 4);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Rice", "kg", 200.0, 10.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "Sugar", "kg", 200.0, 10.0) == WS_OK);
    assert(waresync_set_deadlock_prevention(wh, true) == WS_OK);
    assert(waresync_set_sim_speed(wh, 8.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    for (int i = 0; i < 50; i++) {
        WsOrderLineSpec lines[2];
        if (i % 2 == 0) {
            snprintf(lines[0].item_name, WS_MAX_NAME_LEN, "Rice");
            lines[0].qty = 1.0;
            snprintf(lines[1].item_name, WS_MAX_NAME_LEN, "Sugar");
            lines[1].qty = 1.0;
        } else {
            snprintf(lines[0].item_name, WS_MAX_NAME_LEN, "Sugar");
            lines[0].qty = 1.0;
            snprintf(lines[1].item_name, WS_MAX_NAME_LEN, "Rice");
            lines[1].qty = 1.0;
        }
        assert(waresync_submit_multi_order(wh, lines, 2, 5, 0.0, NULL) == WS_OK);
    }

    /* Continuously verify EVERY robot holds AT MOST 1 box lock at a time! */
    int elapsed = 0;
    while (elapsed < 20000) {
        WsSnapshot s;
        assert(waresync_get_snapshot(wh, &s) == WS_OK);
        for (int r = 0; r < s.robot_count; r++) {
            assert(s.robots[r].held_count <= 1);
        }
        int done = s.metrics.orders_completed +
                   s.metrics.orders_failed_stock +
                   s.metrics.orders_failed_deadlock;
        int q = s.pending_queue_count + s.waiting_order_count + s.scheduled_count;
        waresync_free_snapshot(&s);
        if (done >= 50 && q == 0) break;
        sleep_ms(10);
        elapsed += 10;
    }

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.deadlock_detected == false);
    assert(snap.metrics.deadlock_count == 0);
    assert(snap.metrics.orders_completed == 50);
    assert(fabs(snap.items[0].total_qty - 150.0) < 1e-4);
    assert(fabs(snap.items[1].total_qty - 150.0) < 1e-4);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 4. WFG Acyclic Check + Prevention OFF Deadlock Detection + Recovery Test */
static void test_wfg_acyclic_deadlock_and_recovery(void) {
    printf("[TEST 4] WFG Acyclic (no false positive), Prevention OFF Cycle & Recovery...\n");
    WsSchedAlgo algos[2] = { WS_ALGO_FCFS, WS_ALGO_FCFS };
    WsWarehouse *wh = waresync_create("DeadlockWH", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Rice", "kg", 50.0, 5.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "Sugar", "kg", 50.0, 5.0) == WS_OK);

    /* Part A: Verify acyclic waiting (R1 holds Rice picking; R2 waits Rice) is NOT flagged as deadlock */
    int rice_id = wh->inventory[0].id;
    wh->item_locks[rice_id].holder_robot_id = 1;
    wh->robots[0].held_count = 1;
    wh->robots[0].held_item_ids[0] = rice_id;
    snprintf(wh->robots[0].held_item_names[0], WS_MAX_NAME_LEN, "Rice");
    wh->robots[0].waiting_item_id = -1;
    wh->robots[1].held_count = 0;
    wh->robots[1].waiting_item_id = rice_id;
    snprintf(wh->robots[1].waiting_item_name, WS_MAX_NAME_LEN, "Rice");

    int cr[4], crc = 0, ci[8], cic = 0;
    char chain[WS_MAX_CYCLE_TEXT];
    assert(ws_wfg_detect_cycle(wh, cr, &crc, ci, &cic, chain, sizeof(chain)) == false);

    /* Clear synthetic state */
    wh->item_locks[rice_id].holder_robot_id = -1;
    wh->robots[0].held_count = 0;
    wh->robots[1].waiting_item_id = -1;
    wh->robots[1].waiting_item_name[0] = '\0';

    /* Part B: Prevention OFF -> inverted pair [Rice, Sugar] & [Sugar, Rice] triggers true cycle */
    assert(waresync_set_deadlock_prevention(wh, false) == WS_OK);
    wh->unsafe_lock_gap_ms = 120; /* Ensure reliable collision in CI/test */
    assert(waresync_start(wh) == WS_OK);

    WsOrderLineSpec a[2] = { {"Rice", 4.0}, {"Sugar", 4.0} };
    WsOrderLineSpec b[2] = { {"Sugar", 4.0}, {"Rice", 4.0} };
    assert(waresync_submit_multi_order(wh, a, 2, 5, 0.0, NULL) == WS_OK);
    assert(waresync_submit_multi_order(wh, b, 2, 5, 0.0, NULL) == WS_OK);

    wait_until_deadlock(wh, 5000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.deadlock_detected == true);
    assert(snap.deadlock_halted == true);
    assert(strstr(snap.cycle_chain, "R1") != NULL);
    assert(strstr(snap.cycle_chain, "R2") != NULL);
    assert(strstr(snap.cycle_chain, "Rice") != NULL);
    assert(strstr(snap.cycle_chain, "Sugar") != NULL);
    printf("  Detected cycle: %s\n", snap.cycle_chain);
    waresync_free_snapshot(&snap);

    /* Part C: Recovery — switch to Prevention ON or keep OFF; verify exact victim rollback & no stock leak */
    assert(waresync_resolve_deadlock(wh) == WS_OK);
    wait_until_finished(wh, 2, 12000);

    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.deadlock_detected == false);
    assert(snap.metrics.rollback_count >= 1);
    assert(snap.metrics.orders_completed == 2);
    /* Exact inventory preservation: 50 - 4 - 4 = 42 kg for both Rice and Sugar */
    assert(fabs(snap.items[0].total_qty - 42.0) < 1e-4);
    assert(fabs(snap.items[1].total_qty - 42.0) < 1e-4);
    assert(fabs(snap.items[0].reserved_qty) < 1e-6);
    assert(fabs(snap.items[1].reserved_qty) < 1e-6);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 5. Speed Clamping Test (8x speed never produces negative remaining qty) */
static void test_speed_clamping_8x(void) {
    printf("[TEST 5] Speed Clamping at 8x Speed...\n");
    WsRobot r;
    memset(&r, 0, sizeof(r));
    r.base_pick_rate = 5.0;

    assert(fabs(waresync_effective_pick_rate(&r, 8.0) - 40.0) < 1e-9);
    assert(fabs(waresync_effective_pick_rate(&r, 20.0) - 40.0) < 1e-9); /* clamped to 8x */
    assert(fabs(waresync_effective_pick_rate(&r, 0.01) - 1.25) < 1e-9); /* clamped to 0.25x */

    double d = waresync_clamp_pick_delta(2.5, &r, 8.0, 1.0); /* raw = 40.0 > remaining = 2.5 */
    assert(fabs(d - 2.5) < 1e-9);
    assert((2.5 - d) >= 0.0);

    double d0 = waresync_clamp_pick_delta(0.0, &r, 8.0, 1.0);
    assert(fabs(d0 - 0.0) < 1e-9);
    printf("  PASS\n");
}

/* 6. Manual Intake Test: auto simTime stamp, duplicate prevention, pause freezes arrivals */
static void test_manual_intake_and_pause_freeze(void) {
    printf("[TEST 6] Manual Intake (auto simTime, duplicate rejection, pause freeze)...\n");
    WsSchedAlgo algos[2] = { WS_ALGO_PRIORITY, WS_ALGO_SJF };
    WsWarehouse *wh = waresync_create("IntakeWH", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Rice", "kg", 50.0, 5.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "Sugar", "kg", 50.0, 5.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);
    assert(waresync_pause(wh) == WS_OK);

    double t_before = waresync_get_sim_time(wh);
    sleep_ms(120);
    double t_after = waresync_get_sim_time(wh);
    assert(fabs(t_after - t_before) < 1e-6); /* Clock MUST NOT advance while paused */

    /* Duplicate item in single order rejected */
    WsOrderLineSpec dup[2] = { {"Rice", 2.0}, {"rice", 3.0} };
    assert(waresync_submit_multi_order(wh, dup, 2, 5, 0.0, NULL) == WS_ERR_DUPLICATE);

    /* Non-positive quantity rejected */
    WsOrderLineSpec bad[1] = { {"Rice", 0.0} };
    assert(waresync_submit_multi_order(wh, bad, 1, 5, 0.0, NULL) == WS_ERR_INVALID_ARG);

    /* Future order stays in scheduled queue while paused */
    WsOrderLineSpec valid[1] = { {"Rice", 2.0} };
    int oid = -1;
    assert(waresync_submit_multi_order(wh, valid, 1, 7, 0.25, &oid) == WS_OK);
    assert(oid > 0);
    sleep_ms(120);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.scheduled_count == 1);
    assert(snap.ready_count == 0);
    assert(fabs(snap.scheduled_orders[0].created_at_sec - t_after) < 1e-5);
    waresync_free_snapshot(&snap);

    /* Resume and verify scheduled order promotes & completes */
    assert(waresync_resume(wh) == WS_OK);
    wait_until_finished(wh, 1, 6000);
    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 7. Round Robin Preemption, Whole-Unit Integrity & IPC Order Generator */
static void test_rr_and_ipc(void) {
    printf("[TEST 7] Round Robin Preemption (Whole Units, Default 500ms) & IPC Generator...\n");
    WsSchedAlgo algos[2] = { WS_ALGO_RR, WS_ALGO_RR };
    WsWarehouse *wh = waresync_create("RRIPCWH", 2, algos, 2, 2);
    assert(wh != NULL);
    /* Default quantum must allow even the slowest robot (2.0 unit/s) to pick >= 1 full unit */
    assert(wh->rr_quantum_ms == 500);
    assert(waresync_admin_add_item(wh, "Flour", "kg", 300.0, 10.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "Salt", "kg", 300.0, 10.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    WsBatchOrderSpec ipc_orders[4] = {
        { "Flour", 5.0, 5, 0 },
        { "Salt",  5.0, 5, 0 },
        { "Flour", 5.0, 5, 0 },
        { "Salt",  5.0, 5, 0 }
    };
    assert(waresync_run_ipc_order_generator(wh, ipc_orders, 4) == WS_OK);

    /* Poll continuously during RR execution and verify ZERO fractional inventory values */
    int elapsed = 0;
    while (elapsed < 18000) {
        WsSnapshot s;
        assert(waresync_get_snapshot(wh, &s) == WS_OK);
        for (int i = 0; i < s.item_count; i++) {
            assert(fabs(s.items[i].total_qty - round(s.items[i].total_qty)) < 1e-6);
            assert(fabs(s.items[i].reserved_qty - round(s.items[i].reserved_qty)) < 1e-6);
            assert(fabs(s.items[i].available_qty - round(s.items[i].available_qty)) < 1e-6);
        }
        int done = s.metrics.orders_completed + s.metrics.orders_failed_stock + s.metrics.orders_failed_deadlock;
        int q = s.pending_queue_count + s.scheduled_count;
        waresync_free_snapshot(&s);
        if (done >= 4 && q == 0) break;
        sleep_ms(20);
        elapsed += 20;
    }

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 4);
    assert(snap.metrics.total_context_switches > 0);
    /* Exact integer totals: 300 - 5 - 5 = 290 with zero reserved leak */
    assert(fabs(snap.items[0].total_qty - 290.0) < 1e-6);
    assert(fabs(snap.items[1].total_qty - 290.0) < 1e-6);
    assert(fabs(snap.items[0].reserved_qty) < 1e-6);
    assert(fabs(snap.items[1].reserved_qty) < 1e-6);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);

    /* Even if a user sets a tiny quantum (120 ms), whole-unit guard must still pick >= 1 full unit */
    wh = waresync_create("RRSmallQ", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_set_rr_quantum(wh, 120) == WS_OK);
    assert(waresync_admin_add_item(wh, "Oil", "L", 50.0, 5.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);
    assert(waresync_submit_order(wh, "Oil", 4.0, 5, NULL) == WS_OK);
    wait_until_finished(wh, 1, 10000);
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 1);
    assert(snap.metrics.total_context_switches > 0);
    assert(fabs(snap.items[0].total_qty - 46.0) < 1e-6);
    assert(fabs(snap.items[0].reserved_qty) < 1e-6);
    waresync_free_snapshot(&snap);
    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 8. File Persistence, Auto-Save on Order Completion & Heap Hash Table DSA Test */
static void test_file_persistence_and_hash_dsa(void) {
    printf("[TEST 8] Atomic .txt Auto-Create, Heap Hash Table Rehash & Auto-Save on Order...\n");

    char slug_path[WS_MAX_PATH_LEN];
    assert(waresync_build_warehouse_path("Test Hub #1!", slug_path, sizeof(slug_path)) == WS_OK);
    assert(strcmp(slug_path, "data/test_hub_1.txt") == 0);

    const char *test_file =
#ifdef _WIN32
        "build/waresync_autosave_test.txt";
#else
        "/tmp/waresync_autosave_test.txt";
#endif
    remove(test_file);

    WsSchedAlgo algos[2] = { WS_ALGO_SJF, WS_ALGO_SJF };
    WsWarehouse *wh = NULL;
    assert(waresync_create_and_save("AutoSaveHub", 2, algos, 2, 2, test_file, &wh) == WS_OK);
    assert(wh != NULL);

    /* Confirm file exists immediately on disk right after creation */
    FILE *chk = fopen(test_file, "r");
    assert(chk != NULL);
    fclose(chk);

    /* Verify config + custom unit/threshold persist via auto_save */
    assert(waresync_set_deadlock_prevention(wh, false) == WS_OK);
    assert(waresync_set_global_algo(wh, true, WS_ALGO_PRIORITY) == WS_OK);
    assert(waresync_set_rr_quantum(wh, 300) == WS_OK);
    assert(waresync_admin_add_item(wh, "Coffee Beans", "boxes", 50.0, 12.5) == WS_OK);
    assert(waresync_admin_add_item(wh, "Tea Leaves", "L", 30.0, 5.0) == WS_OK);

    /* Stress heap hash table rehash: add 34 more items (> 32 initial cap) */
    for (int i = 0; i < 34; i++) {
        char nm[32];
        snprintf(nm, sizeof(nm), "Part_%02d", i);
        assert(waresync_admin_add_item(wh, nm, "units", 10.0 + i, 2.0) == WS_OK);
    }
    assert(wh->item_index_cap >= 64); /* Proves geometric rehash executed */

    /* O(1) case-insensitive hash lookup & remove/rebuild */
    double q = 0.0;
    assert(waresync_get_item_qty(wh, "coffee beans", &q) == WS_OK);
    assert(fabs(q - 50.0) < 1e-6);
    assert(waresync_remove_item(wh, "Part_17") == WS_OK);
    assert(waresync_get_item_qty(wh, "Part_17", &q) == WS_ERR_NOT_FOUND);
    assert(waresync_get_item_qty(wh, "Part_33", &q) == WS_OK);

    /* Execute a real order and verify .txt auto-updates on completion */
    uint64_t saves_before = wh->save_count;
    assert(waresync_set_sim_speed(wh, 8.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);
    assert(waresync_submit_order(wh, "Coffee Beans", 7.0, 8, NULL) == WS_OK);
    wait_until_finished(wh, 1, 6000);
    assert(waresync_stop(wh) == WS_OK);
    assert(wh->save_count > saves_before);
    waresync_destroy(wh);

    /* Reload from disk into a fresh heap object and verify EVERYTHING survived */
    WsStatus st = WS_OK;
    WsWarehouse *reloaded = waresync_load_file(test_file, &st);
    assert(reloaded != NULL && st == WS_OK);
    assert(strcmp(waresync_get_filepath(reloaded), test_file) == 0);
    assert(reloaded->auto_save == true);
    assert(atomic_load(&reloaded->resources.prevent_deadlock) == false);
    assert(reloaded->use_global_algo == true);
    assert(reloaded->global_algo == WS_ALGO_PRIORITY);
    assert(reloaded->rr_quantum_ms == 300);

    WsItem it;
    assert(waresync_get_item_state(reloaded, "coffee beans", &it) == WS_OK);
    assert(strcmp(it.unit, "boxes") == 0);
    assert(fabs(it.low_stock_threshold - 12.5) < 1e-6);
    assert(fabs(it.total_qty - 43.0) < 1e-4); /* 50 - 7 = 43 persisted on completion! */

    assert(waresync_get_item_state(reloaded, "Tea Leaves", &it) == WS_OK);
    assert(strcmp(it.unit, "L") == 0);
    assert(fabs(it.total_qty - 30.0) < 1e-4);

    assert(waresync_get_item_qty(reloaded, "Part_17", &q) == WS_ERR_NOT_FOUND);
    assert(waresync_get_item_qty(reloaded, "Part_33", &q) == WS_OK);

    waresync_destroy(reloaded);
    remove(test_file);
    printf("  PASS\n");
}

/* 9. Per-Warehouse Activity Logs in .txt, Isolation, Sanitization & Ring Buffer Wrap */
static void test_per_warehouse_activity_logs(void) {
    printf("[TEST 9] Per-Warehouse Activity Logs (.txt), Isolation & O(1) Ring Wrap...\n");
    const char *file_a =
#ifdef _WIN32
        "build/waresync_log_alpha.txt";
#else
        "/tmp/waresync_log_alpha.txt";
#endif
    const char *file_b =
#ifdef _WIN32
        "build/waresync_log_beta.txt";
#else
        "/tmp/waresync_log_beta.txt";
#endif
    remove(file_a);
    remove(file_b);

    WsSchedAlgo algos[1] = { WS_ALGO_FCFS };
    WsWarehouse *wa = NULL, *wb = NULL;
    assert(waresync_create_and_save("AlphaLogWH", 1, algos, 1, 1, file_a, &wa) == WS_OK);
    assert(waresync_create_and_save("BetaLogWH",  1, algos, 1, 1, file_b, &wb) == WS_OK);

    assert(waresync_admin_add_item(wa, "AlphaItem", "kg", 20.0, 5.0) == WS_OK);
    ws_trace_log(wa, "CUSTOM_A", "Alpha unique event | with pipe\nand newline");
    assert(waresync_admin_add_item(wb, "BetaItem", "kg", 20.0, 5.0) == WS_OK);
    ws_trace_log(wb, "CUSTOM_B", "Beta unique event");

    /* Compact both files and destroy heap objects */
    assert(waresync_persist(wa) == WS_OK);
    assert(waresync_persist(wb) == WS_OK);
    waresync_destroy(wa);
    waresync_destroy(wb);

    /* Reload both into fresh heap objects and prove strict isolation */
    WsStatus st = WS_OK;
    WsWarehouse *ra = waresync_load_file(file_a, &st);
    assert(ra != NULL && st == WS_OK);
    WsWarehouse *rb = waresync_load_file(file_b, &st);
    assert(rb != NULL && st == WS_OK);

    WsSnapshot sa, sb;
    assert(waresync_get_snapshot(ra, &sa) == WS_OK);
    assert(waresync_get_snapshot(rb, &sb) == WS_OK);

    bool a_has_alpha = false, a_has_beta = false, a_sanitized = false;
    for (int i = 0; i < sa.trace_count; i++) {
        if (strstr(sa.trace_events[i].message, "Alpha unique event") != NULL) {
            a_has_alpha = true;
            if (strchr(sa.trace_events[i].message, '|') == NULL &&
                strchr(sa.trace_events[i].message, '\n') == NULL) {
                a_sanitized = true;
            }
        }
        if (strstr(sa.trace_events[i].message, "Beta unique event") != NULL) a_has_beta = true;
    }
    assert(a_has_alpha && !a_has_beta && a_sanitized);

    bool b_has_beta = false, b_has_alpha = false;
    for (int i = 0; i < sb.trace_count; i++) {
        if (strstr(sb.trace_events[i].message, "Beta unique event") != NULL) b_has_beta = true;
        if (strstr(sb.trace_events[i].message, "Alpha unique event") != NULL) b_has_alpha = true;
    }
    assert(b_has_beta && !b_has_alpha);

    uint64_t prev_max_seq = sa.trace_events[sa.trace_count - 1].seq;
    waresync_free_snapshot(&sa);
    waresync_free_snapshot(&sb);

    /* Wrap-around stress test on ring buffer: push WS_MAX_TRACE_LOG + 100 events */
    for (int i = 0; i < WS_MAX_TRACE_LOG + 100; i++) {
        ws_trace_log(ra, "WRAP", "wrap_evt_%04d", i);
    }
    assert(waresync_get_snapshot(ra, &sa) == WS_OK);
    assert(sa.trace_count == WS_MAX_TRACE_LOG);
    assert(sa.trace_events[0].seq > prev_max_seq);
    for (int i = 1; i < sa.trace_count; i++) {
        assert(sa.trace_events[i].seq > sa.trace_events[i - 1].seq);
    }
    assert(strstr(sa.trace_events[sa.trace_count - 1].message, "wrap_evt_") != NULL);
    waresync_free_snapshot(&sa);

    /* Compact save must write AT MOST WS_MAX_TRACE_LOG '# LOG ' lines */
    assert(waresync_persist(ra) == WS_OK);
    FILE *fp = fopen(file_a, "r");
    assert(fp != NULL);
    int log_lines = 0;
    char line[512];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "# LOG ", 6) == 0) log_lines++;
    }
    fclose(fp);
    assert(log_lines == WS_MAX_TRACE_LOG);

    waresync_destroy(ra);
    waresync_destroy(rb);
    remove(file_a);
    remove(file_b);
    printf("  PASS\n");
}

/* 10. Explicit PCB (Process Control Block) Lifecycle & Context Save/Restore under RR */
static void test_pcb_context_switch_lifecycle(void) {
    printf("[TEST 10] PCB Lifecycle, PC, Context Save/Restore under RR...\n");
    WsSchedAlgo algos[1] = { WS_ALGO_RR };
    WsWarehouse *wh = waresync_create("PCBTestWH", 1, algos, 1, 1);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Rice", "kg", 50.0, 5.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    int oid = -1;
    assert(waresync_submit_order(wh, "Rice", 4.0, 6, &oid) == WS_OK);
    wait_until_finished(wh, 1, 12000);

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.order_count == 1);
    const WsPCB *pcb = &snap.orders[0].pcb;
    assert(pcb->pid == oid);
    assert(pcb->state == WS_PROC_TERMINATED);
    assert(pcb->context_switches >= 1);
    assert(pcb->cpu_time_ms > 0.0);
    assert(pcb->pc_unit >= 4.0 - 1e-6);
    assert(pcb->turnaround_ms >= pcb->wait_time_ms);
    assert(strcmp(pcb->last_save_reason, "COMPLETE") == 0);
    assert(snap.metrics.orders_completed == 1);
    assert(fabs(snap.items[0].total_qty - 46.0) < 1e-6);

    bool saw_save = false, saw_restore = false;
    for (int i = 0; i < snap.trace_count; i++) {
        if (strcmp(snap.trace_events[i].category, "PCB_SAVE") == 0) saw_save = true;
        if (strcmp(snap.trace_events[i].category, "PCB_RESTORE") == 0) saw_restore = true;
    }
    assert(saw_save && saw_restore);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 11. Non-Blocking Defer -> WAITING Queue -> Lock Unlock Signal & Turn Token */
static void test_nonblocking_defer_and_semaphores(void) {
    printf("[TEST 11] Non-Blocking Defer (WAITING), Mutex Signal, Turn Token & Semaphores...\n");
    WsSchedAlgo algos[3] = { WS_ALGO_FCFS, WS_ALGO_FCFS, WS_ALGO_FCFS };
    /* Pathway cap=2, Packing cap=1 with 3 robots so counting semaphores truly bound access! */
    WsWarehouse *wh = waresync_create("DeferSemWH", 3, algos, 2, 1);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Rice", "kg", 60.0, 5.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "Oil", "L", 60.0, 5.0) == WS_OK);
    assert(waresync_admin_add_item(wh, "Salt", "kg", 60.0, 5.0) == WS_OK);
    assert(waresync_set_deadlock_prevention(wh, true) == WS_OK);
    assert(waresync_set_sim_speed(wh, 4.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    /* Submit two orders contending on Rice plus two uncontended orders (Oil & Salt).
     * Robot 2 must NOT sit idle on Rice when Oil/Salt orders are ready! */
    assert(waresync_submit_order(wh, "Rice", 6.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Rice", 2.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Oil", 2.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Salt", 2.0, 5, NULL) == WS_OK);

    /* While running, verify pathway/packing semaphore counts never exceed capacity */
    int elapsed = 0;
    while (elapsed < 12000) {
        WsSnapshot s;
        assert(waresync_get_snapshot(wh, &s) == WS_OK);
        assert(s.pathway_used <= 2);
        assert(s.packing_used <= 1);
        int done = s.metrics.orders_completed + s.metrics.orders_failed_stock;
        int q = s.pending_queue_count + s.waiting_order_count + s.scheduled_count;
        waresync_free_snapshot(&s);
        if (done >= 4 && q == 0) break;
        sleep_ms(20);
        elapsed += 20;
    }

    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 4);
    assert(snap.waiting_order_count == 0);
    assert(snap.pathway_used == 0 && snap.packing_used == 0);
    assert(fabs(snap.items[0].total_qty - 52.0) < 1e-4);
    assert(fabs(snap.items[1].total_qty - 58.0) < 1e-4);
    assert(fabs(snap.items[2].total_qty - 58.0) < 1e-4);
    assert(fabs(snap.items[0].reserved_qty) < 1e-6);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

/* 12. Pause-Safe Sim-Time Aging + RR Reservation Preservation */
static void test_sim_aging_and_rr_reservation_atomicity(void) {
    printf("[TEST 12] Sim-Time Aging (pause freeze) & RR Reservation Atomicity...\n");
    WsSchedAlgo algos[2] = { WS_ALGO_PRIORITY, WS_ALGO_PRIORITY };
    WsWarehouse *wh = waresync_create("AgingWH", 2, algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Wheat", "kg", 20.0, 5.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);
    assert(waresync_pause(wh) == WS_OK);

    int oid = -1;
    assert(waresync_submit_order(wh, "Wheat", 2.0, 2, &oid) == WS_OK);
    sleep_ms(500); /* Wait half a second while PAUSED -> aging MUST NOT boost! */
    WsSnapshot snap;
    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.ready_count == 1);
    assert(snap.ready_orders[0].aging_boost == 0);
    assert(snap.ready_orders[0].priority == 2);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);

    /* Now verify RR keeps remaining reserved_qty across preemption so a late competing
     * order cannot steal the remaining stock mid-order and cause partial deduction! */
    WsSchedAlgo rr_algos[2] = { WS_ALGO_RR, WS_ALGO_RR };
    wh = waresync_create("RRAtomWH", 2, rr_algos, 2, 2);
    assert(wh != NULL);
    assert(waresync_admin_add_item(wh, "Diesel", "L", 10.0, 2.0) == WS_OK);
    assert(waresync_set_sim_speed(wh, 2.0) == WS_OK);
    assert(waresync_start(wh) == WS_OK);

    /* Submit two orders totaling 14 L against 10 L stock:
     * Exactly ONE must succeed (7 L or 7 L -> 3 L left), the other must fail cleanly! */
    assert(waresync_submit_order(wh, "Diesel", 7.0, 5, NULL) == WS_OK);
    assert(waresync_submit_order(wh, "Diesel", 7.0, 5, NULL) == WS_OK);
    wait_until_finished(wh, 2, 10000);

    assert(waresync_get_snapshot(wh, &snap) == WS_OK);
    assert(snap.metrics.orders_completed == 1);
    assert(snap.metrics.orders_failed_stock == 1);
    assert(fabs(snap.items[0].total_qty - 3.0) < 1e-4);
    assert(fabs(snap.items[0].reserved_qty) < 1e-6);
    waresync_free_snapshot(&snap);

    assert(waresync_stop(wh) == WS_OK);
    waresync_destroy(wh);
    printf("  PASS\n");
}

int main(void) {
    test_inventory_guard_and_save_load();
    test_mutex_oversell_protection();
    test_prevention_on_50_inverted_orders();
    test_wfg_acyclic_deadlock_and_recovery();
    test_speed_clamping_8x();
    test_manual_intake_and_pause_freeze();
    test_rr_and_ipc();
    test_file_persistence_and_hash_dsa();
    test_per_warehouse_activity_logs();
    test_pcb_context_switch_lifecycle();
    test_nonblocking_defer_and_semaphores();
    test_sim_aging_and_rr_reservation_atomicity();
    printf("\nALL 12 WARESYNC OS, CONCURRENCY, PCB, DSA & PERSISTENCE TESTS PASSED!\n");
    return 0;
}
