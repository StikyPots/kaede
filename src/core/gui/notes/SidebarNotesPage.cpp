#include "SidebarNotesPage.h"

#include <memory>
#include <set>

#include "control/Control.h"
#include "gui/MainWindow.h"
#include "model/Document.h"
#include "util/PathUtil.h"
#include "util/StringUtils.h"
#include "util/XojMsgBox.h"
#include "util/gtk4_helper.h"
#include "util/i18n.h"

#include "Workspace.h"

namespace {
enum { COL_ICON, COL_NAME, COL_PATH, COL_FOLDER, N_COLS };
constexpr size_t MAX_WATCHED = 200;

std::string u8(const fs::path& p) { return std::string(char_cast(p.u8string())); }

GtkWidget* iconButton(const char* icon, const char* tooltip) {
    GtkWidget* b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_widget_set_tooltip_text(b, tooltip);
    gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
    return b;
}

/// A line of the popover menu
GtkWidget* menuItem(GtkWidget* box, const char* label, std::function<void()> action) {
    GtkWidget* item = gtk_model_button_new();
    g_object_set(item, "text", label, nullptr);
    g_signal_connect_data(
            item, "clicked", G_CALLBACK(+[](GtkWidget*, gpointer d) { (*static_cast<std::function<void()>*>(d))(); }),
            new std::function<void()>(std::move(action)),
            +[](gpointer d, GClosure*) { delete static_cast<std::function<void()>*>(d); }, GConnectFlags(0));
    gtk_container_add(GTK_CONTAINER(box), item);
    return item;
}

void destroyWhenClosed(GtkWidget* popover) {
    g_signal_connect(popover, "closed", G_CALLBACK(+[](GtkPopover* p, gpointer) {
                         // Not at once: the signal comes from inside the popover
                         g_idle_add(+[](gpointer w) -> gboolean {
                             gtk_widget_destroy(GTK_WIDGET(w));
                             return G_SOURCE_REMOVE;
                         }, p);
                     }),
                     nullptr);
}
}  // namespace

