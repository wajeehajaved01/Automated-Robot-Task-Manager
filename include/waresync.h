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
 * Target: Linux/Ubuntu & Windows UCRT64 (GCC, POSIX pthreads, semaphores, IPC)
 * ============================================================================ */

#define WS_MAX_NAME_LEN         64
#define WS_MAX_UNIT_LEN         16
#define WS_MAX_PATH_LEN         256
#define WS_MAX_QUEUE_CAP        256
#define WS_DEFAULT_QUEUE_CAP    128
#define WS_MAX_WAITING_ORDERS   128
#define WS_MAX_ORDER_HISTORY    512
#define WS_MAX_SCHEDULED_ORDERS 256
#define WS_MAX_ORDER_LINES      16
#define WS_MAX_ITEMS            64
#define WS_MAX_ROBOTS_TRACKED   32
#define WS_MAX_SHELF_LOCKS      16
#define WS_MIN_RESOURCE_CAP     2
#define WS_MAX_RESOURCE_CAP     16
#define WS_MAX_TRACE_LOG        512     /* Must remain power of 2 for O(1) bitmask wrap */
#define WS_TRACE_LOG_MASK       (WS_MAX_TRACE_LOG - 1)
#define WS_MAX_CYCLE_TEXT       256
/* 500 ms * min robot base_pick_rate (2.0 unit/s) = 1.0 full unit per RR slice */
#define WS_DEFAULT_QUANTUM_MS   500
#define WS_MAX_BURST_MS         60000
#define WS_WAIT_TURN_LEASE_SEC  3.0
#define WS_STEP_WORK_MS         100
#define WS_DEFAULT_THRESHOLD    10.0
#define WS_MIN_SIM_SPEED        0.25
#define WS_MAX_SIM_SPEED        8.0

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
    WS_ERR_IPC = -12,
    WS_ERR_LOCKED_STOCK = -13,
    WS_ERR_CONFIG_LOCKED = -14
} WsStatus;

/* CPU Scheduling Algorithms */
typedef enum {
    WS_ALGO_FCFS = 0,
    WS_ALGO_SJF = 1,
    WS_ALGO_PRIORITY = 2,
    WS_ALGO_RR = 3
} WsSchedAlgo;

/* Robot lifecycle states (semantic states for UI badges & monitoring) */
typedef enum {
    WS_ROBOT_IDLE = 0,
    WS_ROBOT_MOVING_TO_SHELF,   /* Displayed as ACQUIRING LOCK */
    WS_ROBOT_PICKING,
    WS_ROBOT_WAITING_RESOURCE,  /* Displayed as BLOCKED */
    WS_ROBOT_PACKING,           /* Displayed as PACKAGING */
    WS_ROBOT_DELIVERING,
    WS_ROBOT_PREEMPTED,
    WS_ROBOT_STOPPED,
    WS_ROBOT_DEADLOCKED,
    WS_ROBOT_FAILED
} WsRobotState;

/* Order lifecycle states */
typedef enum {
    WS_ORDER_PENDING = 0,
    WS_ORDER_IN_PROGRESS,
    WS_ORDER_COMPLETED,
    WS_ORDER_FAILED_STOCK,
    WS_ORDER_FAILED_DEADLOCK,
    WS_ORDER_SCHEDULED
} WsOrderState;

/* Inventory item (copy-safe value struct; mutex lives in WsItemLock pool) */
typedef struct {
    int id;                                 /* Stable canonical ID (0..WS_MAX_ITEMS-1) */
    char name[WS_MAX_NAME_LEN];
    char unit[WS_MAX_UNIT_LEN];             /* e.g. "kg", "units", "L", "boxes" */
    double total_qty;                       /* Physical total stock in warehouse */
    double reserved_qty;                    /* Currently reserved/locked by active orders */
    double available_qty;                   /* total_qty - reserved_qty (never < 0) */
    double quantity_kg;                     /* Legacy alias synced with available_qty */
    double low_stock_threshold;             /* Low-stock indicator threshold */
    int lock_holder_robot_id;               /* -1 if free, else robot ID holding mutex */
    int turn_order_id;                      /* -1 if free, else woken order ID with turn token */
    int waiting_robot_ids[WS_MAX_ROBOTS_TRACKED];
    int waiting_count;
    int queued_waiter_count;                /* Parked WS_PROC_WAITING orders awaiting this item */
    bool in_deadlock_cycle;
} WsItem;

