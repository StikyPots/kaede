#include "Workspace.h"

#include <algorithm>
#include <set>
#include <shared_mutex>

#include <gdk/gdkkeysyms.h>

#include "control/Control.h"
#include "control/settings/Settings.h"
#include "control/xojfile/LoadHandler.h"
#include "gui/MainWindow.h"
#include "gui/XournalView.h"
#include "gui/sidebar/Sidebar.h"
#include "model/Document.h"
#include "model/XojPage.h"
#include "undo/UndoRedoHandler.h"
#include "util/PathUtil.h"
#include "util/StringUtils.h"
#include "util/XojMsgBox.h"
#include "util/i18n.h"
#include "view/DocumentView.h"
#include "view/overlays/StrokeToolView.h"

#include "QuickSwitcher.h"

namespace {
constexpr auto SESSION = "notesSession";
constexpr size_t MAX_HISTORY = 100;

std::string u8(const fs::path& p) { return std::string(char_cast(p.u8string())); }

/// Actions that make sense whatever is shown. All the others are about the drawing.
bool isGeneral(const std::string& action) {
    static const std::set<std::string> general{
            "show-sidebar", "fullscreen",         "show-menubar", "open",  "new-file", "annotate-pdf",
            "preferences",  "clear-recent-files", "open-file-at", "about", "help",     "remove-file-at"};
    return action.starts_with("k-") || general.count(action);
}
}  // namespace

Workspace::Workspace(MainWindow* win, GtkBox* parent, GtkWidget* canvas, GtkOverlay* overlay):
        win(win), folder(win->getControl()->getSettings()) {
    editor = std::make_unique<MarkdownEditor>(
            &folder,
            MarkdownEditor::Callbacks{
                    [this](const std::string& link, bool newTab) { openLink(link, newTab); },
                    [this](const fs::path& to) { rename(editor->getPath(), to); },
                    [this]() {
                        if (textOpen) {
                            updateHeader();
                        }
                    },
                    [this](const std::string& m) { XojMsgBox::showErrorToUser(this->win->getControl()->getGtkWindow(), m); },
                    [this](const fs::path& note, int w, int h, auto& out) { return preview(note, w, h, out); }});

    tabBar = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_widget_set_name(tabBar, "tabBar");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(tabBar), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
    tabBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_add(GTK_CONTAINER(tabBar), tabBox);

    stack = gtk_stack_new();
    // The drawing asks for its own size: the stack must not follow it from one to the other
    gtk_stack_set_homogeneous(GTK_STACK(stack), true);
    gtk_stack_add_named(GTK_STACK(stack), canvas, "drawing");
    gtk_stack_add_named(GTK_STACK(stack), editor->getWidget(), "text");
    gtk_box_pack_start(parent, tabBar, false, false, 0);
    gtk_box_pack_start(parent, stack, true, true, 0);
    gtk_widget_show(stack);
    gtk_widget_show(tabBox);

    switcher = std::make_unique<QuickSwitcher>(win, this, overlay);
    addActions();
}

Workspace::~Workspace() = default;

fs::path Workspace::current() const {
    if (textOpen) {
        return editor->getPath();
    }
    auto* doc = win->getControl()->getDocument();
    std::shared_lock lock(*doc);
    return doc->getFilepath().empty() ? doc->getPdfFilepath() : doc->getFilepath();
}

bool Workspace::flush() { return !textOpen || editor->save(); }

// ================================================================ opening

void Workspace::open(const fs::path& path, bool newTab) {
    win->getControl()->whenReady([this, path, newTab]() { openNow(path, newTab); });
}

void Workspace::openNow(const fs::path& path, bool newTab) {
    if (path.empty() || path == current()) {
        return;
    }
    if (!flush()) {
        return;
    }
    nextInNewTab = newTab;
    auto* control = win->getControl();
    if (NotesFolder::isText(path)) {
        // The drawing underneath stays loaded, but nothing of it may be lost
        control->saveBeforeLeaving([this, path]() { showText(path); });
        return;
    }
    control->openDrawing(path, [this]() {
        // It was still there, under the text
        showDrawing();
        drawingUpdated();
    });
}