SidebarNotesPage::SidebarNotesPage(Control* control):
        AbstractSidebarPage(control), folder(control->getSettings()), iconNameHelper(control->getSettings()) {
    box.reset(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), xoj::util::refsink);

    // Folder name and buttons
    GtkWidget* bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_name(bar, "notesBar");
    GtkWidget* folderButton = gtk_button_new();
    folderLabel = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(folderLabel), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(folderLabel), 0);
    gtk_container_add(GTK_CONTAINER(folderButton), folderLabel);
    gtk_button_set_relief(GTK_BUTTON(folderButton), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(folderButton, _("Choose another folder"));
    g_signal_connect_swapped(folderButton, "clicked", G_CALLBACK(+[](SidebarNotesPage* s) { s->chooseFolder(); }),
                             this);
    gtk_box_pack_start(GTK_BOX(bar), folderButton, true, true, 0);

    GtkWidget* folderNew = iconButton(iconNameHelper.iconName("folder-new").c_str(), _("New folder"));
    g_signal_connect_swapped(folderNew, "clicked",
                             G_CALLBACK(+[](SidebarNotesPage* s) { s->newFolder(s->targetFolder()); }), this);
    gtk_box_pack_start(GTK_BOX(bar), folderNew, false, false, 0);
    GtkWidget* drawing = iconButton(iconNameHelper.iconName("notes-note").c_str(), _("New handwritten note"));
    g_signal_connect_swapped(drawing, "clicked", G_CALLBACK(+[](SidebarNotesPage* s) {
                                 const auto target = s->targetFolder();
                                 s->askName(_("New handwritten note"), "", _("Create"), [s, target](const std::string& n) {
                                     s->workspace()->newDrawing(NotesFolder::freePath(target, n));
                                 });
                             }),
                             this);
    gtk_box_pack_start(GTK_BOX(bar), drawing, false, false, 0);
    newButton = iconButton(iconNameHelper.iconName("note-new").c_str(), _("New note (Ctrl+N)"));
    g_signal_connect_swapped(newButton, "clicked",
                             G_CALLBACK(+[](SidebarNotesPage* s) { s->workspace()->newText(s->targetFolder()); }), this);
    gtk_box_pack_start(GTK_BOX(bar), newButton, false, false, 0);
    gtk_box_pack_start(GTK_BOX(box.get()), bar, false, false, 0);

    // The tree
    store = gtk_tree_store_new(N_COLS, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);
    tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
    g_object_unref(store);
    gtk_widget_set_name(tree, "notesTree");
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(tree), false);
    gtk_tree_view_set_activate_on_single_click(GTK_TREE_VIEW(tree), true);
    gtk_tree_view_set_search_column(GTK_TREE_VIEW(tree), COL_NAME);
    gtk_tree_view_set_level_indentation(GTK_TREE_VIEW(tree), 2);

    GtkTreeViewColumn* column = gtk_tree_view_column_new();
    GtkCellRenderer* icon = gtk_cell_renderer_pixbuf_new();
    gtk_cell_renderer_set_padding(icon, 4, 0);
    gtk_tree_view_column_pack_start(column, icon, false);
    gtk_tree_view_column_add_attribute(column, icon, "icon-name", COL_ICON);
    GtkCellRenderer* text = gtk_cell_renderer_text_new();
    g_object_set(text, "ellipsize", PANGO_ELLIPSIZE_END, "ypad", 7, nullptr);
    gtk_tree_view_column_pack_start(column, text, true);
    gtk_tree_view_column_add_attribute(column, text, "text", COL_NAME);
    gtk_tree_view_append_column(GTK_TREE_VIEW(tree), column);

    g_signal_connect(tree, "row-activated",
                     G_CALLBACK(+[](GtkTreeView* view, GtkTreePath* row, GtkTreeViewColumn*, gpointer d) {
                         auto* self = static_cast<SidebarNotesPage*>(d);
                         bool isFolder = false;
                         const auto path = self->pathAt(row, &isFolder);
                         if (!isFolder) {
                             if (!path.empty()) {
                                 GdkModifierType mods{};
                                 gtk_get_current_event_state(&mods);
                                 self->workspace()->open(path, mods & GDK_CONTROL_MASK);
                             }
                         } else if (gtk_tree_view_row_expanded(view, row)) {
                             gtk_tree_view_collapse_row(view, row);
                         } else {
                             gtk_tree_view_expand_row(view, row, false);
                         }
                     }),
                     this);
    g_signal_connect(tree, "button-press-event",
                     G_CALLBACK(+[](GtkWidget*, GdkEventButton* e, gpointer d) -> gboolean {
                         if (!gdk_event_triggers_context_menu(reinterpret_cast<GdkEvent*>(e))) {
                             return false;
                         }
                         static_cast<SidebarNotesPage*>(d)->showMenu(e->x, e->y);
                         return true;
                     }),
                     this);

    // With a finger or the pen, a long press is the right click
    GtkGesture* press = gtk_gesture_long_press_new(tree);
    gtk_gesture_single_set_touch_only(GTK_GESTURE_SINGLE(press), false);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(press), GTK_PHASE_CAPTURE);
    g_signal_connect(press, "pressed", G_CALLBACK(+[](GtkGestureLongPress* g, double x, double y, gpointer d) {
                         gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
                         static_cast<SidebarNotesPage*>(d)->showMenu(x, y);
                     }),
                     this);
    g_object_set_data_full(G_OBJECT(tree), "press", press, g_object_unref);

    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), tree);

    GtkWidget* empty = gtk_label_new(_("No notes here yet.\nCreate one with the button above."));
    gtk_label_set_line_wrap(GTK_LABEL(empty), true);
    gtk_label_set_justify(GTK_LABEL(empty), GTK_JUSTIFY_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(empty), "notesEmpty");

    stack = gtk_stack_new();
    gtk_stack_add_named(GTK_STACK(stack), scroll, "tree");
    gtk_stack_add_named(GTK_STACK(stack), empty, "empty");
    gtk_box_pack_start(GTK_BOX(box.get()), stack, true, true, 0);
    gtk_widget_show_all(box.get());

    refresh();
    registerListener(control);
}

SidebarNotesPage::~SidebarNotesPage() {
    if (refreshTimer) {
        g_source_remove(refreshTimer);
    }
    for (auto& m: monitors) {
        g_signal_handlers_disconnect_by_data(m.get(), this);
    }
}

Workspace* SidebarNotesPage::workspace() const { return control->getWindow()->getWorkspace(); }

void SidebarNotesPage::enableSidebar() {}
void SidebarNotesPage::disableSidebar() {}
void SidebarNotesPage::layout() {}
std::string SidebarNotesPage::getName() { return _("Notes"); }
std::string SidebarNotesPage::getIconName() { return iconNameHelper.iconName("sidebar-notes"); }
bool SidebarNotesPage::hasData() { return true; }
GtkWidget* SidebarNotesPage::getWidget() { return box.get(); }
void SidebarNotesPage::setTmpDisabled(bool disabled) { gtk_widget_set_sensitive(box.get(), !disabled); }

