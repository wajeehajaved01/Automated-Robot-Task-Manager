#include "ui/app.h"
#include "ui/header.h"
#include "ui/pages.h"
#include "ui/sidebar.h"
#include "ui/welcome.h"
#include "ui/warehouse_selection.h"

#include <string.h>

static void on_page_changed(WsPageId page, gpointer user_data)
{
    WsApp *app = user_data;
    const WsPageInfo *info = ws_get_page_info(page);

    if (info == NULL || app == NULL) {
        return;
    }

    gtk_stack_set_visible_child_name(GTK_STACK(app->stack_pages),
                                     ws_pages_stack_page_name(page));
    ws_header_set_page_title(app->header, info->title);
}

static gchar *find_stylesheet(void)
{
    const gchar *cwd_paths[] = {
        "assets/styles/theme.css",
        "../assets/styles/theme.css",
        NULL
    };
    gchar *executable = NULL;
    gchar *directory = NULL;
    gchar *executable_path = NULL;
    gchar *result = NULL;
    gint i;

    executable = g_file_read_link("/proc/self/exe", NULL);
    if (executable != NULL) {
        directory = g_path_get_dirname(executable);
        executable_path = g_build_filename(directory, "..", "assets",
                                           "styles", "theme.css", NULL);
    }

    for (i = 0; cwd_paths[i] != NULL; ++i) {
        if (g_file_test(cwd_paths[i], G_FILE_TEST_EXISTS)) {
            result = g_strdup(cwd_paths[i]);
            break;
        }
    }

    if (result == NULL && executable_path != NULL &&
        g_file_test(executable_path, G_FILE_TEST_EXISTS)) {
        result = g_strdup(executable_path);
    }

    g_free(executable_path);
    g_free(directory);
    g_free(executable);
    return result;
}

static void load_stylesheet(void)
{
    GtkCssProvider *provider = gtk_css_provider_new();
    gchar *path = find_stylesheet();

    if (path == NULL) {
        g_warning("WareSync stylesheet not found; running with fallback styling");
        g_object_unref(provider);
        return;
    }

    gtk_css_provider_load_from_path(provider, path);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    g_free(path);
}

static void show_screen(WsApp *app, const gchar *name, const gchar *title)
{
    if (app->welcome != NULL && g_strcmp0(name, "welcome") != 0) {
        ws_welcome_set_active(app->welcome, FALSE);
    }
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack), name);
    if (app->welcome != NULL && g_strcmp0(name, "welcome") == 0) {
        ws_welcome_set_active(app->welcome, TRUE);
    }
    gtk_window_set_title(GTK_WINDOW(app->window), title);
}

static void go_to_selection(WsApp *app)
{
    show_screen(app, "selection", "WareSync — Select Workspace");
    ws_warehouse_selection_focus_default(app->selection);
}

static void go_to_main(WsApp *app)
{
    show_screen(app, "main", "WareSync");
    ws_workspace_start_polling(app->workspace);
}

static void on_switch_workspace(GtkButton *button, gpointer user_data)
{
    WsApp *app = user_data;

    (void)button;
    ws_workspace_clear_warehouse(app->workspace);
    go_to_selection(app);
}

static void on_quit_clicked(GtkButton *button, gpointer user_data)
{
    WsApp *app = user_data;

    (void)button;
    ws_workspace_clear_warehouse(app->workspace);
    g_application_quit(G_APPLICATION(app->app));
}

static void show_notice(WsApp *app, const gchar *title, const gchar *message)
{
    GtkAlertDialog *dialog = gtk_alert_dialog_new("%s", title);

    gtk_alert_dialog_set_message(dialog, message);
    gtk_alert_dialog_show(dialog, GTK_WINDOW(app->window));
    g_object_unref(dialog);
}

typedef struct {
    WsApp *app;
    GtkWidget *window;
    GtkWidget *name_entry;
    GtkWidget *robot_count;
} WsCreateDialog;

