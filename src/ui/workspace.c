#include "ui/workspace.h"
#include "ui/header.h"
#include "ui/warehouse_canvas.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    WsWorkspace *ws;
    GtkWidget *row_box;
    GtkWidget *item_dropdown;
    GtkWidget *qty_spin;
    GtkWidget *action_btn; /* "+ Add" on row 0, "×" Remove on rows > 0 */
    gboolean is_first;
} WsIntakeRow;

typedef struct {
    double total;
    double reserved;
    double available;
    gboolean in_deadlock;
    gboolean low_stock;
} WsInvBarData;

typedef struct {
    double frac;
    gboolean active;
    gboolean is_warn;
} WsQuantumBarData;

typedef struct {
    WsWorkspace *ws;
    GtkWidget *dialog;
    GtkWidget *algo_dropdown;
    GtkWidget *quantum_box;
    GtkWidget *quantum_spin;
    GtkWidget *robot_spin;
    GtkWidget *pathway_spin;
    GtkWidget *packing_spin;
    GtkWidget *radio_on;
    GtkWidget *radio_off;
    GtkWidget *lock_note;
    GtkWidget *save_status;
    GtkWidget *apply_btn;
} WsConfigDialog;

typedef struct {
    WsWorkspace *ws;
    GtkWidget *dialog;
    GtkWidget *add_name;
    GtkWidget *add_unit;
    GtkWidget *add_qty;
    GtkWidget *add_thresh;
    GtkWidget *status_label;
    GtkWidget *items_box;
} WsSettingsDialog;

struct WsWorkspace {
    WsWarehouse *warehouse;
    GtkWindow *parent;
    guint poll_id;

    WsWorkspaceActionCb on_switch_workspace;
    WsWorkspaceActionCb on_quit;
    gpointer callback_user_data;

    GtkWidget *root;

    /* Slim top header */
    GtkWidget *wh_btn;
    GtkWidget *wh_label;
    GtkWidget *algo_badge;
    GtkWidget *deadlock_badge;
    GtkWidget *path_sem_badge;
    GtkWidget *pack_sem_badge;
    GtkWidget *play_pause_btn;
    GtkWidget *reset_btn;
    GtkWidget *clock_label;
    GtkWidget *speed_scale;
    GtkWidget *speed_label;
    GtkWidget *config_btn;
    GtkWidget *settings_btn;
    gboolean updating_controls;

    /* High-contrast RED deadlock banner */
    GtkWidget *deadlock_banner;
    GtkWidget *deadlock_chain_label;
    GtkWidget *resolve_btn;

    /* Col 1: Order Intake & Generator */
    GtkWidget *intake_rows_box;
    GList *intake_rows; /* WsIntakeRow* */
    GtkWidget *intake_priority_row;
    GtkWidget *intake_priority_spin;
    GtkWidget *intake_warning_label;
    GtkWidget *intake_submit_btn;
    GtkWidget *gen_count_dropdown;
    GtkWidget *gen_btn;
    GtkWidget *gen_status_label;

    /* Cached inventory names/units/avail for intake dropdowns */
    char inv_names[WS_MAX_ITEMS][WS_MAX_NAME_LEN];
    char inv_units[WS_MAX_ITEMS][WS_MAX_UNIT_LEN];
    double inv_avail[WS_MAX_ITEMS];
    int inv_count;
    char inv_sig[1024];

    /* Col 2: Ready Queue, Waiting (Mutex Signal Queue) & Scheduled Arrivals */
    GtkWidget *ready_count_label;
    GtkWidget *ready_list_box;
    GtkWidget *waiting_count_label;
    GtkWidget *waiting_list_box;
    GtkWidget *scheduled_count_label;
    GtkWidget *scheduled_list_box;

    /* Col 3: Animated Warehouse Floor + Robot Fulfillment Bay */
    WsWarehouseCanvas *canvas;
    GtkWidget *inline_canvas_slot;
    GtkWidget *col3_fs_btn;
    GtkWidget *robot_count_label;
    GtkWidget *robot_bay_box;

    /* Full-Screen Live Warehouse Floor view */
    gboolean is_canvas_fullscreen;
    GtkWidget *pipeline_canvas;
    GtkWidget *bottom_drawer_widget;
    GtkWidget *fullscreen_host;
    GtkWidget *fs_canvas_slot;
    GtkWidget *fs_hud_label;

    /* Col 4: Read-only Live Inventory Dock */
    GtkWidget *inv_dock_box;

    /* Collapsible Bottom Drawer (collapsed by default) */
    gboolean drawer_expanded;
    GtkWidget *drawer_toggle_btn;
    GtkWidget *drawer_toggle_label;
    GtkWidget *drawer_body;
    GtkWidget *drawer_notebook;
    GtkWidget *pcb_state_new_lbl;
    GtkWidget *pcb_state_ready_lbl;
    GtkWidget *pcb_state_run_lbl;
    GtkWidget *pcb_state_wait_lbl;
    GtkWidget *pcb_state_term_lbl;
    GtkWidget *pcb_list_box;
    GtkWidget *completed_list_box;
    GtkWidget *failed_list_box;
    GtkWidget *trace_list_box;

    /* Active dialogs (kept updated gently if open) */
    WsConfigDialog *config_dlg;
    WsSettingsDialog *settings_dlg;

    /* Last rendered signatures to avoid excessive widget churn */
    uint64_t last_trace_seq;
    gboolean trace_dirty;
};

static const gchar *const GEN_COUNTS[] = {
    "10", "15", "20", "25", "30", "35", "40", "45", "50", NULL
};

static const gchar *const ALGO_NAMES[] = {
    "FCFS", "SJF", "PRIORITY", "RR", NULL
};

static void clear_container(GtkWidget *box)
{
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box)) != NULL) {
        gtk_box_remove(GTK_BOX(box), child);
    }
}

static GtkWidget *make_label(const gchar *text, const gchar *css_class)
{
    GtkWidget *label = gtk_label_new(text ? text : "");
    gtk_label_set_xalign(GTK_LABEL(label), 0.0);
    gtk_label_set_wrap(GTK_LABEL(label), TRUE);
    if (css_class != NULL) {
        gtk_widget_add_css_class(label, css_class);
    }
    return label;
}

static GtkWidget *make_vscroll(GtkWidget *child)
{
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), FALSE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child);
    gtk_widget_set_vexpand(scroll, TRUE);
    return scroll;
}

static const gchar *robot_state_css_class(WsRobotState state)
{
    switch (state) {
        case WS_ROBOT_IDLE:             return "ws-rstate-idle";
        case WS_ROBOT_MOVING_TO_SHELF:  return "ws-rstate-lock";
        case WS_ROBOT_PICKING:          return "ws-rstate-picking";
        case WS_ROBOT_PACKING:
        case WS_ROBOT_DELIVERING:       return "ws-rstate-packing";
        case WS_ROBOT_WAITING_RESOURCE: return "ws-rstate-blocked";
        case WS_ROBOT_DEADLOCKED:       return "ws-rstate-deadlock";
        case WS_ROBOT_FAILED:           return "ws-rstate-failed";
        default:                        return "ws-rstate-idle";
    }
}

static void format_qty_clean(char *buf, size_t sz, double val)
{
    if (!buf || sz == 0) return;
    if (!isfinite(val)) {
        snprintf(buf, sz, "0");
        return;
    }
    double r = round(val);
    if (fabs(val - r) < 1e-4) {
        if (fabs(r) < 1e-9) r = 0.0;
        snprintf(buf, sz, "%.0f", r);
    } else {
        snprintf(buf, sz, "%.2f", val);
    }
}

static void format_order_items_short(const WsOrder *order, char *buf, size_t sz)
{
    buf[0] = '\0';
    size_t off = 0;
    for (int i = 0; i < order->line_count; i++) {
        char qbuf[24];
        format_qty_clean(qbuf, sizeof(qbuf), order->lines[i].qty);
        int w = snprintf(buf + off, sz - off, "%s%s %s %s",
                         (i > 0) ? " \xC2\xB7 " : "",
                         order->lines[i].item_name,
                         qbuf,
                         order->lines[i].unit);
        if (w <= 0 || (size_t)w >= sz - off) break;
        off += (size_t)w;
    }
}

/* Segmented Fill Bar for Inventory Dock (Available=MongoDB Leaf Green, Reserved=Amber) */
static void draw_inventory_bar(GtkDrawingArea *area, cairo_t *cr,
                               int width, int height, gpointer user_data)
{
    WsInvBarData *d = (WsInvBarData *)user_data;
    (void)area;

    cairo_set_source_rgb(cr, 0.0, 0.08, 0.12); /* #00151F */
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    double total = (d && d->total > 1e-9) ? d->total : 0.0;
    if (total > 0.0) {
        double avail_frac = d->available / total;
        double res_frac = d->reserved / total;
        if (avail_frac < 0.0) avail_frac = 0.0;
        if (avail_frac > 1.0) avail_frac = 1.0;
        if (res_frac < 0.0) res_frac = 0.0;
        if (avail_frac + res_frac > 1.0) res_frac = 1.0 - avail_frac;

        double aw = avail_frac * (double)width;
        double rw = res_frac * (double)width;

        if (aw > 0.5) {
            if (d->low_stock) {
                cairo_set_source_rgb(cr, 1.0, 0.75, 0.06); /* #FFC010 amber */
            } else {
                cairo_set_source_rgb(cr, 0.0, 0.93, 0.39); /* #00ED64 Atlas green */
            }
            cairo_rectangle(cr, 0, 0, aw, height);
            cairo_fill(cr);
        }
        if (rw > 0.5) {
            cairo_set_source_rgb(cr, 0.98, 0.57, 0.24); /* orange for locked */
            cairo_rectangle(cr, aw, 0, rw, height);
            cairo_fill(cr);
        }
    }

    if (d && d->in_deadlock) {
        cairo_set_source_rgb(cr, 1.0, 0.30, 0.30);
        cairo_set_line_width(cr, 1.5);
        cairo_rectangle(cr, 0.5, 0.5, width - 1.0, height - 1.0);
        cairo_stroke(cr);
    }
}

/* Mini sleek Time-Quantum / Slice Bar for PCBs */
static void draw_quantum_bar(GtkDrawingArea *area, cairo_t *cr,
                             int width, int height, gpointer user_data)
{
    WsQuantumBarData *q = (WsQuantumBarData *)user_data;
    (void)area;

    cairo_set_source_rgb(cr, 0.0, 0.08, 0.12);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    if (q && q->frac > 0.005) {
        double f = q->frac > 1.0 ? 1.0 : q->frac;
        if (q->is_warn) {
            cairo_set_source_rgb(cr, 1.0, 0.75, 0.06);
        } else if (q->active) {
            cairo_set_source_rgb(cr, 0.02, 0.65, 0.96);
        } else {
            cairo_set_source_rgb(cr, 0.36, 0.55, 0.62);
        }
        cairo_rectangle(cr, 0, 0, f * (double)width, height);
        cairo_fill(cr);
    }
}

static const gchar *proc_state_badge_css(WsProcState st)
{
    switch (st) {
        case WS_PROC_NEW:        return "ws-pbadge-new";
        case WS_PROC_READY:      return "ws-pbadge-ready";
        case WS_PROC_RUNNING:    return "ws-pbadge-run";
        case WS_PROC_WAITING:    return "ws-pbadge-wait";
        case WS_PROC_TERMINATED: return "ws-pbadge-term";
        default:                 return "ws-pbadge-term";
    }
}

/* ============================================================================
 * Intake Form Helpers (Col 1)
 * ============================================================================ */

static void set_intake_warning(WsWorkspace *ws, const gchar *msg, gboolean is_error)
{
    if (!ws->intake_warning_label) return;
    gtk_label_set_text(GTK_LABEL(ws->intake_warning_label), msg ? msg : "");
    gtk_widget_remove_css_class(ws->intake_warning_label, "ws-warn-amber");
    gtk_widget_remove_css_class(ws->intake_warning_label, "ws-warn-error");
    gtk_widget_remove_css_class(ws->intake_warning_label, "ws-warn-ok");
    if (msg && msg[0] != '\0') {
        gtk_widget_add_css_class(ws->intake_warning_label,
                                 is_error ? "ws-warn-error" : "ws-warn-amber");
        gtk_widget_set_visible(ws->intake_warning_label, TRUE);
    } else {
        gtk_widget_set_visible(ws->intake_warning_label, FALSE);
    }
}

static GtkStringList *build_item_string_list(WsWorkspace *ws)
{
    GtkStringList *list = gtk_string_list_new(NULL);
    if (ws->inv_count == 0) {
        gtk_string_list_append(list, "(No inventory items)");
        return list;
    }
    for (int i = 0; i < ws->inv_count; i++) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%s (%s, %.1f avail)",
                 ws->inv_names[i], ws->inv_units[i], ws->inv_avail[i]);
        gtk_string_list_append(list, buf);
    }
    return list;
}

static void validate_intake_live(WsWorkspace *ws)
{
    if (!ws || ws->inv_count == 0) {
        set_intake_warning(ws, "Add inventory items in Settings first.", TRUE);
        return;
    }

    gboolean has_dup = FALSE;
    gboolean has_bad_qty = FALSE;
    gboolean has_shortage = FALSE;
    char shortage_msg[192] = "";

    int seen[WS_MAX_ITEMS];
    int seen_count = 0;

    for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
        WsIntakeRow *row = (WsIntakeRow *)l->data;
        guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(row->item_dropdown));
        double qty = gtk_spin_button_get_value(GTK_SPIN_BUTTON(row->qty_spin));
        if (qty <= 0.0) {
            has_bad_qty = TRUE;
        }
        if (sel < (guint)ws->inv_count) {
            for (int k = 0; k < seen_count; k++) {
                if (seen[k] == (int)sel) {
                    has_dup = TRUE;
                    break;
                }
            }
            if (seen_count < WS_MAX_ITEMS) seen[seen_count++] = (int)sel;

            if (qty > ws->inv_avail[sel] + 1e-9 && !has_shortage) {
                has_shortage = TRUE;
                snprintf(shortage_msg, sizeof(shortage_msg),
                         "Exceeds current stock (%.1f %s avail); will contend/fail at fulfillment.",
                         ws->inv_avail[sel], ws->inv_units[sel]);
            }
        }
    }

    if (has_dup) {
        set_intake_warning(ws, "Duplicate item selected in order. Remove or pick a different item.", TRUE);
    } else if (has_bad_qty) {
        set_intake_warning(ws, "Quantity must be greater than 0.", TRUE);
    } else if (has_shortage) {
        set_intake_warning(ws, shortage_msg, FALSE);
    } else {
        set_intake_warning(ws, "", FALSE);
    }
}

static void on_intake_field_changed(GObject *obj, GParamSpec *pspec, gpointer user_data)
{
    (void)obj;
    (void)pspec;
    validate_intake_live((WsWorkspace *)user_data);
}

static void on_intake_qty_changed(GtkSpinButton *spin, gpointer user_data)
{
    (void)spin;
    validate_intake_live((WsWorkspace *)user_data);
}

static void add_intake_row(WsWorkspace *ws, gboolean is_first);

static void on_intake_remove_clicked(GtkButton *btn, gpointer user_data)
{
    WsIntakeRow *row = (WsIntakeRow *)user_data;
    WsWorkspace *ws = row->ws;
    (void)btn;

    gtk_box_remove(GTK_BOX(ws->intake_rows_box), row->row_box);
    ws->intake_rows = g_list_remove(ws->intake_rows, row);
    g_free(row);
    validate_intake_live(ws);
}

static void on_intake_add_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if ((int)g_list_length(ws->intake_rows) >= WS_MAX_ORDER_LINES) {
        set_intake_warning(ws, "Max 16 line items per order.", TRUE);
        return;
    }
    add_intake_row(ws, FALSE);
    validate_intake_live(ws);
}

static void on_intake_dd_setup(GtkSignalListItemFactory *factory, GObject *obj, gpointer user_data)
{
    GtkWidget *lbl = gtk_label_new("");
    (void)factory;
    (void)user_data;
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(lbl), 10);
    gtk_list_item_set_child(GTK_LIST_ITEM(obj), lbl);
}