void SidebarNotesPage::documentChanged(DocumentChangeType type) {
    if (type == DOCUMENT_CHANGE_COMPLETE) {
        selectCurrent();
    }
}

// ---------------------------------------------------------------- the tree

void SidebarNotesPage::watch(const fs::path& path) {
    if (monitors.size() >= MAX_WATCHED) {
        return;
    }
    xoj::util::GObjectSPtr<GFile> file(g_file_new_for_path(path.c_str()), xoj::util::adopt);
    GFileMonitor* monitor = g_file_monitor_directory(file.get(), G_FILE_MONITOR_WATCH_MOVES, nullptr, nullptr);
    if (!monitor) {
        return;
    }
    g_signal_connect(monitor, "changed",
                     G_CALLBACK(+[](GFileMonitor*, GFile*, GFile*, GFileMonitorEvent e, gpointer d) {
                         auto* self = static_cast<SidebarNotesPage*>(d);
                         if (e == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT) {
                             self->workspace()->filesChanged();
                         }
                         // Only what adds, removes or renames a file: saving a note changes nothing here
                         if (e != G_FILE_MONITOR_EVENT_CHANGED && e != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT &&
                             e != G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED) {
                             self->refreshSoon();
                         }
                     }),
                     this);
    monitors.emplace_back(monitor, xoj::util::adopt);
}

void SidebarNotesPage::refreshSoon() {
    if (refreshTimer) {
        g_source_remove(refreshTimer);
    }
    refreshTimer = g_timeout_add(
            300,
            +[](gpointer d) -> gboolean {
                auto* self = static_cast<SidebarNotesPage*>(d);
                self->refreshTimer = 0;
                self->refresh();
                self->workspace()->filesChanged();
                return G_SOURCE_REMOVE;
            },
            this);
}

void SidebarNotesPage::fill(const std::vector<NotesFolder::Entry>& entries, GtkTreeIter* parent) {
    const auto folderIcon = iconNameHelper.iconName("notes-folder");
    const auto noteIcon = iconNameHelper.iconName("notes-note");
    const auto textIcon = iconNameHelper.iconName("notes-text");
    const auto pdfIcon = iconNameHelper.iconName("notes-pdf");
    for (const auto& e: entries) {
        GtkTreeIter it;
        gtk_tree_store_append(store, &it, parent);
        const auto& icon = e.isFolder ? folderIcon : NotesFolder::isNote(e.path) ? noteIcon : NotesFolder::isText(e.path) ? textIcon : pdfIcon;
        gtk_tree_store_set(store, &it, COL_ICON, icon.c_str(), COL_NAME, e.name.c_str(), COL_PATH, u8(e.path).c_str(),
                           COL_FOLDER, e.isFolder, -1);
        if (e.isFolder) {
            watch(e.path);
            fill(e.children, &it);
        }
    }
}

void SidebarNotesPage::refresh() {
    std::set<std::string> open;
    gtk_tree_view_map_expanded_rows(
            GTK_TREE_VIEW(tree),
            +[](GtkTreeView*, GtkTreePath* row, gpointer d) {
                auto* data = static_cast<std::pair<SidebarNotesPage*, std::set<std::string>*>*>(d);
                data->second->insert(u8(data->first->pathAt(row, nullptr)));
            },
            std::make_unique<std::pair<SidebarNotesPage*, std::set<std::string>*>>(this, &open).get());

    for (auto& m: monitors) {
        g_signal_handlers_disconnect_by_data(m.get(), this);
    }
    monitors.clear();

    const auto root = folder.getPath();
    gtk_label_set_text(GTK_LABEL(folderLabel), u8(root.filename()).c_str());
    const auto entries = folder.list();
    gtk_tree_store_clear(store);
    watch(root);
    fill(entries, nullptr);

    std::pair<SidebarNotesPage*, std::set<std::string>*> data{this, &open};
    gtk_tree_model_foreach(
            GTK_TREE_MODEL(store),
            +[](GtkTreeModel*, GtkTreePath* row, GtkTreeIter*, gpointer d) -> gboolean {
                auto* data = static_cast<std::pair<SidebarNotesPage*, std::set<std::string>*>*>(d);
                if (data->second->count(u8(data->first->pathAt(row, nullptr)))) {
                    gtk_tree_view_expand_row(GTK_TREE_VIEW(data->first->tree), row, false);
                }
                return false;
            },
            &data);

    gtk_stack_set_visible_child_name(GTK_STACK(stack), entries.empty() ? "empty" : "tree");
    selectCurrent();
}

