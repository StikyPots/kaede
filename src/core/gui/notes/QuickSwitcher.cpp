#include "QuickSwitcher.h"

#include <algorithm>
#include <map>

#include "control/Control.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "util/StringUtils.h"
#include "util/i18n.h"
#include "util/raii/GObjectSPtr.h"
#include "view/overlays/StrokeToolView.h"

#include "Markdown.h"
#include "Workspace.h"

namespace {
constexpr size_t MAX_SHOWN = 40;

std::string u8(const fs::path& p) { return std::string(char_cast(p.u8string())); }

/// Lower case, without accents
std::vector<gunichar> fold(const std::string& s) {
    std::vector<gunichar> out;
    gchar* n = g_utf8_normalize(s.c_str(), -1, G_NORMALIZE_ALL);
    for (const gchar* p = n; p && *p; p = g_utf8_next_char(p)) {
        const gunichar c = g_utf8_get_char(p);
        if (!g_unichar_ismark(c)) {
            out.push_back(g_unichar_tolower(c));
        }
    }
    g_free(n);
    return out;
}
}  // namespace

int QuickSwitcher::score(const std::string& query, const std::string& text) {
    const auto q = fold(query);
    const auto t = fold(text);
    int total = 0;
    size_t pos = 0;
    bool previous = false;
    for (gunichar c: q) {
        if (g_unichar_isspace(c)) {
            previous = false;
            continue;
        }
        const auto start = pos;
        while (pos < t.size() && t[pos] != c) {
            ++pos;
        }
        if (pos == t.size()) {
            return -1;
        }
        const bool wordStart = pos == 0 || !g_unichar_isalnum(t[pos - 1]);
        total += 1 + (previous && pos == start ? 6 : 0) + (wordStart ? 5 : 0);
        previous = true;
        ++pos;
    }
    // A run of letters found whole beats the same letters scattered, and short names beat long ones
    if (!q.empty() && std::search(t.begin(), t.end(), q.begin(), q.end()) != t.end()) {
        total += 20;
    }
    return total * 100 - static_cast<int>(std::min<size_t>(t.size(), 99));
}

QuickSwitcher::QuickSwitcher(MainWindow* win, Workspace* workspace, GtkOverlay* overlay):
        win(win), workspace(workspace) {
    backdrop = gtk_event_box_new();
    gtk_widget_set_name(backdrop, "quickSwitcherBackdrop");

    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_name(box, "quickSwitcher");
    gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(box, GTK_ALIGN_START);
    gtk_widget_set_margin_top(box, 70);
    gtk_widget_set_size_request(box, 520, -1);

    entry = gtk_entry_new();
    list = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), true);
    scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), true);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 380);
    gtk_container_add(GTK_CONTAINER(scroll), list);
    gtk_box_pack_start(GTK_BOX(box), entry, false, false, 0);
    gtk_box_pack_start(GTK_BOX(box), scroll, true, true, 0);

    // A press inside must not reach the backdrop
    GtkWidget* inside = gtk_event_box_new();
    gtk_widget_set_halign(inside, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(inside, GTK_ALIGN_START);
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(inside), false);
    gtk_container_add(GTK_CONTAINER(inside), box);
    g_signal_connect(inside, "button-press-event", G_CALLBACK(gtk_true), nullptr);
    gtk_container_add(GTK_CONTAINER(backdrop), inside);
    gtk_overlay_add_overlay(overlay, backdrop);
    gtk_widget_show_all(backdrop);
    gtk_widget_hide(backdrop);

    g_signal_connect(backdrop, "button-press-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer d) -> gboolean {
                         static_cast<QuickSwitcher*>(d)->hide();
                         return true;
                     }),
                     this);
    g_signal_connect_swapped(entry, "changed", G_CALLBACK(+[](QuickSwitcher* s) { s->update(); }), this);
    g_signal_connect(list, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer d) {
                         static_cast<QuickSwitcher*>(d)->run(static_cast<size_t>(gtk_list_box_row_get_index(row)), false);
                     }),
                     this);
    g_signal_connect(entry, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* e, gpointer d) -> gboolean {
                         auto* self = static_cast<QuickSwitcher*>(d);
                         switch (e->keyval) {
                             case GDK_KEY_Escape:
                                 self->hide();
                                 return true;
                             case GDK_KEY_Down:
                                 self->move(1);
                                 return true;
                             case GDK_KEY_Up:
                                 self->move(-1);
                                 return true;
                             case GDK_KEY_Return:
                             case GDK_KEY_KP_Enter:
                                 if (auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(self->list))) {
                                     self->run(static_cast<size_t>(gtk_list_box_row_get_index(row)), e->state & GDK_CONTROL_MASK);
                                 }
                                 return true;
                             default:
                                 return false;
                         }
                     }),
                     this);
}

bool QuickSwitcher::isVisible() const { return gtk_widget_get_visible(backdrop); }

void QuickSwitcher::toggle(Mode newMode, bool newTab) {
    const bool same = isVisible() && mode == newMode;
    mode = newMode;
    inNewTab = newTab;
    same ? hide() : show();
}

