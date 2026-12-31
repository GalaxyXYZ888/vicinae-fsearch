/*
   Real folder sizes in Thunar's Size column, taken from the FSearch index.
   License: GPL-2.0-or-later.

   Thunar has no plugin interface for columns, so this hooks in from the inside:

   - The size column is empty for folders when "Show number of containing items" is set to never.
     get_value() of Thunar's two list models is wrapped to fill in that empty text.
   - Thunar sorts by the size stored in each file's GFileInfo. The folder's real size is
     written there, so sorting and the "Size in Bytes" column work without further help.

   It also adds an empty column at the end of the detailed list when Thunar doesn't size the
   columns itself. GTK gives all the space that is left to the last column, so without it the
   sizes would end up at the far right of the window.

   Nothing on disk is touched, and without FSearch the column stays empty as usual.
*/

#include <gtk/gtk.h>
#include <string.h>
#include <thunarx/thunarx.h>

#define BUS_NAME "io.github.cboxdoerfer.FSearch"
#define OBJECT_PATH "/io/github/cboxdoerfer/FSearch/Search"
#define INTERFACE "io.github.cboxdoerfer.FSearch.Search"

#define COLLECT_MS 20                          // wait for more folders before asking
#define RETRY_MS 3000                          // FSearch is running but still loading its index
#define REFRESH_SECONDS 3                      // while a Thunar window has the focus
#define MAX_TRIES 10
#define MAX_AGE (2 * G_USEC_PER_SEC)           // when a folder in the list is looked up again
#define MIN_AGE (1 * G_USEC_PER_SEC)           // for folders that keep changing
#define MAX_PATHS 20000                        // per request
#define MAX_CACHE 100000

typedef struct {
    gint64 size; // -1: not in the index
    gint64 time; // of the last lookup, 0: never
} Entry;

typedef void (*GetValueFunc)(GtkTreeModel *, GtkTreeIter *, gint, GValue *);

static GHashTable *cache;   // path -> Entry
static GHashTable *wanted;  // path -> ThunarxFileInfo, to ask for next
static GHashTable *asked;   // the same, on its way
static GPtrArray *models;   // models that were shown, weak
static GDBusConnection *bus;
static gboolean fsearch_running;
static guint tries_left;
static guint send_id;
static gint col_file = -1, col_size = -1, col_bytes = -1;
static GQuark get_value_quark, sort_pending_quark, filler_quark;

static void send_soon(guint ms);

static gchar *
folder_path(ThunarxFileInfo *file) {
    if (!thunarx_file_info_is_directory(file)) {
        return NULL;
    }
    g_autoptr(GFile) location = thunarx_file_info_get_location(file);
    // Network folders have a local path too, but nothing there is indexed
    return location && g_file_is_native(location) ? g_file_get_path(location) : NULL;
}

// Returns whether it was a different size before
static gboolean
store_size(ThunarxFileInfo *file, gint64 size) {
    g_autoptr(GFileInfo) info = thunarx_file_info_get_file_info(file);
    if (!info || size < 0
        || g_file_info_get_attribute_uint64(info, G_FILE_ATTRIBUTE_STANDARD_SIZE) == (guint64)size) {
        return FALSE;
    }
    g_file_info_set_attribute_uint64(info, G_FILE_ATTRIBUTE_STANDARD_SIZE, (guint64)size);
    return TRUE;
}

// The size we know so far, or -1. Looks it up again if it is older than max_age.
static gint64
get_size(ThunarxFileInfo *file, gint64 max_age) {
    g_autofree gchar *path = folder_path(file);
    if (!path) {
        return -1;
    }
    const Entry *entry = g_hash_table_lookup(cache, path);
    const gint64 size = entry ? entry->size : -1;
    if ((!entry || g_get_monotonic_time() - entry->time > max_age) && !g_hash_table_contains(asked, path)
        && g_hash_table_size(wanted) < MAX_PATHS) {
        g_hash_table_insert(wanted, g_steal_pointer(&path), g_object_ref(file));
        send_soon(COLLECT_MS);
    }
    return size;
}

// region Showing new sizes