static void on_create_confirmed(GtkButton *button, gpointer user_data)
{
    WsCreateDialog *request = user_data;
    const gchar *name = gtk_editable_get_text(
        GTK_EDITABLE(request->name_entry));
    int robot_count = gtk_spin_button_get_value_as_int(
        GTK_SPIN_BUTTON(request->robot_count));
    WsSchedAlgo *algorithms;
    WsWarehouse *warehouse;
    WsStatus status;
    int i;

    (void)button;
    if (name[0] == '\0' || strlen(name) >= WS_MAX_NAME_LEN) {
        show_notice(request->app, "Invalid warehouse name",
                    "Enter a name between 1 and 63 characters.");
        return;
    }

    algorithms = g_new(WsSchedAlgo, robot_count);
    for (i = 0; i < robot_count; ++i) {
        algorithms[i] = WS_ALGO_FCFS;
    }
    warehouse = waresync_create(name, robot_count, algorithms, 2, 2);
    g_free(algorithms);
    if (warehouse == NULL) {
        show_notice(request->app, "Warehouse creation failed",
                    "WareSync could not allocate the new warehouse.");
        return;
    }

    status = ws_workspace_set_warehouse(request->app->workspace, warehouse);
    if (status != WS_OK) {
        waresync_destroy(warehouse);
        show_notice(request->app, "Warehouse startup failed",
                    waresync_status_to_str(status));
        return;
    }
    go_to_main(request->app);
    gtk_window_destroy(GTK_WINDOW(request->window));
}

static void on_create_cancelled(GtkButton *button, gpointer user_data)
{
    WsCreateDialog *request = user_data;

    (void)button;
    gtk_window_destroy(GTK_WINDOW(request->window));
}

static void open_create_dialog(WsApp *app)
{
    WsCreateDialog *request = g_new0(WsCreateDialog, 1);
    GtkWidget *dialog = gtk_window_new();
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    GtkWidget *name = gtk_entry_new();
    GtkWidget *robots = gtk_spin_button_new_with_range(1, 32, 1);
    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel");
    GtkWidget *create = gtk_button_new_with_label("Create warehouse");

    request->app = app;
    request->window = dialog;
    request->name_entry = name;
    request->robot_count = robots;
    g_object_set_data_full(G_OBJECT(dialog), "ws-create-request", request,
                           g_free);

    gtk_window_set_title(GTK_WINDOW(dialog), "Create New Warehouse");
    gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(app->window));
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 420, 220);
    gtk_widget_add_css_class(content, "ws-dialog-content");
    gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Warehouse name");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(robots), 3);
    gtk_box_append(GTK_BOX(content), gtk_label_new("Warehouse name"));
    gtk_box_append(GTK_BOX(content), name);
    gtk_box_append(GTK_BOX(content), gtk_label_new("Robot count"));
    gtk_box_append(GTK_BOX(content), robots);
    gtk_box_append(GTK_BOX(actions), cancel);
    gtk_box_append(GTK_BOX(actions), create);
    gtk_box_append(GTK_BOX(content), actions);
    gtk_window_set_child(GTK_WINDOW(dialog), content);

    g_signal_connect(create, "clicked", G_CALLBACK(on_create_confirmed),
                     request);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_create_cancelled),
                     request);
    gtk_window_present(GTK_WINDOW(dialog));
}

static void on_load_file_finished(GObject *source, GAsyncResult *result,
                                  gpointer user_data)
{
    WsApp *app = user_data;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result,
                                              &error);
    gchar *path;
    WsStatus status;
    WsWarehouse *warehouse;

    if (file == NULL) {
        if (error != NULL && !g_error_matches(error, GTK_DIALOG_ERROR,
                                              GTK_DIALOG_ERROR_DISMISSED)) {
            show_notice(app, "Unable to open configuration", error->message);
        }
        g_clear_error(&error);
        return;
    }

    path = g_file_get_path(file);
    if (path == NULL) {
        show_notice(app, "Unable to open configuration",
                    "The selected file is not available as a local path.");
        g_object_unref(file);
        return;
    }
    warehouse = waresync_load_file(path, &status);
    g_free(path);
    g_object_unref(file);
    if (warehouse == NULL) {
        show_notice(app, "Unable to load warehouse",
                    waresync_status_to_str(status));
        return;
    }

    status = ws_workspace_set_warehouse(app->workspace, warehouse);
    if (status != WS_OK) {
        waresync_destroy(warehouse);
        show_notice(app, "Warehouse startup failed",
                    waresync_status_to_str(status));
        return;
    }
    go_to_main(app);
}