static void on_intake_dd_list_setup(GtkSignalListItemFactory *factory, GObject *obj, gpointer user_data)
{
    GtkWidget *lbl = gtk_label_new("");
    (void)factory;
    (void)user_data;
    gtk_label_set_xalign(GTK_LABEL(lbl), 0.0);
    gtk_list_item_set_child(GTK_LIST_ITEM(obj), lbl);
}

static void on_intake_dd_bind(GtkSignalListItemFactory *factory, GObject *obj, gpointer user_data)
{
    GtkListItem *item = GTK_LIST_ITEM(obj);
    GtkStringObject *str_obj = GTK_STRING_OBJECT(gtk_list_item_get_item(item));
    GtkWidget *lbl = gtk_list_item_get_child(item);
    (void)factory;
    (void)user_data;
    if (str_obj && lbl) {
        gtk_label_set_text(GTK_LABEL(lbl), gtk_string_object_get_string(str_obj));
    }
}

static void add_intake_row(WsWorkspace *ws, gboolean is_first)
{
    WsIntakeRow *row = g_new0(WsIntakeRow, 1);
    row->ws = ws;
    row->is_first = is_first;

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(box, "ws-intake-row");

    GtkStringList *model = build_item_string_list(ws);
    GtkWidget *dd = gtk_drop_down_new(G_LIST_MODEL(model), NULL);
    GtkListItemFactory *btn_factory = gtk_signal_list_item_factory_new();
    GtkListItemFactory *list_factory = gtk_signal_list_item_factory_new();
    g_signal_connect(btn_factory, "setup", G_CALLBACK(on_intake_dd_setup), NULL);
    g_signal_connect(btn_factory, "bind", G_CALLBACK(on_intake_dd_bind), NULL);
    g_signal_connect(list_factory, "setup", G_CALLBACK(on_intake_dd_list_setup), NULL);
    g_signal_connect(list_factory, "bind", G_CALLBACK(on_intake_dd_bind), NULL);
    gtk_drop_down_set_factory(GTK_DROP_DOWN(dd), btn_factory);
    gtk_drop_down_set_list_factory(GTK_DROP_DOWN(dd), list_factory);
    g_object_unref(btn_factory);
    g_object_unref(list_factory);
    gtk_widget_set_hexpand(dd, TRUE);
    gtk_widget_set_size_request(dd, 88, -1);
    gtk_widget_add_css_class(dd, "ws-compact-dd");

    /* Default new row to the first unused item so duplicates are avoided out of the box */
    if (ws->inv_count > 0) {
        guint pick = 0;
        for (int candidate = 0; candidate < ws->inv_count; candidate++) {
            gboolean used = FALSE;
            for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
                WsIntakeRow *other = (WsIntakeRow *)l->data;
                if ((int)gtk_drop_down_get_selected(GTK_DROP_DOWN(other->item_dropdown)) == candidate) {
                    used = TRUE;
                    break;
                }
            }
            if (!used) {
                pick = (guint)candidate;
                break;
            }
        }
        gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), pick);
    }

    GtkWidget *qty = gtk_spin_button_new_with_range(0.0, 9999.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(qty), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(qty), 2.0);
    gtk_editable_set_width_chars(GTK_EDITABLE(qty), 3);
    gtk_editable_set_max_width_chars(GTK_EDITABLE(qty), 4);
    gtk_widget_set_size_request(qty, 48, -1);
    gtk_widget_add_css_class(qty, "ws-compact-spin");

    GtkWidget *btn;
    if (is_first) {
        btn = gtk_button_new_with_label("+");
        gtk_widget_add_css_class(btn, "ws-btn-mini");
        gtk_widget_set_size_request(btn, 30, -1);
        gtk_widget_set_tooltip_text(btn, "Add another item to this order");
        g_signal_connect(btn, "clicked", G_CALLBACK(on_intake_add_clicked), ws);
    } else {
        btn = gtk_button_new_with_label("\xC3\x97");
        gtk_widget_add_css_class(btn, "ws-btn-mini-danger");
        gtk_widget_set_size_request(btn, 30, -1);
        gtk_widget_set_tooltip_text(btn, "Remove item");
        g_signal_connect(btn, "clicked", G_CALLBACK(on_intake_remove_clicked), row);
    }

    gtk_box_append(GTK_BOX(box), dd);
    gtk_box_append(GTK_BOX(box), qty);
    gtk_box_append(GTK_BOX(box), btn);

    row->row_box = box;
    row->item_dropdown = dd;
    row->qty_spin = qty;
    row->action_btn = btn;

    g_signal_connect(dd, "notify::selected", G_CALLBACK(on_intake_field_changed), ws);
    g_signal_connect(qty, "value-changed", G_CALLBACK(on_intake_qty_changed), ws);

    gtk_box_append(GTK_BOX(ws->intake_rows_box), box);
    ws->intake_rows = g_list_append(ws->intake_rows, row);
}

static void refresh_intake_dropdowns(WsWorkspace *ws, const WsSnapshot *snap)
{
    char new_sig[1024];
    new_sig[0] = '\0';
    size_t off = 0;

    int count = (snap->item_count <= WS_MAX_ITEMS) ? snap->item_count : WS_MAX_ITEMS;
    for (int i = 0; i < count; i++) {
        int w = snprintf(new_sig + off, sizeof(new_sig) - off, "%s:%.1f:%s|",
                         snap->items[i].name, snap->items[i].available_qty, snap->items[i].unit);
        if (w <= 0 || (size_t)w >= sizeof(new_sig) - off) break;
        off += (size_t)w;
    }

    if (strcmp(new_sig, ws->inv_sig) == 0) {
        return;
    }
    snprintf(ws->inv_sig, sizeof(ws->inv_sig), "%s", new_sig);
    ws->inv_count = count;
    for (int i = 0; i < count; i++) {
        snprintf(ws->inv_names[i], WS_MAX_NAME_LEN, "%s", snap->items[i].name);
        snprintf(ws->inv_units[i], WS_MAX_UNIT_LEN, "%s", snap->items[i].unit);
        ws->inv_avail[i] = snap->items[i].available_qty;
    }

    for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
        WsIntakeRow *row = (WsIntakeRow *)l->data;
        guint prev_sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(row->item_dropdown));
        GtkStringList *list = build_item_string_list(ws);
        gtk_drop_down_set_model(GTK_DROP_DOWN(row->item_dropdown), G_LIST_MODEL(list));
        g_object_unref(list);
        if (count > 0) {
            gtk_drop_down_set_selected(GTK_DROP_DOWN(row->item_dropdown),
                                       (prev_sel < (guint)count) ? prev_sel : 0);
        }
    }
    validate_intake_live(ws);
}

static void on_submit_manual_order(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse || ws->inv_count == 0) {
        set_intake_warning(ws, "No inventory items available.", TRUE);
        return;
    }

    WsOrderLineSpec lines[WS_MAX_ORDER_LINES];
    int line_count = 0;
    for (GList *l = ws->intake_rows; l != NULL; l = l->next) {
        WsIntakeRow *row = (WsIntakeRow *)l->data;
        guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(row->item_dropdown));
        double qty = gtk_spin_button_get_value(GTK_SPIN_BUTTON(row->qty_spin));
        if (sel >= (guint)ws->inv_count || qty <= 0.0) {
            set_intake_warning(ws, "Each line needs a valid item and quantity > 0.", TRUE);
            return;
        }
        /* Duplicate check */
        for (int k = 0; k < line_count; k++) {
            if (g_ascii_strcasecmp(lines[k].item_name, ws->inv_names[sel]) == 0) {
                set_intake_warning(ws, "Duplicate item in order rejected. Select distinct items.", TRUE);
                return;
            }
        }
        if (qty > ws->inv_avail[sel] + 1e-9) {
            char shortage_msg[192];
            snprintf(shortage_msg, sizeof(shortage_msg),
                     "Exceeds current stock (%.1f %s avail); will contend/fail at fulfillment.",
                     ws->inv_avail[sel], ws->inv_units[sel]);
            set_intake_warning(ws, shortage_msg, FALSE);
            return;
        }
        snprintf(lines[line_count].item_name, WS_MAX_NAME_LEN, "%s", ws->inv_names[sel]);
        lines[line_count].qty = qty;
        line_count++;
    }

    int prio = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(ws->intake_priority_spin));
    int oid = -1;
    WsStatus st = waresync_submit_multi_order(ws->warehouse, lines, line_count, prio, 0.0, &oid);
    if (st != WS_OK) {
        set_intake_warning(ws, waresync_status_to_str(st), TRUE);
        return;
    }

    char ok_msg[96];
    snprintf(ok_msg, sizeof(ok_msg), "Submitted O#%d (auto-stamped @ %.2fs)",
             oid, waresync_get_sim_time(ws->warehouse));
    gtk_label_set_text(GTK_LABEL(ws->gen_status_label), ok_msg);

    /* Reset back to a single clean row */
    GList *extra = ws->intake_rows ? ws->intake_rows->next : NULL;
    while (extra != NULL) {
        GList *next = extra->next;
        WsIntakeRow *r = (WsIntakeRow *)extra->data;
        gtk_box_remove(GTK_BOX(ws->intake_rows_box), r->row_box);
        ws->intake_rows = g_list_remove(ws->intake_rows, r);
        g_free(r);
        extra = next;
    }
    validate_intake_live(ws);
}

static void on_generate_random_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;

    guint idx = gtk_drop_down_get_selected(GTK_DROP_DOWN(ws->gen_count_dropdown));
    int count = 10 + (int)idx * 5;
    if (count < 10) count = 10;
    if (count > 50) count = 50;

    WsStatus st = waresync_generate_random_orders(ws->warehouse, count);
    if (st == WS_OK) {
        char msg[128];
        snprintf(msg, sizeof(msg), "Scheduled %d contention-aware orders (press Play to run).", count);
        gtk_label_set_text(GTK_LABEL(ws->gen_status_label), msg);
    } else {
        gtk_label_set_text(GTK_LABEL(ws->gen_status_label), waresync_status_to_str(st));
    }
}

/* ============================================================================
 * Header Controls & Deadlock Banner Handlers
 * ============================================================================ */

static void on_play_pause_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;

    WsSnapshot snap;
    if (waresync_get_snapshot(ws->warehouse, &snap) != WS_OK) return;
    if (snap.deadlock_halted) {
        waresync_free_snapshot(&snap);
        return;
    }
    if (snap.paused) {
        waresync_resume(ws->warehouse);
    } else {
        waresync_pause(ws->warehouse);
    }
    waresync_free_snapshot(&snap);
}

static void on_reset_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;
    waresync_reset(ws->warehouse);
    ws->last_trace_seq = 0;
}

static void on_speed_changed(GtkRange *range, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    if (!ws->warehouse || ws->updating_controls) return;
    double val = gtk_range_get_value(range);
    waresync_set_sim_speed(ws->warehouse, val);
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2gx", val);
    gtk_label_set_text(GTK_LABEL(ws->speed_label), buf);
}

static void on_resolve_deadlock_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (!ws->warehouse) return;
    waresync_resolve_deadlock(ws->warehouse);
}

static void on_drawer_toggle_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    ws->drawer_expanded = !ws->drawer_expanded;
    gtk_widget_set_visible(ws->drawer_body, ws->drawer_expanded);
}

static void on_switch_ws_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    if (ws->on_switch_workspace) {
        ws->on_switch_workspace(ws->callback_user_data);
    }
}

static void set_canvas_fullscreen(WsWorkspace *ws, gboolean enable)
{
    if (!ws || !ws->canvas || !ws->inline_canvas_slot || !ws->fs_canvas_slot) return;
    if (ws->is_canvas_fullscreen == enable) return;

    ws->is_canvas_fullscreen = enable;
    GtkWidget *cw = ws_warehouse_canvas_get_widget(ws->canvas);
    g_object_ref(cw);
    if (enable) {
        gtk_box_remove(GTK_BOX(ws->inline_canvas_slot), cw);
        gtk_box_append(GTK_BOX(ws->fs_canvas_slot), cw);
        gtk_widget_set_visible(ws->pipeline_canvas, FALSE);
        gtk_widget_set_visible(ws->bottom_drawer_widget, FALSE);
        gtk_widget_set_visible(ws->fullscreen_host, TRUE);
        ws_warehouse_canvas_set_expanded(ws->canvas, TRUE);
        if (ws->col3_fs_btn) {
            gtk_button_set_label(GTK_BUTTON(ws->col3_fs_btn), "Exit Full Screen");
        }
        if (ws->parent) {
            gtk_window_fullscreen(ws->parent);
        }
    } else {
        gtk_box_remove(GTK_BOX(ws->fs_canvas_slot), cw);
        gtk_box_append(GTK_BOX(ws->inline_canvas_slot), cw);
        gtk_widget_set_visible(ws->fullscreen_host, FALSE);
        gtk_widget_set_visible(ws->pipeline_canvas, TRUE);
        gtk_widget_set_visible(ws->bottom_drawer_widget, TRUE);
        ws_warehouse_canvas_set_expanded(ws->canvas, FALSE);
        if (ws->col3_fs_btn) {
            gtk_button_set_label(GTK_BUTTON(ws->col3_fs_btn), "Full Screen");
        }
        if (ws->parent) {
            gtk_window_unfullscreen(ws->parent);
        }
    }
    g_object_unref(cw);
}

static void on_fullscreen_btn_clicked(GtkButton *btn, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)btn;
    set_canvas_fullscreen(ws, !ws->is_canvas_fullscreen);
}

static void on_canvas_double_click(GtkGestureClick *gesture, gint n_press,
                                   gdouble x, gdouble y, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)gesture;
    (void)x;
    (void)y;
    if (n_press == 2) {
        set_canvas_fullscreen(ws, !ws->is_canvas_fullscreen);
    }
}

static gboolean on_fs_key_pressed(GtkEventControllerKey *ctrl,
                                  guint keyval, guint keycode,
                                  GdkModifierType state, gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    (void)ctrl;
    (void)keycode;
    (void)state;
    if (!ws || !ws->warehouse) return FALSE;
    if (keyval == GDK_KEY_F11) {
        set_canvas_fullscreen(ws, !ws->is_canvas_fullscreen);
        return TRUE;
    }
    if (keyval == GDK_KEY_Escape && ws->is_canvas_fullscreen) {
        set_canvas_fullscreen(ws, FALSE);
        return TRUE;
    }
    return FALSE;
}

static void on_open_config_clicked(GtkButton *btn, gpointer user_data)
{
    (void)btn;
    ws_workspace_open_config_dialog((WsWorkspace *)user_data);
}

static void on_open_settings_clicked(GtkButton *btn, gpointer user_data)
{
    (void)btn;
    ws_workspace_open_settings_dialog((WsWorkspace *)user_data);
}

/* ============================================================================
 * Warehouse Config Modal (Deadlock Prevention ON/OFF Radio + Scheduling)
 * ============================================================================ */

static void on_config_save_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    GError *err = NULL;
    GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &err);
    if (!file) {
        g_clear_error(&err);
        return;
    }
    char *path = g_file_get_path(file);
    if (path && dlg->ws->warehouse) {
        WsStatus st = waresync_save_file(dlg->ws->warehouse, path);
        gtk_label_set_text(GTK_LABEL(dlg->save_status),
                           st == WS_OK ? "Saved warehouse configuration." : waresync_status_to_str(st));
    }
    g_free(path);
    g_object_unref(file);
}

static void on_config_save_clicked(GtkButton *btn, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    (void)btn;
    GtkFileDialog *fd = gtk_file_dialog_new();
    gtk_file_dialog_set_title(fd, "Save Warehouse Configuration (.txt)");
    gtk_file_dialog_set_initial_name(fd, "warehouse.txt");
    gtk_file_dialog_save(fd, GTK_WINDOW(dlg->dialog), NULL, on_config_save_done, dlg);
    g_object_unref(fd);
}

static void update_config_algo_controls(WsConfigDialog *dlg)
{
    if (!dlg || !dlg->algo_dropdown) return;
    gboolean is_rr = ((WsSchedAlgo)gtk_drop_down_get_selected(GTK_DROP_DOWN(dlg->algo_dropdown)) == WS_ALGO_RR);
    if (dlg->quantum_spin) {
        gtk_widget_set_sensitive(dlg->quantum_spin, is_rr);
    }
    if (dlg->quantum_box) {
        gtk_widget_set_visible(dlg->quantum_box, is_rr);
    }
}