void QuickSwitcher::show() {
    all.clear();
    texts.clear();
    auto& folder = workspace->getFolder();
    const char* hint = "";
    switch (mode) {
        case NOTES: {
            hint = inNewTab ? _("Open a note in a new tab…") : _("Open or create a note…");
            const auto root = folder.getPath();
            const auto current = workspace->current();
            for (auto& e: folder.listFlat()) {
                if (e.path != current) {
                    auto where = e.path.parent_path().lexically_relative(root);
                    all.push_back({Item::NOTE, e.name, where == "." ? "" : u8(where), e.path, "", {}});
                }
            }
            break;
        }
        case COMMANDS:
            hint = _("Run a command…");
            addCommands();
            collectCommands(win->getMenuModel(), "");
            break;
        case SEARCH:
            hint = _("Search in all typed notes…");
            for (auto& e: folder.listTexts()) {
                std::string text;
                if (NotesFolder::readText(e.path, text)) {
                    texts.emplace_back(std::move(e), std::move(text));
                }
            }
            break;
        case BACKLINKS:
            hint = _("Notes that link here");
            collectBacklinks();
            break;
    }
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), hint);
    gtk_entry_set_text(GTK_ENTRY(entry), "");
    update();
    gtk_widget_show(backdrop);
    gtk_widget_grab_focus(entry);
}

void QuickSwitcher::collectBacklinks() {
    auto& folder = workspace->getFolder();
    const auto here = workspace->current();
    std::map<std::string, bool> known;
    for (const auto& e: folder.listTexts()) {
        std::string text;
        if (e.path == here || !NotesFolder::readText(e.path, text) || text.find("[[") == std::string::npos) {
            continue;
        }
        for (const auto& link: markdown::findLinks(text)) {
            const auto [at, fresh] = known.try_emplace(link.target, false);
            if (fresh) {
                at->second = folder.resolve(markdown::splitTarget(link.target).file) == here;
            }
            if (at->second) {
                const auto begin = text.rfind('\n', link.start) + 1;
                const auto line = std::count(text.begin(), text.begin() + static_cast<long>(link.start), '\n');
                all.push_back({Item::LINE, StringUtils::trim(text.substr(begin, text.find('\n', link.start) - begin)),
                               e.name, e.path, "", {}, 0, static_cast<int>(line)});
            }
        }
    }
}

void QuickSwitcher::searchTexts(const std::string& query) {
    // Case and accents do not count, as in the names
    const auto wanted = fold(query);
    for (const auto& [entry, text]: texts) {
        size_t begin = 0;
        for (int n = 0; begin <= text.size() && shown.size() < MAX_SHOWN; ++n) {
            const auto end = std::min(text.find('\n', begin), text.size());
            const auto line = text.substr(begin, end - begin);
            const auto folded = fold(line);
            if (std::search(folded.begin(), folded.end(), wanted.begin(), wanted.end()) != folded.end()) {
                shown.push_back({Item::LINE, StringUtils::trim(line), entry.name, entry.path, "", {}, 0, n});
            }
            begin = end + 1;
        }
    }
}

void QuickSwitcher::addCommands() {
    const auto add = [this](const char* label, const char* keys, const char* action) {
        if (g_action_group_get_action_enabled(G_ACTION_GROUP(win->getWindow()), action)) {
            all.push_back({Item::COMMAND, label, keys, {}, action, {}});
        }
    };
    add(_("New note"), "Ctrl+N", "k-new-text");
    add(_("New handwritten note"), "Ctrl+Shift+N", "k-new-drawing");
    add(_("Insert a drawing"), "", "k-insert-drawing");
    add(_("Open a note"), "Ctrl+O", "k-open-note");
    add(_("Search in all notes"), "Ctrl+Shift+F", "k-search-all");
    add(_("Show the notes that link here"), "", "k-backlinks");
    add(_("Toggle reading view"), "Ctrl+E", "k-toggle-reading");
    add(_("Rename this note"), "F2", "k-rename");
    add(_("New tab"), "Ctrl+T", "k-new-tab");
    add(_("Close this tab"), "Ctrl+W", "k-close-tab");
    add(_("Reopen the closed tab"), "Ctrl+Shift+T", "k-reopen-tab");
    add(_("Next tab"), "Ctrl+Tab", "k-next-tab");
    add(_("Previous tab"), "Ctrl+Shift+Tab", "k-previous-tab");
    add(_("Ink ahead of the pen"), xoj::view::StrokeToolView::predictionEnabled ? _("on") : _("off"), "k-ink-ahead");
    add(_("Go back"), "Ctrl+Alt+Left", "k-back");
    add(_("Go forward"), "Ctrl+Alt+Right", "k-forward");
}

void QuickSwitcher::hide() {
    gtk_widget_hide(backdrop);
    workspace->focusContent();
}

