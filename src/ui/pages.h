#ifndef WARESYNC_PAGES_H
#define WARESYNC_PAGES_H

#include <gtk/gtk.h>

typedef struct WsWorkspace WsWorkspace;

typedef enum {
    WS_PAGE_OVERVIEW = 0,
    WS_PAGE_INVENTORY,
    WS_PAGE_ORDERS,
    WS_PAGE_METRICS,
    WS_PAGE_COUNT
} WsPageId;

typedef struct {
    WsPageId id;
    const gchar *title;
    const gchar *description;
    const gchar *icon_name;
} WsPageInfo;

const WsPageInfo *ws_get_page_info(WsPageId id);
GtkWidget *ws_pages_create_stack(WsWorkspace *workspace);
const gchar *ws_pages_stack_page_name(WsPageId id);

#endif