static void on_config_algo_changed(GObject *obj, GParamSpec *pspec, gpointer user_data)
{
    (void)obj;
    (void)pspec;
    update_config_algo_controls((WsConfigDialog *)user_data);
}

static void on_config_apply_clicked(GtkButton *btn, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    WsWorkspace *ws = dlg->ws;
    (void)btn;
    if (!ws->warehouse) return;

    WsSchedAlgo algo = (WsSchedAlgo)gtk_drop_down_get_selected(GTK_DROP_DOWN(dlg->algo_dropdown));
    waresync_set_global_algo(ws->warehouse, true, algo);
    if (algo == WS_ALGO_RR) {
        int q = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(dlg->quantum_spin));
        waresync_set_rr_quantum(ws->warehouse, q);
    }

    /* Apply robot count if stopped/paused with no held locks */
    if (!ws->warehouse->running) {
        int rc = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(dlg->robot_spin));
        waresync_set_robot_count(ws->warehouse, rc);
    }

    /* Apply Pathway / Packing semaphore capacities (2..16) if no slots are held */
    int pwc = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(dlg->pathway_spin));
    int pkc = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(dlg->packing_spin));
    if (pwc != ws->warehouse->resources.pathway_capacity ||
        pkc != ws->warehouse->resources.packing_capacity) {
        WsStatus cs = waresync_set_resource_caps(ws->warehouse, pwc, pkc);
        if (cs == WS_ERR_CONFIG_LOCKED) {
            gtk_label_set_text(GTK_LABEL(dlg->save_status),
                               "Pause/Reset simulation (with 0 active slots) to change semaphore capacities.");
            return;
        }
    }

    /* Deadlock Prevention radio group (strict guard: disabled when running with held locks) */
    gboolean want_on = gtk_check_button_get_active(GTK_CHECK_BUTTON(dlg->radio_on));
    WsStatus ds = waresync_set_deadlock_prevention_strict(ws->warehouse, want_on != FALSE);
    if (ds == WS_ERR_CONFIG_LOCKED) {
        gtk_label_set_text(GTK_LABEL(dlg->save_status),
                           "Algorithms updated. Pause/Reset simulation to toggle Deadlock Prevention.");
        return;
    }

    gtk_window_destroy(GTK_WINDOW(dlg->dialog));
}

static void on_config_close_clicked(GtkButton *btn, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    (void)btn;
    gtk_window_destroy(GTK_WINDOW(dlg->dialog));
}

static void on_config_destroy(GtkWidget *widget, gpointer user_data)
{
    WsConfigDialog *dlg = (WsConfigDialog *)user_data;
    (void)widget;
    if (dlg->ws->config_dlg == dlg) {
        dlg->ws->config_dlg = NULL;
    }
    g_free(dlg);
}

void ws_workspace_open_config_dialog(WsWorkspace *ws)
{
    if (!ws || !ws->warehouse) return;
    if (ws->config_dlg) {
        gtk_window_present(GTK_WINDOW(ws->config_dlg->dialog));
        return;
    }

    WsSnapshot snap;
    if (waresync_get_snapshot(ws->warehouse, &snap) != WS_OK) return;

    WsConfigDialog *dlg = g_new0(WsConfigDialog, 1);
    dlg->ws = ws;
    ws->config_dlg = dlg;

    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "Warehouse Configuration");
    gtk_window_set_transient_for(GTK_WINDOW(win), ws->parent);
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), 480, 460);
    gtk_widget_add_css_class(win, "ws-window");
    dlg->dialog = win;

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(content, "ws-modal-body");

    gtk_box_append(GTK_BOX(content), make_label(snap.warehouse_name, "ws-modal-title"));

    if (snap.filepath[0] != '\0') {
        char ftxt[WS_MAX_PATH_LEN + 64];
        snprintf(ftxt, sizeof(ftxt), "Synced file: %s  (auto-saves: %llu)",
                 snap.filepath, (unsigned long long)snap.save_count);
        gtk_box_append(GTK_BOX(content), make_label(ftxt, "ws-helper-muted"));
    } else {
        gtk_box_append(GTK_BOX(content),
                       make_label("No .txt file linked yet — click Save .txt below.", "ws-helper-muted"));
    }

    /* Scheduling Algorithm */
    gtk_box_append(GTK_BOX(content), make_label("ACTIVE SCHEDULING ALGORITHM", "ws-section-kicker"));
    GtkStringList *algos = gtk_string_list_new(ALGO_NAMES);
    dlg->algo_dropdown = gtk_drop_down_new(G_LIST_MODEL(algos), NULL); /* transfers ownership */
    gtk_drop_down_set_selected(GTK_DROP_DOWN(dlg->algo_dropdown), (guint)snap.active_algo);
    gtk_box_append(GTK_BOX(content), dlg->algo_dropdown);

    GtkWidget *row_qr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *qbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(qbox, TRUE);
    gtk_box_append(GTK_BOX(qbox), make_label("RR Quantum (ms)", "ws-field-label"));
    dlg->quantum_spin = gtk_spin_button_new_with_range(50, 2000, 50);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->quantum_spin), snap.rr_quantum_ms);
    gtk_widget_set_tooltip_text(dlg->quantum_spin,
                                "Default 500 ms lets every robot (min 2.0/s) pick at least 1 full unit per slice.");
    gtk_box_append(GTK_BOX(qbox), dlg->quantum_spin);
    dlg->quantum_box = qbox;

    GtkWidget *rbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(rbox, TRUE);
    gtk_box_append(GTK_BOX(rbox), make_label("Robot Fleet Count", "ws-field-label"));
    dlg->robot_spin = gtk_spin_button_new_with_range(1, WS_MAX_ROBOTS_TRACKED, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->robot_spin), snap.robot_count);
    gtk_widget_set_sensitive(dlg->robot_spin, !snap.running);
    gtk_box_append(GTK_BOX(rbox), dlg->robot_spin);
    gtk_box_append(GTK_BOX(row_qr), qbox);
    gtk_box_append(GTK_BOX(row_qr), rbox);
    gtk_box_append(GTK_BOX(content), row_qr);
    g_signal_connect(dlg->algo_dropdown, "notify::selected",
                     G_CALLBACK(on_config_algo_changed), dlg);
    update_config_algo_controls(dlg);

    gboolean can_edit_sem = (!snap.running || snap.paused) &&
                            snap.pathway_used == 0 && snap.packing_used == 0;
    GtkWidget *row_sem = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *pwbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(pwbox, TRUE);
    gtk_box_append(GTK_BOX(pwbox), make_label("Pathway Slots (sem_t) [2-16]", "ws-field-label"));
    dlg->pathway_spin = gtk_spin_button_new_with_range(WS_MIN_RESOURCE_CAP, WS_MAX_RESOURCE_CAP, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->pathway_spin),
                              snap.pathway_capacity >= WS_MIN_RESOURCE_CAP ? snap.pathway_capacity : WS_MIN_RESOURCE_CAP);
    gtk_widget_set_sensitive(dlg->pathway_spin, can_edit_sem);
    gtk_box_append(GTK_BOX(pwbox), dlg->pathway_spin);

    GtkWidget *pkbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_hexpand(pkbox, TRUE);
    gtk_box_append(GTK_BOX(pkbox), make_label("Packing Bays (sem_t) [2-16]", "ws-field-label"));
    dlg->packing_spin = gtk_spin_button_new_with_range(WS_MIN_RESOURCE_CAP, WS_MAX_RESOURCE_CAP, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->packing_spin),
                              snap.packing_capacity >= WS_MIN_RESOURCE_CAP ? snap.packing_capacity : WS_MIN_RESOURCE_CAP);
    gtk_widget_set_sensitive(dlg->packing_spin, can_edit_sem);
    gtk_box_append(GTK_BOX(pkbox), dlg->packing_spin);
    gtk_box_append(GTK_BOX(row_sem), pwbox);
    gtk_box_append(GTK_BOX(row_sem), pkbox);
    gtk_box_append(GTK_BOX(content), row_sem);

    /* Deadlock Prevention Radio Group (ON / OFF) */
    gtk_box_append(GTK_BOX(content), make_label("DEADLOCK PREVENTION MODE", "ws-section-kicker"));
    GtkWidget *radio_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(radio_card, "ws-modal-card");

    dlg->radio_on = gtk_check_button_new_with_label(
        "ON  — 1 Box Lock per Robot + Upfront Reserve (zero Hold & Wait)");
    dlg->radio_off = gtk_check_button_new_with_label(
        "OFF — Unprotected raw order sequence (enables WFG deadlock demo)");
    gtk_check_button_set_group(GTK_CHECK_BUTTON(dlg->radio_off),
                               GTK_CHECK_BUTTON(dlg->radio_on));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(
        snap.prevent_deadlock ? dlg->radio_on : dlg->radio_off), TRUE);

    gboolean can_edit = snap.can_edit_deadlock_mode;
    gtk_widget_set_sensitive(dlg->radio_on, can_edit);
    gtk_widget_set_sensitive(dlg->radio_off, can_edit);

    dlg->lock_note = make_label(
        can_edit
            ? "ON reserves all order items atomically in memory, then locks strictly 1 physical box at a time (breaks Hold & Wait). OFF holds multiple locks for WFG deadlock demo."
            : "Locked while simulation is actively running with held locks. Pause or Reset first to change.",
        can_edit ? "ws-helper-muted" : "ws-warn-amber");

    gtk_box_append(GTK_BOX(radio_card), dlg->radio_on);
    gtk_box_append(GTK_BOX(radio_card), dlg->radio_off);
    gtk_box_append(GTK_BOX(radio_card), dlg->lock_note);
    gtk_box_append(GTK_BOX(content), radio_card);

    dlg->save_status = make_label("", "ws-helper-muted");
    gtk_box_append(GTK_BOX(content), dlg->save_status);

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(content), spacer);

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *save_btn = gtk_button_new_with_label("Save .txt...");
    gtk_widget_add_css_class(save_btn, "ws-button");
    gtk_widget_add_css_class(save_btn, "ws-button-ghost");
    GtkWidget *act_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(act_spacer, TRUE);
    GtkWidget *cancel_btn = gtk_button_new_with_label("Close");
    gtk_widget_add_css_class(cancel_btn, "ws-button");
    gtk_widget_add_css_class(cancel_btn, "ws-button-ghost");
    dlg->apply_btn = gtk_button_new_with_label("Apply Config");
    gtk_widget_add_css_class(dlg->apply_btn, "ws-button");
    gtk_widget_add_css_class(dlg->apply_btn, "ws-button-primary");

    gtk_box_append(GTK_BOX(actions), save_btn);
    gtk_box_append(GTK_BOX(actions), act_spacer);
    gtk_box_append(GTK_BOX(actions), cancel_btn);
    gtk_box_append(GTK_BOX(actions), dlg->apply_btn);
    gtk_box_append(GTK_BOX(content), actions);

    gtk_window_set_child(GTK_WINDOW(win), content);
    g_signal_connect(save_btn, "clicked", G_CALLBACK(on_config_save_clicked), dlg);
    g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_config_close_clicked), dlg);
    g_signal_connect(dlg->apply_btn, "clicked", G_CALLBACK(on_config_apply_clicked), dlg);
    g_signal_connect(win, "destroy", G_CALLBACK(on_config_destroy), dlg);

    waresync_free_snapshot(&snap);
    gtk_window_present(GTK_WINDOW(win));
    update_config_algo_controls(dlg);
}

/* ============================================================================
 * Settings Modal -> Warehouse Inventory Management
 * ============================================================================ */

typedef struct {
    WsSettingsDialog *dlg;
    char item_name[WS_MAX_NAME_LEN];
    GtkWidget *abs_spin;
    GtkWidget *thresh_spin;
    double delta;
} WsAdminRowCtx;

static void rebuild_settings_items(WsSettingsDialog *dlg);

static void set_settings_status(WsSettingsDialog *dlg, const gchar *msg, gboolean is_error)
{
    gtk_label_set_text(GTK_LABEL(dlg->status_label), msg ? msg : "");
    gtk_widget_remove_css_class(dlg->status_label, "ws-warn-error");
    gtk_widget_remove_css_class(dlg->status_label, "ws-warn-ok");
    if (msg && msg[0] != '\0') {
        gtk_widget_add_css_class(dlg->status_label,
                                 is_error ? "ws-warn-error" : "ws-warn-ok");
    }
}

static void on_admin_add_item(GtkButton *btn, gpointer user_data)
{
    WsSettingsDialog *dlg = (WsSettingsDialog *)user_data;
    (void)btn;
    if (!dlg->ws->warehouse) return;

    const gchar *name = gtk_editable_get_text(GTK_EDITABLE(dlg->add_name));
    const gchar *unit = gtk_editable_get_text(GTK_EDITABLE(dlg->add_unit));
    double qty = gtk_spin_button_get_value(GTK_SPIN_BUTTON(dlg->add_qty));
    double thresh = gtk_spin_button_get_value(GTK_SPIN_BUTTON(dlg->add_thresh));

    WsStatus st = waresync_admin_add_item(dlg->ws->warehouse, name, unit, qty, thresh);
    if (st != WS_OK) {
        set_settings_status(dlg, waresync_status_to_str(st), TRUE);
        return;
    }
    gtk_editable_set_text(GTK_EDITABLE(dlg->add_name), "");
    set_settings_status(dlg, "Item added to warehouse inventory.", FALSE);
    rebuild_settings_items(dlg);
}

static void on_admin_set_abs(GtkButton *btn, gpointer user_data)
{
    WsAdminRowCtx *ctx = (WsAdminRowCtx *)user_data;
    (void)btn;
    double val = gtk_spin_button_get_value(GTK_SPIN_BUTTON(ctx->abs_spin));
    double thr = gtk_spin_button_get_value(GTK_SPIN_BUTTON(ctx->thresh_spin));

    WsStatus st = waresync_admin_update_item(ctx->dlg->ws->warehouse,
                                             ctx->item_name, val, false, thr, true);
    if (st != WS_OK) {
        set_settings_status(ctx->dlg, waresync_status_to_str(st), TRUE);
        return;
    }
    set_settings_status(ctx->dlg, "Updated item total & low-stock threshold.", FALSE);
    rebuild_settings_items(ctx->dlg);
}

static void on_admin_restock_delta(GtkButton *btn, gpointer user_data)
{
    WsAdminRowCtx *ctx = (WsAdminRowCtx *)user_data;
    (void)btn;
    WsStatus st = waresync_admin_update_item(ctx->dlg->ws->warehouse,
                                             ctx->item_name, ctx->delta, true, 0.0, false);
    if (st != WS_OK) {
        set_settings_status(ctx->dlg, waresync_status_to_str(st), TRUE);
        return;
    }
    char msg[96];
    snprintf(msg, sizeof(msg), "Restocked '%s' by +%.0f.", ctx->item_name, ctx->delta);
    set_settings_status(ctx->dlg, msg, FALSE);
    rebuild_settings_items(ctx->dlg);
}

