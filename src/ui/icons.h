#ifndef WARESYNC_ICONS_H
#define WARESYNC_ICONS_H

#include <gtk/gtk.h>

GtkWidget *ws_icon_new(const gchar *name, gboolean active, gint size);
void ws_icon_set_active(GtkWidget *icon, const gchar *name, gboolean active);

#endif
