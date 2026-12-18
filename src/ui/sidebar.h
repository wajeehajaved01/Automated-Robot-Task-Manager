#ifndef WARESYNC_SIDEBAR_H
#define WARESYNC_SIDEBAR_H

#include <gtk/gtk.h>

#include "ui/pages.h"

typedef void (*WsNavigationCallback)(WsPageId page, gpointer user_data);

typedef struct {
    GtkWidget *root;
    GtkToggleButton *buttons[WS_PAGE_COUNT];
    WsNavigationCallback callback;
    gpointer user_data;
} WsSidebar;

WsSidebar *ws_sidebar_new(WsNavigationCallback callback, gpointer user_data);
GtkWidget *ws_sidebar_get_widget(WsSidebar *sidebar);
void ws_sidebar_set_active(WsSidebar *sidebar, WsPageId page);
void ws_sidebar_free(WsSidebar *sidebar);

#endif