void Workspace::openAt(const fs::path& path, int line, bool newTab) {
    open(path, newTab);
    afterOpening(path, [this, line]() { editor->scrollToLine(line); });
}

void Workspace::focusContent() {
    textOpen ? editor->focus() : gtk_widget_grab_focus(win->getXournal()->getWidget());
}

void Workspace::afterOpening(const fs::path& path, std::function<void()> then) {
    if (textOpen && editor->getPath() == path) {
        then();
    } else {
        waiting = {path, std::move(then)};  // a drawing is being saved first
    }
}

void Workspace::showText(const fs::path& path) {
    const bool wasOpen = textOpen;
    if (wasOpen && !editor->close()) {
        return;
    }
    if (!editor->open(path)) {
        if (wasOpen) {
            showDrawing();
            drawingUpdated();
        }
        return;
    }
    if (!textOpen) {
        textOpen = true;
        setDrawingActions(false);
        hiddenToolbars.clear();
        for (const auto& w: win->getToolbarWidgets()) {
            if (gtk_widget_get_visible(w.get())) {
                gtk_widget_hide(w.get());
                hiddenToolbars.push_back(w.get());
            }
        }
        gtk_stack_set_visible_child_name(GTK_STACK(stack), "text");
        win->getControl()->getSidebar()->setNotesOnly(true);
    }
    arrived(path);
    editor->focus();
    if (auto then = std::exchange(waiting, {}); then.second && then.first == path) {
        then.second();
    }
}

void Workspace::showDrawing() {
    if (!textOpen) {
        return;
    }
    editor->close();
    textOpen = false;
    setDrawingActions(true);
    for (auto* w: hiddenToolbars) {
        gtk_widget_show(w);
    }
    hiddenToolbars.clear();
    gtk_stack_set_visible_child_name(GTK_STACK(stack), "drawing");
    win->getControl()->getSidebar()->setNotesOnly(false);
    gtk_widget_grab_focus(win->getXournal()->getWidget());
    settled = false;
}

void Workspace::setDrawingActions(bool enabled) {
    auto* map = G_ACTION_MAP(win->getWindow());
    if (enabled) {
        for (const auto& [name, was]: actionsBefore) {
            g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(map, name.c_str())), was);
        }
        actionsBefore.clear();
        return;
    }
    gchar** names = g_action_group_list_actions(G_ACTION_GROUP(map));
    for (gchar** n = names; *n; ++n) {
        auto* action = g_action_map_lookup_action(map, *n);
        if (!isGeneral(*n) && G_IS_SIMPLE_ACTION(action)) {
            actionsBefore[*n] = g_action_get_enabled(action);
            g_simple_action_set_enabled(G_SIMPLE_ACTION(action), false);
        }
    }
    g_strfreev(names);
}

void Workspace::drawingReplaced() { showDrawing(); }

void Workspace::drawingUpdated() {
    if (textOpen) {
        return;
    }
    const auto path = current();
    if (path != shown || !settled) {
        arrived(path);
    }
    updateHeader();
}

void Workspace::newText(const fs::path& where, const std::string& name, bool newTab) {
    std::error_code err;
    std::string error;
    fs::create_directories(where, err);
    const auto path = NotesFolder::freePath(where, name, ".md");
    if (!NotesFolder::writeText(path, "", error)) {
        XojMsgBox::showErrorToUser(win->getControl()->getGtkWindow(), error);
        return;
    }
    open(path, newTab);
    afterOpening(path, [this, name]() {
        if (name.empty()) {
            editor->editTitle();
        }
    });
}

void Workspace::newDrawing(const fs::path& path, bool newTab) {
    if (!flush()) {
        return;
    }
    win->getControl()->whenReady([this, path, newTab]() {
        nextInNewTab = newTab;
        win->getControl()->newNote(path);
    });
}