static gboolean
redraw_row(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer changed) {
    g_autoptr(GObject) file = NULL;
    gtk_tree_model_get(model, iter, col_file, &file, -1);
    if (file && g_hash_table_contains(changed, file)) {
        gtk_tree_model_row_changed(model, path, iter);
    }
    return FALSE;
}

static void
sort_again(GtkTreeModel *model) {
    gint column = -1;
    GtkSortType order = GTK_SORT_ASCENDING;
    if (gtk_tree_sortable_get_sort_column_id(GTK_TREE_SORTABLE(model), &column, &order)
        && (column == col_size || column == col_bytes)) {
        // Setting the same order again sorts everything. Thunar would also save it as the choice
        // for this folder, which nobody made, so it doesn't get to hear about it.
        const guint signal = g_signal_lookup("sort-column-changed", GTK_TYPE_TREE_SORTABLE);
        g_signal_handlers_block_matched(model, G_SIGNAL_MATCH_ID, signal, 0, NULL, NULL, NULL);
        gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(model), column, order);
        g_signal_handlers_unblock_matched(model, G_SIGNAL_MATCH_ID, signal, 0, NULL, NULL, NULL);
    }
}

static void
apply_sizes(GVariant *reply, GPtrArray *paths) {
    g_autoptr(GVariant) array = g_variant_get_child_value(reply, 0);
    gsize n = 0;
    const gint64 *sizes = g_variant_get_fixed_array(array, &n, sizeof(gint64));
    g_autoptr(GHashTable) changed = g_hash_table_new(NULL, NULL);
    const gint64 now = g_get_monotonic_time();

    if (g_hash_table_size(cache) > MAX_CACHE) {
        g_hash_table_remove_all(cache);
    }
    for (guint i = 0; i < paths->len && i < n; i++) {
        const gchar *path = g_ptr_array_index(paths, i);
        ThunarxFileInfo *file = g_hash_table_lookup(asked, path);
        Entry *entry = g_hash_table_lookup(cache, path);
        if (!entry) {
            entry = g_new0(Entry, 1);
            entry->size = -1;
            g_hash_table_insert(cache, g_strdup(path), entry);
        }
        if (entry->size != sizes[i]) {
            g_hash_table_add(changed, file);
        }
        entry->size = sizes[i];
        entry->time = now;
        store_size(file, entry->size);
    }
    if (g_hash_table_size(changed) == 0) {
        return;
    }
    for (guint i = 0; i < models->len; i++) {
        g_autoptr(GtkTreeModel) model = g_object_ref(g_ptr_array_index(models, i));
        sort_again(model);
        gtk_tree_model_foreach(model, redraw_row, changed);
    }
}

// endregion
// region Asking FSearch

static void
on_reply(GObject *source, GAsyncResult *result, gpointer user_data) {
    g_autoptr(GPtrArray) paths = user_data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
    guint delay = COLLECT_MS;
    if (reply) {
        tries_left = MAX_TRIES;
        apply_sizes(reply, paths);
        g_hash_table_remove_all(asked);
    }
    else if (g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD) && --tries_left == 0) {
        // Not just starting up: this is the normal FSearch, or an old build of the patched one
        g_message("fsearch-sizes: this FSearch can't tell folder sizes");
        fsearch_running = FALSE;
        g_hash_table_remove_all(asked);
    }
    else {
        // Still loading, or it just quit: keep the folders for the next try
        GHashTableIter iter;
        gpointer path, file;
        g_hash_table_iter_init(&iter, asked);
        while (g_hash_table_iter_next(&iter, &path, &file)) {
            g_hash_table_iter_steal(&iter);
            g_hash_table_insert(wanted, path, file);
        }
        delay = RETRY_MS;
    }
    if (g_hash_table_size(wanted) > 0) {
        send_soon(delay);
    }
}

