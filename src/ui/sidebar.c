#include "ui/sidebar.h"
#include "ui/icons.h"

static void on_nav_toggled(GtkToggleButton *button, gpointer user_data)
{
    WsSidebar *sidebar = user_data;
    gint i;
    WsPageId active_page = WS_PAGE_COUNT;

    if (!gtk_toggle_button_get_active(button)) {
        return;
    }

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        gboolean is_active = sidebar->buttons[i] == button;
        GtkWidget *inner = gtk_button_get_child(
            GTK_BUTTON(sidebar->buttons[i]));
        GtkWidget *icon = gtk_widget_get_first_child(inner);
        const WsPageInfo *info = ws_get_page_info((WsPageId)i);

        if (!is_active &&
            gtk_toggle_button_get_active(sidebar->buttons[i])) {
            gtk_toggle_button_set_active(sidebar->buttons[i], FALSE);
        }
        ws_icon_set_active(icon, info->icon_name, is_active);
        if (is_active) {
            active_page = (WsPageId)i;
        }
    }
    if (active_page != WS_PAGE_COUNT && sidebar->callback != NULL) {
        sidebar->callback(active_page, sidebar->user_data);
    }
}

WsSidebar *ws_sidebar_new(WsNavigationCallback callback, gpointer user_data)
{
    WsSidebar *sidebar = g_new0(WsSidebar, 1);
    GtkWidget *section_label = gtk_label_new("WORKSPACE");
    gint i;

    sidebar->callback = callback;
    sidebar->user_data = user_data;
    sidebar->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(sidebar->root, "ws-sidebar");
    gtk_widget_set_size_request(sidebar->root, 210, -1);

    gtk_widget_add_css_class(section_label, "ws-sidebar-section");
    gtk_label_set_xalign(GTK_LABEL(section_label), 0.0);
    gtk_box_append(GTK_BOX(sidebar->root), section_label);

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        const WsPageInfo *info = ws_get_page_info((WsPageId)i);
        GtkWidget *button = gtk_toggle_button_new();
        GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        GtkWidget *icon = ws_icon_new(info->icon_name, FALSE, 20);
        GtkWidget *label = gtk_label_new(info->title);

        gtk_widget_add_css_class(icon, "ws-nav-icon");
        gtk_widget_set_halign(icon, GTK_ALIGN_CENTER);
        gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
        gtk_label_set_xalign(GTK_LABEL(label), 0.0);

        gtk_box_append(GTK_BOX(inner), icon);
        gtk_box_append(GTK_BOX(inner), label);
        gtk_button_set_child(GTK_BUTTON(button), inner);
        gtk_widget_add_css_class(button, "ws-nav-button");
        gtk_widget_set_halign(button, GTK_ALIGN_FILL);

        g_signal_connect(button, "toggled", G_CALLBACK(on_nav_toggled),
                         sidebar);

        sidebar->buttons[i] = GTK_TOGGLE_BUTTON(button);
        gtk_box_append(GTK_BOX(sidebar->root), button);
    }

    return sidebar;
}

GtkWidget *ws_sidebar_get_widget(WsSidebar *sidebar)
{
    return sidebar->root;
}

void ws_sidebar_set_active(WsSidebar *sidebar, WsPageId page)
{
    gint i;

    if (page < 0 || page >= WS_PAGE_COUNT) {
        return;
    }

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        gtk_toggle_button_set_active(sidebar->buttons[i], i == (gint)page);
    }
}

void ws_sidebar_free(WsSidebar *sidebar)
{
    g_free(sidebar);
}