static void rebuild_settings_items(WsSettingsDialog *dlg)
{
    clear_container(dlg->items_box);
    if (!dlg->ws->warehouse) return;

    WsSnapshot snap;
    if (waresync_get_snapshot(dlg->ws->warehouse, &snap) != WS_OK) return;

    if (snap.item_count == 0) {
        gtk_box_append(GTK_BOX(dlg->items_box),
                       make_label("No inventory items yet. Add one above.", "ws-helper-muted"));
    }

    for (int i = 0; i < snap.item_count; i++) {
        const WsItem *it = &snap.items[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(card, "ws-modal-card");

        char header_txt[160];
        snprintf(header_txt, sizeof(header_txt),
                 "%s (%s)  —  Total: %.1f  |  Locked: %.1f  |  Avail: %.1f",
                 it->name, it->unit, it->total_qty, it->reserved_qty, it->available_qty);
        gtk_box_append(GTK_BOX(card), make_label(header_txt, "ws-settings-item-title"));

        GtkWidget *ctrl = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(ctrl), make_label("Total:", "ws-helper-muted"));
        GtkWidget *abs_spin = gtk_spin_button_new_with_range(0.0, 99999.0, 1.0);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(abs_spin), 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(abs_spin), it->total_qty);
        gtk_widget_set_size_request(abs_spin, 86, -1);
        gtk_box_append(GTK_BOX(ctrl), abs_spin);

        gtk_box_append(GTK_BOX(ctrl), make_label("Low:", "ws-helper-muted"));
        GtkWidget *thr_spin = gtk_spin_button_new_with_range(0.0, 9999.0, 1.0);
        gtk_spin_button_set_digits(GTK_SPIN_BUTTON(thr_spin), 1);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(thr_spin), it->low_stock_threshold);
        gtk_widget_set_size_request(thr_spin, 70, -1);
        gtk_box_append(GTK_BOX(ctrl), thr_spin);

        GtkWidget *set_btn = gtk_button_new_with_label("Update");
        gtk_widget_add_css_class(set_btn, "ws-btn-mini");
        WsAdminRowCtx *ctx_set = g_new0(WsAdminRowCtx, 1);
        ctx_set->dlg = dlg;
        snprintf(ctx_set->item_name, WS_MAX_NAME_LEN, "%s", it->name);
        ctx_set->abs_spin = abs_spin;
        ctx_set->thresh_spin = thr_spin;
        g_object_set_data_full(G_OBJECT(set_btn), "ws-ctx", ctx_set, g_free);
        g_signal_connect(set_btn, "clicked", G_CALLBACK(on_admin_set_abs), ctx_set);
        gtk_box_append(GTK_BOX(ctrl), set_btn);

        GtkWidget *r10 = gtk_button_new_with_label("+10");
        gtk_widget_add_css_class(r10, "ws-btn-mini");
        WsAdminRowCtx *ctx_10 = g_new0(WsAdminRowCtx, 1);
        ctx_10->dlg = dlg;
        snprintf(ctx_10->item_name, WS_MAX_NAME_LEN, "%s", it->name);
        ctx_10->delta = 10.0;
        g_object_set_data_full(G_OBJECT(r10), "ws-ctx", ctx_10, g_free);
        g_signal_connect(r10, "clicked", G_CALLBACK(on_admin_restock_delta), ctx_10);
        gtk_box_append(GTK_BOX(ctrl), r10);

        GtkWidget *r25 = gtk_button_new_with_label("+25");
        gtk_widget_add_css_class(r25, "ws-btn-mini");
        WsAdminRowCtx *ctx_25 = g_new0(WsAdminRowCtx, 1);
        ctx_25->dlg = dlg;
        snprintf(ctx_25->item_name, WS_MAX_NAME_LEN, "%s", it->name);
        ctx_25->delta = 25.0;
        g_object_set_data_full(G_OBJECT(r25), "ws-ctx", ctx_25, g_free);
        g_signal_connect(r25, "clicked", G_CALLBACK(on_admin_restock_delta), ctx_25);
        gtk_box_append(GTK_BOX(ctrl), r25);

        gtk_box_append(GTK_BOX(card), ctrl);
        gtk_box_append(GTK_BOX(dlg->items_box), card);
    }

    waresync_free_snapshot(&snap);
}

static void on_settings_close(GtkButton *btn, gpointer user_data)
{
    WsSettingsDialog *dlg = (WsSettingsDialog *)user_data;
    (void)btn;
    gtk_window_destroy(GTK_WINDOW(dlg->dialog));
}

static void on_settings_destroy(GtkWidget *widget, gpointer user_data)
{
    WsSettingsDialog *dlg = (WsSettingsDialog *)user_data;
    (void)widget;
    if (dlg->ws->settings_dlg == dlg) {
        dlg->ws->settings_dlg = NULL;
    }
    g_free(dlg);
}

void ws_workspace_open_settings_dialog(WsWorkspace *ws)
{
    if (!ws || !ws->warehouse) return;
    if (ws->settings_dlg) {
        gtk_window_present(GTK_WINDOW(ws->settings_dlg->dialog));
        return;
    }

    WsSettingsDialog *dlg = g_new0(WsSettingsDialog, 1);
    dlg->ws = ws;
    ws->settings_dlg = dlg;

    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), "Settings — Warehouse Inventory Management");
    gtk_window_set_transient_for(GTK_WINDOW(win), ws->parent);
    gtk_window_set_modal(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), 620, 560);
    gtk_widget_add_css_class(win, "ws-window");
    dlg->dialog = win;

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(content, "ws-modal-body");
    gtk_box_append(GTK_BOX(content), make_label("Warehouse Inventory Management", "ws-modal-title"));
    gtk_box_append(GTK_BOX(content),
                   make_label("All edits are guarded under mutex locks. Setting Total < Locked/Reserved is forbidden.",
                              "ws-helper-muted"));

    /* Add new item card */
    GtkWidget *add_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(add_card, "ws-modal-card");
    gtk_box_append(GTK_BOX(add_card), make_label("ADD NEW ITEM", "ws-section-kicker"));

    GtkWidget *add_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    dlg->add_name = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(dlg->add_name), "Item name (unique)");
    gtk_widget_set_hexpand(dlg->add_name, TRUE);

    dlg->add_unit = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(dlg->add_unit), "kg");
    gtk_entry_set_placeholder_text(GTK_ENTRY(dlg->add_unit), "unit");
    gtk_widget_set_size_request(dlg->add_unit, 64, -1);

    dlg->add_qty = gtk_spin_button_new_with_range(0.0, 99999.0, 5.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(dlg->add_qty), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->add_qty), 20.0);
    gtk_widget_set_size_request(dlg->add_qty, 82, -1);

    dlg->add_thresh = gtk_spin_button_new_with_range(0.0, 9999.0, 1.0);
    gtk_spin_button_set_digits(GTK_SPIN_BUTTON(dlg->add_thresh), 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(dlg->add_thresh), 10.0);
    gtk_widget_set_size_request(dlg->add_thresh, 70, -1);
    gtk_widget_set_tooltip_text(dlg->add_thresh, "Low-stock threshold");

    GtkWidget *add_btn = gtk_button_new_with_label("Add Item");
    gtk_widget_add_css_class(add_btn, "ws-button");
    gtk_widget_add_css_class(add_btn, "ws-button-primary");

    gtk_box_append(GTK_BOX(add_row), dlg->add_name);
    gtk_box_append(GTK_BOX(add_row), dlg->add_unit);
    gtk_box_append(GTK_BOX(add_row), dlg->add_qty);
    gtk_box_append(GTK_BOX(add_row), dlg->add_thresh);
    gtk_box_append(GTK_BOX(add_row), add_btn);
    gtk_box_append(GTK_BOX(add_card), add_row);
    gtk_box_append(GTK_BOX(content), add_card);

    dlg->status_label = make_label("", "ws-helper-muted");
    gtk_box_append(GTK_BOX(content), dlg->status_label);

    gtk_box_append(GTK_BOX(content), make_label("EXISTING INVENTORY", "ws-section-kicker"));
    dlg->items_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(content), make_vscroll(dlg->items_box));

    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    GtkWidget *close_btn = gtk_button_new_with_label("Close");
    gtk_widget_add_css_class(close_btn, "ws-button");
    gtk_widget_add_css_class(close_btn, "ws-button-ghost");
    gtk_box_append(GTK_BOX(footer), spacer);
    gtk_box_append(GTK_BOX(footer), close_btn);
    gtk_box_append(GTK_BOX(content), footer);

    gtk_window_set_child(GTK_WINDOW(win), content);
    g_signal_connect(add_btn, "clicked", G_CALLBACK(on_admin_add_item), dlg);
    g_signal_connect(close_btn, "clicked", G_CALLBACK(on_settings_close), dlg);
    g_signal_connect(win, "destroy", G_CALLBACK(on_settings_destroy), dlg);

    rebuild_settings_items(dlg);
    gtk_window_present(GTK_WINDOW(win));
}

/* ============================================================================
 * Live Snapshot Polling & Rendering
 * ============================================================================ */

static void render_ready_queue(WsWorkspace *ws, const WsSnapshot *snap)
{
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->ready_count);
    gtk_label_set_text(GTK_LABEL(ws->ready_count_label), count_buf);

    clear_container(ws->ready_list_box);
    if (snap->ready_count == 0) {
        gtk_box_append(GTK_BOX(ws->ready_list_box),
                       make_label("No orders waiting", "ws-empty-hint"));
        return;
    }

    int limit = (snap->ready_count > 30) ? 30 : snap->ready_count;
    for (int i = 0; i < limit; i++) {
        const WsOrder *o = &snap->ready_orders[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(card, "ws-queue-card");
        if (i == 0) gtk_widget_add_css_class(card, "ws-queue-next");
        if (o->has_waiter_turn) gtk_widget_add_css_class(card, "ws-queue-turn");
        else if (o->escalated) gtk_widget_add_css_class(card, "ws-queue-esc");

        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        char pos_txt[12];
        snprintf(pos_txt, sizeof(pos_txt), "#%d", i + 1);
        gtk_box_append(GTK_BOX(top), make_label(pos_txt, "ws-queue-pos"));

        char title[32];
        snprintf(title, sizeof(title), "O#%d", o->id);
        GtkWidget *tl = make_label(title, "ws-card-id");
        gtk_widget_set_hexpand(tl, TRUE);
        gtk_box_append(GTK_BOX(top), tl);

        if (o->has_waiter_turn) {
            GtkWidget *tb = gtk_label_new("TURN");
            gtk_widget_add_css_class(tb, "ws-turn-pill");
            gtk_widget_set_tooltip_text(tb, "Woken by lock-unlock signal (logical baton pass)");
            gtk_box_append(GTK_BOX(top), tb);
        } else if (o->escalated) {
            GtkWidget *eb = gtk_label_new("ESC");
            gtk_widget_add_css_class(eb, "ws-esc-pill");
            gtk_widget_set_tooltip_text(eb, "Multi-item anti-starvation escalation active");
            gtk_box_append(GTK_BOX(top), eb);
        }

        if (snap->active_algo == WS_ALGO_PRIORITY) {
            char prio_txt[28];
            if (o->aging_boost > 0) {
                snprintf(prio_txt, sizeof(prio_txt), "P%d+%d", o->base_priority, o->aging_boost);
            } else {
                snprintf(prio_txt, sizeof(prio_txt), "P%d", o->priority);
            }
            GtkWidget *pl = gtk_label_new(prio_txt);
            gtk_widget_add_css_class(pl, o->aging_boost > 0 ? "ws-prio-pill-aged" : "ws-prio-pill");
            gtk_box_append(GTK_BOX(top), pl);
        }
        gtk_box_append(GTK_BOX(card), top);

        char items_txt[160];
        format_order_items_short(o, items_txt, sizeof(items_txt));
        gtk_box_append(GTK_BOX(card), make_label(items_txt, "ws-card-items"));

        /* Progressive disclosure: show saved PCB / retry / preempt info when relevant */
        if (o->retry_after_sec > snap->sim_time_sec + 1e-6) {
            char rb[96];
            snprintf(rb, sizeof(rb), "Retry %.1fs  \xC2\xB7  PCB CS %d  \xC2\xB7  RB %d",
                     o->retry_after_sec - snap->sim_time_sec, o->pcb.context_switches, o->rollback_count);
            gtk_box_append(GTK_BOX(card), make_label(rb, "ws-warn-amber"));
        } else if (o->pcb.context_switches > 0 || o->progress_pct > 0.5) {
            char pb[112];
            snprintf(pb, sizeof(pb), "Saved PCB  \xC2\xB7  PC L%d:U%.0f  \xC2\xB7  CS %d%s",
                     o->pcb.pc_line, o->pcb.pc_unit, o->pcb.context_switches,
                     o->preempt_reserved ? "  \xC2\xB7  Rsvd" : "");
            gtk_box_append(GTK_BOX(card), make_label(pb, "ws-chip-info"));
        }

        gtk_box_append(GTK_BOX(ws->ready_list_box), card);
    }
}

static void render_waiting_queue(WsWorkspace *ws, const WsSnapshot *snap)
{
    if (!ws->waiting_list_box || !ws->waiting_count_label) return;

    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->waiting_order_count);
    gtk_label_set_text(GTK_LABEL(ws->waiting_count_label), count_buf);

    clear_container(ws->waiting_list_box);
    if (snap->waiting_order_count == 0) {
        gtk_box_append(GTK_BOX(ws->waiting_list_box),
                       make_label("No parked orders", "ws-empty-hint"));
        return;
    }

    int limit = (snap->waiting_order_count > 25) ? 25 : snap->waiting_order_count;
    for (int i = 0; i < limit; i++) {
        const WsOrder *o = &snap->waiting_orders[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(card, "ws-wait-card");

        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        char qpos[16];
        snprintf(qpos, sizeof(qpos), "#%d", o->wait_queue_pos > 0 ? o->wait_queue_pos : i + 1);
        gtk_box_append(GTK_BOX(top), make_label(qpos, "ws-wait-pos"));

        char title[32];
        snprintf(title, sizeof(title), "O#%d", o->id);
        GtkWidget *tl = make_label(title, "ws-card-id");
        gtk_widget_set_hexpand(tl, TRUE);
        gtk_box_append(GTK_BOX(top), tl);

        double waited = snap->sim_time_sec - o->wait_started_sim_sec;
        if (waited < 0.0) waited = 0.0;
        char wtime[24];
        snprintf(wtime, sizeof(wtime), "%.1fs", waited);
        gtk_box_append(GTK_BOX(top), make_label(wtime, "ws-wait-time"));
        gtk_box_append(GTK_BOX(card), top);

        GtkWidget *chips = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
        char wlbl[96];
        snprintf(wlbl, sizeof(wlbl), "Awaits: %s",
                 o->waiting_item_name[0] ? o->waiting_item_name : "mutex");
        gtk_box_append(GTK_BOX(chips), make_label(wlbl, "ws-chip-wait"));

        if (o->defer_count > 0) {
            char df[28];
            snprintf(df, sizeof(df), "Defer %d", o->defer_count);
            gtk_box_append(GTK_BOX(chips), make_label(df, "ws-prio-pill"));
        }
        gtk_box_append(GTK_BOX(card), chips);

        char pb[96];
        snprintf(pb, sizeof(pb), "PCB WAITING  \xC2\xB7  PC L%d:U%.0f  \xC2\xB7  CS %d",
                 o->pcb.pc_line, o->pcb.pc_unit, o->pcb.context_switches);
        gtk_box_append(GTK_BOX(card), make_label(pb, "ws-card-meta"));

        gtk_box_append(GTK_BOX(ws->waiting_list_box), card);
    }
}

static void render_scheduled_arrivals(WsWorkspace *ws, const WsSnapshot *snap)
{
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->scheduled_order_count);
    gtk_label_set_text(GTK_LABEL(ws->scheduled_count_label), count_buf);

    clear_container(ws->scheduled_list_box);
    if (snap->scheduled_order_count == 0) {
        gtk_box_append(GTK_BOX(ws->scheduled_list_box),
                       make_label("None scheduled", "ws-empty-hint"));
        return;
    }

    int limit = (snap->scheduled_order_count > 25) ? 25 : snap->scheduled_order_count;
    for (int i = 0; i < limit; i++) {
        const WsOrder *o = &snap->scheduled_orders[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        gtk_widget_add_css_class(card, "ws-sched-card");

        double rem = o->scheduled_arrival_sec - snap->sim_time_sec;
        if (rem < 0.0) rem = 0.0;

        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char title[32];
        snprintf(title, sizeof(title), "O#%d", o->id);
        GtkWidget *tl = make_label(title, "ws-card-id");
        gtk_widget_set_hexpand(tl, TRUE);

        char eta[32];
        snprintf(eta, sizeof(eta), "in %.1fs", rem);
        GtkWidget *el = make_label(eta, "ws-eta-badge");
        gtk_label_set_xalign(GTK_LABEL(el), 1.0);
        gtk_box_append(GTK_BOX(top), tl);
        gtk_box_append(GTK_BOX(top), el);
        gtk_box_append(GTK_BOX(card), top);

        char items_txt[160];
        format_order_items_short(o, items_txt, sizeof(items_txt));
        gtk_box_append(GTK_BOX(card), make_label(items_txt, "ws-card-items"));
        gtk_box_append(GTK_BOX(ws->scheduled_list_box), card);
    }
}

