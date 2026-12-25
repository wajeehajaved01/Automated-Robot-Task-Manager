#ifndef WARESYNC_WAREHOUSE_CANVAS_H
#define WARESYNC_WAREHOUSE_CANVAS_H

#include <gtk/gtk.h>
#include "waresync.h"

typedef struct WsWarehouseCanvas WsWarehouseCanvas;

WsWarehouseCanvas *ws_warehouse_canvas_new(void);
GtkWidget *ws_warehouse_canvas_get_widget(WsWarehouseCanvas *canvas);
void ws_warehouse_canvas_update_snapshot(WsWarehouseCanvas *canvas, const WsSnapshot *snap);
void ws_warehouse_canvas_set_active(WsWarehouseCanvas *canvas, gboolean active);
void ws_warehouse_canvas_set_expanded(WsWarehouseCanvas *canvas, gboolean expanded);
void ws_warehouse_canvas_free(WsWarehouseCanvas *canvas);

#endif /* WARESYNC_WAREHOUSE_CANVAS_H */
