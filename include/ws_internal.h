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

/* Scheduler & Queue internals (scheduler.c) */
WsStatus ws_queue_init(WsOrderQueue *q, int capacity);
void ws_queue_destroy(WsOrderQueue *q);
WsStatus ws_queue_push(WsOrderQueue *q, const WsOrder *order, const atomic_bool *stop_flag);
bool ws_queue_pop_for_algo(WsOrderQueue *q,
                           WsSchedAlgo algo,
                           WsOrder *out_order,
                           const atomic_bool *stop_flag);
void ws_queue_apply_aging(WsOrderQueue *q, uint64_t now_ms);
void ws_queue_wake_all(WsOrderQueue *q);

/* Inventory reservation helper (warehouse.c) */
WsStatus ws_inventory_reserve(WsWarehouse *wh, const char *item_name, double qty_kg);

#endif /* WS_INTERNAL_H */