/* Per-item mutex slot stored at a fixed address in WsWarehouse */
typedef struct {
    bool active;
    int item_id;
    pthread_mutex_t mutex;
    int holder_robot_id;
    int holder_order_id;
    int turn_order_id;                      /* Logical baton-pass token (prevents hijacking) */
    double turn_expires_sim_sec;            /* Lease expiry so a stalled waiter never blocks */
    int waiter_order_ids[WS_MAX_WAITING_ORDERS]; /* FIFO wait queue for this item */
    int waiter_count;
} WsItemLock;

/* Single line item inside a multi-item order */
typedef struct {
    int item_id;                            /* Resolved item ID, or -1 if unknown */
    char item_name[WS_MAX_NAME_LEN];
    char unit[WS_MAX_UNIT_LEN];
    double qty;                             /* Requested quantity */
    double picked_qty;                      /* Picked so far (clamped to qty) */
    double reserved_qty;                    /* Uncommitted reservation held under lock */
    bool locked;                            /* True while robot holds this item's mutex */
    bool reserved;                          /* True while reservation is active */
} WsOrderLine;

/* Input spec for creating a multi-item order line */
typedef struct {
    char item_name[WS_MAX_NAME_LEN];
    double qty;
} WsOrderLineSpec;

/* Textbook 5-state OS Process Lifecycle for each Order/Task PCB */
typedef enum {
    WS_PROC_NEW = 0,
    WS_PROC_READY,
    WS_PROC_RUNNING,
    WS_PROC_WAITING,
    WS_PROC_TERMINATED
} WsProcState;

/* Process Control Block (PCB) — saved/restored across every preemptive context switch */
typedef struct {
    int pid;                                /* Process ID (matches Order ID) */
    WsProcState state;                      /* NEW, READY, RUNNING, WAITING, TERMINATED */
    int assigned_cpu;                       /* Robot ID executing process (-1 if none) */
    int pc_line;                            /* Program Counter: current order line index */
    double pc_unit;                         /* Program Counter: units picked on current line */
    int total_lines;                        /* Total order lines (instruction count) */
    double cpu_time_ms;                     /* Cumulative CPU execution time across slices */
    double quantum_used_ms;                 /* Elapsed time in current RR slice */
    int quantum_limit_ms;                   /* Snapshot of RR time quantum limit */
    double wait_time_ms;                    /* Total waiting time */
    double turnaround_ms;                   /* Turnaround time upon termination */
    int context_switches;                   /* Times this PCB was saved/preempted */
    char held_locks[96];                    /* Mutex resources currently held */
    char waiting_lock[WS_MAX_NAME_LEN];     /* Mutex resource waited on (if WAITING) */
    char last_save_reason[32];              /* e.g. RR_PREEMPT, DEADLOCK_ROLLBACK, COMPLETE */
    char saved_ctx[96];                     /* Human-readable saved context summary */
} WsPCB;

