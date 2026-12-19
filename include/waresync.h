#ifndef WARESYNC_H
#define WARESYNC_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * WareSync Core Engine - Public API
 * Target: Ubuntu/Linux (GCC, POSIX pthreads, semaphores, fork/pipe)
 * ============================================================================ */

#define WS_MAX_NAME_LEN        64
#define WS_MAX_PATH_LEN        256
#define WS_MAX_QUEUE_CAP       128
#define WS_DEFAULT_QUEUE_CAP   64
#define WS_MAX_ORDER_HISTORY   256
#define WS_MAX_SHELF_LOCKS     16
#define WS_DEFAULT_QUANTUM_MS  150
#define WS_STEP_WORK_MS        100

/* Status / Error codes */
typedef enum {
    WS_OK = 0,
    WS_ERR_INVALID_ARG = -1,
    WS_ERR_NOMEM = -2,
    WS_ERR_IO = -3,
    WS_ERR_PARSE = -4,
    WS_ERR_NOT_FOUND = -5,
    WS_ERR_DUPLICATE = -6,
    WS_ERR_INSUFFICIENT_STOCK = -7,
    WS_ERR_QUEUE_FULL = -8,
    WS_ERR_ALREADY_RUNNING = -9,
    WS_ERR_NOT_RUNNING = -10,
    WS_ERR_DEADLOCK_DETECTED = -11,
    WS_ERR_IPC = -12
} WsStatus;

/* CPU Scheduling Algorithms */
typedef enum {
    WS_ALGO_FCFS = 0,
    WS_ALGO_SJF = 1,
    WS_ALGO_PRIORITY = 2,
    WS_ALGO_RR = 3
} WsSchedAlgo;

/* Robot lifecycle states (for GUI rendering & monitoring) */
typedef enum {
    WS_ROBOT_IDLE = 0,
    WS_ROBOT_MOVING_TO_SHELF,
    WS_ROBOT_PICKING,
    WS_ROBOT_WAITING_RESOURCE,
    WS_ROBOT_PACKING,
    WS_ROBOT_DELIVERING,
    WS_ROBOT_PREEMPTED,
    WS_ROBOT_STOPPED
} WsRobotState;

/* Order lifecycle states */
typedef enum {
    WS_ORDER_PENDING = 0,
    WS_ORDER_IN_PROGRESS,
    WS_ORDER_COMPLETED,
    WS_ORDER_FAILED_STOCK,
    WS_ORDER_FAILED_DEADLOCK
} WsOrderState;

/* Inventory item (no extra classification, per spec) */
typedef struct {
    char name[WS_MAX_NAME_LEN];
    double quantity_kg;
} WsItem;

/* Customer order / robot task */
typedef struct {
    int id;
    char item_name[WS_MAX_NAME_LEN];
    double quantity_kg;
    int priority;               /* Higher value = higher priority (1..10) */
    int base_priority;          /* Original priority before aging */
    int burst_ms;               /* Estimated work duration in ms */
    int remaining_ms;           /* Remaining work for Round Robin preemption */
    uint64_t arrival_ms;        /* Timestamp relative to simulation start */
    uint64_t start_ms;          /* First execution timestamp */
    uint64_t finish_ms;         /* Completion timestamp */
    int assigned_robot_id;      /* -1 if unassigned */
    WsOrderState state;
    bool started;
} WsOrder;

/* Batch order entry (for scheduled/timestamped bursts of 10-30+ orders) */
typedef struct {
    char item_name[WS_MAX_NAME_LEN];
    double quantity_kg;
    int priority;
    uint32_t delay_ms;          /* Offset from batch submission */
} WsBatchOrderSpec;

/* Robot configuration & runtime state */
typedef struct {
    int id;
    WsSchedAlgo algo;
    WsRobotState state;
    int current_order_id;
    char current_item[WS_MAX_NAME_LEN];
    double current_qty_kg;
    int progress_pct;           /* 0..100 for 2.5D GUI animation */
    int tasks_completed;
    int context_switches;
    pthread_t thread;
    bool active;
    void *system_ptr;           /* Back-pointer to WsWarehouse */
} WsRobot;

/* Resource Manager (Mutexes, Semaphores, Deadlock Demo/Prevention) */
typedef struct {
    pthread_mutex_t shelf_mutexes[WS_MAX_SHELF_LOCKS]; /* Per-shelf locks */
    pthread_mutex_t pathway_mutex;   /* Resource A */
    pthread_mutex_t packing_mutex;   /* Resource B */
    sem_t pathway_slots;             /* Limited pathway capacity */
    sem_t packing_slots;             /* Limited packing station capacity */
    int pathway_capacity;
    int packing_capacity;
    atomic_bool prevent_deadlock;    /* true = strict Shelf->Pathway->Packing ordering */
    atomic_bool deadlock_detected;
    atomic_int deadlock_events;
} WsResourceMgr;

/* Scheduling & Simulation Metrics */
typedef struct {
    int total_orders_submitted;
    int orders_completed;
    int orders_failed_stock;
    int orders_failed_deadlock;
    int total_context_switches;
    double avg_waiting_ms;
    double avg_turnaround_ms;
    double total_waiting_ms;
    double total_turnaround_ms;
    int completed_for_metrics;
} WsMetrics;