static void render_robot_bay(WsWorkspace *ws, const WsSnapshot *snap)
{
    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), "%d", snap->robot_count);
    gtk_label_set_text(GTK_LABEL(ws->robot_count_label), count_buf);

    clear_container(ws->robot_bay_box);
    for (int i = 0; i < snap->robot_count; i++) {
        const WsRobot *r = &snap->robots[i];
        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
        gtk_widget_add_css_class(card, "ws-robot-card");
        if (r->in_deadlock_cycle) {
            gtk_widget_add_css_class(card, "ws-card-deadlock");
        }

        /* Header row: Robot name + subtle rate + bold semantic state pill */
        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char name_txt[32];
        snprintf(name_txt, sizeof(name_txt), "Robot %d", r->id);
        GtkWidget *id_lbl = make_label(name_txt, "ws-robot-id");
        char rate_txt[32];
        snprintf(rate_txt, sizeof(rate_txt), "%.1f/s",
                 waresync_effective_pick_rate(r, snap->sim_speed));
        GtkWidget *rate_lbl = make_label(rate_txt, "ws-robot-rate");
        gtk_widget_set_hexpand(rate_lbl, TRUE);
        char rate_tip[64];
        snprintf(rate_tip, sizeof(rate_tip), "Base: %.1f/s  |  Effective: %.2f/s (%.2fx)",
                 r->base_pick_rate, waresync_effective_pick_rate(r, snap->sim_speed),
                 snap->sim_speed);
        gtk_widget_set_tooltip_text(rate_lbl, rate_tip);

        GtkWidget *badge = gtk_label_new(waresync_robot_state_to_str(r->state));
        gtk_widget_add_css_class(badge, "ws-state-badge");
        gtk_widget_add_css_class(badge, robot_state_css_class(r->state));
        gtk_box_append(GTK_BOX(top), id_lbl);
        gtk_box_append(GTK_BOX(top), rate_lbl);
        gtk_box_append(GTK_BOX(top), badge);
        gtk_box_append(GTK_BOX(card), top);

        /* Order + Progress Bar (only when active) */
        if (r->current_order_id > 0) {
            GtkWidget *orow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            char otxt[96];
            snprintf(otxt, sizeof(otxt), "O#%d  \xC2\xB7  %s", r->current_order_id, r->current_item);
            GtkWidget *ol = make_label(otxt, "ws-card-items");
            gtk_widget_set_hexpand(ol, TRUE);
            char ptxt[16];
            snprintf(ptxt, sizeof(ptxt), "%.0f%%", r->progress_exact_pct);
            GtkWidget *pl = make_label(ptxt, "ws-card-meta");
            gtk_label_set_xalign(GTK_LABEL(pl), 1.0);
            gtk_box_append(GTK_BOX(orow), ol);
            gtk_box_append(GTK_BOX(orow), pl);
            gtk_box_append(GTK_BOX(card), orow);

            GtkWidget *pbar = gtk_progress_bar_new();
            gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(pbar),
                                          CLAMP(r->progress_exact_pct / 100.0, 0.0, 1.0));
            gtk_widget_add_css_class(pbar, r->in_deadlock_cycle ? "ws-pbar-danger" : "ws-pbar");
            gtk_box_append(GTK_BOX(card), pbar);

            /* Compact live PCB mini-card with quantum slice bar */
            const WsOrder *active_o = NULL;
            for (int oi = snap->order_count - 1; oi >= 0; oi--) {
                if (snap->orders[oi].id == r->current_order_id) {
                    active_o = &snap->orders[oi];
                    break;
                }
            }
            if (active_o != NULL) {
                GtkWidget *pcb_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
                gtk_widget_add_css_class(pcb_box, "ws-pcb-card");

                GtkWidget *pcb_top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                GtkWidget *pbadge = gtk_label_new(waresync_proc_state_to_str(active_o->pcb.state));
                gtk_widget_add_css_class(pbadge, "ws-pbadge");
                gtk_widget_add_css_class(pbadge, proc_state_badge_css(active_o->pcb.state));
                gtk_box_append(GTK_BOX(pcb_top), pbadge);

                char pcb_line[160];
                snprintf(pcb_line, sizeof(pcb_line),
                         "PID %d  \xC2\xB7  PC L%d:U%.0f  \xC2\xB7  CPU %.0fms  \xC2\xB7  CS %d",
                         active_o->pcb.pid,
                         active_o->pcb.pc_line,
                         active_o->pcb.pc_unit,
                         active_o->pcb.cpu_time_ms,
                         active_o->pcb.context_switches);
                GtkWidget *plbl = make_label(pcb_line, "ws-pcb-mini-text");
                gtk_widget_set_hexpand(plbl, TRUE);
                gtk_box_append(GTK_BOX(pcb_top), plbl);
                gtk_box_append(GTK_BOX(pcb_box), pcb_top);

                if (snap->active_algo == WS_ALGO_RR) {
                    int qlim = active_o->pcb.quantum_limit_ms > 0
                                   ? active_o->pcb.quantum_limit_ms : snap->rr_quantum_ms;
                    double qfrac = (qlim > 0) ? CLAMP(active_o->pcb.quantum_used_ms / (double)qlim, 0.0, 1.0) : 0.0;
                    GtkWidget *qrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                    char qtxt[36];
                    snprintf(qtxt, sizeof(qtxt), "Q %.0f/%dms", active_o->pcb.quantum_used_ms, qlim);
                    gtk_box_append(GTK_BOX(qrow), make_label(qtxt, "ws-pcb-q-lbl"));

                    WsQuantumBarData *qd = g_new0(WsQuantumBarData, 1);
                    qd->frac = qfrac;
                    qd->active = (active_o->pcb.state == WS_PROC_RUNNING);
                    qd->is_warn = (qfrac >= 0.80);
                    GtkWidget *qbar = gtk_drawing_area_new();
                    gtk_widget_set_hexpand(qbar, TRUE);
                    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(qbar), 5);
                    gtk_widget_set_size_request(qbar, 60, 5);
                    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(qbar), draw_quantum_bar, qd, g_free);
                    gtk_widget_set_valign(qbar, GTK_ALIGN_CENTER);
                    gtk_box_append(GTK_BOX(qrow), qbar);
                    gtk_box_append(GTK_BOX(pcb_box), qrow);
                }

                gtk_box_append(GTK_BOX(card), pcb_box);
            }
        }

        /* Lock & Semaphore chips — ONLY shown when holding/waiting (zero idle noise!) */
        if (r->held_count > 0 || r->in_pathway || r->in_packing ||
            (r->waiting_item_id >= 0 && r->waiting_item_name[0] != '\0')) {
            GtkWidget *locks_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            gtk_widget_add_css_class(locks_row, "ws-locks-row");
            if (r->in_pathway) {
                gtk_box_append(GTK_BOX(locks_row), make_label("PATH SEM", "ws-chip-sem"));
            }
            if (r->in_packing) {
                gtk_box_append(GTK_BOX(locks_row), make_label("PACK SEM", "ws-chip-sem"));
            }
            if (r->held_count > 0) {
                char held[140];
                held[0] = '\0';
                size_t off = 0;
                for (int h = 0; h < r->held_count; h++) {
                    int w = snprintf(held + off, sizeof(held) - off, "%s%s",
                                     (h > 0) ? ", " : "", r->held_item_names[h]);
                    if (w > 0 && (size_t)w < sizeof(held) - off) off += (size_t)w;
                }
                char hchip[160];
                snprintf(hchip, sizeof(hchip),
                         (r->held_count == 1) ? "Box Lock: %s" : "Held: %s", held);
                gtk_box_append(GTK_BOX(locks_row), make_label(hchip, "ws-chip-held"));
            }
            if (r->waiting_item_id >= 0 && r->waiting_item_name[0] != '\0') {
                char wchip[96];
                snprintf(wchip, sizeof(wchip), "Waits: %s", r->waiting_item_name);
                gtk_box_append(GTK_BOX(locks_row),
                               make_label(wchip, r->in_deadlock_cycle ? "ws-chip-deadlock" : "ws-chip-wait"));
            }
            gtk_box_append(GTK_BOX(card), locks_row);
        }

        /* Activity counters shown once robot has done any work */
        if (r->tasks_completed > 0 || r->rollback_count > 0 ||
            r->defer_count > 0 || r->signals_sent > 0) {
            char stxt[112];
            snprintf(stxt, sizeof(stxt), "Done %d  \xC2\xB7  Defers %d  \xC2\xB7  Signals %d%s",
                     r->tasks_completed, r->defer_count, r->signals_sent,
                     r->rollback_count > 0 ? "  \xC2\xB7  RB" : "");
            if (r->rollback_count > 0) {
                snprintf(stxt, sizeof(stxt),
                         "Done %d  \xC2\xB7  Defers %d  \xC2\xB7  Signals %d  \xC2\xB7  RB %d",
                         r->tasks_completed, r->defer_count, r->signals_sent, r->rollback_count);
            }
            gtk_box_append(GTK_BOX(card), make_label(stxt, "ws-card-meta"));
        }

        gtk_box_append(GTK_BOX(ws->robot_bay_box), card);
    }
}

static void render_inventory_dock(WsWorkspace *ws, const WsSnapshot *snap)
{
    clear_container(ws->inv_dock_box);
    if (snap->item_count == 0) {
        gtk_box_append(GTK_BOX(ws->inv_dock_box),
                       make_label("No items yet", "ws-empty-hint"));
        return;
    }

    for (int i = 0; i < snap->item_count; i++) {
        const WsItem *it = &snap->items[i];
        gboolean is_out = (it->available_qty <= 1e-9);
        gboolean is_low = (!is_out && it->available_qty <= it->low_stock_threshold + 1e-9);

        GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_add_css_class(card, "ws-inv-card");
        if (it->in_deadlock_cycle) {
            gtk_widget_add_css_class(card, "ws-card-deadlock");
        }

        /* Line 1: Clean Item Name + Bold Available Readout */
        GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *nl = make_label(it->name, "ws-inv-name");
        gtk_widget_set_hexpand(nl, TRUE);
        char av_q[24], av_txt[48];
        format_qty_clean(av_q, sizeof(av_q), it->available_qty);
        snprintf(av_txt, sizeof(av_txt), "%s %s", av_q, it->unit);
        GtkWidget *avl = gtk_label_new(av_txt);
        gtk_widget_add_css_class(avl, "ws-inv-avail");
        if (is_out) gtk_widget_add_css_class(avl, "ws-inv-avail-out");
        else if (is_low) gtk_widget_add_css_class(avl, "ws-inv-avail-low");
        gtk_box_append(GTK_BOX(top), nl);
        gtk_box_append(GTK_BOX(top), avl);
        gtk_box_append(GTK_BOX(card), top);

        /* Line 2: Sleek segmented bar (8px rounded feel) */
        WsInvBarData *bd = g_new0(WsInvBarData, 1);
        bd->total = it->total_qty;
        bd->reserved = it->reserved_qty;
        bd->available = it->available_qty;
        bd->in_deadlock = it->in_deadlock_cycle;
        bd->low_stock = is_low;

        GtkWidget *bar = gtk_drawing_area_new();
        gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(bar), 7);
        gtk_widget_set_size_request(bar, -1, 7);
        gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(bar), draw_inventory_bar, bd, g_free);
        gtk_box_append(GTK_BOX(card), bar);

        /* Line 3: Minimal total + optional active lock/low pills */
        GtkWidget *meta = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        char tot_q[24], res_q[24], nums[64];
        format_qty_clean(tot_q, sizeof(tot_q), it->total_qty);
        if (it->reserved_qty > 1e-4) {
            format_qty_clean(res_q, sizeof(res_q), it->reserved_qty);
            snprintf(nums, sizeof(nums), "Total %s \xC2\xB7 Locked %s", tot_q, res_q);
        } else {
            snprintf(nums, sizeof(nums), "Total %s", tot_q);
        }
        GtkWidget *ml = make_label(nums, "ws-inv-nums");
        gtk_widget_set_hexpand(ml, TRUE);
        gtk_box_append(GTK_BOX(meta), ml);

        if (it->lock_holder_robot_id > 0) {
            char lk[24];
            snprintf(lk, sizeof(lk), "Locked: R%d", it->lock_holder_robot_id);
            GtkWidget *lkb = gtk_label_new(lk);
            gtk_widget_add_css_class(lkb, it->in_deadlock_cycle ? "ws-chip-deadlock" : "ws-chip-held");
            gtk_box_append(GTK_BOX(meta), lkb);
        } else if (it->turn_order_id > 0) {
            char tk[28];
            snprintf(tk, sizeof(tk), "Turn: O#%d", it->turn_order_id);
            GtkWidget *tkb = gtk_label_new(tk);
            gtk_widget_add_css_class(tkb, "ws-turn-pill");
            gtk_box_append(GTK_BOX(meta), tkb);
        }
        if (it->queued_waiter_count > 0) {
            char qw[20];
            snprintf(qw, sizeof(qw), "%dW", it->queued_waiter_count);
            GtkWidget *qwb = gtk_label_new(qw);
            gtk_widget_add_css_class(qwb, "ws-chip-wait");
            gtk_box_append(GTK_BOX(meta), qwb);
        }
        if (is_out) {
            GtkWidget *ob = gtk_label_new("OUT");
            gtk_widget_add_css_class(ob, "ws-chip-out");
            gtk_box_append(GTK_BOX(meta), ob);
        } else if (is_low) {
            GtkWidget *lb = gtk_label_new("LOW");
            gtk_widget_add_css_class(lb, "ws-chip-low");
            gtk_box_append(GTK_BOX(meta), lb);
        }
        gtk_box_append(GTK_BOX(card), meta);

        gtk_box_append(GTK_BOX(ws->inv_dock_box), card);
    }
}