/* Customer order / robot task */
typedef struct {
    int id;
    /* Legacy single-item mirrors of lines[0] for CLI/backward compatibility */
    char item_name[WS_MAX_NAME_LEN];
    double quantity_kg;

    /* Multi-item order lines */
    WsOrderLine lines[WS_MAX_ORDER_LINES];
    int line_count;

    int priority;                           /* Higher value = higher priority (1..10) */
    int base_priority;                      /* Original priority before aging */
    int burst_ms;                           /* Estimated work duration in ms */
    int remaining_ms;                       /* Remaining work for SJF / RR */
    double total_qty;                       /* Sum of requested line quantities */
    double picked_qty;                      /* Sum of picked line quantities */
    double progress_pct;                    /* 0.0..100.0 exact progress */

    uint64_t arrival_ms;                    /* Monotonic ms arrival timestamp */
    uint64_t start_ms;                      /* First execution timestamp */
    uint64_t finish_ms;                     /* Completion timestamp */
    double created_at_sec;                  /* Auto-stamped simTime on submission */
    double arrival_sim_sec;                 /* Sim-time ready-queue arrival (pause-safe aging) */
    double scheduled_arrival_sec;           /* Future arrival simTime (<= simTime => ready) */
    double finish_sim_sec;                  /* Completion/failure simTime */
    double retry_after_sec;                 /* Retry backoff after deadlock rollback */
    double wait_started_sim_sec;            /* Sim-time when parked in WAITING queue */

    int assigned_robot_id;                  /* -1 if unassigned */
    int waiting_item_id;                    /* -1 if not parked in WAITING queue */
    char waiting_item_name[WS_MAX_NAME_LEN];
    int wait_queue_pos;                     /* 1-based FIFO position in item wait queue */
    int defer_count;                        /* Times deferred on EBUSY (no idle waiting!) */
    int aging_boost;                        /* Current sim-time priority aging boost */
    int rollback_count;                     /* Number of deadlock rollbacks */
    char fail_reason[WS_MAX_NAME_LEN];      /* e.g. "INSUFFICIENT_STOCK" */
    WsOrderState state;
    bool started;
    bool has_waiter_turn;                   /* True when woken by lock signal with turn token */
    bool escalated;                         /* Multi-item anti-starvation escalation active */
    bool preempt_reserved;                  /* True when RR preemption retained reserved_qty */
    WsPCB pcb;                              /* Process Control Block for preemptive scheduling */
} WsOrder;

/* Batch order entry (legacy single-item scheduled bursts) */
typedef struct {
    char item_name[WS_MAX_NAME_LEN];
    double quantity_kg;
    int priority;
    uint32_t delay_ms;
} WsBatchOrderSpec;

/* Structured event/concurrency trace entry */
typedef struct {
    uint64_t seq;
    double sim_time_sec;
    char category[24];
    char message[192];
} WsTraceEvent;

/* Robot configuration & runtime state */
typedef struct {
    int id;
    WsSchedAlgo algo;
    WsRobotState state;
    double base_pick_rate;                  /* item unit/s at 1.0x sim speed */
    int current_order_id;
    char current_item[WS_MAX_NAME_LEN];     /* Current item name or summary */
    double current_qty_kg;
    int progress_pct;                       /* 0..100 integer mirror */
    double progress_exact_pct;              /* 0.0..100.0 exact */
    int tasks_completed;
    int context_switches;
    int rollback_count;
    int defer_count;                        /* Non-blocking defers (switched instead of waiting) */
    int signals_sent;                       /* Lock-unlock wakeup signals dispatched */

    /* Live lock visibility for Robot Fulfillment Bay & WFG */
    int held_item_ids[WS_MAX_ORDER_LINES];
    char held_item_names[WS_MAX_ORDER_LINES][WS_MAX_NAME_LEN];
    int held_count;
    int waiting_item_id;                    /* -1 if not blocked on any item */
    char waiting_item_name[WS_MAX_NAME_LEN];
    int target_item_id;                     /* Active shelf target for canvas animation (-1 if none) */
    char target_item_name[WS_MAX_NAME_LEN];
    bool in_pathway;                        /* Holding a pathway counting semaphore slot */
    bool in_packing;                        /* Holding a packing counting semaphore slot */
    bool in_deadlock_cycle;
    atomic_bool abort_for_recovery;

    /* Visual animation event hooks (monotonically incremented counters) */
    uint64_t last_pick_seq;
    uint64_t last_event_seq;
    char last_event_kind[16];               /* "DEFER", "PREEMPT", "SIGNAL", "COMPLETE", "SHORTAGE" */
    int last_event_order_id;
    int last_event_item_id;

    pthread_t thread;
    bool active;
    void *system_ptr;                       /* Back-pointer to WsWarehouse */
} WsRobot;