/* Bounded Producer-Consumer Task Queue */
typedef struct {
    WsOrder *items;
    int capacity;
    int count;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
} WsOrderQueue;

/* Main Warehouse System */
typedef struct {
    char name[WS_MAX_NAME_LEN];

    /* Dynamic inventory table */
    WsItem *inventory;
    int item_count;
    int item_capacity;
    pthread_mutex_t inventory_mutex;

    /* Dynamic robot fleet */
    WsRobot *robots;
    int robot_count;
    pthread_mutex_t robot_mutex;

    /* Global scheduling override */
    bool use_global_algo;
    WsSchedAlgo global_algo;
    int rr_quantum_ms;

    /* Producer-consumer order queue */
    WsOrderQueue queue;

    /* Order history / tracking (in-memory for GUI & metrics) */
    WsOrder *orders;
    int order_count;
    int order_capacity;
    int next_order_id;
    pthread_mutex_t orders_mutex;

    /* Resource management & synchronization */
    WsResourceMgr resources;

    /* Metrics */
    WsMetrics metrics;
    pthread_mutex_t metrics_mutex;

    /* Simulation lifecycle */
    bool running;
    atomic_bool stop_requested;
    uint64_t sim_start_ms;
    pthread_t aging_thread;
} WsWarehouse;

/* Thread-safe Snapshot for 2.5D GUI Polling (copy-out, lock-free to render) */
typedef struct {
    char warehouse_name[WS_MAX_NAME_LEN];
    bool running;
    bool prevent_deadlock;
    bool deadlock_detected;
    bool use_global_algo;
    WsSchedAlgo global_algo;
    int pending_queue_count;
    int item_count;
    WsItem *items;              /* Caller-freed via waresync_free_snapshot() */
    int robot_count;
    WsRobot *robots;            /* Caller-freed via waresync_free_snapshot() */
    int order_count;
    WsOrder *orders;            /* Caller-freed via waresync_free_snapshot() */
    WsMetrics metrics;
} WsSnapshot;

/* ============================================================================
 * 1. Warehouse Lifecycle & File I/O (Create / Save / Load)
 * ============================================================================ */

WsWarehouse *waresync_create(const char *name,
                             int robot_count,
                             const WsSchedAlgo *robot_algos,
                             int pathway_cap,
                             int packing_cap);

void waresync_destroy(WsWarehouse *wh);

WsStatus waresync_save_file(WsWarehouse *wh, const char *filepath);
WsWarehouse *waresync_load_file(const char *filepath, WsStatus *out_status);

/* ============================================================================
 * 2. Inventory Management (CRUD - Thread-Safe)
 * ============================================================================ */

WsStatus waresync_add_item(WsWarehouse *wh, const char *item_name, double quantity_kg);
WsStatus waresync_update_item(WsWarehouse *wh, const char *item_name, double new_quantity_kg);
WsStatus waresync_remove_item(WsWarehouse *wh, const char *item_name);
WsStatus waresync_get_item_qty(WsWarehouse *wh, const char *item_name, double *out_qty);

/* ============================================================================
 * 3. Scheduling & Resource Configuration
 * ============================================================================ */

WsStatus waresync_set_robot_algo(WsWarehouse *wh, int robot_id, WsSchedAlgo algo);
WsStatus waresync_set_global_algo(WsWarehouse *wh, bool enable, WsSchedAlgo algo);
WsStatus waresync_set_rr_quantum(WsWarehouse *wh, int quantum_ms);
WsStatus waresync_set_deadlock_prevention(WsWarehouse *wh, bool enable);

/* ============================================================================
 * 4. Simulation Engine, Order Submission & IPC
 * ============================================================================ */

WsStatus waresync_start(WsWarehouse *wh);
WsStatus waresync_stop(WsWarehouse *wh);

/* Real-time single order submission */
WsStatus waresync_submit_order(WsWarehouse *wh,
                               const char *item_name,
                               double quantity_kg,
                               int priority,
                               int *out_order_id);

/* Batch/scheduled order submission (with relative timestamps) */
WsStatus waresync_submit_batch_orders(WsWarehouse *wh,
                                      const WsBatchOrderSpec *specs,
                                      int count);

/* IPC via fork() + pipe() + waitpid(): child process generates orders over pipe */
WsStatus waresync_run_ipc_order_generator(WsWarehouse *wh,
                                          const WsBatchOrderSpec *specs,
                                          int count);

/* ============================================================================
 * 5. GUI Snapshot & Helpers
 * ============================================================================ */

WsStatus waresync_get_snapshot(WsWarehouse *wh, WsSnapshot *out_snap);
void waresync_free_snapshot(WsSnapshot *snap);

const char *waresync_algo_to_str(WsSchedAlgo algo);
bool waresync_str_to_algo(const char *str, WsSchedAlgo *out_algo);
const char *waresync_robot_state_to_str(WsRobotState state);
const char *waresync_order_state_to_str(WsOrderState state);
const char *waresync_status_to_str(WsStatus status);
uint64_t waresync_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* WARESYNC_H */