static void open_load_dialog(WsApp *app)
{
    GtkFileDialog *dialog = gtk_file_dialog_new();
    GtkFileFilter *filter = gtk_file_filter_new();
    GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);

    gtk_file_dialog_set_title(dialog, "Load Existing Warehouse");
    gtk_file_filter_set_name(filter, "Warehouse text files");
    gtk_file_filter_add_pattern(filter, "*.txt");
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    gtk_file_dialog_open(dialog, GTK_WINDOW(app->window), NULL,
                         on_load_file_finished, app);
    g_object_unref(filter);
    g_object_unref(filters);
    g_object_unref(dialog);
}

static void on_welcome_continue(gpointer user_data)
{
    WsApp *app = user_data;

    if (app != NULL && !app->startup_advanced) {
        app->startup_advanced = TRUE;
        go_to_selection(app);
    }
}

static gboolean on_window_key_pressed(GtkEventControllerKey *controller,
                                      guint keyval, guint keycode,
                                      GdkModifierType state,
                                      gpointer user_data)
{
    WsApp *app = user_data;
    const gchar *screen;

    (void)controller;
    (void)keycode;
    (void)state;

    screen = gtk_stack_get_visible_child_name(GTK_STACK(app->stack));
    if (g_strcmp0(screen, "welcome") == 0 &&
        (keyval == GDK_KEY_space || keyval == GDK_KEY_Return ||
         keyval == GDK_KEY_KP_Enter)) {
        on_welcome_continue(app);
        return TRUE;
    }

    return FALSE;
}

static void on_selection_action(WsSelectionAction action, gpointer user_data)
{
    WsApp *app = user_data;

    if (app == NULL) {
        return;
    }

    if (action == WS_SELECTION_CREATE) {
        open_create_dialog(app);
    } else if (action == WS_SELECTION_LOAD) {
        open_load_dialog(app);
    }
}

static void action_continue(GSimpleAction *action, GVariant *parameter,
                            gpointer user_data)
{
    (void)action;
    (void)parameter;
    on_welcome_continue(user_data);
}

static void action_create(GSimpleAction *action, GVariant *parameter,
                          gpointer user_data)
{
    (void)action;
    (void)parameter;
    on_selection_action(WS_SELECTION_CREATE, user_data);
}

static void action_load(GSimpleAction *action, GVariant *parameter,
                        gpointer user_data)
{
    (void)action;
    (void)parameter;
    on_selection_action(WS_SELECTION_LOAD, user_data);
}

static const GActionEntry app_actions[] = {
    { .name = "continue", .activate = action_continue },
    { .name = "create-warehouse", .activate = action_create },
    { .name = "load-warehouse", .activate = action_load }
};