void Workspace::openLink(const std::string& link, bool newTab) {
    const auto target = markdown::splitTarget(link);
    if (target.file.empty()) {
        editor->scrollToHeading(target.heading);
        return;
    }
    auto path = folder.resolve(target.file);
    if (path.empty()) {
        path = folder.resolve(target.file, true);
        if (!path.empty() && !NotesFolder::isNote(path) && !Util::hasPdfFileExt(path)) {
            // A picture or another file: not ours to show
            gchar* uri = g_filename_to_uri(path.c_str(), nullptr, nullptr);
            gtk_show_uri_on_window(win->getControl()->getGtkWindow(), uri, GDK_CURRENT_TIME, nullptr);
            g_free(uri);
            return;
        }
    }
    if (path.empty()) {
        // "Folder/Note" makes the folder too, but never leaves the notes folder
        fs::path where = folder.getPath();
        const fs::path wanted(target.file);
        for (const auto& part: wanted.parent_path()) {
            const auto clean = NotesFolder::cleanName(u8(part));
            if (!clean.empty()) {
                where /= fs::path(clean);
            }
        }
        auto name = u8(wanted.filename());
        if (name.ends_with(".md")) {
            name.resize(name.size() - 3);
        }
        newText(where, name, newTab);
        return;
    }
    open(path, newTab);
    if (!target.heading.empty()) {
        afterOpening(path, [this, heading = target.heading]() { editor->scrollToHeading(heading); });
    }
}

// ================================================================ files that move

void Workspace::rename(fs::path from, fs::path to) {
    std::error_code err;
    if (from.empty() || fs::exists(to, err)) {
        return;
    }
    if (textOpen && editor->getPath() == from) {
        if (!editor->save()) {
            return;
        }
        fs::rename(from, to, err);
        if (err) {
            XojMsgBox::showErrorToUser(win->getControl()->getGtkWindow(), err.message());
            return;
        }
        editor->setPath(to);
        shown = to;
    } else {
        win->getControl()->renameNote(from, to);
    }
    for (auto* list: {&tabs, &history, &closed}) {
        std::replace(list->begin(), list->end(), from, to);
    }
    updateTabs();
    updateHeader();
    saveSession();
    updateLinks(from, to);
}

void Workspace::updateLinks(const fs::path& from, const fs::path& to) {
    const std::string oldName = u8(from.stem());
    const std::string newName = u8(to.stem());
    if (oldName == newName) {
        return;
    }
    // Links that no longer lead anywhere, and used to lead here
    const auto pointsHere = [&](const std::string& target) {
        const auto file = markdown::splitTarget(target).file;
        const auto name = fs::path(file).filename();
        return (u8(name) == oldName || name == from.filename()) && folder.resolve(file).empty();
    };
    std::vector<std::pair<fs::path, std::string>> changes;
    std::map<std::string, bool> known;
    for (const auto& e: folder.listTexts()) {
        std::string text;
        if (!NotesFolder::readText(e.path, text) || text.find("[[") == std::string::npos) {
            continue;
        }
        auto links = markdown::findLinks(text);
        bool changed = false;
        // From the end, so that the places before stay right
        for (auto it = links.rbegin(); it != links.rend(); ++it) {
            const auto [at, fresh] = known.try_emplace(it->target, false);
            if (fresh) {
                at->second = pointsHere(it->target);
            }
            if (!at->second) {
                continue;
            }
            const auto file = markdown::splitTarget(it->target).file;
            const auto place = it->target.find(file);
            const auto base = file.rfind(oldName);
            text.replace(it->start + place + base, oldName.size(), newName);
            changed = true;
        }
        if (changed) {
            changes.emplace_back(e.path, std::move(text));
        }
    }
    if (changes.empty()) {
        return;
    }
    const auto question = changes.size() == 1 ?
                                  FS(_F("Update the links to \"{1}\" in one note?") % oldName) :
                                  FS(_F("Update the links to \"{1}\" in {2} notes?") % oldName % changes.size());
    XojMsgBox::askQuestion(win->getControl()->getGtkWindow(), question,
                           FS(_F("They will point to \"{1}\".") % newName), {{_("Update"), 1}, {_("Leave them"), 2}},
                           [this, changes = std::move(changes)](int answer) {
                               if (answer != 1) {
                                   return;
                               }
                               for (const auto& [path, text]: changes) {
                                   std::string error;
                                   if ((!textOpen || editor->getPath() != path || editor->save()) &&
                                       !NotesFolder::writeText(path, text, error)) {
                                       XojMsgBox::showErrorToUser(win->getControl()->getGtkWindow(), error);
                                       return;
                                   }
                               }
                               editor->refresh();
                           });
}