static void render_bottom_drawer(WsWorkspace *ws, const WsSnapshot *snap)
{
    int completed = 0;
    int failed = 0;
    for (int i = 0; i < snap->order_count; i++) {
        if (snap->orders[i].state == WS_ORDER_COMPLETED) completed++;
        if (snap->orders[i].state == WS_ORDER_FAILED_STOCK ||
            snap->orders[i].state == WS_ORDER_FAILED_DEADLOCK) failed++;
    }

int robot_sig_total = 0;
    for (int i = 0; i < snap->robot_count; i++) {
        robot_sig_total += snap->robots[i].signals_sent;
    }

    char toggle_txt[180];
    snprintf(toggle_txt, sizeof(toggle_txt),
             "%s  Activity, PCB & Logs   \xC2\xB7   Done %d   \xC2\xB7   Failed %d   \xC2\xB7   Wait %d   \xC2\xB7   CS %d   \xC2\xB7   Sig %d   \xC2\xB7   Events %d",
              ws->drawer_expanded ? "\xE2\x96\xBC" : "\xE2\x96\xB2",
              completed, failed, snap->waiting_order_count,
              snap->metrics.total_context_switches, snap->metrics.total_signals, snap->trace_count);
    gtk_label_set_text(GTK_LABEL(ws->drawer_toggle_label), toggle_txt);
    if (ws->drawer_toggle_btn) {
        char sig_tip[180];
        snprintf(sig_tip, sizeof(sig_tip),
                 "Sig = total signals sent by robots (mutex + semaphore unlocks): %d (mutex/turn wakeups incl. lease release: %d)",
                 robot_sig_total, snap->metrics.total_signals);
        gtk_widget_set_tooltip_text(ws->drawer_toggle_btn, sig_tip);
    }

    if (!ws->drawer_expanded) return;

    /* 5-state OS Process Lifecycle counters */
    int cnt_new = 0, cnt_ready = 0, cnt_run = 0, cnt_wait = 0, cnt_term = 0;
    for (int i = 0; i < snap->order_count; i++) {
        switch (snap->orders[i].pcb.state) {
            case WS_PROC_NEW:        cnt_new++; break;
            case WS_PROC_READY:      cnt_ready++; break;
            case WS_PROC_RUNNING:    cnt_run++; break;
            case WS_PROC_WAITING:    cnt_wait++; break;
            case WS_PROC_TERMINATED: cnt_term++; break;
            default: break;
        }
    }
    if (ws->pcb_state_new_lbl) {
        char b[32];
        snprintf(b, sizeof(b), "NEW  %d", cnt_new);
        gtk_label_set_text(GTK_LABEL(ws->pcb_state_new_lbl), b);
        snprintf(b, sizeof(b), "READY  %d", cnt_ready);
        gtk_label_set_text(GTK_LABEL(ws->pcb_state_ready_lbl), b);
        snprintf(b, sizeof(b), "RUNNING  %d", cnt_run);
        gtk_label_set_text(GTK_LABEL(ws->pcb_state_run_lbl), b);
        snprintf(b, sizeof(b), "WAITING  %d", cnt_wait);
        gtk_label_set_text(GTK_LABEL(ws->pcb_state_wait_lbl), b);
        snprintf(b, sizeof(b), "TERMINATED  %d", cnt_term);
        gtk_label_set_text(GTK_LABEL(ws->pcb_state_term_lbl), b);
    }

    gboolean is_rr = (snap->active_algo == WS_ALGO_RR);
    gboolean is_prio = (snap->active_algo == WS_ALGO_PRIORITY);

    /* Live PCB Table (styled structured rows, active non-terminated first) */
    if (ws->pcb_list_box) {
        clear_container(ws->pcb_list_box);

        GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_add_css_class(hdr, "ws-pcb-table-hdr");
        const struct { const char *t; int w; } cols[] = {
            { "PID", 54 }, { "STATE", 94 }, { "CPU", 42 }, { "PC", 68 },
            { "PRIO", 56 }, { "CPU ms", 62 }, { "QUANTUM", 110 },
            { "CS / DF / RB", 92 }, { "LOCKS", 136 }, { "SAVED CONTEXT", 140 }
        };
        for (int ci = 0; ci < 10; ci++) {
            if (ci == 4 && !is_prio) continue;
            if (ci == 6 && !is_rr) continue;
            GtkWidget *cl = make_label(cols[ci].t, "ws-pcb-col-hdr");
            gtk_widget_set_size_request(cl, cols[ci].w, -1);
            if (ci == 9) gtk_widget_set_hexpand(cl, TRUE);
            gtk_box_append(GTK_BOX(hdr), cl);
        }
        gtk_box_append(GTK_BOX(ws->pcb_list_box), hdr);

        int p_shown = 0;
        for (int pass = 0; pass < 2; pass++) {
            for (int i = snap->order_count - 1; i >= 0 && p_shown < 80; i--) {
                const WsOrder *o = &snap->orders[i];
                gboolean is_term = (o->pcb.state == WS_PROC_TERMINATED);
                if ((pass == 0 && is_term) || (pass == 1 && !is_term)) continue;

                GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
                gtk_widget_add_css_class(row, "ws-pcb-row");
                if (o->pcb.state == WS_PROC_RUNNING) gtk_widget_add_css_class(row, "ws-pcb-row-run");
                else if (o->pcb.state == WS_PROC_WAITING) gtk_widget_add_css_class(row, "ws-pcb-row-wait");

                char b[64];
                snprintf(b, sizeof(b), "%d", o->pcb.pid > 0 ? o->pcb.pid : o->id);
                GtkWidget *c_pid = make_label(b, "ws-pcb-cell-strong");
                gtk_widget_set_size_request(c_pid, 54, -1);
                gtk_box_append(GTK_BOX(row), c_pid);

                GtkWidget *sb_wrap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
                gtk_widget_set_size_request(sb_wrap, 94, -1);
                GtkWidget *sbadge = gtk_label_new(waresync_proc_state_to_str(o->pcb.state));
                gtk_widget_add_css_class(sbadge, "ws-pbadge");
                gtk_widget_add_css_class(sbadge, proc_state_badge_css(o->pcb.state));
                gtk_box_append(GTK_BOX(sb_wrap), sbadge);
                gtk_box_append(GTK_BOX(row), sb_wrap);

                if (o->pcb.assigned_cpu > 0) snprintf(b, sizeof(b), "R%d", o->pcb.assigned_cpu);
                else snprintf(b, sizeof(b), "-");
                GtkWidget *c_cpu = make_label(b, "ws-pcb-cell");
                gtk_widget_set_size_request(c_cpu, 42, -1);
                gtk_box_append(GTK_BOX(row), c_cpu);

                snprintf(b, sizeof(b), "L%d:U%.0f", o->pcb.pc_line, o->pcb.pc_unit);
                GtkWidget *c_pc = make_label(b, "ws-pcb-cell");
                gtk_widget_set_size_request(c_pc, 68, -1);
                gtk_box_append(GTK_BOX(row), c_pc);

                if (is_prio) {
                    if (o->aging_boost > 0) snprintf(b, sizeof(b), "P%d+%d", o->base_priority, o->aging_boost);
                    else snprintf(b, sizeof(b), "P%d", o->priority);
                    GtkWidget *c_pr = make_label(b, o->aging_boost > 0 ? "ws-pcb-cell-cyan" : "ws-pcb-cell");
                    gtk_widget_set_size_request(c_pr, 56, -1);
                    gtk_box_append(GTK_BOX(row), c_pr);
                }

                snprintf(b, sizeof(b), "%.0f", o->pcb.cpu_time_ms);
                GtkWidget *c_ct = make_label(b, "ws-pcb-cell");
                gtk_widget_set_size_request(c_ct, 62, -1);
                gtk_box_append(GTK_BOX(row), c_ct);

                if (is_rr) {
                    int qlim = o->pcb.quantum_limit_ms > 0 ? o->pcb.quantum_limit_ms : snap->rr_quantum_ms;
                    GtkWidget *qwrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
                    gtk_widget_set_size_request(qwrap, 110, -1);
                    gtk_widget_set_valign(qwrap, GTK_ALIGN_CENTER);
                    snprintf(b, sizeof(b), "%.0f/%dms", o->pcb.quantum_used_ms, qlim);
                    gtk_box_append(GTK_BOX(qwrap), make_label(b, "ws-pcb-q-lbl"));
                    WsQuantumBarData *qd = g_new0(WsQuantumBarData, 1);
                    qd->frac = (qlim > 0) ? CLAMP(o->pcb.quantum_used_ms / (double)qlim, 0.0, 1.0) : 0.0;
                    qd->active = (o->pcb.state == WS_PROC_RUNNING);
                    qd->is_warn = (qd->frac >= 0.80);
                    GtkWidget *qbar = gtk_drawing_area_new();
                    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(qbar), 4);
                    gtk_widget_set_size_request(qbar, 100, 4);
                    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(qbar), draw_quantum_bar, qd, g_free);
                    gtk_box_append(GTK_BOX(qwrap), qbar);
                    gtk_box_append(GTK_BOX(row), qwrap);
                }

                snprintf(b, sizeof(b), "%d / %d / %d",
                         o->pcb.context_switches, o->defer_count, o->rollback_count);
                GtkWidget *c_cs = make_label(b, "ws-pcb-cell");
                gtk_widget_set_size_request(c_cs, 92, -1);
                gtk_box_append(GTK_BOX(row), c_cs);

                const char *locks = o->pcb.held_locks[0] ? o->pcb.held_locks
                                  : (o->pcb.waiting_lock[0] ? o->pcb.waiting_lock : "-");
                GtkWidget *c_lk = make_label(locks,
                                             o->pcb.held_locks[0] ? "ws-pcb-cell-green"
                                             : (o->pcb.waiting_lock[0] ? "ws-pcb-cell-amber" : "ws-pcb-cell"));
                gtk_widget_set_size_request(c_lk, 136, -1);
                gtk_box_append(GTK_BOX(row), c_lk);

                char ctx_buf[180];
                snprintf(ctx_buf, sizeof(ctx_buf), "%s%s%s",
                         o->pcb.last_save_reason[0] ? o->pcb.last_save_reason : "-",
                         o->pcb.saved_ctx[0] ? "  " : "",
                         o->pcb.saved_ctx[0] ? o->pcb.saved_ctx : "");
                GtkWidget *c_ctx = make_label(ctx_buf, "ws-pcb-cell-muted");
                gtk_widget_set_hexpand(c_ctx, TRUE);
                gtk_box_append(GTK_BOX(row), c_ctx);

                gtk_box_append(GTK_BOX(ws->pcb_list_box), row);
                p_shown++;
            }
        }
        if (p_shown == 0) {
            gtk_box_append(GTK_BOX(ws->pcb_list_box),
                           make_label("No processes yet. Submit or generate orders to inspect live PCBs.",
                                      "ws-empty-hint"));
        }
    }

    clear_container(ws->completed_list_box);
    clear_container(ws->failed_list_box);

    int c_shown = 0, f_shown = 0;
    for (int i = snap->order_count - 1; i >= 0; i--) {
        const WsOrder *o = &snap->orders[i];
        char items_txt[160];
        format_order_items_short(o, items_txt, sizeof(items_txt));
        if (o->state == WS_ORDER_COMPLETED && c_shown < 80) {
            char line[280];
            if (is_prio) {
                snprintf(line, sizeof(line),
                         "[t=%.2fs] O#%d  R%d  P%d  |  %s  |  Rollbacks: %d",
                         o->finish_sim_sec, o->id, o->assigned_robot_id,
                         o->priority, items_txt, o->rollback_count);
            } else {
                snprintf(line, sizeof(line),
                         "[t=%.2fs] O#%d  R%d  |  %s  |  Rollbacks: %d",
                         o->finish_sim_sec, o->id, o->assigned_robot_id,
                         items_txt, o->rollback_count);
            }
            gtk_box_append(GTK_BOX(ws->completed_list_box), make_label(line, "ws-drawer-row-ok"));
            c_shown++;
        } else if ((o->state == WS_ORDER_FAILED_STOCK || o->state == WS_ORDER_FAILED_DEADLOCK) && f_shown < 80) {
            char line[280];
            snprintf(line, sizeof(line),
                     "[t=%.2fs] O#%d  %s  |  %s",
                     o->finish_sim_sec, o->id,
                     o->fail_reason[0] ? o->fail_reason : waresync_order_state_to_str(o->state),
                     items_txt);
            gtk_box_append(GTK_BOX(ws->failed_list_box), make_label(line, "ws-drawer-row-fail"));
            f_shown++;
        }
    }
    if (c_shown == 0) {
        gtk_box_append(GTK_BOX(ws->completed_list_box), make_label("No completed orders yet.", "ws-empty-hint"));
    }
    if (f_shown == 0) {
        gtk_box_append(GTK_BOX(ws->failed_list_box), make_label("No failed/rejected orders.", "ws-empty-hint"));
    }

    /* Trace log (newest first for immediate visibility) */
    uint64_t newest_seq = (snap->trace_count > 0) ? snap->trace_events[snap->trace_count - 1].seq : 0;
    if (ws->trace_dirty || newest_seq != ws->last_trace_seq) {
        ws->trace_dirty = FALSE;
        ws->last_trace_seq = newest_seq;
        clear_container(ws->trace_list_box);
        int start = (snap->trace_count > 120) ? snap->trace_count - 120 : 0;
        for (int i = snap->trace_count - 1; i >= start; i--) {
            const WsTraceEvent *ev = &snap->trace_events[i];
            char line[280];
            snprintf(line, sizeof(line), "[t=%.2fs] [%s] %s",
                     ev->sim_time_sec, ev->category, ev->message);
            const gchar *cls = "ws-trace-row";
            if (strcmp(ev->category, "DEADLOCK_DETECTED") == 0) cls = "ws-trace-danger";
            else if (strcmp(ev->category, "DEADLOCK_RECOVERY") == 0) cls = "ws-trace-ok";
            else if (strcmp(ev->category, "STOCK_SHORTAGE") == 0 ||
                     strcmp(ev->category, "ORDER_PARKED") == 0) cls = "ws-trace-warn";
            else if (strcmp(ev->category, "MUTEX_SIGNAL") == 0) cls = "ws-trace-signal";
            else if (strcmp(ev->category, "SEM_WAIT") == 0 ||
                     strcmp(ev->category, "SEM_ACQUIRE") == 0 ||
                     strcmp(ev->category, "PCB_SAVE") == 0 ||
                     strcmp(ev->category, "PCB_RESTORE") == 0) cls = "ws-pcb-ready";
            gtk_box_append(GTK_BOX(ws->trace_list_box), make_label(line, cls));
        }
        if (snap->trace_count == 0) {
            gtk_box_append(GTK_BOX(ws->trace_list_box), make_label("Trace log empty.", "ws-empty-hint"));
        }
    }
}

static const gchar *algo_display_name(WsSchedAlgo algo)
{
    switch (algo) {
        case WS_ALGO_FCFS:     return "FCFS";
        case WS_ALGO_SJF:      return "SJF";
        case WS_ALGO_PRIORITY: return "Priority";
        case WS_ALGO_RR:       return "Round Robin";
        default:               return waresync_algo_to_str(algo);
    }
}

