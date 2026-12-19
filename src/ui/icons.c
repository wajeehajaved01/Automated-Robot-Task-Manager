#include "ui/icons.h"

static gchar *find_icon_file(const gchar *name, gboolean active)
{
    gchar *filename = active
        ? g_strdup_printf("%s-active.svg", name)
        : g_strdup_printf("%s.svg", name);
    gchar *executable = g_file_read_link("/proc/self/exe", NULL);
    gchar *directory = executable != NULL
        ? g_path_get_dirname(executable) : NULL;
    gchar *candidates[5] = {
        g_build_filename("assets", "icons", filename, NULL),
        g_build_filename("..", "assets", "icons", filename, NULL),
        directory != NULL
            ? g_build_filename(directory, "assets", "icons", filename, NULL)
            : NULL,
        directory != NULL
            ? g_build_filename(directory, "..", "assets", "icons", filename,
                               NULL)
            : NULL,
        directory != NULL
            ? g_build_filename(directory, "..", "..", "assets", "icons",
                               filename, NULL)
            : NULL
    };
    gchar *result = NULL;
    guint i;

    for (i = 0; i < G_N_ELEMENTS(candidates); ++i) {
        if (candidates[i] != NULL &&
            g_file_test(candidates[i], G_FILE_TEST_IS_REGULAR)) {
            result = g_strdup(candidates[i]);
            break;
        }
    }

    for (i = 0; i < G_N_ELEMENTS(candidates); ++i) {
        g_free(candidates[i]);
    }
    g_free(directory);
    g_free(executable);
    g_free(filename);

    if (result == NULL) {
        g_warning("WareSync icon '%s' was not found", name);
    }
    return result;
}

void ws_icon_set_active(GtkWidget *icon, const gchar *name, gboolean active)
{
    gchar *path;

    if (icon == NULL || name == NULL || !GTK_IS_PICTURE(icon)) {
        return;
    }

    path = find_icon_file(name, active);
    if (path == NULL) {
        gtk_picture_set_paintable(GTK_PICTURE(icon), NULL);
        return;
    }
    gtk_picture_set_filename(GTK_PICTURE(icon), path);
    g_free(path);
}

GtkWidget *ws_icon_new(const gchar *name, gboolean active, gint size)
{
    GtkWidget *icon = gtk_picture_new();

    gtk_picture_set_content_fit(GTK_PICTURE(icon), GTK_CONTENT_FIT_CONTAIN);
    gtk_picture_set_can_shrink(GTK_PICTURE(icon), TRUE);
    gtk_widget_set_size_request(icon, size, size);
    gtk_widget_set_halign(icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    ws_icon_set_active(icon, name, active);
    return icon;
}