void Workspace::forget(fs::path path) {
    const auto it = std::find(tabs.begin(), tabs.end(), path);
    if (it != tabs.end()) {
        closeTab(static_cast<size_t>(it - tabs.begin()));
    }
    std::erase(closed, path);
    std::erase(history, path);
    position = std::min(position, history.empty() ? 0 : history.size() - 1);
}

void Workspace::filesChanged() {
    if (textOpen) {
        editor->refresh();
    }
}

void Workspace::insertDrawing() {
    if (!textOpen || !editor->save()) {
        return;
    }
    const auto text = editor->getPath();
    const auto path = NotesFolder::freePath(text.parent_path(), u8(text.stem()) + " drawing");
    editor->insert("![[" + u8(path.filename()) + "]]\n");
    if (editor->save()) {
        newDrawing(path, true);
    }
}

bool Workspace::preview(const fs::path& note, int width, int height, xoj::util::GObjectSPtr<GdkPixbuf>& out) {
    LoadHandler loader;
    std::unique_ptr<Document> doc;
    try {
        doc = loader.loadDocument(note);
    } catch (const std::exception& e) {
        g_warning("No preview of %s: %s", note.c_str(), e.what());
    }
    if (!doc || doc->getPageCount() == 0) {
        return false;
    }
    auto page = doc->getPage(0);
    const double scale = width / page->getWidth();
    const int h = std::min(height, static_cast<int>(page->getHeight() * scale));
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, h);
    cairo_t* cr = cairo_create(surface);
    // Round corners, like the rest
    const double r = 10;
    cairo_arc(cr, width - r, r, r, -G_PI / 2, 0);
    cairo_arc(cr, width - r, h - r, r, 0, G_PI / 2);
    cairo_arc(cr, r, h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, r, r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
    cairo_clip(cr);
    cairo_scale(cr, scale, scale);
    DocumentView().drawPage(page, cr, true);
    cairo_destroy(cr);
    out.reset(gdk_pixbuf_get_from_surface(surface, 0, 0, width, h), xoj::util::adopt);
    cairo_surface_destroy(surface);
    return bool(out);
}

// ================================================================ tabs and history

void Workspace::arrived(const fs::path& path) {
    shown = path;
    settled = true;
    const bool newTab = std::exchange(nextInNewTab, false);
    if (!path.empty()) {
        const auto it = std::find(tabs.begin(), tabs.end(), path);
        if (it != tabs.end()) {
            active = static_cast<size_t>(it - tabs.begin());
        } else if (tabs.empty() || newTab || active >= tabs.size()) {
            active = tabs.empty() ? 0 : std::min(active + 1, tabs.size());
            tabs.insert(tabs.begin() + static_cast<long>(active), path);
        } else {
            tabs[active] = path;
        }
        if (!travelling && (history.empty() || history[position] != path)) {
            if (!history.empty()) {
                history.resize(position + 1);
            }
            history.push_back(path);
            if (history.size() > MAX_HISTORY) {
                history.erase(history.begin());
            }
            position = history.size() - 1;
        }
    } else {
        active = tabs.size();  // a drawing without a file has no tab yet
    }
    travelling = false;
    updateTabs();
    updateHeader();
    saveSession();
    win->getControl()->getSidebar()->selectNote();
}

void Workspace::go(int delta) {
    const long target = static_cast<long>(position) + delta;
    if (history.empty() || target < 0 || target >= static_cast<long>(history.size())) {
        return;
    }
    std::error_code err;
    const auto path = history[static_cast<size_t>(target)];
    if (!fs::exists(path, err)) {
        return;
    }
    position = static_cast<size_t>(target);
    travelling = true;
    open(path);
}

void Workspace::selectTab(size_t index) {
    if (index < tabs.size()) {
        open(fs::path(tabs[index]));
    }
}