void QuickSwitcher::collectCommands(GMenuModel* menu, const std::string& prefix) {
    if (!menu) {
        return;
    }
    auto* group = G_ACTION_GROUP(win->getWindow());
    for (int i = 0; i < g_menu_model_get_n_items(menu); ++i) {
        gchar* text = nullptr;
        gchar* action = nullptr;
        g_menu_model_get_item_attribute(menu, i, "label", "s", &text);
        g_menu_model_get_item_attribute(menu, i, "action", "s", &action);
        std::string label;
        for (const gchar* p = text; p && *p; ++p) {
            if (*p != '_') {
                label += *p;
            }
        }
        const std::string name = action ? action : "";
        g_free(text);
        g_free(action);

        if (name.starts_with("win.") && !label.empty()) {
            const std::string bare = name.substr(4);
            // Recent files are notes, not commands
            if (bare != "open-file-at" && bare != "remove-file-at" &&
                g_action_group_has_action(group, bare.c_str()) &&
                g_action_group_get_action_enabled(group, bare.c_str())) {
                xoj::util::GVariantSPtr target(g_menu_model_get_item_attribute_value(menu, i, "target", nullptr),
                                               xoj::util::adopt);
                all.push_back({Item::COMMAND, label, prefix, {}, bare, std::move(target)});
            }
        }
        for (const char* link: {G_MENU_LINK_SUBMENU, G_MENU_LINK_SECTION}) {
            xoj::util::GObjectSPtr<GMenuModel> sub(g_menu_model_get_item_link(menu, i, link), xoj::util::adopt);
            if (sub) {
                collectCommands(sub.get(), label.empty() ? prefix : prefix.empty() ? label : prefix + " › " + label);
            }
        }
    }
}

void QuickSwitcher::update() {
    const std::string query = StringUtils::trim(gtk_entry_get_text(GTK_ENTRY(entry)));
    shown.clear();
    bool exact = false;
    for (const auto& item: all) {
        const int s = score(query, item.label);
        if (s >= 0 || query.empty()) {
            shown.push_back(item);
            shown.back().score = query.empty() ? 0 : s;
        }
        exact |= item.kind == Item::NOTE && item.label == query;
    }
    if (mode == SEARCH && !query.empty()) {
        searchTexts(query);
    }
    std::stable_sort(shown.begin(), shown.end(), [](const Item& a, const Item& b) { return a.score > b.score; });
    if (shown.size() > MAX_SHOWN) {
        shown.resize(MAX_SHOWN);
    }
    if (mode == NOTES && !query.empty() && !exact && !NotesFolder::cleanName(query).empty()) {
        shown.push_back({Item::CREATE, NotesFolder::cleanName(query), _("Create this note"), {}, "", {}});
    }

    gtk_container_foreach(
            GTK_CONTAINER(list), +[](GtkWidget* w, gpointer) { gtk_widget_destroy(w); }, nullptr);
    for (const auto& item: shown) {
        GtkWidget* row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        const char* icon = "xopp-command";
        if (item.kind == Item::CREATE) {
            icon = "xopp-note-new";
        } else if (item.kind != Item::COMMAND) {
            icon = NotesFolder::isNote(item.path) ? "xopp-notes-note" :
                   NotesFolder::isText(item.path) ? "xopp-notes-text" :
                                                    "xopp-notes-pdf";
        }
        gtk_box_pack_start(GTK_BOX(row), gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_MENU), false, false, 0);
        GtkWidget* label = gtk_label_new(item.label.c_str());
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_box_pack_start(GTK_BOX(row), label, false, true, 0);
        GtkWidget* detail = gtk_label_new(item.detail.c_str());
        gtk_label_set_ellipsize(GTK_LABEL(detail), PANGO_ELLIPSIZE_START);
        gtk_style_context_add_class(gtk_widget_get_style_context(detail), "dim-label");
        gtk_box_pack_end(GTK_BOX(row), detail, false, true, 0);
        gtk_list_box_insert(GTK_LIST_BOX(list), row, -1);
    }
    gtk_widget_show_all(list);
    gtk_widget_set_visible(scroll, !shown.empty());
    if (auto* first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0)) {
        gtk_list_box_select_row(GTK_LIST_BOX(list), first);
    }
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)), 0);
}

void QuickSwitcher::move(int delta) {
    auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
    const int next = (row ? gtk_list_box_row_get_index(row) : -1) + delta;
    if (next < 0 || next >= static_cast<int>(shown.size())) {
        return;
    }
    row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), next);
    gtk_list_box_select_row(GTK_LIST_BOX(list), row);
    int y = 0;
    gtk_widget_translate_coordinates(GTK_WIDGET(row), list, 0, 0, nullptr, &y);
    gtk_adjustment_clamp_page(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)), y,
                              y + gtk_widget_get_allocated_height(GTK_WIDGET(row)));
}

void QuickSwitcher::run(size_t index, bool newTab) {
    if (index >= shown.size()) {
        return;
    }
    const Item item = shown[index];
    newTab |= inNewTab;
    hide();
    switch (item.kind) {
        case Item::NOTE:
            workspace->open(item.path, newTab);
            break;
        case Item::LINE:
            workspace->openAt(item.path, item.line, newTab);
            break;
        case Item::CREATE:
            workspace->newText(workspace->getFolder().getPath(), item.label, newTab);
            break;
        case Item::COMMAND:
            g_action_group_activate_action(G_ACTION_GROUP(win->getWindow()), item.action.c_str(), item.target.get());
            break;
    }
}