/* Resource Manager (Mutexes, Semaphores, Deadlock Prevention/WFG Detection) */
typedef struct {
    pthread_mutex_t shelf_mutexes[WS_MAX_SHELF_LOCKS];
    pthread_mutex_t pathway_mutex;
    pthread_mutex_t packing_mutex;
    sem_t pathway_slots;
    sem_t packing_slots;
    int pathway_capacity;
    int packing_capacity;
    atomic_int pathway_used;
    atomic_int packing_used;
    atomic_int pathway_waiters;
    atomic_int packing_waiters;
    /* true  = Deadlock Prevention (Strict Canonical Lock Ordering, breaks Circular Wait)
     *         + Non-Blocking Defer to WAITING queue (breaks Hold & Wait, zero idle robots).
     * false = Unprotected Mode (raw order-line lock ordering; WFG DFS detects cycles). */
    atomic_bool prevent_deadlock;
    atomic_bool deadlock_detected;
    atomic_int deadlock_events;
    char cycle_chain[WS_MAX_CYCLE_TEXT];
    int cycle_robot_ids[WS_MAX_ROBOTS_TRACKED];
    int cycle_robot_count;
    int cycle_item_ids[WS_MAX_ITEMS];
    int cycle_item_count;
} WsResourceMgr;

/* Scheduling & Simulation Metrics */
typedef struct {
    int total_orders_submitted;
    int orders_completed;
    int orders_failed_stock;
    int orders_failed_deadlock;
    int total_context_switches;
    int total_defers;
    int total_signals;
    int total_sem_waits;
    int rollback_count;
    int deadlock_count;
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

/* Open-addressing hash slot for O(1) case-insensitive heap item lookup */
typedef struct {
    int item_idx;                           /* -1 = empty, -2 = tombstone, >=0 = inventory[] idx */
    uint32_t hash;
} WsItemHashSlot;

/* Main Warehouse System (heap-allocated OOP-style object with encapsulated mutexes & DSA) */
typedef struct {
    char name[WS_MAX_NAME_LEN];
    char filepath[WS_MAX_PATH_LEN];         /* Linked .txt file on disk (empty if unlinked) */
    bool auto_save;                         /* True = atomically persist on order completion & edits */
    uint64_t save_count;                    /* Successful atomic disk writes performed */
    pthread_mutex_t file_mutex;             /* Serializes atomic temp->rename disk writes */

    /* Dynamic heap inventory array + O(1) open-addressing hash table index */
    WsItem *inventory;
    WsItem initial_inventory[WS_MAX_ITEMS];
    int initial_item_count;
    int item_count;
    int item_capacity;
    int next_item_id;
    WsItemHashSlot *item_index;             /* Heap-allocated hash table (power-of-2 capacity) */
    int item_index_cap;
    int item_index_used;
    WsItemLock item_locks[WS_MAX_ITEMS];
    pthread_mutex_t inventory_mutex;

    /* Dynamic robot fleet */
    WsRobot *robots;
    int robot_count;
    pthread_mutex_t robot_mutex;

    /* Global scheduling override */
    bool use_global_algo;
    WsSchedAlgo global_algo;
    int rr_quantum_ms;

    /* Producer-consumer ready queue */
    WsOrderQueue queue;

    /* Parked WAITING orders awaiting a mutex signal (protected by robot_mutex
     * together with item_locks[].waiter_order_ids to prevent lost wakeups). */
    WsOrder *waiting_orders;
    int waiting_count;
    int waiting_capacity;

    /* Scheduled/future arrivals waiting for sim_time_sec >= scheduled_arrival_sec */
    WsOrder *scheduled_orders;
    int scheduled_count;
    int scheduled_capacity;
    pthread_mutex_t scheduled_mutex;

    /* Order history / tracking */
    WsOrder *orders;
    int order_count;
    int order_capacity;
    int next_order_id;
    pthread_mutex_t orders_mutex;

    /* Heap-allocated power-of-2 circular ring buffer for per-warehouse Activity Logs.
     * O(1) append, O(1) oldest-eviction (bitwise mask), zero memmove, 2-slice memcpy copy-out. */
    WsTraceEvent *trace_log;
    int trace_cap;
    int trace_head;
    int trace_count;
    uint64_t trace_next_seq;
    pthread_mutex_t trace_mutex;

    /* Resource management & synchronization */
    WsResourceMgr resources;

    /* Metrics */
    WsMetrics metrics;
    pthread_mutex_t metrics_mutex;

    /* Simulation lifecycle & clock */
    bool running;
    bool paused;
    bool deadlock_halted;
    atomic_bool stop_requested;
    uint64_t sim_start_ms;
    double sim_time_sec;
    double sim_speed;                       /* 0.25 .. 8.0 */
    pthread_mutex_t sim_mutex;
    pthread_cond_t sim_cv;
    pthread_cond_t lock_cv;
    pthread_t aging_thread;
    pthread_t clock_thread;
    unsigned int rng_state;
    uint32_t deadlock_recovery_epoch;
    /* Brief travel window (ms) between raw multi-item locks when Prevention is OFF */
    int unsafe_lock_gap_ms;
} WsWarehouse;

/* Thread-safe Snapshot for GUI Polling (copy-out, lock-free to render) */
typedef struct {
    char warehouse_name[WS_MAX_NAME_LEN];
    char filepath[WS_MAX_PATH_LEN];
    uint64_t save_count;
    bool running;
    bool paused;
    bool deadlock_halted;
    bool prevent_deadlock;
    bool deadlock_detected;
    bool can_edit_deadlock_mode;
    char cycle_chain[WS_MAX_CYCLE_TEXT];
    bool use_global_algo;
    WsSchedAlgo global_algo;
    WsSchedAlgo active_algo;
    int rr_quantum_ms;
    double sim_time_sec;
    double sim_speed;
    int pending_queue_count;
    int waiting_order_count;
    int scheduled_count;
    int held_lock_count;
    int pathway_used;
    int pathway_capacity;
    int pathway_waiters;
    int packing_used;
    int packing_capacity;
    int packing_waiters;

    int item_count;
    WsItem *items;
    int robot_count;
    WsRobot *robots;
    int ready_count;
    WsOrder *ready_orders;                  /* Ordered in TRUE dispatch order */
    WsOrder *waiting_orders;                /* Parked orders waiting on item mutex signals */
    int scheduled_order_count;
    WsOrder *scheduled_orders;              /* Sorted by scheduled_arrival_sec */
    int order_count;
    WsOrder *orders;
    int trace_count;
    WsTraceEvent *trace_events;             /* Chronological copy of trace log */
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
WsStatus waresync_build_warehouse_path(const char *name, char *out_path, size_t out_sz);
WsStatus waresync_set_filepath(WsWarehouse *wh, const char *filepath, bool auto_save);
const char *waresync_get_filepath(const WsWarehouse *wh);
WsStatus waresync_persist(WsWarehouse *wh);
WsStatus waresync_create_and_save(const char *name,
                                  int robot_count,
                                  const WsSchedAlgo *robot_algos,
                                  int pathway_cap,
                                  int packing_cap,
                                  const char *filepath,
                                  WsWarehouse **out_wh);

/* ============================================================================
 * 2. Inventory Management (CRUD + Admin Guardrails - Thread-Safe)
 * ============================================================================ */

WsStatus waresync_add_item(WsWarehouse *wh, const char *item_name, double quantity_kg);
WsStatus waresync_admin_add_item(WsWarehouse *wh,
                                 const char *item_name,
                                 const char *unit,
                                 double quantity,
                                 double low_stock_threshold);
WsStatus waresync_update_item(WsWarehouse *wh, const char *item_name, double new_quantity_kg);
WsStatus waresync_admin_update_item(WsWarehouse *wh,
                                    const char *item_name,
                                    double new_total_or_delta,
                                    bool is_delta,
                                    double low_stock_threshold,
                                    bool update_threshold);
WsStatus waresync_remove_item(WsWarehouse *wh, const char *item_name);
WsStatus waresync_get_item_qty(WsWarehouse *wh, const char *item_name, double *out_qty);
WsStatus waresync_get_item_state(WsWarehouse *wh, const char *item_name, WsItem *out_item);

/* ============================================================================
 * 3. Scheduling, Speed & Deadlock Configuration
 * ============================================================================ */

WsStatus waresync_set_robot_algo(WsWarehouse *wh, int robot_id, WsSchedAlgo algo);
WsStatus waresync_set_global_algo(WsWarehouse *wh, bool enable, WsSchedAlgo algo);
WsStatus waresync_set_rr_quantum(WsWarehouse *wh, int quantum_ms);
WsStatus waresync_set_deadlock_prevention(WsWarehouse *wh, bool enable);
WsStatus waresync_set_deadlock_prevention_strict(WsWarehouse *wh, bool enable);
WsStatus waresync_set_sim_speed(WsWarehouse *wh, double speed_multiplier);
double waresync_get_sim_speed(WsWarehouse *wh);
double waresync_get_sim_time(WsWarehouse *wh);
double waresync_effective_pick_rate(const WsRobot *robot, double sim_speed_multiplier);
bool waresync_has_held_locks(WsWarehouse *wh);
WsStatus waresync_set_robot_count(WsWarehouse *wh, int robot_count);
WsStatus waresync_set_resource_caps(WsWarehouse *wh, int pathway_cap, int packing_cap);

/* ============================================================================
 * 4. Simulation Lifecycle, Orders, Generator, IPC & Deadlock Recovery
 * ============================================================================ */

WsStatus waresync_start(WsWarehouse *wh);
WsStatus waresync_stop(WsWarehouse *wh);
WsStatus waresync_pause(WsWarehouse *wh);
WsStatus waresync_resume(WsWarehouse *wh);
WsStatus waresync_reset(WsWarehouse *wh);
WsStatus waresync_resolve_deadlock(WsWarehouse *wh);

/* Real-time single-item order submission (legacy API) */
WsStatus waresync_submit_order(WsWarehouse *wh,
                               const char *item_name,
                               double quantity_kg,
                               int priority,
                               int *out_order_id);

/* Multi-item order submission (auto-stamps created_at_sec = simTime) */
WsStatus waresync_submit_multi_order(WsWarehouse *wh,
                                     const WsOrderLineSpec *lines,
                                     int line_count,
                                     int priority,
                                     double scheduled_delay_sec,
                                     int *out_order_id);

/* Contention-aware random order generator (counts: 10..50) */
WsStatus waresync_generate_random_orders(WsWarehouse *wh, int count);

/* Batch/scheduled order submission (legacy API) */
WsStatus waresync_submit_batch_orders(WsWarehouse *wh,
                                      const WsBatchOrderSpec *specs,
                                      int count);

/* IPC via fork() + pipe() + waitpid() on POSIX; _pipe + thread fallback on Win32 */
WsStatus waresync_run_ipc_order_generator(WsWarehouse *wh,
                                          const WsBatchOrderSpec *specs,
                                          int count);

/* Deterministic pick clamp helper (exposed for direct unit verification) */
double waresync_clamp_pick_delta(double remaining_qty,
                                 const WsRobot *robot,
                                 double sim_speed_multiplier,
                                 double dt_sec);

/* ============================================================================
 * 5. GUI Snapshot & Helpers
 * ============================================================================ */

WsStatus waresync_get_snapshot(WsWarehouse *wh, WsSnapshot *out_snap);
void waresync_free_snapshot(WsSnapshot *snap);

const char *waresync_algo_to_str(WsSchedAlgo algo);
bool waresync_str_to_algo(const char *str, WsSchedAlgo *out_algo);
const char *waresync_robot_state_to_str(WsRobotState state);
const char *waresync_order_state_to_str(WsOrderState state);
const char *waresync_proc_state_to_str(WsProcState state);
const char *waresync_status_to_str(WsStatus status);
uint64_t waresync_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* WARESYNC_H */