void Workspace::closeTab(size_t index) {
    if (index >= tabs.size()) {
        return;
    }
    if (index == active && !flush()) {
        return;
    }
    closed.push_back(tabs[index]);
    tabs.erase(tabs.begin() + static_cast<long>(index));
    if (index != active) {
        if (index < active) {
            --active;
        }
        updateTabs();
        saveSession();
        return;
    }
    if (!tabs.empty()) {
        active = std::min(index, tabs.size() - 1);
        open(fs::path(tabs[active]));
        updateTabs();
        return;
    }
    updateTabs();
    saveSession();
    // Nothing left: a blank page, which only becomes a file if it is saved
    win->getControl()->saveBeforeLeaving([this]() { win->getControl()->newFile(); });
}

void Workspace::reopenTab() {
    std::error_code err;
    while (!closed.empty()) {
        const auto path = closed.back();
        closed.pop_back();
        if (fs::exists(path, err)) {
            open(path, true);
            return;
        }
    }
}

void Workspace::updateTabs() {
    gtk_container_foreach(
            GTK_CONTAINER(tabBox), +[](GtkWidget* w, gpointer) { gtk_widget_destroy(w); }, nullptr);
    for (size_t i = 0; i < tabs.size(); ++i) {
        GtkWidget* tab = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        auto* style = gtk_widget_get_style_context(tab);
        gtk_style_context_add_class(style, "tab");
        if (i == active) {
            gtk_style_context_add_class(style, "active");
        }
        GtkWidget* name = gtk_button_new_with_label(u8(tabs[i].stem()).c_str());
        GtkWidget* label = gtk_bin_get_child(GTK_BIN(name));
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 22);
        gtk_button_set_relief(GTK_BUTTON(name), GTK_RELIEF_NONE);
        GtkWidget* close = gtk_button_new_from_icon_name("window-close-symbolic", GTK_ICON_SIZE_MENU);
        gtk_button_set_relief(GTK_BUTTON(close), GTK_RELIEF_NONE);
        for (GtkWidget* b: {name, close}) {
            gtk_widget_set_can_focus(b, false);
            g_object_set_data(G_OBJECT(b), "index", GSIZE_TO_POINTER(i));
            gtk_box_pack_start(GTK_BOX(tab), b, false, false, 0);
        }
        // Later: both rebuild the tabs, and with them the button being pressed
        const auto later = [this](GtkWidget* button, GSourceFunc what) {
            g_object_set_data(G_OBJECT(button), "workspace", this);
            auto clicked = +[](GtkWidget* b, gpointer f) {
                auto* ws = static_cast<Workspace*>(g_object_get_data(G_OBJECT(b), "workspace"));
                const size_t index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(b), "index"));
                g_idle_add(reinterpret_cast<GSourceFunc>(f), new std::pair<Workspace*, size_t>(ws, index));
            };
            g_signal_connect(button, "clicked", G_CALLBACK(clicked), reinterpret_cast<gpointer>(what));
        };
        later(name, +[](gpointer p) -> gboolean {
            std::unique_ptr<std::pair<Workspace*, size_t>> d(static_cast<std::pair<Workspace*, size_t>*>(p));
            d->first->selectTab(d->second);
            return G_SOURCE_REMOVE;
        });
        later(close, +[](gpointer p) -> gboolean {
            std::unique_ptr<std::pair<Workspace*, size_t>> d(static_cast<std::pair<Workspace*, size_t>*>(p));
            d->first->closeTab(d->second);
            return G_SOURCE_REMOVE;
        });
        gtk_box_pack_start(GTK_BOX(tabBox), tab, false, false, 0);
    }
    gtk_widget_show_all(tabBox);
    gtk_widget_set_visible(tabBar, tabs.size() > 1);
}

void Workspace::updateHeader() {
    const auto path = current();
    auto* undo = win->getControl()->getUndoRedoHandler();
    const bool modified = textOpen ? editor->isModified() : undo->isChanged() && !path.empty();
    win->setHeaderTitle(path.empty() ? _("New note") : u8(path.stem()),
                        path.empty() ? _("Not saved yet") : u8(path.parent_path().filename()), modified);
    if (textOpen) {
        gtk_window_set_title(win->getControl()->getGtkWindow(), (u8(path.filename()) + " - Kaede").c_str());
    }
    const auto enable = [this](const char* name, bool on) {
        g_simple_action_set_enabled(
                G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(win->getWindow()), name)), on);
    };
    enable("k-undo", textOpen ? editor->canUndo() : undo->canUndo());
    enable("k-redo", textOpen ? editor->canRedo() : undo->canRedo());
    enable("k-toggle-reading", textOpen);
    enable("k-insert-drawing", textOpen);
    enable("k-rename", textOpen);
    enable("k-backlinks", !path.empty());
    enable("k-back", position > 0);
    enable("k-forward", position + 1 < history.size());
}

