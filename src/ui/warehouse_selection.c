#include "ui/warehouse_selection.h"
#include "ui/header.h"

static void on_card_clicked(GtkButton *button, gpointer user_data)
{
    WsWarehouseSelection *selection = user_data;
    WsSelectionAction action;

    action = (WsSelectionAction)GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(button), "ws-action"));

    if (selection->callback != NULL) {
        selection->callback(action, selection->user_data);
    }
}

static GtkWidget *create_card(WsWarehouseSelection *selection,
                              WsSelectionAction action,
                              const gchar *variant_class,
                              const gchar *icon_name,
                              const gchar *title,
                              const gchar *description,
                              const gchar *metadata,
                              const gchar *label)
{
    GtkWidget *button = gtk_button_new();
    GtkWidget *inner = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *icon = gtk_image_new_from_icon_name(icon_name);
    GtkWidget *tag = gtk_label_new(label);
    GtkWidget *title_label = gtk_label_new(title);
    GtkWidget *description_label = gtk_label_new(description);
    GtkWidget *metadata_label = gtk_label_new(metadata);
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *cta = gtk_label_new("SELECT WORKSPACE");
    GtkWidget *arrow = gtk_image_new_from_icon_name("go-next-symbolic");
    GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    gtk_widget_add_css_class(button, "ws-choice-card");
    gtk_widget_add_css_class(button, variant_class);
    gtk_button_set_has_frame(GTK_BUTTON(button), FALSE);
    gtk_widget_set_hexpand(button, TRUE);
    gtk_widget_set_vexpand(button, TRUE);
    gtk_widget_set_tooltip_text(button, title);
    g_object_set_data(G_OBJECT(button), "ws-action",
                      GINT_TO_POINTER((gint)action));

    gtk_widget_add_css_class(icon, "ws-choice-icon");
    gtk_image_set_icon_size(GTK_IMAGE(icon), GTK_ICON_SIZE_LARGE);
    gtk_widget_add_css_class(tag, "ws-choice-label");
    gtk_label_set_xalign(GTK_LABEL(tag), 0.0);
    gtk_widget_set_valign(tag, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(header, TRUE);
    gtk_box_append(GTK_BOX(header), icon);
    gtk_box_append(GTK_BOX(header), tag);

    gtk_widget_add_css_class(title_label, "ws-choice-title");
    gtk_label_set_xalign(GTK_LABEL(title_label), 0.0);
    gtk_widget_set_margin_top(title_label, 26);

    gtk_widget_add_css_class(description_label, "ws-choice-description");
    gtk_label_set_xalign(GTK_LABEL(description_label), 0.0);
    gtk_label_set_wrap(GTK_LABEL(description_label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(description_label), 40);
    gtk_widget_set_margin_top(description_label, 10);

    gtk_widget_add_css_class(metadata_label, "ws-choice-meta");
    gtk_label_set_xalign(GTK_LABEL(metadata_label), 0.0);
    gtk_widget_set_margin_top(metadata_label, 12);

    gtk_widget_add_css_class(cta, "ws-choice-cta");
    gtk_label_set_xalign(GTK_LABEL(cta), 0.0);
    gtk_image_set_icon_size(GTK_IMAGE(arrow), GTK_ICON_SIZE_NORMAL);
    gtk_widget_add_css_class(arrow, "ws-choice-arrow");
    gtk_widget_set_hexpand(spacer, TRUE);
    gtk_widget_add_css_class(footer, "ws-choice-footer");
    gtk_widget_set_margin_top(footer, 28);
    gtk_box_append(GTK_BOX(footer), cta);
    gtk_box_append(GTK_BOX(footer), spacer);
    gtk_box_append(GTK_BOX(footer), arrow);

    gtk_box_append(GTK_BOX(inner), header);
    gtk_box_append(GTK_BOX(inner), title_label);
    gtk_box_append(GTK_BOX(inner), description_label);
    gtk_box_append(GTK_BOX(inner), metadata_label);
    gtk_box_append(GTK_BOX(inner), footer);
    gtk_widget_add_css_class(inner, "ws-choice-inner");
    gtk_button_set_child(GTK_BUTTON(button), inner);

    g_signal_connect(button, "clicked", G_CALLBACK(on_card_clicked),
                     selection);
    return button;
}

WsWarehouseSelection *ws_warehouse_selection_new(WsSelectionCallback callback,
                                                 gpointer user_data)
{
    WsWarehouseSelection *selection = g_new0(WsWarehouseSelection, 1);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *brand_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    GtkWidget *brand_mark = ws_header_create_brand_mark();
    GtkWidget *brand = gtk_label_new("WARESYNC");
    GtkWidget *step = gtk_label_new("WORKSPACE SETUP  /  STEP 1 OF 2");
    GtkWidget *top_spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *center = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *heading = gtk_label_new("Welcome to WareSync");
    GtkWidget *subtitle = gtk_label_new("How would you like to get started?");
    GtkWidget *cards = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
    GtkWidget *hint = gtk_label_new("TAB TO NAVIGATE   \xC2\xB7   SPACE OR ENTER TO SELECT");
    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);

    selection->callback = callback;
    selection->user_data = user_data;

    gtk_widget_add_css_class(top, "ws-welcome-top");
    gtk_widget_add_css_class(brand_box, "ws-brand-lockup");
    gtk_widget_add_css_class(brand, "ws-welcome-top-brand");
    gtk_widget_add_css_class(step, "ws-welcome-top-meta");
    gtk_label_set_xalign(GTK_LABEL(brand), 0.0);
    gtk_label_set_xalign(GTK_LABEL(step), 1.0);
    gtk_widget_set_hexpand(top_spacer, TRUE);
    gtk_box_append(GTK_BOX(brand_box), brand_mark);
    gtk_box_append(GTK_BOX(brand_box), brand);
    gtk_box_append(GTK_BOX(top), brand_box);
    gtk_box_append(GTK_BOX(top), top_spacer);
    gtk_box_append(GTK_BOX(top), step);

    gtk_widget_add_css_class(center, "ws-selection-body");
    gtk_widget_set_valign(center, GTK_ALIGN_CENTER);
    gtk_widget_set_hexpand(center, TRUE);
    gtk_widget_set_vexpand(center, TRUE);
    gtk_widget_add_css_class(heading, "ws-selection-heading");
    gtk_widget_add_css_class(subtitle, "ws-selection-subtitle");
    gtk_label_set_xalign(GTK_LABEL(heading), 0.0);
    gtk_label_set_xalign(GTK_LABEL(subtitle), 0.0);
    gtk_box_append(GTK_BOX(center), heading);
    gtk_box_append(GTK_BOX(center), subtitle);
    gtk_widget_add_css_class(cards, "ws-selection-cards");
    gtk_widget_set_margin_top(cards, 40);
    gtk_widget_set_hexpand(cards, TRUE);
    gtk_box_append(GTK_BOX(center), cards);

    selection->cards[WS_SELECTION_CREATE] = create_card(
        selection, WS_SELECTION_CREATE, "ws-choice-create",
        "list-add-symbolic", "Create Warehouse",
        "Start fresh and configure your own warehouse environment.",
        "Empty stock · configure your fleet", "NEW WORKSPACE");
    selection->cards[WS_SELECTION_LOAD] = create_card(
        selection, WS_SELECTION_LOAD, "ws-choice-load",
        "folder-open-symbolic", "Load Warehouse",
        "Open a saved warehouse and resume operations.",
        "Warehouse configuration supported · .txt", "EXISTING WORKSPACE");
    gtk_box_append(GTK_BOX(cards), selection->cards[WS_SELECTION_CREATE]);
    gtk_box_append(GTK_BOX(cards), selection->cards[WS_SELECTION_LOAD]);

    gtk_widget_add_css_class(hint, "ws-selection-hint");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.5);
    gtk_widget_add_css_class(footer, "ws-selection-footer");
    gtk_box_append(GTK_BOX(footer), hint);

    selection->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(selection->root, "ws-selection");
    gtk_box_append(GTK_BOX(selection->root), top);
    gtk_box_append(GTK_BOX(selection->root), center);
    gtk_box_append(GTK_BOX(selection->root), footer);

    return selection;
}

GtkWidget *ws_warehouse_selection_get_widget(WsWarehouseSelection *selection)
{
    return selection->root;
}

void ws_warehouse_selection_focus_default(WsWarehouseSelection *selection)
{
    if (selection != NULL && selection->root != NULL) {
        gtk_widget_grab_focus(selection->cards[WS_SELECTION_CREATE]);
    }
}

void ws_warehouse_selection_free(WsWarehouseSelection *selection)
{
    g_free(selection);
}
