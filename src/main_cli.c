#include "waresync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void read_line(char *buf, size_t sz) {
    if (!fgets(buf, (int)sz, stdin)) {
        buf[0] = '\0';
        return;
    }
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
        buf[--len] = '\0';
    }
}

static int read_int(const char *prompt, int fallback) {
    char buf[64];
    printf("%s", prompt);
    read_line(buf, sizeof(buf));
    if (buf[0] == '\0') return fallback;
    char *end = NULL;
    long val = strtol(buf, &end, 10);
    if (end == buf || *end != '\0') return fallback;
    return (int)val;
}

static double read_double(const char *prompt, double fallback) {
    char buf[64];
    printf("%s", prompt);
    read_line(buf, sizeof(buf));
    if (buf[0] == '\0') return fallback;
    char *end = NULL;
    double val = strtod(buf, &end);
    if (end == buf || *end != '\0') return fallback;
    return val;
}

static WsSchedAlgo prompt_algo(const char *label) {
    char buf[32];
    while (1) {
        printf("%s (FCFS / SJF / PRIORITY / RR): ", label);
        read_line(buf, sizeof(buf));
        WsSchedAlgo algo;
        if (waresync_str_to_algo(buf, &algo)) {
            return algo;
        }
        printf("  Invalid algorithm. Try FCFS, SJF, PRIORITY, or RR.\n");
    }
}

static void print_snapshot(WsWarehouse *wh) {
    WsSnapshot snap;
    if (waresync_get_snapshot(wh, &snap) != WS_OK) return;

    printf("\n============================================================\n");
    printf(" Warehouse: %-20s | Running: %s | Deadlock Guard: %s\n",
           snap.warehouse_name,
           snap.running ? "YES" : "NO",
           snap.prevent_deadlock ? "ON" : "OFF (DEMO)");
    printf(" Mode: %s", snap.use_global_algo ? "GLOBAL (" : "PER-ROBOT");
    if (snap.use_global_algo) {
        printf("%s)", waresync_algo_to_str(snap.global_algo));
    }
    printf(" | Pending Queue: %d | Deadlock Detected: %s\n",
           snap.pending_queue_count,
           snap.deadlock_detected ? "YES" : "NO");
    printf("------------------------------------------------------------\n");
    printf(" INVENTORY (%d items):\n", snap.item_count);
    for (int i = 0; i < snap.item_count; i++) {
        printf("   - %-24s : %.2f kg\n", snap.items[i].name, snap.items[i].quantity_kg);
    }
    printf("------------------------------------------------------------\n");
    printf(" ROBOTS (%d):\n", snap.robot_count);
    for (int i = 0; i < snap.robot_count; i++) {
        const WsRobot *r = &snap.robots[i];
        printf("   [R%d | %-8s] %-16s | Order: %-3d | Done: %-2d | CS: %-2d | %3d%%\n",
               r->id,
               waresync_algo_to_str(r->algo),
               waresync_robot_state_to_str(r->state),
               r->current_order_id,
               r->tasks_completed,
               r->context_switches,
               r->progress_pct);
    }
    printf("------------------------------------------------------------\n");
    printf(" METRICS: Submitted=%d | Completed=%d | StockFail=%d | DeadlockFail=%d\n",
           snap.metrics.total_orders_submitted,
           snap.metrics.orders_completed,
           snap.metrics.orders_failed_stock,
           snap.metrics.orders_failed_deadlock);
    printf("          AvgWait=%.1f ms | AvgTurnaround=%.1f ms | ContextSwitches=%d\n",
           snap.metrics.avg_waiting_ms,
           snap.metrics.avg_turnaround_ms,
           snap.metrics.total_context_switches);
    printf("============================================================\n");

    waresync_free_snapshot(&snap);
}