fs::path SidebarNotesPage::pathAt(GtkTreePath* row, bool* isFolder) {
    GtkTreeIter it;
    if (!row || !gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &it, row)) {
        return {};
    }
    gchar* path = nullptr;
    gboolean f = false;
    gtk_tree_model_get(GTK_TREE_MODEL(store), &it, COL_PATH, &path, COL_FOLDER, &f, -1);
    if (isFolder) {
        *isFolder = f;
    }
    fs::path result(path ? path : "");
    g_free(path);
    return result;
}

void SidebarNotesPage::selectCurrent() {
    const auto path = workspace()->current();
    auto* selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(tree));
    gtk_tree_selection_unselect_all(selection);
    if (path.empty()) {
        return;
    }
    std::pair<SidebarNotesPage*, const fs::path*> data{this, &path};
    gtk_tree_model_foreach(
            GTK_TREE_MODEL(store),
            +[](GtkTreeModel*, GtkTreePath* row, GtkTreeIter*, gpointer d) -> gboolean {
                auto* data = static_cast<std::pair<SidebarNotesPage*, const fs::path*>*>(d);
                if (data->first->pathAt(row, nullptr) != *data->second) {
                    return false;
                }
                auto* view = GTK_TREE_VIEW(data->first->tree);
                gtk_tree_view_expand_to_path(view, row);
                gtk_tree_selection_select_path(gtk_tree_view_get_selection(view), row);
                gtk_tree_view_scroll_to_cell(view, row, nullptr, false, 0, 0);
                return true;
            },
            &data);
}

fs::path SidebarNotesPage::targetFolder() {
    GtkTreeIter it;
    GtkTreeModel* model = nullptr;
    if (gtk_tree_selection_get_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(tree)), &model, &it)) {
        GtkTreePath* row = gtk_tree_model_get_path(model, &it);
        bool isFolder = false;
        const auto path = pathAt(row, &isFolder);
        gtk_tree_path_free(row);
        return isFolder ? path : path.parent_path();
    }
    return folder.getPath();
}

// ---------------------------------------------------------------- actions

void SidebarNotesPage::askName(const char* title, const std::string& initial, const char* button,
                               std::function<void(std::string)> then) {
    struct Data {
        std::function<void(std::string)> then;
        GtkWidget* popover;
        GtkWidget* entry;
        void done() {
            const std::string name = gtk_entry_get_text(GTK_ENTRY(entry));
            auto callback = std::move(then);
            gtk_popover_popdown(GTK_POPOVER(popover));
            if (callback) {
                callback(name);
            }
        }
    };
    GtkWidget* popover = gtk_popover_new(newButton);
    gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_BOTTOM);
    GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(content), 12);
    GtkWidget* label = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(label), "title");
    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), initial.c_str());
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), _("Untitled"));
    gtk_entry_set_width_chars(GTK_ENTRY(entry), 26);
    GtkWidget* ok = gtk_button_new_with_label(button);
    gtk_style_context_add_class(gtk_widget_get_style_context(ok), "suggested-action");
    gtk_container_add(GTK_CONTAINER(content), label);
    gtk_container_add(GTK_CONTAINER(content), entry);
    gtk_container_add(GTK_CONTAINER(content), ok);
    gtk_container_add(GTK_CONTAINER(popover), content);

    auto* data = new Data{std::move(then), popover, entry};
    g_signal_connect_swapped(entry, "activate", G_CALLBACK(+[](Data* d) { d->done(); }), data);
    g_signal_connect_swapped(ok, "clicked", G_CALLBACK(+[](Data* d) { d->done(); }), data);
    destroyWhenClosed(popover);
    g_object_set_data_full(G_OBJECT(popover), "data", data, +[](gpointer d) { delete static_cast<Data*>(d); });
    gtk_widget_show_all(content);
    gtk_popover_popup(GTK_POPOVER(popover));
    gtk_widget_grab_focus(entry);
}

void SidebarNotesPage::newFolder(const fs::path& parent) {
    askName(_("New folder"), "", _("Create"), [this, parent](const std::string& name) {
        const auto clean = NotesFolder::cleanName(name);
        if (clean.empty()) {
            return;
        }
        std::error_code err;
        fs::create_directories(parent / fs::path(clean), err);
        if (err) {
            XojMsgBox::showErrorToUser(control->getGtkWindow(), err.message());
        }
        refresh();
    });
}

