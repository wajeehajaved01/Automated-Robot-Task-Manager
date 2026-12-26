#include "ui/app.h"
#include "ui/welcome.h"
#include "ui/warehouse_selection.h"

#include <string.h>

static gchar *find_stylesheet(void)
{
    const gchar *cwd_paths[] = {
        "assets/styles/theme.css",
        "../assets/styles/theme.css",
        NULL
    };
    gchar *result = NULL;
    gint i;

    for (i = 0; cwd_paths[i] != NULL; ++i) {
        if (g_file_test(cwd_paths[i], G_FILE_TEST_EXISTS)) {
            result = g_strdup(cwd_paths[i]);
            break;
        }
    }

#ifndef _WIN32
    if (result == NULL) {
        gchar *executable = g_file_read_link("/proc/self/exe", NULL);
        if (executable != NULL) {
            gchar *directory = g_path_get_dirname(executable);
            gchar *exec_path = g_build_filename(directory, "..", "assets",
                                                "styles", "theme.css", NULL);
            if (g_file_test(exec_path, G_FILE_TEST_EXISTS)) {
                result = g_strdup(exec_path);
            }
            g_free(exec_path);
            g_free(directory);
            g_free(executable);
        }
    }
#endif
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
    show_screen(app, "main", "WareSync — Robot Task Manager");
    ws_workspace_start_polling(app->workspace);
}

static void on_switch_workspace(gpointer user_data)
{
    WsApp *app = user_data;
    ws_workspace_clear_warehouse(app->workspace);
    go_to_selection(app);
}

static void on_quit_app(gpointer user_data)
{
    WsApp *app = user_data;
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
    GtkWidget *path_preview;
    GtkWidget *robot_count;
    GtkWidget *pathway_cap;
    GtkWidget *packing_cap;
    GtkWidget *algo_dropdown;
    GtkWidget *radio_prevent_on;
    GtkWidget *radio_prevent_off;
    GtkWidget *starter_check;
} WsCreateDialog;

static void on_create_name_changed(GtkEditable *editable, gpointer user_data)
{
    WsCreateDialog *req = user_data;
    const gchar *name = gtk_editable_get_text(editable);
    char path[WS_MAX_PATH_LEN];
    char label[WS_MAX_PATH_LEN + 32];

    if (waresync_build_warehouse_path(name, path, sizeof(path)) == WS_OK) {
        snprintf(label, sizeof(label), "File: %s (auto-saved)", path);
    } else {
        snprintf(label, sizeof(label), "File: data/warehouse.txt");
    }
    gtk_label_set_text(GTK_LABEL(req->path_preview), label);
}