static WsWarehouse *wizard_create_warehouse(void) {
    char name[WS_MAX_NAME_LEN];
    printf("Enter warehouse name: ");
    read_line(name, sizeof(name));
    if (name[0] == '\0') snprintf(name, sizeof(name), "MainWarehouse");

    int rcount = read_int("Enter number of robots (e.g. 3): ", 3);
    if (rcount <= 0) rcount = 1;

    WsSchedAlgo *algos = (WsSchedAlgo *)calloc((size_t)rcount, sizeof(WsSchedAlgo));
    for (int i = 0; i < rcount; i++) {
        char lbl[48];
        snprintf(lbl, sizeof(lbl), "  Algorithm for Robot %d", i + 1);
        algos[i] = prompt_algo(lbl);
    }

    WsWarehouse *wh = waresync_create(name, rcount, algos, 2, 2);
    free(algos);
    if (!wh) return NULL;

    printf("\nNow add initial inventory items (enter blank name to finish):\n");
    while (1) {
        char item[WS_MAX_NAME_LEN];
        printf("  Item name: ");
        read_line(item, sizeof(item));
        if (item[0] == '\0') break;
        double qty = read_double("  Quantity (kg): ", 0.0);
        WsStatus st = waresync_add_item(wh, item, qty);
        if (st != WS_OK) {
            printf("  Error adding item: %s\n", waresync_status_to_str(st));
        }
    }

    char save_path[WS_MAX_PATH_LEN];
    printf("Save configuration to .txt file (blank to skip, e.g. data/my_wh.txt): ");
    read_line(save_path, sizeof(save_path));
    if (save_path[0] != '\0') {
        WsStatus st = waresync_save_file(wh, save_path);
        printf("Save status: %s\n", waresync_status_to_str(st));
    }

    return wh;
}

static WsWarehouse *wizard_load_warehouse(void) {
    char path[WS_MAX_PATH_LEN];
    printf("Enter .txt file path (default: data/sample_warehouse.txt): ");
    read_line(path, sizeof(path));
    if (path[0] == '\0') snprintf(path, sizeof(path), "data/sample_warehouse.txt");

    WsStatus st = WS_OK;
    WsWarehouse *wh = waresync_load_file(path, &st);
    if (!wh) {
        printf("Failed to load '%s': %s\n", path, waresync_status_to_str(st));
        return NULL;
    }
    printf("Loaded warehouse '%s' successfully!\n", wh->name);
    return wh;
}

