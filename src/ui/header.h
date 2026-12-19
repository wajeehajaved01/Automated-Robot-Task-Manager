#ifndef WARESYNC_HEADER_H
#define WARESYNC_HEADER_H

#include <gtk/gtk.h>

typedef struct {
    GtkWidget *root;
    GtkWidget *page_title;
    GtkWidget *live_dot;
} WsHeader;

WsHeader *ws_header_new(void);
GtkWidget *ws_header_create_brand_mark(void);
GtkWidget *ws_header_get_widget(WsHeader *header);
void ws_header_set_page_title(WsHeader *header, const gchar *title);
void ws_header_free(WsHeader *header);

#endif
