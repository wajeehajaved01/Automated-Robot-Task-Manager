#include "ui/sidebar.h"

static void on_nav_toggled(GtkToggleButton *button, gpointer user_data)
{
    WsSidebar *sidebar = user_data;
    gint i;

    if (!gtk_toggle_button_get_active(button)) {
        return;
    }

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        if (sidebar->buttons[i] == GTK_TOGGLE_BUTTON(button)) {
            if (sidebar->callback != NULL) {
                sidebar->callback((WsPageId)i, sidebar->user_data);
            }
            break;
        }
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
    gtk_widget_set_size_request(sidebar->root, 250, -1);

    gtk_widget_add_css_class(section_label, "ws-sidebar-section");
    gtk_label_set_xalign(GTK_LABEL(section_label), 0.0);
    gtk_box_append(GTK_BOX(sidebar->root), section_label);

    for (i = 0; i < WS_PAGE_COUNT; ++i) {
        const WsPageInfo *info = ws_get_page_info((WsPageId)i);
        GtkWidget *button = gtk_toggle_button_new();
        GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        GtkWidget *icon = gtk_image_new_from_icon_name(info->icon_name);
        GtkWidget *label = gtk_label_new(info->title);

        gtk_image_set_icon_size(GTK_IMAGE(icon), GTK_ICON_SIZE_NORMAL);
        gtk_widget_add_css_class(icon, "ws-nav-icon");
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