static void on_create_confirmed(GtkButton *button, gpointer user_data)
{
    WsCreateDialog *req = user_data;
    const gchar *name = gtk_editable_get_text(GTK_EDITABLE(req->name_entry));
    int robot_count = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(req->robot_count));
    int pathway_cap = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(req->pathway_cap));
    int packing_cap = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(req->packing_cap));
    WsSchedAlgo algo = (WsSchedAlgo)gtk_drop_down_get_selected(GTK_DROP_DOWN(req->algo_dropdown));
    gboolean prevent_on = gtk_check_button_get_active(GTK_CHECK_BUTTON(req->radio_prevent_on));
    gboolean add_starter = gtk_check_button_get_active(GTK_CHECK_BUTTON(req->starter_check));

    (void)button;
    if (name[0] == '\0' || strlen(name) >= WS_MAX_NAME_LEN) {
        show_notice(req->app, "Invalid warehouse name",
                    "Enter a name between 1 and 63 characters.");
        return;
    }

    char filepath[WS_MAX_PATH_LEN];
    if (waresync_build_warehouse_path(name, filepath, sizeof(filepath)) != WS_OK) {
        show_notice(req->app, "Invalid file path",
                    "Could not generate a .txt filename for this warehouse.");
        return;
    }

    WsSchedAlgo *algorithms = g_new(WsSchedAlgo, robot_count);
    for (int i = 0; i < robot_count; ++i) {
        algorithms[i] = algo;
    }
    WsWarehouse *warehouse = waresync_create(name, robot_count, algorithms, pathway_cap, packing_cap);
    g_free(algorithms);
    if (warehouse == NULL) {
        show_notice(req->app, "Warehouse creation failed",
                    "WareSync could not allocate the new warehouse.");
        return;
    }

    waresync_set_global_algo(warehouse, true, algo);
    waresync_set_deadlock_prevention(warehouse, prevent_on != FALSE);

    if (add_starter) {
        waresync_admin_add_item(warehouse, "Basmati Rice", "kg", 20.0, 8.0);
        waresync_admin_add_item(warehouse, "White Sugar", "kg", 20.0, 8.0);
        waresync_admin_add_item(warehouse, "Cooking Oil", "L", 16.0, 6.0);
        waresync_admin_add_item(warehouse, "Wheat Flour", "kg", 30.0, 10.0);
    }

    /* Immediately create data/<name>.txt on disk and enable atomic auto-save */
    WsStatus save_st = waresync_save_file(warehouse, filepath);
    if (save_st != WS_OK) {
        waresync_destroy(warehouse);
        show_notice(req->app, "Unable to create warehouse file",
                    waresync_status_to_str(save_st));
        return;
    }
    waresync_set_filepath(warehouse, filepath, true);

    WsStatus status = ws_workspace_set_warehouse(req->app->workspace, warehouse);
    if (status != WS_OK) {
        waresync_destroy(warehouse);
        show_notice(req->app, "Warehouse startup failed",
                    waresync_status_to_str(status));
        return;
    }
    go_to_main(req->app);
    gtk_window_destroy(GTK_WINDOW(req->window));
}

static void on_create_cancelled(GtkButton *button, gpointer user_data)
{
    WsCreateDialog *req = user_data;
    (void)button;
    gtk_window_destroy(GTK_WINDOW(req->window));
}

