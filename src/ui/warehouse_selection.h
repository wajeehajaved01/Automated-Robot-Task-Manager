#ifndef WARESYNC_WAREHOUSE_SELECTION_H
#define WARESYNC_WAREHOUSE_SELECTION_H

#include <gtk/gtk.h>

typedef enum {
    WS_SELECTION_CREATE = 0,
    WS_SELECTION_LOAD = 1
} WsSelectionAction;

typedef void (*WsSelectionCallback)(WsSelectionAction action,
                                    gpointer user_data);

typedef struct {
    GtkWidget *root;
    GtkWidget *cards[2];
    WsSelectionCallback callback;
    gpointer user_data;
} WsWarehouseSelection;

WsWarehouseSelection *ws_warehouse_selection_new(WsSelectionCallback callback,
                                                 gpointer user_data);
GtkWidget *ws_warehouse_selection_get_widget(WsWarehouseSelection *selection);
void ws_warehouse_selection_focus_default(WsWarehouseSelection *selection);
void ws_warehouse_selection_free(WsWarehouseSelection *selection);

#endif