int main(void) {
    printf("=== WareSync: Automated Warehouse & Robot Task Manager ===\n");
    printf("1. Create New Warehouse\n");
    printf("2. Load Existing Warehouse from File\n");
    int choice = read_int("Select option (1 or 2): ", 1);

    WsWarehouse *wh = (choice == 2) ? wizard_load_warehouse() : wizard_create_warehouse();
    if (!wh) {
        printf("Exiting due to initialization failure.\n");
        return 1;
    }

    if (waresync_start(wh) != WS_OK) {
        printf("Failed to start simulation.\n");
        waresync_destroy(wh);
        return 1;
    }

    int running_cli = 1;
    while (running_cli) {
        printf("\n--- Simulation Menu ---\n");
        printf("1. View Live Status & Metrics\n");
        printf("2. Submit Single Real-Time Order\n");
        printf("3. Submit Batch Orders (with timestamps)\n");
        printf("4. Run IPC Child Process Order Generator (fork + pipe)\n");
        printf("5. Add / Update / Remove Inventory Item\n");
        printf("6. Change Scheduling Algorithm\n");
        printf("7. Toggle Deadlock Prevention (Safe vs. Circular Wait Demo)\n");
        printf("8. Save Warehouse to .txt File\n");
        printf("0. Stop Simulation & Exit\n");

        int cmd = read_int("Choice: ", -1);
        switch (cmd) {
            case 1:
                print_snapshot(wh);
                break;
            case 2: {
                char item[WS_MAX_NAME_LEN];
                printf("Item name: ");
                read_line(item, sizeof(item));
                double qty = read_double("Quantity (kg): ", 1.0);
                int prio = read_int("Priority (1-10): ", 5);
                int oid = -1;
                WsStatus st = waresync_submit_order(wh, item, qty, prio, &oid);
                printf("Submit Order #%d -> %s\n", oid, waresync_status_to_str(st));
                break;
            }
            case 3: {
                int n = read_int("How many batch orders (1..20)? ", 5);
                if (n < 1) n = 1;
                if (n > 20) n = 20;
                WsBatchOrderSpec specs[20];
                for (int i = 0; i < n; i++) {
                    printf("Order %d/%d item name: ", i + 1, n);
                    read_line(specs[i].item_name, WS_MAX_NAME_LEN);
                    specs[i].quantity_kg = read_double("  Quantity (kg): ", 1.0);
                    specs[i].priority = read_int("  Priority (1-10): ", 5);
                    specs[i].delay_ms = (uint32_t)read_int("  Delay timestamp (ms): ", i * 100);
                }
                WsStatus st = waresync_submit_batch_orders(wh, specs, n);
                printf("Batch submit status: %s\n", waresync_status_to_str(st));
                break;
            }
            case 4: {
                WsSnapshot snap;
                waresync_get_snapshot(wh, &snap);
                if (snap.item_count == 0) {
                    printf("No inventory items to generate IPC orders for.\n");
                    waresync_free_snapshot(&snap);
                    break;
                }
                WsBatchOrderSpec ipc_specs[3];
                for (int i = 0; i < 3; i++) {
                    snprintf(ipc_specs[i].item_name, WS_MAX_NAME_LEN, "%s",
                             snap.items[i % snap.item_count].name);
                    ipc_specs[i].quantity_kg = 1.0;
                    ipc_specs[i].priority = 5 + i;
                    ipc_specs[i].delay_ms = 0;
                }
                waresync_free_snapshot(&snap);
                WsStatus st = waresync_run_ipc_order_generator(wh, ipc_specs, 3);
                printf("IPC fork()+pipe() generator: %s\n", waresync_status_to_str(st));
                break;
            }
            case 5: {
                int sub = read_int("1=Add, 2=Update, 3=Remove: ", 1);
                char item[WS_MAX_NAME_LEN];
                printf("Item name: ");
                read_line(item, sizeof(item));
                if (sub == 1) {
                    double q = read_double("Quantity (kg): ", 10.0);
                    printf("%s\n", waresync_status_to_str(waresync_add_item(wh, item, q)));
                } else if (sub == 2) {
                    double q = read_double("New quantity (kg): ", 10.0);
                    printf("%s\n", waresync_status_to_str(waresync_update_item(wh, item, q)));
                } else if (sub == 3) {
                    printf("%s\n", waresync_status_to_str(waresync_remove_item(wh, item)));
                }
                break;
            }
            case 6: {
                int mode = read_int("1=Global override, 2=Per-robot: ", 1);
                if (mode == 1) {
                    int en = read_int("Enable global override? (1=Yes, 0=No): ", 1);
                    WsSchedAlgo a = en ? prompt_algo("Global algorithm") : WS_ALGO_FCFS;
                    waresync_set_global_algo(wh, en != 0, a);
                } else {
                    int rid = read_int("Robot ID: ", 1);
                    WsSchedAlgo a = prompt_algo("Robot algorithm");
                    printf("%s\n", waresync_status_to_str(waresync_set_robot_algo(wh, rid, a)));
                }
                break;
            }
            case 7: {
                int en = read_int("Deadlock Prevention (1=ON/Safe, 0=OFF/Demo Circular Wait): ", 1);
                waresync_set_deadlock_prevention(wh, en != 0);
                printf("Deadlock prevention is now %s.\n", en ? "ON" : "OFF (Demo)");
                break;
            }
            case 8: {
                char path[WS_MAX_PATH_LEN];
                printf("Save file path: ");
                read_line(path, sizeof(path));
                printf("Save: %s\n", waresync_status_to_str(waresync_save_file(wh, path)));
                break;
            }
            case 0:
                running_cli = 0;
                break;
            default:
                printf("Invalid option.\n");
        }
    }

    waresync_stop(wh);
    waresync_destroy(wh);
    printf("WareSync stopped cleanly.\n");
    return 0;
}
