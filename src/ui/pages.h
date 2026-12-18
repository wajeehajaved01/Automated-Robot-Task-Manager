#ifndef WARESYNC_PAGES_H
#define WARESYNC_PAGES_H

#include <gtk/gtk.h>

typedef enum {
    WS_PAGE_OVERVIEW = 0,
    WS_PAGE_WAREHOUSE_SETUP,
    WS_PAGE_ROBOT_FLEET,
    WS_PAGE_ORDERS_MANAGEMENT,
    WS_PAGE_TASK_SCHEDULER,
    WS_PAGE_INVENTORY,
    WS_PAGE_RESOURCES_DEADLOCKS,
    WS_PAGE_MONITORING_ANALYTICS,
    WS_PAGE_SETTINGS,
    WS_PAGE_COUNT
} WsPageId;

typedef struct {
    WsPageId id;
    const gchar *title;
    const gchar *description;
    const gchar *icon_name;
} WsPageInfo;

const WsPageInfo *ws_get_page_info(WsPageId id);
GtkWidget *ws_pages_create_stack(void);
const gchar *ws_pages_stack_page_name(WsPageId id);

#endif
