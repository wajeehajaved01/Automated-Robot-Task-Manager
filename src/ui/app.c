#include "ui/app.h"
#include "ui/header.h"
#include "ui/pages.h"
#include "ui/sidebar.h"

static void on_page_changed(WsPageId page, gpointer user_data)
{
    WsApp *app = user_data;
    const WsPageInfo *info = ws_get_page_info(page);

    if (info == NULL || app == NULL) {
        return;
    }

    gtk_stack_set_visible_child_name(GTK_STACK(app->stack),
                                     ws_pages_stack_page_name(page));
    ws_header_set_page_title(app->header, info->title);
}

static void load_stylesheet(GtkApplication *application)
{
    GtkCssProvider *provider = gtk_css_provider_new();

    (void)application;
    const gchar *paths[] = {
        "assets/styles/theme.css",
        "../assets/styles/theme.css",
        NULL
    };
    gint i;

    for (i = 0; paths[i] != NULL; ++i) {
        if (g_file_test(paths[i], G_FILE_TEST_EXISTS)) {
            gtk_css_provider_load_from_path(provider, paths[i]);
            gtk_style_context_add_provider_for_display(
                gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
            g_object_unref(provider);
            return;
        }
    }

    g_warning("WareSync stylesheet not found; running with fallback styling");
    g_object_unref(provider);
}

static void on_activate(GApplication *application, gpointer user_data)
{
    WsApp *app = user_data;
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    load_stylesheet(GTK_APPLICATION(application));

    app->header = ws_header_new();
    app->sidebar = ws_sidebar_new(on_page_changed, app);
    app->stack = ws_pages_create_stack();

    gtk_box_append(GTK_BOX(body), ws_sidebar_get_widget(app->sidebar));
    gtk_box_append(GTK_BOX(body), app->stack);
    gtk_widget_set_hexpand(app->stack, TRUE);
    gtk_widget_set_vexpand(app->stack, TRUE);

    gtk_box_append(GTK_BOX(root), ws_header_get_widget(app->header));
    gtk_box_append(GTK_BOX(root), body);
    gtk_widget_set_vexpand(body, TRUE);

    app->window = gtk_application_window_new(GTK_APPLICATION(application));
    gtk_window_set_title(GTK_WINDOW(app->window), "WareSync");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1280, 800);
    gtk_widget_set_size_request(GTK_WIDGET(app->window), 960, 620);
    gtk_widget_add_css_class(app->window, "ws-window");
    gtk_window_set_child(GTK_WINDOW(app->window), root);

    ws_sidebar_set_active(app->sidebar, WS_PAGE_OVERVIEW);
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), "overview");
    ws_header_set_page_title(app->header, "Overview");

    gtk_window_present(GTK_WINDOW(app->window));
}

WsApp *ws_app_new(void)
{
    WsApp *app = g_new0(WsApp, 1);

    app->app = gtk_application_new("org.waresync.desktop",
                                   G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app->app, "activate", G_CALLBACK(on_activate), app);

    return app;
}

int ws_app_run(WsApp *app, int *argc, char ***argv)
{
    return g_application_run(G_APPLICATION(app->app), *argc, *argv);
}

void ws_app_free(WsApp *app)
{
    if (app == NULL) {
        return;
    }

    if (app->sidebar != NULL) {
        ws_sidebar_free(app->sidebar);
    }
    if (app->header != NULL) {
        ws_header_free(app->header);
    }
    if (app->app != NULL) {
        g_object_unref(app->app);
    }
    g_free(app);
}