static void open_create_dialog(WsApp *app)
{
    WsCreateDialog *req = g_new0(WsCreateDialog, 1);
    GtkWidget *dialog = gtk_window_new();
    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    GtkWidget *name = gtk_entry_new();
    GtkWidget *robots = gtk_spin_button_new_with_range(1, WS_MAX_ROBOTS_TRACKED, 1);
    GtkWidget *pathway_spin = gtk_spin_button_new_with_range(WS_MIN_RESOURCE_CAP, WS_MAX_RESOURCE_CAP, 1);
    GtkWidget *packing_spin = gtk_spin_button_new_with_range(WS_MIN_RESOURCE_CAP, WS_MAX_RESOURCE_CAP, 1);
    static const gchar *const algos[] = { "FCFS", "SJF", "PRIORITY", "RR", NULL };
    GtkStringList *algo_list = gtk_string_list_new(algos);
    GtkWidget *algo_dd = gtk_drop_down_new(G_LIST_MODEL(algo_list), NULL); /* transfers ownership */

    GtkWidget *radio_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *r_on = gtk_check_button_new_with_label(
        "ON  — 1 Box Lock per Robot + Upfront Reserve (zero Hold & Wait)");
    GtkWidget *r_off = gtk_check_button_new_with_label(
        "OFF — Raw order sequence (triggers WFG Deadlock demo)");
    gtk_check_button_set_group(GTK_CHECK_BUTTON(r_off), GTK_CHECK_BUTTON(r_on));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(r_on), TRUE);

    GtkWidget *starter = gtk_check_button_new_with_label(
        "Preload starter items (Rice, Sugar, Oil, Flour) for immediate testing");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(starter), TRUE);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cancel = gtk_button_new_with_label("Cancel");
    GtkWidget *create = gtk_button_new_with_label("Create warehouse");
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);

    req->app = app;
    req->window = dialog;
    req->name_entry = name;
    req->robot_count = robots;
    req->pathway_cap = pathway_spin;
    req->packing_cap = packing_spin;
    req->algo_dropdown = algo_dd;
    req->radio_prevent_on = r_on;
    req->radio_prevent_off = r_off;
    req->starter_check = starter;
    g_object_set_data_full(G_OBJECT(dialog), "ws-create-request", req, g_free);

    gtk_window_set_title(GTK_WINDOW(dialog), "Create New Warehouse");
    gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(app->window));
    gtk_window_set_modal(GTK_WINDOW(dialog), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 480, 420);
    gtk_widget_add_css_class(dialog, "ws-window");
    gtk_widget_add_css_class(content, "ws-modal-body");

    gtk_entry_set_placeholder_text(GTK_ENTRY(name), "Warehouse name (e.g. Lahore Hub)");
    gtk_editable_set_text(GTK_EDITABLE(name), "Central Warehouse");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(robots), 4);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(pathway_spin), 2);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(packing_spin), 2);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(algo_dd), 0);

    GtkWidget *lbl_title = gtk_label_new("Create New Warehouse");
    gtk_label_set_xalign(GTK_LABEL(lbl_title), 0.0);
    gtk_widget_add_css_class(lbl_title, "ws-modal-title");
    gtk_box_append(GTK_BOX(content), lbl_title);

    gtk_box_append(GTK_BOX(content), gtk_label_new("Warehouse name"));
    gtk_box_append(GTK_BOX(content), name);
    req->path_preview = gtk_label_new("File: data/central_warehouse.txt (auto-saved)");
    gtk_label_set_xalign(GTK_LABEL(req->path_preview), 0.0);
    gtk_widget_add_css_class(req->path_preview, "ws-helper-muted");
    gtk_box_append(GTK_BOX(content), req->path_preview);
    g_signal_connect(name, "changed", G_CALLBACK(on_create_name_changed), req);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *rb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(rb, TRUE);
    gtk_box_append(GTK_BOX(rb), gtk_label_new("Robot count"));
    gtk_box_append(GTK_BOX(rb), robots);
    GtkWidget *ab = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(ab, TRUE);
    gtk_box_append(GTK_BOX(ab), gtk_label_new("Scheduling algorithm"));
    gtk_box_append(GTK_BOX(ab), algo_dd);
    gtk_box_append(GTK_BOX(row), rb);
    gtk_box_append(GTK_BOX(row), ab);
    gtk_box_append(GTK_BOX(content), row);

    GtkWidget *sem_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *pwb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(pwb, TRUE);
    gtk_box_append(GTK_BOX(pwb), gtk_label_new("Pathway Slots (sem_t) [2-16]"));
    gtk_box_append(GTK_BOX(pwb), pathway_spin);
    GtkWidget *pkb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(pkb, TRUE);
    gtk_box_append(GTK_BOX(pkb), gtk_label_new("Packing Bays (sem_t) [2-16]"));
    gtk_box_append(GTK_BOX(pkb), packing_spin);
    gtk_box_append(GTK_BOX(sem_row), pwb);
    gtk_box_append(GTK_BOX(sem_row), pkb);
    gtk_box_append(GTK_BOX(content), sem_row);

    GtkWidget *dl_lbl = gtk_label_new("DEADLOCK PREVENTION");
    gtk_label_set_xalign(GTK_LABEL(dl_lbl), 0.0);
    gtk_widget_add_css_class(dl_lbl, "ws-section-kicker");
    gtk_box_append(GTK_BOX(content), dl_lbl);
    gtk_widget_add_css_class(radio_card, "ws-modal-card");
    gtk_box_append(GTK_BOX(radio_card), r_on);
    gtk_box_append(GTK_BOX(radio_card), r_off);
    gtk_box_append(GTK_BOX(content), radio_card);

    gtk_box_append(GTK_BOX(content), starter);

    gtk_widget_add_css_class(cancel, "ws-button");
    gtk_widget_add_css_class(cancel, "ws-button-ghost");
    gtk_widget_add_css_class(create, "ws-button");
    gtk_widget_add_css_class(create, "ws-button-primary");
    gtk_box_append(GTK_BOX(actions), spacer);
    gtk_box_append(GTK_BOX(actions), cancel);
    gtk_box_append(GTK_BOX(actions), create);
    gtk_box_append(GTK_BOX(content), actions);
    gtk_window_set_child(GTK_WINDOW(dialog), content);

    g_signal_connect(create, "clicked", G_CALLBACK(on_create_confirmed), req);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_create_cancelled), req);
    gtk_window_present(GTK_WINDOW(dialog));
}