void Workspace::saveSession() {
    if (!restored) {
        return;
    }
    auto* settings = win->getControl()->getSettings();
    auto& e = settings->getCustomElement(SESSION);
    int count = 0;
    e.getInt("count", count);
    for (int i = static_cast<int>(tabs.size()); i < count; ++i) {
        e.setString("tab" + std::to_string(i), "");
    }
    for (size_t i = 0; i < tabs.size(); ++i) {
        e.setString("tab" + std::to_string(i), u8(tabs[i]));
    }
    e.setInt("count", static_cast<int>(tabs.size()));
    e.setInt("active", static_cast<int>(active));
    settings->customSettingsChanged();
}

void Workspace::restore(const fs::path& asked) {
    restored = true;
    auto& e = win->getControl()->getSettings()->getCustomElement(SESSION);
    int count = 0;
    int last = 0;
    e.getInt("count", count);
    e.getInt("active", last);
    std::vector<fs::path> found;
    fs::path wanted = asked;
    std::error_code err;
    for (int i = 0; i < std::min(count, 50); ++i) {
        std::string path;
        if (e.getString("tab" + std::to_string(i), path) && !path.empty() && fs::is_regular_file(path, err)) {
            found.emplace_back(path);
            if (i == last && asked.empty()) {
                wanted = path;
            }
        }
    }
    tabs = std::move(found);
    active = tabs.size();
    if (wanted.empty() && !tabs.empty()) {
        wanted = tabs.front();
    }
    settled = false;
    if (!wanted.empty() && wanted != current()) {
        open(wanted);
    } else {
        drawingUpdated();
    }
}

// ================================================================ actions

void Workspace::addActions() {
    const auto add = [this](const char* name, std::function<void()> run) {
        GSimpleAction* action = g_simple_action_new(name, nullptr);
        g_signal_connect_data(
                action, "activate",
                G_CALLBACK(+[](GSimpleAction*, GVariant*, gpointer d) { (*static_cast<std::function<void()>*>(d))(); }),
                new std::function<void()>(std::move(run)),
                +[](gpointer d, GClosure*) { delete static_cast<std::function<void()>*>(d); }, GConnectFlags(0));
        g_action_map_add_action(G_ACTION_MAP(win->getWindow()), G_ACTION(action));
        g_object_unref(action);
    };
    const auto drawing = [this](const char* action) {
        g_action_group_activate_action(G_ACTION_GROUP(win->getWindow()), action, nullptr);
    };
    add("k-undo", [this, drawing]() { textOpen ? editor->undo() : drawing("undo"); });
    add("k-redo", [this, drawing]() { textOpen ? editor->redo() : drawing("redo"); });
    add("k-save", [this, drawing]() { textOpen ? void(editor->save()) : drawing("save"); });
    add("k-find", [this, drawing]() { textOpen ? editor->showFind(false) : drawing("search"); });
    add("k-open-note", [this]() { switcher->toggle(QuickSwitcher::NOTES); });
    add("k-commands", [this]() { switcher->toggle(QuickSwitcher::COMMANDS); });
    add("k-search-all", [this]() { switcher->toggle(QuickSwitcher::SEARCH); });
    add("k-backlinks", [this]() { switcher->toggle(QuickSwitcher::BACKLINKS); });
    add("k-new-text", [this]() { newText(folder.getPath()); });
    add("k-new-drawing", [this]() { newDrawing(NotesFolder::freePath(folder.getPath(), "")); });
    add("k-insert-drawing", [this]() { insertDrawing(); });
    add("k-toggle-reading", [this]() { editor->toggleReading(); });
    add("k-rename", [this]() { editor->editTitle(); });
    add("k-new-tab", [this]() { switcher->toggle(QuickSwitcher::NOTES, true); });
    add("k-close-tab", [this]() { closeTab(active); });
    add("k-reopen-tab", [this]() { reopenTab(); });
    add("k-next-tab", [this]() { selectTab(tabs.empty() ? 0 : (active + 1) % tabs.size()); });
    add("k-previous-tab",
        [this]() { selectTab(tabs.empty() ? 0 : (std::min(active, tabs.size()) + tabs.size() - 1) % tabs.size()); });
    auto& ink = win->getControl()->getSettings()->getCustomElement("ink");
    ink.getBool("ahead", xoj::view::StrokeToolView::predictionEnabled);
    add("k-ink-ahead", [this]() {
        bool& on = xoj::view::StrokeToolView::predictionEnabled;
        on = !on;
        win->getControl()->getSettings()->getCustomElement("ink").setBool("ahead", on);
        win->getControl()->getSettings()->customSettingsChanged();
    });
    add("k-back", [this]() { go(-1); });
    add("k-forward", [this]() { go(1); });
}