static gboolean
send_request(gpointer user_data) {
    send_id = 0;
    if (!fsearch_running || g_hash_table_size(asked) > 0 || g_hash_table_size(wanted) == 0) {
        return G_SOURCE_REMOVE;
    }
    GHashTable *swap = asked;
    asked = wanted;
    wanted = swap;

    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("aay"));
    GHashTableIter iter;
    gpointer path;
    g_hash_table_iter_init(&iter, asked);
    while (g_hash_table_iter_next(&iter, &path, NULL)) {
        g_ptr_array_add(paths, g_strdup(path));
        g_variant_builder_add_value(&builder, g_variant_new_bytestring(path));
    }
    g_dbus_connection_call(bus,
                           BUS_NAME,
                           OBJECT_PATH,
                           INTERFACE,
                           "FolderSizes",
                           g_variant_new("(aay)", &builder),
                           G_VARIANT_TYPE("(ax)"),
                           G_DBUS_CALL_FLAGS_NO_AUTO_START,
                           30000,
                           NULL,
                           on_reply,
                           paths);
    return G_SOURCE_REMOVE;
}

static void
send_soon(guint ms) {
    if (send_id == 0 && fsearch_running && g_hash_table_size(asked) == 0) {
        send_id = g_timeout_add(ms, send_request, NULL);
    }
}

static void
on_fsearch_appeared(GDBusConnection *connection, const gchar *name, const gchar *owner, gpointer user_data) {
    g_set_object(&bus, connection);
    fsearch_running = TRUE;
    tries_left = MAX_TRIES;
    send_soon(COLLECT_MS);
}

static void
on_fsearch_vanished(GDBusConnection *connection, const gchar *name, gpointer user_data) {
    fsearch_running = FALSE;
}

static gboolean
refresh_row(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer user_data) {
    g_autoptr(GObject) file = NULL;
    gtk_tree_model_get(model, iter, col_file, &file, -1);
    if (file) {
        get_size(THUNARX_FILE_INFO(file), MAX_AGE);
    }
    return FALSE;
}

// Thunar only hears about changes directly inside a folder, not about files growing deeper down
static gboolean
refresh(gpointer user_data) {
    g_autoptr(GList) windows = gtk_window_list_toplevels();
    gboolean active = FALSE;
    for (GList *l = windows; l && !active; l = l->next) {
        active = gtk_window_is_active(l->data);
    }
    for (guint i = 0; active && fsearch_running && i < models->len; i++) {
        gtk_tree_model_foreach(g_ptr_array_index(models, i), refresh_row, NULL);
    }
    return G_SOURCE_CONTINUE;
}

// endregion
// region Hooks

static void
forget_model(gpointer data, GObject *model) {
    g_ptr_array_remove_fast(models, model);
}

static gboolean
sort_now(gpointer model) {
    g_object_set_qdata(model, sort_pending_quark, NULL);
    sort_again(model);
    return G_SOURCE_REMOVE;
}

// Not possible right away in get_value(), GTK is in the middle of drawing the list then
static void
sort_soon(GtkTreeModel *model) {
    if (!g_object_get_qdata(G_OBJECT(model), sort_pending_quark)) {
        g_object_set_qdata(G_OBJECT(model), sort_pending_quark, GINT_TO_POINTER(1));
        g_idle_add_full(G_PRIORITY_DEFAULT, sort_now, g_object_ref(model), g_object_unref);
    }
}

static void
remember_model(GtkTreeModel *model) {
    if (!g_ptr_array_find(models, model, NULL)) {
        g_ptr_array_add(models, model);
        g_object_weak_ref(G_OBJECT(model), forget_model, NULL);
        // Sizes that arrived before the first row was drawn were not sorted in yet
        sort_soon(model);
    }
}

static void
get_value(GtkTreeModel *model, GtkTreeIter *iter, gint column, GValue *value) {
    const GetValueFunc original = (GetValueFunc)g_type_get_qdata(G_OBJECT_TYPE(model), get_value_quark);
    original(model, iter, column, value);
    remember_model(model);
    if (column != col_size || !G_VALUE_HOLDS_STRING(value)) {
        return;
    }
    const gchar *text = g_value_get_string(value);
    if (text && text[0] != '\0') {
        return; // a file, or the user wants the number of items
    }
    g_auto(GValue) file_value = G_VALUE_INIT;
    original(model, iter, col_file, &file_value);
    GObject *file = G_VALUE_HOLDS_OBJECT(&file_value) ? g_value_get_object(&file_value) : NULL;
    if (!file || !THUNARX_IS_FILE_INFO(file)) {
        return;
    }
    const gint64 size = get_size(THUNARX_FILE_INFO(file), MAX_AGE);
    if (store_size(THUNARX_FILE_INFO(file), size)) {
        sort_soon(model); // search results, or Thunar read the file from disk again
    }
    if (size >= 0) {
        gboolean binary = FALSE;
        g_object_get(model, "file-size-binary", &binary, NULL);
        g_value_take_string(value,
                            g_format_size_full((guint64)size, binary ? G_FORMAT_SIZE_IEC_UNITS : G_FORMAT_SIZE_DEFAULT));
    }
}