static void on_activate(GApplication *application, gpointer user_data)
{
    WsApp *app = user_data;
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *connection_dot = gtk_label_new("\xE2\x97\x8F");
    GtkWidget *connection_label = gtk_label_new("Warehouse connected");
    GtkWidget *footer_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *switch_workspace = gtk_button_new_with_label("Switch Workspace");
    GtkWidget *quit = gtk_button_new_with_label("Quit");
    GtkEventController *window_keys = gtk_event_controller_key_new();

    (void)application;

    if (app->window != NULL) {
        gtk_window_present(GTK_WINDOW(app->window));
        return;
    }

    load_stylesheet();

    app->welcome = ws_welcome_new(on_welcome_continue, app);
    app->selection = ws_warehouse_selection_new(on_selection_action, app);

    app->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(app->stack),
                                  GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(app->stack), 140);
    gtk_stack_add_named(GTK_STACK(app->stack),
                        ws_welcome_get_widget(app->welcome), "welcome");
    gtk_stack_add_named(GTK_STACK(app->stack),
                        ws_warehouse_selection_get_widget(app->selection),
                        "selection");

    app->header = ws_header_new();
    app->sidebar = ws_sidebar_new(on_page_changed, app);
    app->workspace = ws_workspace_new();
    app->stack_pages = ws_workspace_get_stack(app->workspace);

    gtk_box_append(GTK_BOX(body), ws_sidebar_get_widget(app->sidebar));
    gtk_box_append(GTK_BOX(body), app->stack_pages);
    gtk_widget_set_hexpand(app->stack_pages, TRUE);
    gtk_widget_set_vexpand(app->stack_pages, TRUE);

    gtk_box_append(GTK_BOX(root), ws_header_get_widget(app->header));
    gtk_box_append(GTK_BOX(root), body);
    gtk_widget_set_vexpand(body, TRUE);
    gtk_widget_add_css_class(connection_dot, "ws-status-dot");
    gtk_widget_add_css_class(connection_label, "ws-footer-status");
    gtk_box_append(GTK_BOX(connection), connection_dot);
    gtk_box_append(GTK_BOX(connection), connection_label);
    gtk_widget_set_hexpand(footer_spacer, TRUE);
    gtk_widget_add_css_class(footer, "ws-workspace-footer");
    gtk_widget_add_css_class(switch_workspace, "ws-button");
    gtk_widget_add_css_class(switch_workspace, "ws-button-ghost");
    gtk_widget_add_css_class(quit, "ws-button");
    gtk_widget_add_css_class(quit, "ws-button-danger");
    gtk_box_append(GTK_BOX(footer), connection);
    gtk_box_append(GTK_BOX(footer), footer_spacer);
    gtk_box_append(GTK_BOX(footer), switch_workspace);
    gtk_box_append(GTK_BOX(footer), quit);
    gtk_box_append(GTK_BOX(root), footer);
    g_signal_connect(switch_workspace, "clicked",
                     G_CALLBACK(on_switch_workspace), app);
    g_signal_connect(quit, "clicked", G_CALLBACK(on_quit_clicked), app);
    gtk_stack_add_named(GTK_STACK(app->stack), root, "main");

    app->window = gtk_application_window_new(GTK_APPLICATION(application));
    gtk_event_controller_set_propagation_phase(window_keys, GTK_PHASE_CAPTURE);
    g_signal_connect(window_keys, "key-pressed",
                     G_CALLBACK(on_window_key_pressed), app);
    gtk_widget_add_controller(app->window, window_keys);
    gtk_window_set_title(GTK_WINDOW(app->window), "WareSync — Welcome");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1280, 800);
    gtk_widget_set_size_request(GTK_WIDGET(app->window), 960, 620);
    gtk_widget_add_css_class(app->window, "ws-window");
    gtk_window_set_child(GTK_WINDOW(app->window), app->stack);
    ws_workspace_set_parent(app->workspace, GTK_WINDOW(app->window));

    ws_sidebar_set_active(app->sidebar, WS_PAGE_OVERVIEW);
    gtk_stack_set_visible_child_name(GTK_STACK(app->stack_pages),
                                     "overview");
    ws_header_set_page_title(app->header, "Overview");

    show_screen(app, "welcome", "WareSync — Welcome");
    gtk_window_present(GTK_WINDOW(app->window));
    ws_welcome_focus_default(app->welcome);
}

WsApp *ws_app_new(void)
{
    WsApp *app = g_new0(WsApp, 1);

    if (g_getenv("GTK_THEME") == NULL) {
        g_setenv("GTK_THEME", "Adwaita-dark", TRUE);
    }

    app->app = gtk_application_new("org.waresync.desktop",
                                   G_APPLICATION_DEFAULT_FLAGS);
    g_action_map_add_action_entries(G_ACTION_MAP(app->app), app_actions,
                                    G_N_ELEMENTS(app_actions), app);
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

    if (app->welcome != NULL) {
        ws_welcome_free(app->welcome);
    }
    if (app->selection != NULL) {
        ws_warehouse_selection_free(app->selection);
    }
    if (app->workspace != NULL) {
        ws_workspace_free(app->workspace);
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