bool Workspace::onKey(GdkEventKey* e) {
    const auto mods = static_cast<GdkModifierType>(e->state & gtk_accelerator_get_default_mod_mask());
    const bool ctrl = mods & GDK_CONTROL_MASK;
    const bool shift = mods & GDK_SHIFT_MASK;
    const bool alt = mods & GDK_MOD1_MASK;
    const guint key = gdk_keyval_to_lower(e->keyval);
    const auto run = [this](const char* action) {
        g_action_group_activate_action(G_ACTION_GROUP(win->getWindow()), action, nullptr);
        return true;
    };

    if (ctrl && !alt) {
        // The digits of the top row, whatever they print: on a French keyboard "1" needs Shift
        if (!shift && e->hardware_keycode >= 10 && e->hardware_keycode <= 18) {
            const size_t n = e->hardware_keycode - 10u;
            selectTab(n == 8 && !tabs.empty() ? tabs.size() - 1 : n);
            return true;
        }
        switch (key) {
            case GDK_KEY_o:
                if (!shift) {
                    return run("k-open-note");
                }
                break;
            case GDK_KEY_p:
                if (!shift) {
                    return run("k-commands");
                }
                break;
            case GDK_KEY_n:
                return run(shift ? "k-new-drawing" : "k-new-text");
            case GDK_KEY_f:
                if (shift) {
                    return run("k-search-all");
                }
                break;
            case GDK_KEY_t:
                return run(shift ? "k-reopen-tab" : "k-new-tab");
            case GDK_KEY_w:
                if (!shift) {
                    return run("k-close-tab");
                }
                break;
            case GDK_KEY_Tab:
            case GDK_KEY_ISO_Left_Tab:
                return run(shift ? "k-previous-tab" : "k-next-tab");
            case GDK_KEY_Page_Up:
            case GDK_KEY_Page_Down:
                if (textOpen && !shift) {
                    return run(key == GDK_KEY_Page_Up ? "k-previous-tab" : "k-next-tab");
                }
                break;
            case GDK_KEY_comma:
                return run("preferences");
            default:
                break;
        }
    }
    if (alt && !shift && (key == GDK_KEY_Left || key == GDK_KEY_Right)) {
        const char* own = key == GDK_KEY_Left ? "navigate-back" : "navigate-forward";
        // In a drawing, Alt+arrow first goes back to where a link was followed from
        if (ctrl || textOpen || !g_action_group_get_action_enabled(G_ACTION_GROUP(win->getWindow()), own)) {
            return run(key == GDK_KEY_Left ? "k-back" : "k-forward");
        }
    }
    if (!textOpen) {
        return false;
    }
    if (ctrl && !alt) {
        switch (key) {
            case GDK_KEY_s:
                if (!shift) {
                    return run("k-save");
                }
                break;
            case GDK_KEY_z:
                shift ? editor->redo() : editor->undo();
                return true;
            case GDK_KEY_y:
                editor->redo();
                return true;
            default:
                break;
        }
    }
    return editor->onKey(e);
}
