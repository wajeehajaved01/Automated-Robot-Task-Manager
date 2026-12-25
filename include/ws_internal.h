#ifndef WS_INTERNAL_H
#define WS_INTERNAL_H

#include "waresync.h"

/* Resource Manager internals (resource_mgr.c) */
WsStatus ws_res_init(WsResourceMgr *rm, int pathway_cap, int packing_cap);
void ws_res_destroy(WsResourceMgr *rm);
int ws_res_shelf_index(const char *item_name);
WsStatus ws_res_acquire(WsResourceMgr *rm,
                        int robot_id,
                        int shelf_idx,
                        bool reverse_for_demo,
                        bool *out_shelf_locked);
void ws_res_release(WsResourceMgr *rm, int shelf_idx, bool shelf_locked);

/* Wait-For Graph (WFG) DFS cycle detector (resource_mgr.c) */
bool ws_wfg_detect_cycle(WsWarehouse *wh,
                         int *out_cycle_robots,
                         int *out_cycle_robot_count,
                         int *out_cycle_items,
                         int *out_cycle_item_count,
                         char *out_chain,
                         size_t chain_sz);

/* Snapshot of item lock availability passed to scheduler without nesting mutexes */
typedef struct {
    int holder_robot_id[WS_MAX_ITEMS];
    int turn_order_id[WS_MAX_ITEMS];
    double turn_expires_sim_sec[WS_MAX_ITEMS];
    bool enabled;                           /* True = prefer non-contended orders (Prevention ON) */
} WsLockAvailTable;

/* Scheduler & Queue internals (scheduler.c) */
WsStatus ws_queue_init(WsOrderQueue *q, int capacity);
void ws_queue_destroy(WsOrderQueue *q);
WsStatus ws_queue_push(WsOrderQueue *q, const WsOrder *order, const atomic_bool *stop_flag);
bool ws_queue_pop_for_algo(WsOrderQueue *q,
                           WsSchedAlgo algo,
                           WsOrder *out_order,
                           const atomic_bool *stop_flag);
bool ws_queue_pop_eligible(WsOrderQueue *q,
                           WsSchedAlgo algo,
                           double sim_time_sec,
                           WsOrder *out_order);
bool ws_queue_pop_eligible_ex(WsOrderQueue *q,
                              WsSchedAlgo algo,
                              double sim_time_sec,
                              const WsLockAvailTable *lock_tbl,
                              WsOrder *out_order);
int ws_queue_snapshot_ordered(WsOrderQueue *q,
                              WsSchedAlgo algo,
                              WsOrder *out_orders,
                              int max_orders);
int ws_queue_snapshot_ordered_ex(WsOrderQueue *q,
                                 WsSchedAlgo algo,
                                 double sim_time_sec,
                                 const WsLockAvailTable *lock_tbl,
                                 WsOrder *out_orders,
                                 int max_orders);
void ws_queue_apply_aging(WsOrderQueue *q, uint64_t now_ms);
void ws_queue_apply_aging_sim(WsOrderQueue *q, double sim_time_sec);
void ws_queue_clear(WsOrderQueue *q);
void ws_queue_wake_all(WsOrderQueue *q);

/* Inventory, persistence & trace helpers (warehouse.c) */
int ws_find_item_idx_locked(const WsWarehouse *wh, const char *name);
int ws_find_item_idx_by_id_locked(const WsWarehouse *wh, int item_id);
WsStatus ws_inventory_reserve(WsWarehouse *wh, const char *item_name, double qty_kg);
WsStatus ws_warehouse_persist_if_linked(WsWarehouse *wh, const char *reason);
void ws_trace_log(WsWarehouse *wh, const char *category, const char *fmt, ...);

#endif /* WS_INTERNAL_H */