static gboolean refresh_snapshot(gpointer user_data)
{
    WsWorkspace *ws = (WsWorkspace *)user_data;
    if (!ws || !ws->warehouse) return G_SOURCE_CONTINUE;

    WsSnapshot snap;
    if (waresync_get_snapshot(ws->warehouse, &snap) != WS_OK) {
        return G_SOURCE_CONTINUE;
    }

    /* Update header badges & controls */
    gtk_label_set_text(GTK_LABEL(ws->wh_label), snap.warehouse_name);
    if (ws->wh_btn != NULL) {
        if (snap.filepath[0] != '\0') {
            char tip[WS_MAX_PATH_LEN + 64];
            snprintf(tip, sizeof(tip), "File: %s  ·  Auto-saves: %llu (click to switch)",
                     snap.filepath, (unsigned long long)snap.save_count);
            gtk_widget_set_tooltip_text(ws->wh_btn, tip);
        } else {
            gtk_widget_set_tooltip_text(ws->wh_btn, "Switch or load another warehouse");
        }
    }

    char algo_txt[48];
    snprintf(algo_txt, sizeof(algo_txt), "Scheduler: %s", algo_display_name(snap.active_algo));
    gtk_label_set_text(GTK_LABEL(ws->algo_badge), algo_txt);

    gboolean is_prio = (snap.active_algo == WS_ALGO_PRIORITY);
    if (ws->intake_priority_row) {
        gtk_widget_set_visible(ws->intake_priority_row, is_prio);
    }
    if (ws->intake_priority_spin) {
        gtk_widget_set_sensitive(ws->intake_priority_spin, is_prio);
    }

    /* Delegate RR quantum visibility to the open Config dialog */
    if (ws->config_dlg != NULL) {
        update_config_algo_controls(ws->config_dlg);
    }

    gtk_label_set_text(GTK_LABEL(ws->deadlock_badge),
                       snap.prevent_deadlock ? "Deadlock Safety: ON" : "Deadlock Safety: OFF");
    gtk_widget_remove_css_class(ws->deadlock_badge, "ws-badge-on");
    gtk_widget_remove_css_class(ws->deadlock_badge, "ws-badge-off");
    gtk_widget_add_css_class(ws->deadlock_badge,
                             snap.prevent_deadlock ? "ws-badge-on" : "ws-badge-off");

    if (ws->path_sem_badge) {
        char ps[32];
        snprintf(ps, sizeof(ps), "Pathway %d/%d", snap.pathway_used,
                 snap.pathway_capacity > 0 ? snap.pathway_capacity : 2);
        gtk_label_set_text(GTK_LABEL(ws->path_sem_badge), ps);
        gtk_widget_remove_css_class(ws->path_sem_badge, "ws-badge-off");
        if (snap.pathway_waiters > 0 || (snap.pathway_capacity > 0 && snap.pathway_used >= snap.pathway_capacity)) {
            gtk_widget_add_css_class(ws->path_sem_badge, "ws-badge-off");
        }
    }
    if (ws->pack_sem_badge) {
        char ks[32];
        snprintf(ks, sizeof(ks), "Packing %d/%d", snap.packing_used,
                 snap.packing_capacity > 0 ? snap.packing_capacity : 2);
        gtk_label_set_text(GTK_LABEL(ws->pack_sem_badge), ks);
        gtk_widget_remove_css_class(ws->pack_sem_badge, "ws-badge-off");
        if (snap.packing_waiters > 0 || (snap.packing_capacity > 0 && snap.packing_used >= snap.packing_capacity)) {
            gtk_widget_add_css_class(ws->pack_sem_badge, "ws-badge-off");
        }
    }

    if (snap.deadlock_halted) {
        gtk_button_set_label(GTK_BUTTON(ws->play_pause_btn), "Halted");
        gtk_widget_set_sensitive(ws->play_pause_btn, FALSE);
    } else {
        gtk_widget_set_sensitive(ws->play_pause_btn, TRUE);
        gtk_button_set_label(GTK_BUTTON(ws->play_pause_btn),
                             snap.paused ? "Play" : "Pause");
    }

    char clk[32];
    snprintf(clk, sizeof(clk), "Time: %.1fs", snap.sim_time_sec);
    gtk_label_set_text(GTK_LABEL(ws->clock_label), clk);

    ws->updating_controls = TRUE;
    if (!(gtk_widget_get_state_flags(ws->speed_scale) & GTK_STATE_FLAG_ACTIVE) &&
        fabs(gtk_range_get_value(GTK_RANGE(ws->speed_scale)) - snap.sim_speed) > 0.005) {
        gtk_range_set_value(GTK_RANGE(ws->speed_scale), snap.sim_speed);
    }
    char spd[16];
    snprintf(spd, sizeof(spd), "%.2gx", snap.sim_speed);
    gtk_label_set_text(GTK_LABEL(ws->speed_label), spd);
    ws->updating_controls = FALSE;

    /* Deadlock alert banner */
    if (snap.deadlock_detected) {
        gtk_label_set_text(GTK_LABEL(ws->deadlock_chain_label),
                           snap.cycle_chain[0] ? snap.cycle_chain : "Circular wait detected in Wait-For Graph.");
        gtk_widget_set_visible(ws->deadlock_banner, TRUE);
    } else {
        gtk_widget_set_visible(ws->deadlock_banner, FALSE);
    }

    /* Update intake dropdowns, animated canvas & 4-column pipeline */
    if (ws->canvas) {
        ws_warehouse_canvas_update_snapshot(ws->canvas, &snap);
    }
    if (ws->fs_hud_label) {
        int running_r = 0;
        int hud_sig_total = 0;
        for (int ri = 0; ri < snap.robot_count; ri++) {
            if (snap.robots[ri].current_order_id > 0) running_r++;
            hud_sig_total += snap.robots[ri].signals_sent;
        }
        char hud[240];
        snprintf(hud, sizeof(hud),
                 "READY %d   \xC2\xB7   WAITING %d   \xC2\xB7   ACTIVE %d/%d   \xC2\xB7   DONE %d   \xC2\xB7   FAILED %d   \xC2\xB7   DEFERS %d   \xC2\xB7   SIGNALS %d   \xC2\xB7   CS %d   \xC2\xB7   PATH %d/%d   \xC2\xB7   PACK %d/%d",
                 snap.ready_count,
                 snap.waiting_order_count,
                 running_r, snap.robot_count,
                 snap.metrics.orders_completed,
                 snap.metrics.orders_failed_stock + snap.metrics.orders_failed_deadlock,
                 snap.metrics.total_defers,
                 hud_sig_total,
                 snap.metrics.total_context_switches,
                 snap.pathway_used, snap.pathway_capacity > 0 ? snap.pathway_capacity : 2,
                 snap.packing_used, snap.packing_capacity > 0 ? snap.packing_capacity : 2);
        gtk_label_set_text(GTK_LABEL(ws->fs_hud_label), hud);
    }
    refresh_intake_dropdowns(ws, &snap);
    render_ready_queue(ws, &snap);
    render_waiting_queue(ws, &snap);
    render_scheduled_arrivals(ws, &snap);
    render_robot_bay(ws, &snap);
    render_inventory_dock(ws, &snap);
    render_bottom_drawer(ws, &snap);

    waresync_free_snapshot(&snap);
    return G_SOURCE_CONTINUE;
}

/* ============================================================================
 * Build Main Layout: Slim Header + Deadlock Banner + 4-Column Pipeline + Drawer
 * (ZERO sidebar!)
 * ============================================================================ */

static GtkWidget *build_top_header(WsWorkspace *ws)
{
    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(hdr, "ws-pipe-header");

    GtkWidget *mark = ws_header_create_brand_mark();
    gtk_widget_set_size_request(mark, 26, 26);
    gtk_box_append(GTK_BOX(hdr), mark);

    GtkWidget *brand = make_label("WareSync", "ws-pipe-brand");
    gtk_box_append(GTK_BOX(hdr), brand);

    /* Warehouse selector button */
    GtkWidget *wh_btn = gtk_button_new();
    ws->wh_btn = wh_btn;
    ws->wh_label = gtk_label_new("Warehouse");
    gtk_widget_add_css_class(ws->wh_label, "ws-wh-name");
    GtkWidget *wh_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(wh_box), ws->wh_label);
    gtk_box_append(GTK_BOX(wh_box), gtk_label_new("\xE2\x96\xBE"));
    gtk_button_set_child(GTK_BUTTON(wh_btn), wh_box);
    gtk_widget_add_css_class(wh_btn, "ws-hdr-pill");
    gtk_widget_set_tooltip_text(wh_btn, "Switch or load another warehouse");
    g_signal_connect(wh_btn, "clicked", G_CALLBACK(on_switch_ws_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), wh_btn);

    /* Status badges (read-only labels) */
    ws->algo_badge = gtk_label_new("Scheduler: FCFS");
    gtk_widget_add_css_class(ws->algo_badge, "ws-hdr-badge");
    gtk_widget_set_tooltip_text(ws->algo_badge, "Active scheduling algorithm");
    gtk_box_append(GTK_BOX(hdr), ws->algo_badge);

    ws->deadlock_badge = gtk_label_new("Deadlock Safety: ON");
    gtk_widget_add_css_class(ws->deadlock_badge, "ws-hdr-badge");
    gtk_widget_add_css_class(ws->deadlock_badge, "ws-badge-on");
    gtk_widget_set_tooltip_text(ws->deadlock_badge, "Deadlock Prevention (1 box lock max per robot + atomic upfront reserve + non-blocking defer)");
    gtk_box_append(GTK_BOX(hdr), ws->deadlock_badge);

    ws->path_sem_badge = gtk_label_new("Pathway 0/2");
    gtk_widget_add_css_class(ws->path_sem_badge, "ws-hdr-badge");
    gtk_widget_add_css_class(ws->path_sem_badge, "ws-badge-sem");
    gtk_widget_set_tooltip_text(ws->path_sem_badge, "Pathway counting semaphore slots in use");
    gtk_box_append(GTK_BOX(hdr), ws->path_sem_badge);

    ws->pack_sem_badge = gtk_label_new("Packing 0/2");
    gtk_widget_add_css_class(ws->pack_sem_badge, "ws-hdr-badge");
    gtk_widget_add_css_class(ws->pack_sem_badge, "ws-badge-sem");
    gtk_widget_set_tooltip_text(ws->pack_sem_badge, "Packing station counting semaphore slots in use");
    gtk_box_append(GTK_BOX(hdr), ws->pack_sem_badge);

    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_box_append(GTK_BOX(hdr), spacer);

    /* Global Simulation Controls: Play/Pause, Reset, simTime, Speed Slider */
    ws->play_pause_btn = gtk_button_new_with_label("Pause");
    gtk_widget_add_css_class(ws->play_pause_btn, "ws-btn-mini-primary");
    g_signal_connect(ws->play_pause_btn, "clicked", G_CALLBACK(on_play_pause_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->play_pause_btn);

    ws->reset_btn = gtk_button_new_with_label("Reset");
    gtk_widget_add_css_class(ws->reset_btn, "ws-btn-mini");
    g_signal_connect(ws->reset_btn, "clicked", G_CALLBACK(on_reset_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->reset_btn);

    ws->clock_label = gtk_label_new("Time: 0.0s");
    gtk_widget_add_css_class(ws->clock_label, "ws-clock-pill");
    gtk_widget_set_tooltip_text(ws->clock_label, "Simulation clock (simTime)");
    gtk_box_append(GTK_BOX(hdr), ws->clock_label);

    GtkWidget *spd_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(spd_box, "ws-speed-box");
    ws->speed_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL,
                                               WS_MIN_SIM_SPEED, WS_MAX_SIM_SPEED, 0.25);
    gtk_scale_set_draw_value(GTK_SCALE(ws->speed_scale), FALSE);
    gtk_range_set_value(GTK_RANGE(ws->speed_scale), 1.0);
    gtk_widget_set_size_request(ws->speed_scale, 124, -1);
    gtk_widget_set_valign(ws->speed_scale, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(ws->speed_scale, "Simulation speed (0.25x to 8x)");
    g_signal_connect(ws->speed_scale, "value-changed", G_CALLBACK(on_speed_changed), ws);
    ws->speed_label = gtk_label_new("1x");
    gtk_widget_add_css_class(ws->speed_label, "ws-speed-val");
    gtk_widget_set_size_request(ws->speed_label, 42, -1);
    gtk_label_set_xalign(GTK_LABEL(ws->speed_label), 1.0f);
    gtk_box_append(GTK_BOX(spd_box), ws->speed_scale);
    gtk_box_append(GTK_BOX(spd_box), ws->speed_label);
    gtk_box_append(GTK_BOX(hdr), spd_box);

    /* Modal Triggers */
    ws->config_btn = gtk_button_new_with_label("Config");
    gtk_widget_add_css_class(ws->config_btn, "ws-btn-mini");
    gtk_widget_set_tooltip_text(ws->config_btn, "Warehouse Config & Deadlock Prevention");
    g_signal_connect(ws->config_btn, "clicked", G_CALLBACK(on_open_config_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->config_btn);

    ws->settings_btn = gtk_button_new_with_label("Settings");
    gtk_widget_add_css_class(ws->settings_btn, "ws-btn-mini");
    gtk_widget_set_tooltip_text(ws->settings_btn, "Manage Inventory in Settings");
    g_signal_connect(ws->settings_btn, "clicked", G_CALLBACK(on_open_settings_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->settings_btn);

    return hdr;
}

static GtkWidget *build_deadlock_banner(WsWorkspace *ws)
{
    GtkWidget *banner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(banner, "ws-deadlock-banner");

    GtkWidget *text_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_widget_set_hexpand(text_col, TRUE);
    gtk_box_append(GTK_BOX(text_col),
                   make_label("\xE2\x9A\xA0  DEADLOCK DETECTED — Circular Wait Halted", "ws-deadlock-title"));
    ws->deadlock_chain_label = make_label("", "ws-deadlock-chain");
    gtk_box_append(GTK_BOX(text_col), ws->deadlock_chain_label);

    ws->resolve_btn = gtk_button_new_with_label("Resolve Deadlock");
    gtk_widget_add_css_class(ws->resolve_btn, "ws-btn-resolve");
    gtk_widget_set_valign(ws->resolve_btn, GTK_ALIGN_CENTER);
    g_signal_connect(ws->resolve_btn, "clicked", G_CALLBACK(on_resolve_deadlock_clicked), ws);

    gtk_box_append(GTK_BOX(banner), text_col);
    gtk_box_append(GTK_BOX(banner), ws->resolve_btn);
    gtk_widget_set_visible(banner, FALSE);

    ws->deadlock_banner = banner;
    return banner;
}

static GtkWidget *build_col1_intake(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_set_size_request(col, 248, -1);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *intake_title = make_label("Order Intake", "ws-col-title");
    gtk_label_set_wrap(GTK_LABEL(intake_title), FALSE);
    gtk_box_append(GTK_BOX(hdr), intake_title);
    gtk_box_append(GTK_BOX(col), hdr);

    GtkWidget *intake_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(intake_card, "ws-panel-card");

    ws->intake_rows_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    add_intake_row(ws, TRUE);
    gtk_box_append(GTK_BOX(intake_card), ws->intake_rows_box);

    GtkWidget *prio_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    ws->intake_priority_row = prio_row;
    gtk_box_append(GTK_BOX(prio_row), make_label("Priority", "ws-field-label"));
    ws->intake_priority_spin = gtk_spin_button_new_with_range(1, 10, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(ws->intake_priority_spin), 5);
    gtk_editable_set_width_chars(GTK_EDITABLE(ws->intake_priority_spin), 2);
    gtk_widget_add_css_class(ws->intake_priority_spin, "ws-compact-spin");
    gtk_widget_set_size_request(ws->intake_priority_spin, 56, -1);
    gtk_box_append(GTK_BOX(prio_row), ws->intake_priority_spin);
    GtkWidget *sp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(sp, TRUE);
    gtk_box_append(GTK_BOX(prio_row), sp);
    gtk_widget_set_visible(prio_row, FALSE);
    gtk_box_append(GTK_BOX(intake_card), prio_row);

    ws->intake_warning_label = make_label("", "ws-warn-amber");
    gtk_widget_set_visible(ws->intake_warning_label, FALSE);
    gtk_box_append(GTK_BOX(intake_card), ws->intake_warning_label);

    ws->intake_submit_btn = gtk_button_new_with_label("Submit Order");
    gtk_widget_add_css_class(ws->intake_submit_btn, "ws-button");
    gtk_widget_add_css_class(ws->intake_submit_btn, "ws-button-primary");
    g_signal_connect(ws->intake_submit_btn, "clicked", G_CALLBACK(on_submit_manual_order), ws);
    gtk_box_append(GTK_BOX(intake_card), ws->intake_submit_btn);
    gtk_box_append(GTK_BOX(col), intake_card);

    /* Minimal Contention-Aware Generator Card */
    GtkWidget *gen_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(gen_card, "ws-panel-card");
    gtk_box_append(GTK_BOX(gen_card), make_label("RANDOM BATCH", "ws-section-kicker"));

    GtkWidget *gen_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkStringList *cnt_list = gtk_string_list_new(GEN_COUNTS);
    ws->gen_count_dropdown = gtk_drop_down_new(G_LIST_MODEL(cnt_list), NULL); /* transfers ownership */
    gtk_drop_down_set_selected(GTK_DROP_DOWN(ws->gen_count_dropdown), 0);
    gtk_widget_set_size_request(ws->gen_count_dropdown, 58, -1);

    ws->gen_btn = gtk_button_new();
    GtkWidget *gen_lbl = gtk_label_new("Generate Random Orders");
    gtk_label_set_wrap(GTK_LABEL(gen_lbl), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(gen_lbl), 15);
    gtk_label_set_justify(GTK_LABEL(gen_lbl), GTK_JUSTIFY_CENTER);
    gtk_button_set_child(GTK_BUTTON(ws->gen_btn), gen_lbl);
    gtk_widget_set_hexpand(ws->gen_btn, TRUE);
    gtk_widget_add_css_class(ws->gen_btn, "ws-button");
    gtk_widget_add_css_class(ws->gen_btn, "ws-button-outline-green");
    gtk_widget_set_tooltip_text(ws->gen_btn, "Seeds stock contention & inverted pairs with staggered arrivals");
    g_signal_connect(ws->gen_btn, "clicked", G_CALLBACK(on_generate_random_clicked), ws);

    gtk_box_append(GTK_BOX(gen_row), ws->gen_count_dropdown);
    gtk_box_append(GTK_BOX(gen_row), ws->gen_btn);
    gtk_box_append(GTK_BOX(gen_card), gen_row);

    ws->gen_status_label = make_label("", "ws-helper-muted");
    gtk_box_append(GTK_BOX(gen_card), ws->gen_status_label);
    gtk_box_append(GTK_BOX(col), gen_card);

    return col;
}

static GtkWidget *build_col2_queue(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_set_size_request(col, 210, -1);

    GtkWidget *rh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(rh), make_label("Ready Queue", "ws-col-title"));
    GtkWidget *rs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(rs, TRUE);
    gtk_box_append(GTK_BOX(rh), rs);
    ws->ready_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->ready_count_label, "ws-col-count");
    gtk_box_append(GTK_BOX(rh), ws->ready_count_label);
    gtk_box_append(GTK_BOX(col), rh);

    ws->ready_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
    GtkWidget *rscroll = make_vscroll(ws->ready_list_box);
    gtk_widget_add_css_class(rscroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), rscroll);

    GtkWidget *wh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *wait_hdr_lbl = make_label("WAITING \xC2\xB7 SIGNAL", "ws-section-kicker-wait");
    gtk_label_set_wrap(GTK_LABEL(wait_hdr_lbl), FALSE);
    gtk_box_append(GTK_BOX(wh), wait_hdr_lbl);
    GtkWidget *wsp = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(wsp, TRUE);
    gtk_box_append(GTK_BOX(wh), wsp);
    ws->waiting_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->waiting_count_label, "ws-col-count-wait");
    gtk_box_append(GTK_BOX(wh), ws->waiting_count_label);
    gtk_box_append(GTK_BOX(col), wh);

    ws->waiting_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *wscroll = make_vscroll(ws->waiting_list_box);
    gtk_widget_add_css_class(wscroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), wscroll);

    GtkWidget *sh = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(sh), make_label("UPCOMING", "ws-section-kicker"));
    GtkWidget *ss = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(ss, TRUE);
    gtk_box_append(GTK_BOX(sh), ss);
    ws->scheduled_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->scheduled_count_label, "ws-col-count");
    gtk_box_append(GTK_BOX(sh), ws->scheduled_count_label);
    gtk_box_append(GTK_BOX(col), sh);

    ws->scheduled_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *sscroll = make_vscroll(ws->scheduled_list_box);
    gtk_widget_add_css_class(sscroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), sscroll);

    return col;
}