void SidebarNotesPage::chooseFolder() {
    auto* dialog = gtk_file_chooser_native_new(_("Choose the folder of your notes"), control->getGtkWindow(),
                                               GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER, nullptr, nullptr);
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(dialog), folder.getPath().c_str());
    g_signal_connect(dialog, "response", G_CALLBACK(+[](GtkNativeDialog* d, int response, gpointer s) {
                         if (response == GTK_RESPONSE_ACCEPT) {
                             gchar* name = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
                             if (name) {
                                 auto* self = static_cast<SidebarNotesPage*>(s);
                                 self->folder.setPath(fs::path(name));
                                 self->refresh();
                                 g_free(name);
                             }
                         }
                         g_object_unref(d);
                     }),
                     this);
    gtk_native_dialog_show(GTK_NATIVE_DIALOG(dialog));
}

void SidebarNotesPage::rename(const fs::path& path) {
    if (NotesFolder::hasAttachments(path)) {
        XojMsgBox::showErrorToUser(control->getGtkWindow(),
                                   _("This note keeps an attached file next to it, so it can't be renamed from here.\n"
                                     "Use Save As instead."));
        return;
    }
    askName(_("Rename"), u8(path.stem()), _("Rename"), [this, path](const std::string& name) {
        const auto clean = NotesFolder::cleanName(name);
        if (clean.empty() || clean == u8(path.stem())) {
            return;
        }
        const auto target = path.parent_path() / fs::path(clean + u8(path.extension()));
        std::error_code err;
        if (fs::exists(target, err)) {
            XojMsgBox::showErrorToUser(control->getGtkWindow(), _("Another note already has this name."));
            return;
        }
        workspace()->rename(path, target);
        refresh();
    });
}

void SidebarNotesPage::moveToTrash(const fs::path& path) {
    xoj::util::GObjectSPtr<GFile> file(g_file_new_for_path(path.c_str()), xoj::util::adopt);
    GError* error = nullptr;
    if (!g_file_trash(file.get(), nullptr, &error)) {
        XojMsgBox::showErrorToUser(control->getGtkWindow(), error->message);
        g_error_free(error);
    } else {
        workspace()->forget(path);
    }
    refresh();
}

void SidebarNotesPage::showMenu(double x, double y) {
    GtkTreePath* row = nullptr;
    gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(tree), static_cast<int>(x), static_cast<int>(y), &row,
                                  nullptr, nullptr, nullptr);
    bool isFolder = true;
    fs::path path = row ? pathAt(row, &isFolder) : folder.getPath();
    const bool isRoot = !row;
    gtk_tree_path_free(row);
    const fs::path parent = isFolder ? path : path.parent_path();

    // A popover and not a menu: a menu closes when the finger that opened it is lifted
    GtkWidget* popover = gtk_popover_new(tree);
    GtkWidget* menu = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_set_border_width(GTK_CONTAINER(menu), 6);
    gtk_container_add(GTK_CONTAINER(popover), menu);
    menuItem(menu, _("New note here"), [this, parent]() { workspace()->newText(parent); });
    menuItem(menu, _("New handwritten note here"), [this, parent]() {
        askName(_("New handwritten note"), "", _("Create"), [this, parent](const std::string& name) {
            workspace()->newDrawing(NotesFolder::freePath(parent, name));
        });
    });
    menuItem(menu, _("New folder"), [this, parent]() { newFolder(parent); });
    if (!isRoot && !isFolder) {
        menuItem(menu, _("Open in a new tab"), [this, path]() { workspace()->open(path, true); });
        gtk_container_add(GTK_CONTAINER(menu), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        // Notes point at their PDF by name: renaming one would break them
        if (NotesFolder::isNote(path) || NotesFolder::isText(path)) {
            menuItem(menu, _("Rename"), [this, path]() { rename(path); });
        }
        GtkWidget* trash = menuItem(menu, _("Move to trash"), [this, path]() { moveToTrash(path); });
        gtk_widget_set_sensitive(trash, workspace()->current() != path);
    }
    gtk_container_add(GTK_CONTAINER(menu), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    menuItem(menu, _("Show in file manager"), [this, parent]() {
        gchar* uri = g_filename_to_uri(parent.c_str(), nullptr, nullptr);
        gtk_show_uri_on_window(control->getGtkWindow(), uri, GDK_CURRENT_TIME, nullptr);
        g_free(uri);
    });
    destroyWhenClosed(popover);
    gtk_widget_show_all(menu);
    int wx = 0;
    int wy = 0;
    gtk_tree_view_convert_bin_window_to_widget_coords(GTK_TREE_VIEW(tree), static_cast<int>(x), static_cast<int>(y), &wx,
                                                      &wy);
    const GdkRectangle at{wx, wy, 1, 1};
    gtk_popover_set_pointing_to(GTK_POPOVER(popover), &at);
    gtk_popover_set_position(GTK_POPOVER(popover), GTK_POS_BOTTOM);
    gtk_popover_popup(GTK_POPOVER(popover));
}