// Runs before Thunar's own handlers. Thunar just read these files from disk again, which put the
// 4096 bytes of the folder itself back in place of the size stored earlier.
static gboolean
on_folder_files(GSignalInvocationHint *hint, guint n_params, const GValue *params, gpointer user_data) {
    GHashTable *files = n_params == 2 && G_VALUE_HOLDS_POINTER(&params[1]) ? g_value_get_pointer(&params[1]) : NULL;
    GHashTableIter iter;
    gpointer file;
    if (files) {
        g_hash_table_iter_init(&iter, files);
        while (g_hash_table_iter_next(&iter, &file, NULL)) {
            if (THUNARX_IS_FILE_INFO(file)) {
                store_size(file, get_size(file, MIN_AGE));
            }
        }
    }
    return TRUE;
}

static gint
column_number(GEnumClass *columns, const gchar *name) {
    const GEnumValue *value = g_enum_get_value_by_name(columns, name);
    return value ? value->value : -1;
}

static gboolean
hook_folder(void) {
    static gboolean done = FALSE;
    const GType type = g_type_from_name("ThunarFolder");
    if (!done && type) {
        gpointer class = g_type_class_ref(type); // creates the signals
        const guint added = g_signal_lookup("files-added", type);
        const guint changed = g_signal_lookup("files-changed", type);
        if (added && changed) {
            g_signal_add_emission_hook(added, 0, on_folder_files, NULL, NULL);
            g_signal_add_emission_hook(changed, 0, on_folder_files, NULL, NULL);
        }
        else {
            g_warning("fsearch-sizes: unknown Thunar, sorting by size may be wrong");
        }
        g_type_class_unref(class);
        done = TRUE;
    }
    return done;
}

static void
hook_model(GType type, GtkTreeModelIface *iface) {
    if (iface->get_value == get_value) {
        return;
    }
    const GType column_type = g_type_from_name("ThunarColumn");
    if (!column_type) {
        g_warning("fsearch-sizes: unknown Thunar, folder sizes are off");
        return;
    }
    GEnumClass *columns = g_type_class_ref(column_type);
    col_file = column_number(columns, "THUNAR_COLUMN_FILE");
    col_size = column_number(columns, "THUNAR_COLUMN_SIZE");
    col_bytes = column_number(columns, "THUNAR_COLUMN_SIZE_IN_BYTES");
    g_type_class_unref(columns);
    if (col_file < 0 || col_size < 0) {
        g_warning("fsearch-sizes: unknown Thunar, folder sizes are off");
        return;
    }
    g_type_set_qdata(type, get_value_quark, (gpointer)iface->get_value);
    iface->get_value = get_value;
    if (!hook_folder()) {
        g_warning("fsearch-sizes: no ThunarFolder yet, sorting by size may be wrong");
    }
}