static GtkWidget *build_col3_robots(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_add_css_class(col, "ws-pipe-arena");
    gtk_widget_set_hexpand(col, TRUE);
    gtk_widget_set_size_request(col, 480, -1);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *floor_title = make_label("Live Warehouse Floor & Robots", "ws-col-title");
    gtk_label_set_wrap(GTK_LABEL(floor_title), FALSE);
    gtk_box_append(GTK_BOX(hdr), floor_title);
    GtkWidget *rs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(rs, TRUE);
    gtk_box_append(GTK_BOX(hdr), rs);

    ws->col3_fs_btn = gtk_button_new_with_label("Full Screen");
    gtk_widget_add_css_class(ws->col3_fs_btn, "ws-btn-fullscreen");
    gtk_widget_set_tooltip_text(ws->col3_fs_btn, "Expand live simulation full screen (or double-click canvas / press F11)");
    g_signal_connect(ws->col3_fs_btn, "clicked", G_CALLBACK(on_fullscreen_btn_clicked), ws);
    gtk_box_append(GTK_BOX(hdr), ws->col3_fs_btn);

    ws->robot_count_label = gtk_label_new("0");
    gtk_widget_add_css_class(ws->robot_count_label, "ws-col-count");
    gtk_box_append(GTK_BOX(hdr), ws->robot_count_label);
    gtk_box_append(GTK_BOX(col), hdr);

    /* Interactive Animated Warehouse Canvas (robots picking by hand, shelves, semaphores, arcs) */
    ws->canvas = ws_warehouse_canvas_new();
    GtkWidget *canvas_widget = ws_warehouse_canvas_get_widget(ws->canvas);
    GtkGesture *dbl = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(dbl), 1);
    g_signal_connect(dbl, "released", G_CALLBACK(on_canvas_double_click), ws);
    gtk_widget_add_controller(canvas_widget, GTK_EVENT_CONTROLLER(dbl));

    ws->inline_canvas_slot = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(ws->inline_canvas_slot), canvas_widget);
    gtk_box_append(GTK_BOX(col), ws->inline_canvas_slot);

    ws->robot_bay_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    GtkWidget *scroll = make_vscroll(ws->robot_bay_box);
    gtk_widget_add_css_class(scroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), scroll);

    return col;
}

static GtkWidget *build_col4_inventory(WsWorkspace *ws)
{
    GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(col, "ws-pipe-col");
    gtk_widget_set_size_request(col, 275, -1);

    GtkWidget *hdr = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(hdr), make_label("Inventory", "ws-col-title"));
    GtkWidget *ro = make_label("Read-only", "ws-col-sub");
    gtk_label_set_xalign(GTK_LABEL(ro), 1.0);
    gtk_widget_set_hexpand(ro, TRUE);
    gtk_box_append(GTK_BOX(hdr), ro);
    gtk_box_append(GTK_BOX(col), hdr);

    ws->inv_dock_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *scroll = make_vscroll(ws->inv_dock_box);
    gtk_widget_add_css_class(scroll, "ws-col-scroll");
    gtk_box_append(GTK_BOX(col), scroll);

    GtkWidget *manage_btn = gtk_button_new_with_label("Manage in Settings");
    gtk_widget_add_css_class(manage_btn, "ws-button");
    gtk_widget_add_css_class(manage_btn, "ws-button-ghost");
    g_signal_connect(manage_btn, "clicked", G_CALLBACK(on_open_settings_clicked), ws);
    gtk_box_append(GTK_BOX(col), manage_btn);

    return col;
}

static GtkWidget *build_bottom_drawer(WsWorkspace *ws)
{
    GtkWidget *wrap = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(wrap, "ws-bottom-drawer");

    ws->drawer_toggle_btn = gtk_button_new();
    gtk_widget_add_css_class(ws->drawer_toggle_btn, "ws-drawer-toggle");
    ws->drawer_toggle_label = make_label(
        "\xE2\x96\xB2  Activity & Logs   \xC2\xB7   Done 0   \xC2\xB7   Failed 0   \xC2\xB7   CS 0   \xC2\xB7   Events 0",
        "ws-drawer-toggle-text");
    gtk_button_set_child(GTK_BUTTON(ws->drawer_toggle_btn), ws->drawer_toggle_label);
    g_signal_connect(ws->drawer_toggle_btn, "clicked", G_CALLBACK(on_drawer_toggle_clicked), ws);
    gtk_box_append(GTK_BOX(wrap), ws->drawer_toggle_btn);

    ws->drawer_body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(ws->drawer_body, -1, 250);
    gtk_widget_set_visible(ws->drawer_body, FALSE); /* Collapsed by default */

    ws->drawer_notebook = gtk_notebook_new();
    gtk_widget_add_css_class(ws->drawer_notebook, "ws-drawer-tabs");

    /* PCB Tab: 5-state textbook process lifecycle flow bar + styled PCB table */
    GtkWidget *pcb_page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_add_css_class(pcb_page, "ws-pcb-page");

    GtkWidget *lifecycle = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_add_css_class(lifecycle, "ws-lifecycle-bar");
    ws->pcb_state_new_lbl = gtk_label_new("NEW  0");
    gtk_widget_add_css_class(ws->pcb_state_new_lbl, "ws-pbadge");
    gtk_widget_add_css_class(ws->pcb_state_new_lbl, "ws-pbadge-new");
    ws->pcb_state_ready_lbl = gtk_label_new("READY  0");
    gtk_widget_add_css_class(ws->pcb_state_ready_lbl, "ws-pbadge");
    gtk_widget_add_css_class(ws->pcb_state_ready_lbl, "ws-pbadge-ready");
    ws->pcb_state_run_lbl = gtk_label_new("RUNNING  0");
    gtk_widget_add_css_class(ws->pcb_state_run_lbl, "ws-pbadge");
    gtk_widget_add_css_class(ws->pcb_state_run_lbl, "ws-pbadge-run");
    ws->pcb_state_wait_lbl = gtk_label_new("WAITING  0");
    gtk_widget_add_css_class(ws->pcb_state_wait_lbl, "ws-pbadge");
    gtk_widget_add_css_class(ws->pcb_state_wait_lbl, "ws-pbadge-wait");
    ws->pcb_state_term_lbl = gtk_label_new("TERMINATED  0");
    gtk_widget_add_css_class(ws->pcb_state_term_lbl, "ws-pbadge");
    gtk_widget_add_css_class(ws->pcb_state_term_lbl, "ws-pbadge-term");

    gtk_box_append(GTK_BOX(lifecycle), ws->pcb_state_new_lbl);
    gtk_box_append(GTK_BOX(lifecycle), make_label("\xE2\x86\x92", "ws-lifecycle-arrow"));
    gtk_box_append(GTK_BOX(lifecycle), ws->pcb_state_ready_lbl);
    gtk_box_append(GTK_BOX(lifecycle), make_label("\xE2\x87\x84", "ws-lifecycle-arrow"));
    gtk_box_append(GTK_BOX(lifecycle), ws->pcb_state_run_lbl);
    gtk_box_append(GTK_BOX(lifecycle), make_label("\xE2\x87\x84", "ws-lifecycle-arrow"));
    gtk_box_append(GTK_BOX(lifecycle), ws->pcb_state_wait_lbl);
    gtk_box_append(GTK_BOX(lifecycle), make_label("\xE2\x86\x92", "ws-lifecycle-arrow"));
    gtk_box_append(GTK_BOX(lifecycle), ws->pcb_state_term_lbl);
    gtk_box_append(GTK_BOX(pcb_page), lifecycle);

    ws->pcb_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_box_append(GTK_BOX(pcb_page), make_vscroll(ws->pcb_list_box));
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             pcb_page,
                             gtk_label_new("PCB Table & Lifecycle"));

    ws->completed_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->completed_list_box),
                             gtk_label_new("Completed Orders"));

    ws->failed_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->failed_list_box),
                             gtk_label_new("Failed / Rejected Orders"));

    ws->trace_list_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_notebook_append_page(GTK_NOTEBOOK(ws->drawer_notebook),
                             make_vscroll(ws->trace_list_box),
                             gtk_label_new("Event / Concurrency Trace Log"));

    gtk_box_append(GTK_BOX(ws->drawer_body), ws->drawer_notebook);
    gtk_box_append(GTK_BOX(wrap), ws->drawer_body);
    return wrap;
}

WsWorkspace *ws_workspace_new(void)
{
    WsWorkspace *ws = g_new0(WsWorkspace, 1);

    ws->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(ws->root, "ws-pipeline-root");

    gtk_box_append(GTK_BOX(ws->root), build_top_header(ws));
    gtk_box_append(GTK_BOX(ws->root), build_deadlock_banner(ws));

    GtkWidget *canvas = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_add_css_class(canvas, "ws-pipeline-canvas");
    gtk_widget_set_vexpand(canvas, TRUE);
    gtk_widget_set_hexpand(canvas, TRUE);

    gtk_box_append(GTK_BOX(canvas), build_col1_intake(ws));
    gtk_box_append(GTK_BOX(canvas), build_col2_queue(ws));
    gtk_box_append(GTK_BOX(canvas), build_col3_robots(ws));
    gtk_box_append(GTK_BOX(canvas), build_col4_inventory(ws));
    ws->pipeline_canvas = canvas;
    gtk_box_append(GTK_BOX(ws->root), canvas);

    /* Dedicated Full-Screen Host (hidden until user clicks Full Screen / F11 / double-click) */
    ws->fullscreen_host = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_widget_add_css_class(ws->fullscreen_host, "ws-fs-host");
    gtk_widget_set_vexpand(ws->fullscreen_host, TRUE);
    gtk_widget_set_hexpand(ws->fullscreen_host, TRUE);
    gtk_widget_set_visible(ws->fullscreen_host, FALSE);

    ws->fs_canvas_slot = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(ws->fs_canvas_slot, TRUE);
    gtk_widget_set_hexpand(ws->fs_canvas_slot, TRUE);
    gtk_box_append(GTK_BOX(ws->fullscreen_host), ws->fs_canvas_slot);

    GtkWidget *fs_hud = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_widget_add_css_class(fs_hud, "ws-fs-hud");
    ws->fs_hud_label = make_label("READY 0  \xC2\xB7  WAITING 0  \xC2\xB7  ACTIVE 0/0", "ws-fs-hud-text");
    gtk_widget_set_hexpand(ws->fs_hud_label, TRUE);
    GtkWidget *fs_hint = make_label("Double-click floor or press Esc / F11 to exit full screen", "ws-fs-hud-hint");
    gtk_label_set_xalign(GTK_LABEL(fs_hint), 1.0);
    gtk_box_append(GTK_BOX(fs_hud), ws->fs_hud_label);
    gtk_box_append(GTK_BOX(fs_hud), fs_hint);
    gtk_box_append(GTK_BOX(ws->fullscreen_host), fs_hud);
    gtk_box_append(GTK_BOX(ws->root), ws->fullscreen_host);

    ws->bottom_drawer_widget = build_bottom_drawer(ws);
    gtk_box_append(GTK_BOX(ws->root), ws->bottom_drawer_widget);
    return ws;
}

GtkWidget *ws_workspace_get_widget(WsWorkspace *workspace)
{
    return workspace->root;
}

void ws_workspace_set_parent(WsWorkspace *workspace, GtkWindow *parent)
{
    if (!workspace) return;
    workspace->parent = parent;
    if (parent && !g_object_get_data(G_OBJECT(parent), "ws-fs-key-attached")) {
        GtkEventController *key = gtk_event_controller_key_new();
        g_signal_connect(key, "key-pressed", G_CALLBACK(on_fs_key_pressed), workspace);
        gtk_widget_add_controller(GTK_WIDGET(parent), key);
        g_object_set_data(G_OBJECT(parent), "ws-fs-key-attached", GINT_TO_POINTER(1));
    }
}

void ws_workspace_set_callbacks(WsWorkspace *workspace,
                                WsWorkspaceActionCb on_switch_workspace,
                                WsWorkspaceActionCb on_quit,
                                gpointer user_data)
{
    if (!workspace) return;
    workspace->on_switch_workspace = on_switch_workspace;
    workspace->on_quit = on_quit;
    workspace->callback_user_data = user_data;
}

WsStatus ws_workspace_set_warehouse(WsWorkspace *workspace, WsWarehouse *warehouse)
{
    if (!workspace || !warehouse) return WS_ERR_INVALID_ARG;
    ws_workspace_clear_warehouse(workspace);
    workspace->warehouse = warehouse;
    workspace->inv_sig[0] = '\0';
    workspace->last_trace_seq = 0;
    workspace->trace_dirty = TRUE;

    if (!warehouse->running) {
        WsStatus st = waresync_start(warehouse);
        if (st != WS_OK) {
            workspace->warehouse = NULL;
            return st;
        }
    }
    refresh_snapshot(workspace);
    if (workspace->canvas) {
        ws_warehouse_canvas_set_active(workspace->canvas, TRUE);
    }
    return WS_OK;
}

void ws_workspace_start_polling(WsWorkspace *workspace)
{
    if (!workspace || workspace->poll_id != 0) return;
    workspace->poll_id = g_timeout_add(140, refresh_snapshot, workspace);
    if (workspace->canvas && workspace->warehouse) {
        ws_warehouse_canvas_set_active(workspace->canvas, TRUE);
    }
}

void ws_workspace_clear_warehouse(WsWorkspace *workspace)
{
    if (!workspace) return;
    if (workspace->is_canvas_fullscreen) {
        set_canvas_fullscreen(workspace, FALSE);
    }
    if (workspace->canvas) {
        ws_warehouse_canvas_set_active(workspace->canvas, FALSE);
    }
    if (workspace->poll_id != 0) {
        g_source_remove(workspace->poll_id);
        workspace->poll_id = 0;
    }
    if (workspace->config_dlg) {
        gtk_window_destroy(GTK_WINDOW(workspace->config_dlg->dialog));
    }
    if (workspace->settings_dlg) {
        gtk_window_destroy(GTK_WINDOW(workspace->settings_dlg->dialog));
    }
    if (workspace->warehouse) {
        waresync_stop(workspace->warehouse);
        waresync_destroy(workspace->warehouse);
        workspace->warehouse = NULL;
    }
    workspace->inv_sig[0] = '\0';
    workspace->inv_count = 0;
    workspace->last_trace_seq = 0;
    workspace->trace_dirty = TRUE;
    if (workspace->pcb_list_box) clear_container(workspace->pcb_list_box);
    if (workspace->waiting_list_box) clear_container(workspace->waiting_list_box);
    if (workspace->trace_list_box) clear_container(workspace->trace_list_box);
    if (workspace->completed_list_box) clear_container(workspace->completed_list_box);
    if (workspace->failed_list_box) clear_container(workspace->failed_list_box);
}

void ws_workspace_free(WsWorkspace *workspace)
{
    if (!workspace) return;
    ws_workspace_clear_warehouse(workspace);
    if (workspace->canvas) {
        ws_warehouse_canvas_free(workspace->canvas);
        workspace->canvas = NULL;
    }
    g_list_free_full(workspace->intake_rows, g_free);
    g_free(workspace);
}
