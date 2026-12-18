# WareSync Core Engine — Team & GUI Integration Guide

Welcome to **WareSync — Automated Warehouse & Robot Task Manager** (Operating Systems Lab Semester Project).

This repository contains the **core C backend library (`libwaresync.a`)**, a **CLI interactive simulator (`waresync_cli`)**, and an **automated test suite (`test_waresync`)** targeting **Ubuntu/Linux (GCC + POSIX)**.

---

## 1. Project Structure

```text
waresync/
├── include/
│   ├── waresync.h            # Public C API for GUI & CLI integration
│   └── ws_internal.h         # Internal module declarations
├── src/
│   ├── warehouse.c           # Create/Save/Load .txt, dynamic memory, inventory CRUD
│   ├── scheduler.c           # Bounded queue, FCFS/SJF/Priority/RR, aging (anti-starvation)
│   ├── resource_mgr.c        # Mutexes, semaphores (pathways & packing), deadlock demo/prevention
│   ├── engine.c              # Pthread robot workers, fork()+pipe() IPC, GUI snapshot API
│   └── main_cli.c            # Interactive terminal simulator
├── tests/
│   └── test_waresync.c       # Automated unit, concurrency, IPC & deadlock test suite
├── data/
│   └── sample_warehouse.txt  # Ready-to-load sample warehouse file
├── Makefile                  # Builds library, CLI, tests, and ASan/UBSan checks
└── TEAM_GUIDE.md             # This guide
```

---

## 2. Building & Running on Ubuntu

Open a terminal in the project root and run:

```bash
make              # Builds build/libwaresync.a, build/waresync_cli, build/test_waresync
make run          # Launches the interactive CLI simulator
make test         # Runs the automated test suite
make test-asan    # Runs tests with AddressSanitizer + UndefinedBehaviorSanitizer
make clean        # Cleans build artifacts
```

To link the core library into your GUI (e.g., Raylib, SDL2, or GTK):
```bash
gcc your_gui.c -Iinclude build/libwaresync.a -pthread -lm -lraylib -o waresync_gui
```

---

## 3. Warehouse `.txt` File Format

Used by **Create Warehouse (Save)** and **Load Warehouse from File**:

```text
Lahore Central Warehouse
4
FCFS SJF PRIORITY RR
White Sugar 50.00
Basmati Rice 120.00
Cooking Oil 40.00
```

- **Line 1**: Warehouse name
- **Line 2**: Number of robots (`N`)
- **Line 3**: Space-separated scheduling algorithms for each robot (`FCFS`, `SJF`, `PRIORITY`, `RR`)
- **Lines 4+**: `<Item Name> <Quantity in kg>` (multi-word item names are supported)

---

## 4. GUI Integration Cheat Sheet

Include `#include "waresync.h"` in your GUI source files.

### A. Startup Screen (Two Options)
- **Create New Warehouse**:
  ```c
  WsSchedAlgo algos[] = { WS_ALGO_FCFS, WS_ALGO_SJF, WS_ALGO_RR };
  WsWarehouse *wh = waresync_create("MyWarehouse", 3, algos, 2, 2);
  waresync_add_item(wh, "White Sugar", 50.0);
  waresync_save_file(wh, "data/my_warehouse.txt");
  waresync_start(wh);
  ```
- **Load Existing Warehouse**:
  ```c
  WsStatus st;
  WsWarehouse *wh = waresync_load_file("data/sample_warehouse.txt", &st);
  if (wh) waresync_start(wh);
  ```

### B. Inventory Table (Add / Edit / Remove)
- `waresync_add_item(wh, name, qty_kg)`
- `waresync_update_item(wh, name, new_qty_kg)`
- `waresync_remove_item(wh, name)`

### C. Customer Orders & Batch / IPC Generation
- **Single Real-Time Order** (from dropdown + quantity input):
  ```c
  int order_id = -1;
  waresync_submit_order(wh, "White Sugar", 5.0, 5, &order_id);
  ```
- **Batch Timestamped Orders** (10–30 orders with `delay_ms` offsets):
  ```c
  waresync_submit_batch_orders(wh, specs_array, count);
  ```
- **IPC Child Process Generator (`fork()` + `pipe()` + `waitpid()`)**:
  ```c
  waresync_run_ipc_order_generator(wh, specs_array, count);
  ```

### D. Scheduling & Deadlock Controls
- **Global Algorithm Dropdown**: `waresync_set_global_algo(wh, true, WS_ALGO_RR);` (pass `false` to revert to per-robot algorithms)
- **Per-Robot Algorithm**: `waresync_set_robot_algo(wh, robot_id, WS_ALGO_SJF);`
- **Deadlock Prevention Toggle**: `waresync_set_deadlock_prevention(wh, true);` (`false` triggers the circular-wait deadlock demo)

### E. 2.5D Render Loop (Thread-Safe Snapshot)
Never read `wh->robots` or `wh->inventory` directly while the simulation is running. Call `waresync_get_snapshot()` once per frame:

```c
WsSnapshot snap;
if (waresync_get_snapshot(wh, &snap) == WS_OK) {
    // Render snap.items[0..snap.item_count-1]
    // Render snap.robots[0..snap.robot_count-1] (state, progress_pct, current_item)
    // Render snap.orders[0..snap.order_count-1]
    // Render snap.metrics (completed, failed_stock, avg_waiting_ms, context_switches)
    waresync_free_snapshot(&snap);
}
```

### F. Shutdown
```c
waresync_stop(wh);
waresync_destroy(wh);
```

---

## 5. OS Concepts Implemented

| OS Concept | Implementation |
|---|---|
| **Process Creation & IPC** | `fork()`, `pipe()`, `waitpid()` in `waresync_run_ipc_order_generator()` |
| **Multithreading** | Independent `pthread_t` worker per robot + priority aging thread |
| **Producer-Consumer** | Bounded `WsOrderQueue` with `pthread_mutex_t` + `pthread_cond_t` |
| **CPU Scheduling** | `FCFS`, `SJF`, `PRIORITY` (with aging), `RR` (quantum preemption + context switches) |
| **Mutexes & Critical Sections** | Atomic inventory reservation (`ws_inventory_reserve`) prevents overselling |
| **Semaphores** | `sem_t` limits concurrent access to pathway zones & packing stations |
| **Deadlock & Prevention** | Strict `Pathway -> Packing` ordering vs. circular-wait demo with `pthread_mutex_timedlock` |
| **Starvation Prevention** | Time-based priority aging (`ws_queue_apply_aging`) |