static void on_load_file_finished(GObject *source, GAsyncResult *result, gpointer user_data)
{
    WsApp *app = user_data;
    GError *error = NULL;
    GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    if (file == NULL) {
        if (error != NULL && !g_error_matches(error, GTK_DIALOG_ERROR,
                                              GTK_DIALOG_ERROR_DISMISSED)) {
            show_notice(app, "Unable to open configuration", error->message);
        }
        g_clear_error(&error);
        return;
    }

    gchar *path = g_file_get_path(file);
    if (path == NULL) {
        show_notice(app, "Unable to open configuration",
                    "The selected file is not available as a local path.");
        g_object_unref(file);
        return;
    }
    WsStatus status;
    WsWarehouse *warehouse = waresync_load_file(path, &status);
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
    if (app == NULL) return;
    if (action == WS_SELECTION_CREATE) {
        open_create_dialog(app);
    } else if (action == WS_SELECTION_LOAD) {
        open_load_dialog(app);
    }
}

static void action_continue(GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
    (void)action; (void)parameter;
    on_welcome_continue(user_data);
}

static void action_create(GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
    (void)action; (void)parameter;
    on_selection_action(WS_SELECTION_CREATE, user_data);
}

static void action_load(GSimpleAction *action, GVariant *parameter, gpointer user_data)
{
    (void)action; (void)parameter;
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
    GtkEventController *window_keys = gtk_event_controller_key_new();

    (void)application;
    if (app->window != NULL) {
        gtk_window_present(GTK_WINDOW(app->window));
        return;
    }

    load_stylesheet();

    app->welcome = ws_welcome_new(on_welcome_continue, app);
    app->selection = ws_warehouse_selection_new(on_selection_action, app);
    app->workspace = ws_workspace_new();
    ws_workspace_set_callbacks(app->workspace, on_switch_workspace, on_quit_app, app);

    app->stack = gtk_stack_new();
    gtk_stack_set_transition_type(GTK_STACK(app->stack),
                                  GTK_STACK_TRANSITION_TYPE_CROSSFADE);
    gtk_stack_set_transition_duration(GTK_STACK(app->stack), 140);
    gtk_stack_add_named(GTK_STACK(app->stack),
                        ws_welcome_get_widget(app->welcome), "welcome");
    gtk_stack_add_named(GTK_STACK(app->stack),
                        ws_warehouse_selection_get_widget(app->selection), "selection");
    /* NO SIDEBAR: main dashboard is the 4-column left-to-right pipeline directly */
    gtk_stack_add_named(GTK_STACK(app->stack),
                        ws_workspace_get_widget(app->workspace), "main");

    app->window = gtk_application_window_new(GTK_APPLICATION(application));
    gtk_event_controller_set_propagation_phase(window_keys, GTK_PHASE_CAPTURE);
    g_signal_connect(window_keys, "key-pressed",
                     G_CALLBACK(on_window_key_pressed), app);
    gtk_widget_add_controller(app->window, window_keys);
    gtk_window_set_title(GTK_WINDOW(app->window), "WareSync — Welcome");
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1366, 768);
    gtk_widget_set_size_request(GTK_WIDGET(app->window), 1024, 620);
    gtk_widget_add_css_class(app->window, "ws-window");
    gtk_window_set_child(GTK_WINDOW(app->window), app->stack);
    ws_workspace_set_parent(app->workspace, GTK_WINDOW(app->window));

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
    if (app == NULL) return;
    if (app->workspace != NULL) ws_workspace_free(app->workspace);
    if (app->selection != NULL) ws_warehouse_selection_free(app->selection);
    if (app->welcome != NULL) ws_welcome_free(app->welcome);
    if (app->app != NULL) g_object_unref(app->app);
    g_free(app);
}