static gboolean
on_realize(GSignalInvocationHint *hint, guint n_params, const GValue *params, gpointer user_data) {
    GObject *view = g_value_get_object(&params[0]);
    if (g_strcmp0(G_OBJECT_TYPE_NAME(view), "ThunarDetailsView") != 0
        || !g_object_class_find_property(G_OBJECT_GET_CLASS(view), "fixed-columns")
        || g_object_get_qdata(view, filler_quark)) {
        return TRUE;
    }
    GtkWidget *tree = gtk_bin_get_child(GTK_BIN(view));
    if (GTK_IS_TREE_VIEW(tree)) {
        GtkTreeViewColumn *filler = gtk_tree_view_column_new();
        // Thunar uses GTK's fixed height mode here, which only takes columns of this kind
        gtk_tree_view_column_set_sizing(filler, GTK_TREE_VIEW_COLUMN_FIXED);
        gtk_tree_view_column_set_min_width(filler, 1);
        gtk_tree_view_column_set_fixed_width(filler, 1);
        gtk_tree_view_append_column(GTK_TREE_VIEW(tree), filler);
        // Its header has to fit into a single pixel when the window is narrow
        g_autoptr(GtkCssProvider) css = gtk_css_provider_new();
        gtk_css_provider_load_from_data(css,
                                        "button { padding-left: 0; padding-right: 0; border-left-width: 0;"
                                        " border-right-width: 0; min-width: 0; margin: 0; }",
                                        -1,
                                        NULL);
        gtk_style_context_add_provider(gtk_widget_get_style_context(gtk_tree_view_column_get_button(filler)),
                                       GTK_STYLE_PROVIDER(css),
                                       GTK_STYLE_PROVIDER_PRIORITY_USER + 1);
        g_object_bind_property(view, "fixed-columns", filler, "visible", G_BINDING_SYNC_CREATE);
        g_object_set_qdata(view, filler_quark, filler);
    }
    return TRUE;
}

static const gchar *const model_names[] = {"ThunarTreeViewModel", "ThunarListModel"};

// GObject calls this when a class with interfaces is set up, before its first object exists
static void
on_interface_ready(gpointer data, gpointer g_iface) {
    const GTypeInterface *base = g_iface;
    if (base->g_type != GTK_TYPE_TREE_MODEL) {
        return;
    }
    for (guint i = 0; i < G_N_ELEMENTS(model_names); i++) {
        if (g_strcmp0(g_type_name(base->g_instance_type), model_names[i]) == 0) {
            hook_model(base->g_instance_type, g_iface);
        }
    }
}

// endregion

G_MODULE_EXPORT void
thunar_extension_initialize(ThunarxProviderPlugin *plugin) {
    static gboolean initialized = FALSE;
    // The hooks can't be taken out again
    thunarx_provider_plugin_set_resident(plugin, TRUE);
    if (initialized) {
        return;
    }
    initialized = TRUE;

    // This depends on how Thunar works inside, so a new series has to be checked first
    if (thunarx_major_version != THUNARX_MAJOR_VERSION || thunarx_minor_version != THUNARX_MINOR_VERSION) {
        g_message("fsearch-sizes: built for Thunar %d.%d, not used", THUNARX_MAJOR_VERSION, THUNARX_MINOR_VERSION);
        return;
    }

    get_value_quark = g_quark_from_static_string("fsearch-sizes-get-value");
    sort_pending_quark = g_quark_from_static_string("fsearch-sizes-sort-pending");
    filler_quark = g_quark_from_static_string("fsearch-sizes-filler");
    cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
    asked = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
    models = g_ptr_array_new();

    g_type_class_unref(g_type_class_ref(GTK_TYPE_WIDGET)); // creates the signal
    g_signal_add_emission_hook(g_signal_lookup("realize", GTK_TYPE_WIDGET), 0, on_realize, NULL, NULL);
    g_type_add_interface_check(NULL, on_interface_ready);
    for (guint i = 0; i < G_N_ELEMENTS(model_names); i++) {
        const GType type = g_type_from_name(model_names[i]);
        gpointer class = type ? g_type_class_peek(type) : NULL;
        if (class) {
            hook_model(type, g_type_interface_peek(class, GTK_TYPE_TREE_MODEL));
        }
    }
    g_bus_watch_name(G_BUS_TYPE_SESSION,
                     BUS_NAME,
                     G_BUS_NAME_WATCHER_FLAGS_NONE,
                     on_fsearch_appeared,
                     on_fsearch_vanished,
                     NULL,
                     NULL);
    g_timeout_add_seconds(REFRESH_SECONDS, refresh, NULL);
}

G_MODULE_EXPORT void
thunar_extension_shutdown(void) {}

G_MODULE_EXPORT void
thunar_extension_list_types(const GType **types, gint *n_types) {
    *types = NULL;
    *n_types = 0;
}
