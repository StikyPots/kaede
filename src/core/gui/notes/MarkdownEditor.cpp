#include "MarkdownEditor.h"

#include <algorithm>
#include <cmath>
#include <set>

#include <gdk/gdkkeysyms.h>
#include <gtksourceview/gtksource.h>

#include "util/StringUtils.h"
#include "util/i18n.h"

#include "Formula.h"
#include "QuickSwitcher.h"

using markdown::Kind;
using markdown::Span;
using markdown::State;

namespace {
constexpr int MAX_TEXT_WIDTH = 720;
constexpr int SAVE_DELAY = 1000;
constexpr size_t MAX_COMPLETIONS = 8;

std::string u8(const fs::path& p) { return std::string(char_cast(p.u8string())); }

GtkTextIter lineIndex(GtkTextBuffer* b, int line, size_t byte) {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(b, &it, line);
    // gtk_text_iter_set_line_index() stops the program when it is past the end
    if (static_cast<int>(byte) >= gtk_text_iter_get_bytes_in_line(&it)) {
        if (!gtk_text_iter_ends_line(&it)) {
            gtk_text_iter_forward_to_line_end(&it);
        }
    } else {
        gtk_text_iter_set_line_index(&it, static_cast<int>(byte));
    }
    return it;
}

GdkRGBA colour(GtkWidget* w, const char* name, const char* fallback) {
    GdkRGBA c;
    if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(w), name, &c)) {
        gdk_rgba_parse(&c, fallback);
    }
    return c;
}

GtkWidget* smallButton(const char* icon, const char* tooltip, GCallback clicked, gpointer data) {
    GtkWidget* b = gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_BUTTON);
    gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(b, tooltip);
    g_signal_connect_swapped(b, "clicked", clicked, data);
    return b;
}

const char* tagName(const Span& s) {
    static const char* headings[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
    switch (s.kind) {
        case Kind::HEADING:
            return headings[std::clamp(s.value, 1, 6) - 1];
        case Kind::BOLD:
            return "bold";
        case Kind::ITALIC:
            return "italic";
        case Kind::STRIKE:
            return "strike";
        case Kind::HIGHLIGHT:
            return "highlight";
        case Kind::CODE:
            return "code";
        case Kind::CODE_BLOCK:
            return "codeblock";
        case Kind::MATH:
            return "math";
        case Kind::QUOTE:
            return "quote";
        case Kind::BULLET:
        case Kind::NUMBER:
            return "list";
        case Kind::TASK:
            return "task";
        case Kind::DONE:
            return "done";
        case Kind::LINK:
        case Kind::WEB_LINK:
        case Kind::EMBED:
            return "link";
        case Kind::TAG:
            return "tag";
        default:
            return "dim";
    }
}
}  // namespace

MarkdownEditor::MarkdownEditor(NotesFolder* folder, Callbacks callbacks): folder(folder), call(std::move(callbacks)) {
    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_name(box, "textNote");

    // ---- find and replace
    findBar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_name(findBar, "findBar");
    GtkWidget* findRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    findEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(findEntry), _("Find in this note"));
    findCount = gtk_label_new("");
    gtk_style_context_add_class(gtk_widget_get_style_context(findCount), "dim-label");
    gtk_box_pack_start(GTK_BOX(findRow), findEntry, true, true, 0);
    gtk_box_pack_start(GTK_BOX(findRow), findCount, false, false, 6);
    gtk_box_pack_start(GTK_BOX(findRow),
                       smallButton("go-up-symbolic", _("Previous"),
                                   G_CALLBACK(+[](MarkdownEditor* e) { e->find(false, false); }), this),
                       false, false, 0);
    gtk_box_pack_start(GTK_BOX(findRow),
                       smallButton("go-down-symbolic", _("Next"),
                                   G_CALLBACK(+[](MarkdownEditor* e) { e->find(true, false); }), this),
                       false, false, 0);
    gtk_box_pack_start(GTK_BOX(findRow),
                       smallButton("window-close-symbolic", _("Close"), G_CALLBACK(+[](MarkdownEditor* e) {
                                       gtk_widget_hide(e->findBar);
                                       e->focus();
                                   }),
                                   this),
                       false, false, 0);
    replaceRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    replaceEntry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(replaceEntry), _("Replace with"));
    GtkWidget* one = gtk_button_new_with_label(_("Replace"));
    GtkWidget* every = gtk_button_new_with_label(_("Replace all"));
    g_signal_connect_swapped(one, "clicked", G_CALLBACK(+[](MarkdownEditor* e) { e->replaceOne(); }), this);
    g_signal_connect_swapped(every, "clicked", G_CALLBACK(+[](MarkdownEditor* e) { e->replaceAll(); }), this);
    gtk_box_pack_start(GTK_BOX(replaceRow), replaceEntry, true, true, 0);
    gtk_box_pack_start(GTK_BOX(replaceRow), one, false, false, 0);
    gtk_box_pack_start(GTK_BOX(replaceRow), every, false, false, 0);
    gtk_box_pack_start(GTK_BOX(findBar), findRow, false, false, 0);
    gtk_box_pack_start(GTK_BOX(findBar), replaceRow, false, false, 0);
    g_signal_connect_swapped(findEntry, "changed", G_CALLBACK(+[](MarkdownEditor* e) { e->find(true, true); }), this);
    g_signal_connect_swapped(findEntry, "activate", G_CALLBACK(+[](MarkdownEditor* e) { e->find(true, false); }), this);
    g_signal_connect_swapped(replaceEntry, "activate", G_CALLBACK(+[](MarkdownEditor* e) { e->replaceOne(); }), this);
    gtk_box_pack_start(GTK_BOX(box), findBar, false, false, 0);

    // ---- title: the name of the file
    title = gtk_entry_new();
    gtk_widget_set_name(title, "noteTitle");
    gtk_entry_set_has_frame(GTK_ENTRY(title), false);
    g_signal_connect_swapped(title, "activate", G_CALLBACK(+[](MarkdownEditor* e) { e->focus(); }), this);
    g_signal_connect(title, "focus-out-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer d) -> gboolean {
                         static_cast<MarkdownEditor*>(d)->commitTitle();
                         return false;
                     }),
                     this);
    // The margins that centre the text must not keep the window from getting narrower: these views let them overflow
    // for the time it takes to compute smaller ones
    GtkWidget* titleRow = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(titleRow), GTK_POLICY_EXTERNAL, GTK_POLICY_NEVER);
    gtk_container_add(GTK_CONTAINER(titleRow), title);
    gtk_box_pack_start(GTK_BOX(box), titleRow, false, false, 0);

    // ---- text
    view = gtk_source_view_new();
    gtk_widget_set_name(view, "noteText");
    buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_source_buffer_set_highlight_matching_brackets(GTK_SOURCE_BUFFER(buffer), false);
    gtk_source_buffer_set_highlight_syntax(GTK_SOURCE_BUFFER(buffer), false);
    gtk_source_buffer_set_implicit_trailing_newline(GTK_SOURCE_BUFFER(buffer), false);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_pixels_above_lines(GTK_TEXT_VIEW(view), 4);
    gtk_text_view_set_pixels_below_lines(GTK_TEXT_VIEW(view), 4);
    gtk_text_view_set_pixels_inside_wrap(GTK_TEXT_VIEW(view), 5);
    gtk_text_view_set_top_margin(GTK_TEXT_VIEW(view), 6);
    gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(view), 200);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(view), true);
    scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_EXTERNAL, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(scroll), view);
    gtk_box_pack_start(GTK_BOX(box), scroll, true, true, 0);
    createTags();

    g_signal_connect_swapped(buffer, "changed", G_CALLBACK(+[](MarkdownEditor* e) {
                                 if (e->loading) {
                                     return;
                                 }
                                 e->modified = true;
                                 e->restyleSoon();
                                 if (e->saveSource) {
                                     g_source_remove(e->saveSource);
                                 }
                                 e->saveSource = g_timeout_add(
                                         SAVE_DELAY,
                                         +[](gpointer d) -> gboolean {
                                             auto* self = static_cast<MarkdownEditor*>(d);
                                             self->saveSource = 0;
                                             self->save();
                                             return G_SOURCE_REMOVE;
                                         },
                                         e);
                                 e->call.changed();
                             }),
                             this);
    for (const char* state: {"notify::can-undo", "notify::can-redo"}) {
        g_signal_connect_swapped(buffer, state, G_CALLBACK(+[](MarkdownEditor* e) { e->call.changed(); }), this);
    }
    g_signal_connect_swapped(buffer, "notify::cursor-position",
                             G_CALLBACK(+[](MarkdownEditor* e) { e->restyleSoon(); }), this);
    g_signal_connect_swapped(buffer, "notify::has-selection", G_CALLBACK(+[](MarkdownEditor* e) { e->restyleSoon(); }),
                             this);
    g_signal_connect_after(view, "draw", G_CALLBACK(+[](GtkWidget*, cairo_t* cr, gpointer d) -> gboolean {
                               static_cast<MarkdownEditor*>(d)->draw(cr);
                               return false;
                           }),
                           this);
    g_signal_connect(scroll, "size-allocate", G_CALLBACK(+[](GtkWidget*, GtkAllocation* a, gpointer d) {
                         static_cast<MarkdownEditor*>(d)->layoutMargins(a->width);
                     }),
                     this);
    g_signal_connect_swapped(view, "style-updated", G_CALLBACK(+[](MarkdownEditor* e) { e->updateColours(); }), this);

    // Links and boxes: the target is noted on press, because pressing moves the cursor and shows the signs
    GtkGesture* press = gtk_gesture_multi_press_new(view);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(press), GTK_PHASE_CAPTURE);
    g_signal_connect(press, "pressed", G_CALLBACK(+[](GtkGestureMultiPress* g, int, double x, double y, gpointer d) {
                         auto* self = static_cast<MarkdownEditor*>(d);
                         GdkModifierType mods{};
                         gtk_get_current_event_state(&mods);
                         const bool ctrl = mods & GDK_CONTROL_MASK;
                         int task = -1;
                         self->pressOnLink = false;
                         if (!self->linkAt(x, y, self->pressTarget, self->pressKind, task)) {
                             return;
                         }
                         if (task >= 0) {
                             gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
                             self->toggleTask(task);
                             return;
                         }
                         self->pressOnLink = true;
                         self->pressNewTab = ctrl;
                         gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
                     }),
                     this);
    g_signal_connect(press, "released", G_CALLBACK(+[](GtkGestureMultiPress*, int, double, double, gpointer d) {
                         auto* self = static_cast<MarkdownEditor*>(d);
                         if (std::exchange(self->pressOnLink, false)) {
                             // Once the click is over: following may take this very view off the screen
                             g_idle_add(+[](gpointer e) -> gboolean {
                                 auto* editor = static_cast<MarkdownEditor*>(e);
                                 editor->follow(std::string(editor->pressTarget), editor->pressKind, editor->pressNewTab);
                                 return G_SOURCE_REMOVE;
                             }, self);
                         }
                     }),
                     this);
    g_object_set_data_full(G_OBJECT(view), "press", press, g_object_unref);

    // ---- names after "[["
    completion = gtk_popover_new(view);
    gtk_popover_set_modal(GTK_POPOVER(completion), false);
    gtk_popover_set_position(GTK_POPOVER(completion), GTK_POS_BOTTOM);
    gtk_widget_set_name(completion, "completion");
    completionList = gtk_list_box_new();
    gtk_widget_set_can_focus(completionList, false);
    gtk_container_add(GTK_CONTAINER(completion), completionList);
    g_signal_connect(completionList, "row-activated", G_CALLBACK(+[](GtkListBox* l, GtkListBoxRow* r, gpointer d) {
                         gtk_list_box_select_row(l, r);
                         static_cast<MarkdownEditor*>(d)->complete();
                     }),
                     this);

    gtk_widget_show_all(box);
    gtk_widget_show_all(completionList);
    gtk_widget_hide(findBar);
}

MarkdownEditor::~MarkdownEditor() {
    if (restyleSource) {
        g_source_remove(restyleSource);
    }
    if (saveSource) {
        g_source_remove(saveSource);
    }
}

// ================================================================ the file

std::string MarkdownEditor::getText() const {
    GtkTextIter a;
    GtkTextIter b;
    gtk_text_buffer_get_bounds(buffer, &a, &b);
    gchar* t = gtk_text_buffer_get_text(buffer, &a, &b, true);
    std::string text = t;
    g_free(t);
    return text;
}

bool MarkdownEditor::loadFrom(const std::string& text) {
    loading = true;
    lines.clear();
    // Not undoable: undoing past the opening would empty the note
    gtk_source_buffer_begin_not_undoable_action(GTK_SOURCE_BUFFER(buffer));
    gtk_text_buffer_set_text(buffer, text.data(), static_cast<int>(text.size()));
    gtk_source_buffer_end_not_undoable_action(GTK_SOURCE_BUFFER(buffer));
    loading = false;
    saved = text;
    modified = false;
    GtkTextIter start;
    gtk_text_buffer_get_start_iter(buffer, &start);
    gtk_text_buffer_place_cursor(buffer, &start);
    restyle();
    return true;
}

bool MarkdownEditor::open(const fs::path& newPath) {
    std::string text;
    if (!NotesFolder::readText(newPath, text)) {
        call.error(FS(_F("This note can't be read as text:\n{1}") % u8(newPath)));
        return false;
    }
    path = newPath;
    pictures.clear();
    hideCompletion();
    gtk_widget_hide(findBar);
    gtk_entry_set_text(GTK_ENTRY(title), u8(path.stem()).c_str());
    loadFrom(text);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroll)), 0);
    call.changed();
    return true;
}

bool MarkdownEditor::save() {
    if (saveSource) {
        g_source_remove(saveSource);
        saveSource = 0;
    }
    if (path.empty() || !modified) {
        return true;
    }
    const std::string text = getText();
    if (text == saved) {
        modified = false;
        call.changed();
        return true;
    }
    // Obsidian, or a sync, may have written the file since. Then both versions are kept.
    std::string onDisk;
    std::error_code err;
    std::string error;
    if (fs::exists(path, err) && NotesFolder::readText(path, onDisk) && onDisk != saved && onDisk != text) {
        const auto copy = NotesFolder::freePath(path.parent_path(), u8(path.stem()) + " (conflict)", ".md");
        if (!NotesFolder::writeText(copy, text, error)) {
            call.error(error);
            return false;
        }
        loadFrom(onDisk);
        call.changed();
        call.error(FS(_F("Another program changed this note at the same time.\nYour version is in \"{1}\".") %
                      u8(copy.filename())));
        return true;
    }
    if (!NotesFolder::writeText(path, text, error)) {
        call.error(error);
        return false;
    }
    saved = text;
    modified = false;
    call.changed();
    return true;
}

bool MarkdownEditor::close() {
    if (path.empty()) {
        return true;
    }
    commitTitle();
    if (!save()) {
        return false;
    }
    hideCompletion();
    path.clear();
    loadFrom("");
    return true;
}

void MarkdownEditor::setPath(const fs::path& newPath) {
    path = newPath;
    gtk_entry_set_text(GTK_ENTRY(title), u8(path.stem()).c_str());
}

void MarkdownEditor::refresh() {
    if (path.empty()) {
        return;
    }
    std::string text;
    if (!modified && NotesFolder::readText(path, text) && text != saved) {
        GtkTextIter it;
        gtk_text_buffer_get_iter_at_mark(buffer, &it, gtk_text_buffer_get_insert(buffer));
        const int line = gtk_text_iter_get_line(&it);
        const int column = gtk_text_iter_get_line_offset(&it);
        loadFrom(text);
        gtk_text_buffer_get_iter_at_line(buffer, &it, std::min(line, gtk_text_buffer_get_line_count(buffer) - 1));
        for (int i = 0; i < column && !gtk_text_iter_ends_line(&it); ++i) {
            gtk_text_iter_forward_char(&it);
        }
        gtk_text_buffer_place_cursor(buffer, &it);
    }
    pictures.clear();
    lines.clear();
    restyleSoon();
}

void MarkdownEditor::commitTitle() {
    if (path.empty()) {
        return;
    }
    gtk_editable_select_region(GTK_EDITABLE(title), 0, 0);
    const auto name = NotesFolder::cleanName(gtk_entry_get_text(GTK_ENTRY(title)));
    const auto old = u8(path.stem());
    if (name.empty() || name == old) {
        gtk_entry_set_text(GTK_ENTRY(title), old.c_str());
        return;
    }
    const auto target = path.parent_path() / fs::path(name + ".md");
    std::error_code err;
    if (fs::exists(target, err)) {
        gtk_entry_set_text(GTK_ENTRY(title), old.c_str());
        call.error(_("Another note already has this name."));
        return;
    }
    if (save()) {
        call.rename(target);
    }
}

// ================================================================ looks

void MarkdownEditor::createTags() {
    const auto tag = [this](const char* name, auto... properties) {
        tags[name] = gtk_text_buffer_create_tag(buffer, name, properties..., nullptr);
    };
    tag("h1", "scale", 1.75, "weight", 700, "pixels-above-lines", 16, "pixels-below-lines", 6);
    tag("h2", "scale", 1.45, "weight", 700, "pixels-above-lines", 14, "pixels-below-lines", 5);
    tag("h3", "scale", 1.25, "weight", 600, "pixels-above-lines", 10);
    tag("h4", "scale", 1.12, "weight", 600, "pixels-above-lines", 8);
    tag("h5", "scale", 1.0, "weight", 600);
    tag("h6", "scale", 0.92, "weight", 600);
    tag("quote", "style", PANGO_STYLE_ITALIC);
    tag("done", "strikethrough", TRUE);
    tag("list", "weight", 600);
    tag("task", "family", "monospace");  // "[ ]" and "[x]" as wide as each other
    tag("bold", "weight", 700);
    tag("italic", "style", PANGO_STYLE_ITALIC);
    tag("strike", "strikethrough", TRUE);
    tag("highlight");
    tag("math", "family", "monospace", "scale", 0.95);
    tag("codeblock", "family", "monospace", "scale", 0.92, "pixels-above-lines", 1, "pixels-below-lines", 1);
    tag("code", "family", "monospace", "scale", 0.92);
    tag("tag");
    tag("link");
    tag("dim");
    tag("painted");  // replaced by a drawing: see draw()
    tag("found");
    // Not "invisible": GTK 3 then loses count of the bytes of a line, and stops the program when the mouse selects there
    tag("hidden", "size-points", 0.1);
    tag("flat", "pixels-above-lines", 0, "pixels-below-lines", 0);  // the lines of a drawn formula
    updateColours();
}

void MarkdownEditor::updateColours() {
    if (tags.empty()) {
        return;
    }
    const auto text = colour(view, "k_text", "#f3e7dc");
    const auto dim = colour(view, "k_dim", "#a89387");
    const auto accent = colour(view, "k_accent", "#f28c4b");
    const auto raised = colour(view, "k_raised", "#33231d");
    auto soft = accent;
    soft.alpha = 0.28;
    auto clear = text;
    clear.alpha = 0;
    const auto set = [this](const char* name, const char* property, const GdkRGBA& c) {
        g_object_set(tags[name], property, &c, nullptr);
    };
    set("quote", "foreground-rgba", dim);
    set("done", "foreground-rgba", dim);
    set("list", "foreground-rgba", accent);
    set("task", "foreground-rgba", accent);
    set("highlight", "background-rgba", soft);
    set("math", "foreground-rgba", accent);
    set("codeblock", "paragraph-background-rgba", raised);
    set("code", "background-rgba", raised);
    set("tag", "foreground-rgba", accent);
    set("link", "foreground-rgba", accent);
    set("dim", "foreground-rgba", dim);
    set("painted", "foreground-rgba", clear);
    set("hidden", "foreground-rgba", clear);
    set("found", "background-rgba", soft);
}

void MarkdownEditor::layoutMargins(int width) {
    const int side = std::max(24, (width - MAX_TEXT_WIDTH) / 2);
    const int newWidth = std::max(100, width - 2 * side);
    if (newWidth != textWidth) {
        textWidth = newWidth;
        // Pictures and formulas fit the text
        pictures.clear();
        lines.clear();
        restyleSoon();
    }
    if (gtk_text_view_get_left_margin(GTK_TEXT_VIEW(view)) == side) {
        return;
    }
    gtk_text_view_set_left_margin(GTK_TEXT_VIEW(view), side);
    gtk_text_view_set_right_margin(GTK_TEXT_VIEW(view), side);
    // Not during the allocation this comes from
    g_object_set_data(G_OBJECT(title), "side", GINT_TO_POINTER(side));
    g_idle_add(+[](gpointer w) -> gboolean {
        const int s = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "side"));
        gtk_widget_set_margin_start(GTK_WIDGET(w), s);
        gtk_widget_set_margin_end(GTK_WIDGET(w), s);
        g_object_unref(w);
        return G_SOURCE_REMOVE;
    }, g_object_ref(title));
}

std::string MarkdownEditor::lineText(int n) const {
    GtkTextIter a;
    gtk_text_buffer_get_iter_at_line(buffer, &a, n);
    GtkTextIter b = a;
    if (!gtk_text_iter_ends_line(&b)) {
        gtk_text_iter_forward_to_line_end(&b);
    }
    gchar* t = gtk_text_buffer_get_text(buffer, &a, &b, true);
    std::string s = t;
    g_free(t);
    return s;
}

void MarkdownEditor::cursorLines(int& first, int& last) const {
    GtkTextIter a;
    GtkTextIter b;
    gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
    first = gtk_text_iter_get_line(&a);
    last = gtk_text_iter_get_line(&b);
}

void MarkdownEditor::restyleSoon() {
    if (!restyleSource) {
        restyleSource = g_idle_add_full(
                G_PRIORITY_HIGH_IDLE,
                +[](gpointer d) -> gboolean {
                    auto* self = static_cast<MarkdownEditor*>(d);
                    self->restyleSource = 0;
                    self->restyle();
                    self->updateCompletion();
                    return G_SOURCE_REMOVE;
                },
                this, nullptr);
    }
}

void MarkdownEditor::restyle() {
    int first = 0;
    int last = 0;
    cursorLines(first, last);
    std::vector<Line> now;
    now.reserve(lines.size() + 1);
    State state = State::START;
    const std::string text = getText();
    size_t begin = 0;
    for (int n = 0; n < gtk_text_buffer_get_line_count(buffer); ++n) {
        const size_t end = std::min(text.find('\n', begin), text.size());
        Line line{text.substr(begin, end - begin), state, !reading && n >= first && n <= last};
        if (line.text.ends_with('\r')) {
            line.text.pop_back();
        }
        markdown::parseLine(line.text, state);
        now.push_back(std::move(line));
        begin = std::min(end + 1, text.size());
    }
    markFormulas(now);
    // Only what changed: the same lines at the top and at the bottom keep their looks
    size_t top = 0;
    while (top < now.size() && top < lines.size() && now[top] == lines[top]) {
        ++top;
    }
    size_t bottom = 0;
    while (bottom < now.size() - top && bottom < lines.size() - top &&
           now[now.size() - 1 - bottom] == lines[lines.size() - 1 - bottom]) {
        ++bottom;
    }
    lines = std::move(now);
    for (size_t n = top; n < lines.size() - bottom; ++n) {
        restyleLine(static_cast<int>(n), lines[n]);
    }
    gtk_widget_queue_draw(view);
}

void MarkdownEditor::markFormulas(std::vector<Line>& now) const {
    for (size_t first = 0; first < now.size(); ++first) {
        State state = now[first].before;
        if (state == State::MATH_BLOCK) {
            continue;
        }
        const auto spans = markdown::parseLine(now[first].text, state);
        size_t last = first;
        std::string text = now[first].text;
        bool active = now[first].active;
        if (state == State::MATH_BLOCK) {
            // Down to the line that closes it
            while (++last < now.size()) {
                text += "\n" + now[last].text;
                active |= now[last].active;
                if (last + 1 == now.size() ? now[last].text.find("$$") != std::string::npos :
                                             now[last + 1].before != State::MATH_BLOCK) {
                    break;
                }
            }
            if (last == now.size()) {
                return;  // never closed: still being written
            }
        } else if (spans.size() != 1 || spans[0].kind != Kind::MATH ||
                   StringUtils::trim(text).size() != spans[0].end - spans[0].start) {
            continue;  // a formula among words is placed in its line
        }
        bool display = false;
        const auto formula = markdown::formulaOf(text, display);
        if (!display || formula.empty() || !Formula::get(formula, textSize({}), true)) {
            continue;
        }
        for (size_t n = first; n <= last; ++n) {
            now[n].active = active;
            now[n].inFormula = !active;
        }
        now[active ? last : first].formula = formula;
        first = last;
    }
}

double MarkdownEditor::textSize(const std::vector<Span>& spans) const {
    auto* context = gtk_widget_get_pango_context(view);
    const auto* font = pango_context_get_font_description(context);
    double size = pango_font_description_get_size(font) / static_cast<double>(PANGO_SCALE);
    if (!pango_font_description_get_size_is_absolute(font)) {
        const double dpi = pango_cairo_context_get_resolution(context);
        size *= (dpi > 0 ? dpi : 96) / 72;
    }
    static constexpr double headings[] = {1.75, 1.45, 1.25, 1.12, 1.0, 0.92};  // as in createTags()
    for (const auto& s: spans) {
        if (s.kind == Kind::HEADING) {
            size *= headings[std::clamp(s.value, 1, 6) - 1];
        }
    }
    return size * 1.15;  // the letters of LaTeX are small for their size
}

GtkTextTag* MarkdownEditor::roomTag(const std::string& name, const char* property, int value) {
    GtkTextTag*& tag = tags[name + std::to_string(value)];
    if (!tag) {
        tag = gtk_text_buffer_create_tag(buffer, nullptr, property, value, nullptr);
    }
    return tag;
}

/// A formula wider than the text is drawn smaller
static std::shared_ptr<const Formula> fitted(const std::string& tex, double size, bool display, double width) {
    auto f = Formula::get(tex, size, display);
    if (f && f->getWidth() > width) {
        f = Formula::get(tex, std::max(4.0, size * width / f->getWidth() * 0.98), display);
    }
    return f;
}

bool MarkdownEditor::placeFormula(int n, const std::string& text, const Span& s, double size) {
    bool display = false;
    const auto tex = markdown::formulaOf(std::string_view(text).substr(s.start, s.end - s.start), display);
    const auto f = tex.empty() ? nullptr : fitted(tex, size, display, textWidth);
    if (!f) {
        return false;
    }
    // The text becomes too small to see. Its first letter takes the width of the drawing, as space after it, and the
    // dollars on both sides, moved up and down, take its height.
    const size_t dollars = display ? 2 : 1;
    const auto apply = [&](size_t from, size_t to, GtkTextTag* tag) {
        auto a = lineIndex(buffer, n, from);
        auto b = lineIndex(buffer, n, to);
        gtk_text_buffer_apply_tag(buffer, tag, &a, &b);
    };
    const size_t letter = s.start + dollars;
    const size_t next =
            letter + static_cast<size_t>(g_utf8_next_char(text.c_str() + letter) - (text.c_str() + letter));
    apply(s.start, s.end, tags["hidden"]);
    apply(letter, next, roomTag("wide", "letter-spacing", static_cast<int>(std::ceil(f->getWidth() + 2) * PANGO_SCALE)));
    apply(s.start, letter, roomTag("up", "rise", static_cast<int>(std::ceil(f->getAscent()) * PANGO_SCALE)));
    apply(s.end - dollars, s.end, roomTag("down", "rise", -static_cast<int>(std::ceil(f->getDescent()) * PANGO_SCALE)));
    return true;
}

void MarkdownEditor::drawFormula(cairo_t* cr, int n, const std::string& text, const Span& s, double size) {
    bool display = false;
    const auto tex = markdown::formulaOf(std::string_view(text).substr(s.start, s.end - s.start), display);
    const auto f = tex.empty() ? nullptr : fitted(tex, size, display, textWidth);
    if (!f) {
        return;
    }
    auto at = lineIndex(buffer, n, s.start + (display ? 2 : 1));
    GdkRectangle r;
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(view), &at, &r);
    int x = 0;
    int y = 0;
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &x, &y);
    const auto c = colour(view, "k_text", "#f3e7dc");
    // The letter is so small that its box is the line the text sits on. A box with a height is the whole line.
    const double line = r.height <= 4 ? y + r.height : y + std::ceil(f->getAscent());
    f->draw(cr, x + 1, line, c.red, c.green, c.blue);
}

void MarkdownEditor::restyleLine(int n, const Line& line) {
    GtkTextIter a;
    gtk_text_buffer_get_iter_at_line(buffer, &a, n);
    GtkTextIter b = a;
    gtk_text_iter_forward_line(&b);
    if (gtk_text_iter_equal(&a, &b)) {
        gtk_text_buffer_get_end_iter(buffer, &b);
    }
    gtk_text_buffer_remove_all_tags(buffer, &a, &b);

    State state = line.before;
    int pictureHeight = 0;
    if (!line.formula.empty()) {
        if (const auto f = fitted(line.formula, textSize({}), true, textWidth)) {
            pictureHeight = static_cast<int>(std::ceil(f->getAscent() + f->getDescent())) + 24;
        }
    }
    if (line.inFormula) {
        gtk_text_buffer_apply_tag(buffer, tags["hidden"], &a, &b);
        gtk_text_buffer_apply_tag(buffer, tags["flat"], &a, &b);
        if (pictureHeight > 0) {
            gtk_text_buffer_apply_tag(buffer, roomTag("room", "pixels-below-lines", pictureHeight), &a, &b);
        }
        return;
    }
    bool anythingShown = false;
    const auto spans = markdown::parseLine(line.text, state);
    size_t hiddenBytes = 0;
    for (const auto& s: spans) {
        const bool block = s.kind == Kind::HEADING || s.kind == Kind::QUOTE || s.kind == Kind::CODE_BLOCK;
        const bool painted = !line.active && (s.kind == Kind::BULLET || s.kind == Kind::TASK || s.kind == Kind::RULE);
        const char* name = painted ? "painted" : tagName(s);
        if (s.kind == Kind::MARKER && !line.active) {
            name = "hidden";
            hiddenBytes += s.end - s.start;
        }
        if (s.kind == Kind::EMBED) {
            int width = 0;
            try {
                width = std::stoi(line.text.substr(s.start, s.end - s.start));
            } catch (const std::exception&) {}
            const auto& p = picture(s.target, width);
            if (p.image) {
                pictureHeight += gdk_pixbuf_get_height(p.image.get()) + 14;
                // The picture says it all
                name = line.active ? name : "painted";
            }
        }
        if (s.kind == Kind::MATH && !line.active && line.before != State::MATH_BLOCK &&
            placeFormula(n, line.text, s, textSize(spans))) {
            continue;
        }
        auto from = lineIndex(buffer, n, s.start);
        auto to = lineIndex(buffer, n, s.end);
        if (block) {
            to = b;  // with the end of the line, so that spacing and background take the whole of it
        }
        gtk_text_buffer_apply_tag(buffer, tags[name], &from, &to);
        if (painted && s.kind == Kind::TASK) {
            gtk_text_buffer_apply_tag(buffer, tags["task"], &from, &to);
        }
    }
    anythingShown = hiddenBytes < line.text.size();
    if (!anythingShown && hiddenBytes > 0) {
        // Nothing else on the line: it would be too thin to click on
        gtk_text_buffer_remove_tag(buffer, tags["hidden"], &a, &b);
        gtk_text_buffer_apply_tag(buffer, tags["dim"], &a, &b);
    }
    if (pictureHeight > 0) {
        // Room under the line, where draw() puts the pictures
        gtk_text_buffer_apply_tag(buffer, roomTag("room", "pixels-below-lines", pictureHeight), &a, &b);
    }
}

const MarkdownEditor::Picture& MarkdownEditor::picture(const std::string& target, int width) {
    width = std::clamp(width > 0 ? width : textWidth, 20, std::max(20, std::min(textWidth, MAX_TEXT_WIDTH)));
    const std::string key = target + "|" + std::to_string(width);
    if (auto it = pictures.find(key); it != pictures.end()) {
        return it->second;
    }
    Picture p;
    const auto link = markdown::splitTarget(target);
    std::string name = link.file;
    if (name.find("://") == std::string::npos && !name.empty()) {
        if (gchar* plain = g_uri_unescape_string(name.c_str(), nullptr)) {
            name = plain;
            g_free(plain);
        }
        std::error_code err;
        const auto beside = (path.parent_path() / fs::path(name)).lexically_normal();
        p.path = fs::is_regular_file(beside, err) ? beside : folder->resolve(name, true);
    }
    if (!p.path.empty()) {
        if (NotesFolder::isNote(p.path)) {
            call.preview(p.path, width, 420, p.image);
        } else if (!NotesFolder::isText(p.path) && p.path.extension() != ".pdf") {
            int w = 0;
            int h = 0;
            if (gdk_pixbuf_get_file_info(p.path.c_str(), &w, &h) && w > 0 && h > 0) {
                const double scale = std::min({1.0, width / static_cast<double>(w), 600.0 / h});
                p.image.reset(gdk_pixbuf_new_from_file_at_size(p.path.c_str(), std::max(1, static_cast<int>(w * scale)),
                                                               std::max(1, static_cast<int>(h * scale)), nullptr),
                              xoj::util::adopt);
            }
        }
    }
    return pictures[key] = std::move(p);
}

void MarkdownEditor::draw(cairo_t* cr) {
    auto* tv = GTK_TEXT_VIEW(view);
    GdkRectangle visible;
    gtk_text_view_get_visible_rect(tv, &visible);
    GtkTextIter it;
    int top = 0;
    gtk_text_view_get_line_at_y(tv, &it, visible.y, &top);
    const auto accent = colour(view, "k_accent", "#f28c4b");
    const auto onAccent = colour(view, "k_on_accent", "#24150f");
    const auto border = colour(view, "k_border", "#3d2a23");
    const auto dim = colour(view, "k_dim", "#a89387");
    const int left = gtk_text_view_get_left_margin(tv);

    for (int n = gtk_text_iter_get_line(&it); n < static_cast<int>(lines.size()); ++n) {
        gtk_text_buffer_get_iter_at_line(buffer, &it, n);
        int y = 0;
        int height = 0;
        gtk_text_view_get_line_yrange(tv, &it, &y, &height);
        if (y > visible.y + visible.height) {
            break;
        }
        const auto& line = lines[static_cast<size_t>(n)];
        State state = line.before;
        const auto spans = markdown::parseLine(line.text, state);
        int x0 = 0;
        int y0 = 0;
        gtk_text_view_buffer_to_window_coords(tv, GTK_TEXT_WINDOW_WIDGET, 0, y, &x0, &y0);

        int pictureTop = 0;
        if (!line.formula.empty()) {
            if (const auto f = fitted(line.formula, textSize({}), true, textWidth)) {
                const double space = f->getAscent() + f->getDescent() + 24;
                const double middle = line.inFormula ? y0 + space / 2 : y0 + height - space / 2;
                const auto c = colour(view, "k_text", "#f3e7dc");
                f->draw(cr, x0 + left + (textWidth - f->getWidth()) / 2,
                        middle + (f->getAscent() - f->getDescent()) / 2, c.red, c.green, c.blue);
            }
        }
        if (line.inFormula) {
            continue;
        }
        for (const auto& s: spans) {
            if (s.kind == Kind::MATH && !line.active && line.before != State::MATH_BLOCK) {
                drawFormula(cr, n, line.text, s, textSize(spans));
            }
            if (s.kind == Kind::QUOTE) {
                gdk_cairo_set_source_rgba(cr, &accent);
                cairo_rectangle(cr, x0 + left - 12, y0, 3, height);
                cairo_fill(cr);
            }
            if (s.kind == Kind::EMBED) {
                int width = 0;
                try {
                    width = std::stoi(line.text.substr(s.start, s.end - s.start));
                } catch (const std::exception&) {}
                const auto& p = picture(s.target, width);
                if (p.image) {
                    if (!pictureTop) {
                        auto end = lineIndex(buffer, n, line.text.size());
                        GdkRectangle r;
                        gtk_text_view_get_iter_location(tv, &end, &r);
                        int wx = 0;
                        gtk_text_view_buffer_to_window_coords(tv, GTK_TEXT_WINDOW_WIDGET, 0, r.y + r.height, &wx,
                                                              &pictureTop);
                        pictureTop += 6;
                    }
                    const int w = gdk_pixbuf_get_width(p.image.get());
                    const int h = gdk_pixbuf_get_height(p.image.get());
                    gdk_cairo_set_source_pixbuf(cr, p.image.get(), x0 + left, pictureTop);
                    cairo_rectangle(cr, x0 + left, pictureTop, w, h);
                    cairo_fill(cr);
                    pictureTop += h + 14;
                }
            }
            if (line.active || (s.kind != Kind::BULLET && s.kind != Kind::TASK && s.kind != Kind::RULE)) {
                continue;
            }
            auto at = lineIndex(buffer, n, s.start);
            auto to = lineIndex(buffer, n, s.end);
            GdkRectangle r;
            GdkRectangle e;
            gtk_text_view_get_iter_location(tv, &at, &r);
            gtk_text_view_get_iter_location(tv, &to, &e);
            int wx = 0;
            int wy = 0;
            gtk_text_view_buffer_to_window_coords(tv, GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &wx, &wy);
            const double middle = wy + r.height / 2.0;
            if (s.kind == Kind::RULE) {
                gdk_cairo_set_source_rgba(cr, &border);
                cairo_rectangle(cr, x0 + left, std::floor(middle), textWidth, 2);
                cairo_fill(cr);
            } else if (s.kind == Kind::BULLET) {
                // A task has its box instead
                const bool task = std::any_of(spans.begin(), spans.end(), [](auto& o) { return o.kind == Kind::TASK; });
                if (!task) {
                    gdk_cairo_set_source_rgba(cr, &accent);
                    cairo_arc(cr, wx + 4, middle, 2.6, 0, 2 * M_PI);
                    cairo_fill(cr);
                }
            } else {
                const double size = 15;
                const double bx = wx + std::max(0.0, (e.x - r.x - size) / 2);
                const double by = std::floor(middle - size / 2) + 0.5;
                const double rd = 4.5;
                cairo_new_sub_path(cr);
                cairo_arc(cr, bx + size - rd, by + rd, rd, -M_PI / 2, 0);
                cairo_arc(cr, bx + size - rd, by + size - rd, rd, 0, M_PI / 2);
                cairo_arc(cr, bx + rd, by + size - rd, rd, M_PI / 2, M_PI);
                cairo_arc(cr, bx + rd, by + rd, rd, M_PI, 3 * M_PI / 2);
                cairo_close_path(cr);
                if (s.value) {
                    gdk_cairo_set_source_rgba(cr, &accent);
                    cairo_fill(cr);
                    gdk_cairo_set_source_rgba(cr, &onAccent);
                    cairo_set_line_width(cr, 2);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
                    cairo_move_to(cr, bx + 4, by + 7.8);
                    cairo_line_to(cr, bx + 6.7, by + 10.5);
                    cairo_line_to(cr, bx + 11.2, by + 5);
                    cairo_stroke(cr);
                } else {
                    gdk_cairo_set_source_rgba(cr, &dim);
                    cairo_set_line_width(cr, 1.5);
                    cairo_stroke(cr);
                }
            }
        }
    }
}

// ================================================================ links

bool MarkdownEditor::linkAt(double x, double y, std::string& target, Kind& kind, int& taskLine) {
    auto* tv = GTK_TEXT_VIEW(view);
    int bx = 0;
    int by = 0;
    gtk_text_view_window_to_buffer_coords(tv, GTK_TEXT_WINDOW_WIDGET, static_cast<int>(x), static_cast<int>(y), &bx,
                                          &by);
    GtkTextIter it;
    int top = 0;
    gtk_text_view_get_line_at_y(tv, &it, by, &top);
    const int n = gtk_text_iter_get_line(&it);
    int ly = 0;
    int lh = 0;
    gtk_text_view_get_line_yrange(tv, &it, &ly, &lh);
    if (n >= static_cast<int>(lines.size()) || by > ly + lh) {
        return false;
    }
    const auto& line = lines[static_cast<size_t>(n)];
    State state = line.before;
    const auto spans = markdown::parseLine(line.text, state);

    auto end = lineIndex(buffer, n, line.text.size());
    GdkRectangle r;
    gtk_text_view_get_iter_location(tv, &end, &r);
    if (by > r.y + r.height + 4) {
        // Under the text: a picture
        for (const auto& s: spans) {
            if (s.kind == Kind::EMBED) {
                target = s.target;
                kind = s.kind;
                return true;
            }
        }
        return false;
    }
    GtkTextIter at;
    if (!gtk_text_view_get_iter_at_location(tv, &at, bx, by)) {
        // Boxes are a little wider than their text
        if (spans.empty()) {
            return false;
        }
    }
    const auto byte = static_cast<size_t>(gtk_text_iter_get_line_index(&at));
    GdkModifierType mods{};
    gtk_get_current_event_state(&mods);
    for (const auto& s: spans) {
        if (byte < s.start || byte >= s.end) {
            continue;
        }
        if (s.kind == Kind::TASK && !line.active) {
            taskLine = n;
            return true;
        }
        if ((s.kind == Kind::LINK || s.kind == Kind::WEB_LINK || s.kind == Kind::EMBED) &&
            (!line.active || (mods & GDK_CONTROL_MASK))) {
            target = s.target;
            kind = s.kind;
            return true;
        }
    }
    return false;
}

void MarkdownEditor::follow(const std::string& target, Kind kind, bool newTab) {
    if (kind == Kind::WEB_LINK || target.find("://") != std::string::npos) {
        if (target.starts_with("http://") || target.starts_with("https://") || target.starts_with("mailto:")) {
            GtkWidget* top = gtk_widget_get_toplevel(view);
            gtk_show_uri_on_window(GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : nullptr, target.c_str(), GDK_CURRENT_TIME,
                                   nullptr);
            return;
        }
        if (target.find("://") != std::string::npos) {
            return;
        }
        // [text](Other%20note.md) is a link to a note
        gchar* plain = g_uri_unescape_string(target.c_str(), nullptr);
        call.openLink(plain ? plain : target, newTab);
        g_free(plain);
        return;
    }
    call.openLink(target, newTab);
}

bool MarkdownEditor::followAtCursor(bool newTab) {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it, gtk_text_buffer_get_insert(buffer));
    const auto n = static_cast<size_t>(gtk_text_iter_get_line(&it));
    const auto byte = static_cast<size_t>(gtk_text_iter_get_line_index(&it));
    if (n >= lines.size()) {
        return false;
    }
    State state = lines[n].before;
    for (const auto& s: markdown::parseLine(lines[n].text, state)) {
        // The brackets count too
        if ((s.kind == Kind::LINK || s.kind == Kind::WEB_LINK || s.kind == Kind::EMBED) &&
            byte + s.target.size() + 3 >= s.start && byte <= s.end + 2) {
            const std::string target = s.target;
            follow(target, s.kind, newTab);
            return true;
        }
    }
    return false;
}

// ================================================================ names after "[["

void MarkdownEditor::updateCompletion() {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it, gtk_text_buffer_get_insert(buffer));
    const auto text = lineText(gtk_text_iter_get_line(&it))
                              .substr(0, static_cast<size_t>(gtk_text_iter_get_line_index(&it)));
    const auto open = text.rfind("[[");
    if (reading || !gtk_widget_is_focus(view) || gtk_text_buffer_get_has_selection(buffer) ||
        open == std::string::npos || text.find("]]", open) != std::string::npos ||
        text.find_first_of("|#", open) != std::string::npos) {
        hideCompletion();
        return;
    }
    const std::string query = text.substr(open + 2);
    std::vector<std::pair<int, std::string>> found;
    std::map<std::string, int> count;
    const auto notes = folder->listFlat();
    for (const auto& e: notes) {
        ++count[e.name];
    }
    for (const auto& e: notes) {
        const int score = query.empty() ? 0 : QuickSwitcher::score(query, e.name);
        if (e.path == path || score < 0) {
            continue;
        }
        std::string name = e.name;
        // Two notes with one name: with the folder, and the extension if that is not enough
        if (count[e.name] > 1) {
            name = u8(e.path.lexically_relative(folder->getPath()));
            if (NotesFolder::isText(e.path)) {
                name.resize(name.size() - 3);
            }
        }
        found.emplace_back(score, name);
    }
    std::stable_sort(found.begin(), found.end(), [](auto& a, auto& b) { return a.first > b.first; });
    if (found.empty()) {
        hideCompletion();
        return;
    }
    completionItems.clear();
    gtk_container_foreach(
            GTK_CONTAINER(completionList), +[](GtkWidget* w, gpointer) { gtk_widget_destroy(w); }, nullptr);
    for (size_t i = 0; i < found.size() && i < MAX_COMPLETIONS; ++i) {
        completionItems.push_back(found[i].second);
        GtkWidget* label = gtk_label_new(found[i].second.c_str());
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_label_set_width_chars(GTK_LABEL(label), 24);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 40);
        gtk_list_box_insert(GTK_LIST_BOX(completionList), label, -1);
    }
    gtk_widget_show_all(completionList);
    gtk_list_box_select_row(GTK_LIST_BOX(completionList),
                            gtk_list_box_get_row_at_index(GTK_LIST_BOX(completionList), 0));
    auto from = lineIndex(buffer, gtk_text_iter_get_line(&it), open);
    GdkRectangle r;
    gtk_text_view_get_iter_location(GTK_TEXT_VIEW(view), &from, &r);
    gtk_text_view_buffer_to_window_coords(GTK_TEXT_VIEW(view), GTK_TEXT_WINDOW_WIDGET, r.x, r.y, &r.x, &r.y);
    r.width = 1;
    gtk_popover_set_pointing_to(GTK_POPOVER(completion), &r);
    gtk_popover_popup(GTK_POPOVER(completion));
}

void MarkdownEditor::hideCompletion() {
    completionItems.clear();
    gtk_popover_popdown(GTK_POPOVER(completion));
}

void MarkdownEditor::complete() {
    auto* row = gtk_list_box_get_selected_row(GTK_LIST_BOX(completionList));
    const auto index = row ? static_cast<size_t>(gtk_list_box_row_get_index(row)) : completionItems.size();
    if (index >= completionItems.size()) {
        return;
    }
    const std::string name = completionItems[index];
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it, gtk_text_buffer_get_insert(buffer));
    const int line = gtk_text_iter_get_line(&it);
    const auto byte = static_cast<size_t>(gtk_text_iter_get_line_index(&it));
    const auto text = lineText(line);
    const auto open = text.rfind("[[", byte >= 2 ? byte - 2 : 0);
    if (open == std::string::npos) {
        return;
    }
    gtk_text_buffer_begin_user_action(buffer);
    auto from = lineIndex(buffer, line, open + 2);
    gtk_text_buffer_delete(buffer, &from, &it);
    gtk_text_buffer_insert(buffer, &it, name.c_str(), -1);
    if (text.substr(byte, 2) == "]]") {
        gtk_text_iter_forward_chars(&it, 2);
    } else {
        gtk_text_buffer_insert(buffer, &it, "]]", 2);
    }
    gtk_text_buffer_place_cursor(buffer, &it);
    gtk_text_buffer_end_user_action(buffer);
    hideCompletion();
}

// ================================================================ writing

void MarkdownEditor::wrap(const std::string& mark) {
    GtkTextIter a;
    GtkTextIter b;
    bool selected = gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
    if (!selected && gtk_text_iter_inside_word(&a) && !gtk_text_iter_starts_word(&a)) {
        gtk_text_iter_backward_word_start(&a);
        gtk_text_iter_forward_word_end(&b);
        selected = true;
    }
    const auto count = g_utf8_strlen(mark.c_str(), -1);
    // How many of the sign are just outside, on both sides
    const auto sign = static_cast<gunichar>(mark[0]);
    int left = 0;
    int right = 0;
    for (GtkTextIter i = a; gtk_text_iter_backward_char(&i) && gtk_text_iter_get_char(&i) == sign;) {
        ++left;
    }
    for (GtkTextIter i = b; gtk_text_iter_get_char(&i) == sign && ++right && gtk_text_iter_forward_char(&i);) {}
    const int around = std::min(left, right);
    {
        // "*" is italic, "**" bold, and "***" both
        const bool there = mark == "*" ? around % 2 == 1 : around >= count;
        GtkTextIter before = a;
        GtkTextIter after = b;
        gtk_text_iter_backward_chars(&before, static_cast<int>(count));
        gtk_text_iter_forward_chars(&after, static_cast<int>(count));
        if (there) {
            gtk_text_buffer_begin_user_action(buffer);
            GtkTextMark* start = gtk_text_buffer_create_mark(buffer, nullptr, &a, true);
            gtk_text_buffer_delete(buffer, &b, &after);
            gtk_text_buffer_get_iter_at_mark(buffer, &a, start);
            before = a;
            gtk_text_iter_backward_chars(&before, static_cast<int>(count));
            gtk_text_buffer_delete(buffer, &before, &a);
            gtk_text_buffer_delete_mark(buffer, start);
            gtk_text_buffer_end_user_action(buffer);
            return;
        }
    }
    gtk_text_buffer_begin_user_action(buffer);
    GtkTextMark* start = gtk_text_buffer_create_mark(buffer, nullptr, &a, true);
    GtkTextMark* end = gtk_text_buffer_create_mark(buffer, nullptr, &b, false);
    gtk_text_buffer_insert(buffer, &a, mark.c_str(), -1);
    gtk_text_buffer_get_iter_at_mark(buffer, &b, end);
    gtk_text_buffer_insert(buffer, &b, mark.c_str(), -1);
    gtk_text_buffer_get_iter_at_mark(buffer, &a, start);
    gtk_text_buffer_get_iter_at_mark(buffer, &b, end);
    gtk_text_iter_forward_chars(&a, static_cast<int>(count));
    gtk_text_iter_backward_chars(&b, static_cast<int>(count));
    if (selected) {
        gtk_text_buffer_select_range(buffer, &a, &b);
    } else {
        gtk_text_buffer_place_cursor(buffer, &a);
    }
    gtk_text_buffer_delete_mark(buffer, start);
    gtk_text_buffer_delete_mark(buffer, end);
    gtk_text_buffer_end_user_action(buffer);
}

void MarkdownEditor::toggleTask(int n) {
    const auto text = lineText(n);
    State state = State::TEXT;
    size_t bulletEnd = std::string::npos;
    gtk_text_buffer_begin_user_action(buffer);
    bool done = false;
    for (const auto& s: markdown::parseLine(text, state)) {
        if (s.kind == Kind::BULLET || s.kind == Kind::NUMBER) {
            bulletEnd = s.end;
        } else if (s.kind == Kind::TASK) {
            auto a = lineIndex(buffer, n, s.start + 1);
            auto b = lineIndex(buffer, n, s.start + 2);
            gtk_text_buffer_delete(buffer, &a, &b);
            gtk_text_buffer_insert(buffer, &a, s.value ? " " : "x", 1);
            done = true;
            break;
        }
    }
    if (!done) {
        const auto first = text.find_first_not_of(" \t");
        auto at = lineIndex(buffer, n, bulletEnd != std::string::npos ? bulletEnd + 1 :
                                       first == std::string::npos     ? text.size() :
                                                                        first);
        gtk_text_buffer_insert(buffer, &at, bulletEnd != std::string::npos ? "[ ] " : "- [ ] ", -1);
    }
    gtk_text_buffer_end_user_action(buffer);
}

void MarkdownEditor::indent(bool more) {
    int first = 0;
    int last = 0;
    cursorLines(first, last);
    gtk_text_buffer_begin_user_action(buffer);
    for (int n = first; n <= last; ++n) {
        const auto text = lineText(n);
        GtkTextIter a;
        gtk_text_buffer_get_iter_at_line(buffer, &a, n);
        if (more) {
            gtk_text_buffer_insert(buffer, &a, "\t", 1);
        } else {
            const size_t remove = text.starts_with('\t') ? 1 : std::min<size_t>(text.find_first_not_of(' '), 4);
            auto b = lineIndex(buffer, n, std::min(remove, text.size()));
            gtk_text_buffer_delete(buffer, &a, &b);
        }
    }
    gtk_text_buffer_end_user_action(buffer);
}

void MarkdownEditor::insertLink() {
    GtkTextIter a;
    GtkTextIter b;
    gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
    gchar* t = gtk_text_buffer_get_text(buffer, &a, &b, true);
    const std::string text = t;
    g_free(t);
    const bool url = text.starts_with("http://") || text.starts_with("https://");
    const std::string link = url ? "[](" + text + ")" : "[" + text + "]()";
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &a, &b);
    gtk_text_buffer_insert(buffer, &a, link.c_str(), -1);
    // In the part still empty
    gtk_text_iter_backward_chars(&a, static_cast<int>(url || text.empty() ? g_utf8_strlen(link.c_str(), -1) - 1 : 1));
    gtk_text_buffer_place_cursor(buffer, &a);
    gtk_text_buffer_end_user_action(buffer);
}

void MarkdownEditor::deleteParagraph() {
    int first = 0;
    int last = 0;
    cursorLines(first, last);
    GtkTextIter a;
    GtkTextIter b;
    gtk_text_buffer_get_iter_at_line(buffer, &a, first);
    gtk_text_buffer_get_iter_at_line(buffer, &b, last);
    if (!gtk_text_iter_forward_line(&b) && first > 0) {
        gtk_text_iter_backward_char(&a);
    }
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_delete(buffer, &a, &b);
    gtk_text_buffer_end_user_action(buffer);
}

bool MarkdownEditor::enter() {
    if (gtk_text_buffer_get_has_selection(buffer)) {
        return false;
    }
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_mark(buffer, &it, gtk_text_buffer_get_insert(buffer));
    const int n = gtk_text_iter_get_line(&it);
    if (static_cast<size_t>(n) < lines.size() && lines[static_cast<size_t>(n)].before != State::TEXT &&
        lines[static_cast<size_t>(n)].before != State::START) {
        return false;
    }
    bool empty = false;
    const auto text = lineText(n);
    const auto next = markdown::continuation(text, empty);
    // Before the marker, Enter just pushes the line down
    if (next.empty() || static_cast<size_t>(gtk_text_iter_get_line_index(&it)) < std::min(next.size(), text.size())) {
        return false;
    }
    gtk_text_buffer_begin_user_action(buffer);
    if (empty) {
        auto a = lineIndex(buffer, n, 0);
        auto b = lineIndex(buffer, n, text.size());
        gtk_text_buffer_delete(buffer, &a, &b);
    } else {
        gtk_text_buffer_insert(buffer, &it, ("\n" + next).c_str(), -1);
    }
    gtk_text_buffer_end_user_action(buffer);
    gtk_text_view_scroll_mark_onscreen(GTK_TEXT_VIEW(view), gtk_text_buffer_get_insert(buffer));
    return true;
}

bool MarkdownEditor::pair(gunichar c) {
    static const std::map<gunichar, const char*> closers{{'[', "]"}, {'(', ")"}, {'{', "}"}, {'"', "\""},
                                                         {'*', "*"}, {'_', "_"}, {'`', "`"}, {'=', "="},
                                                         {'~', "~"}, {'$', "$"}};
    GtkTextIter a;
    GtkTextIter b;
    const bool selected = gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
    const gunichar next = gtk_text_iter_get_char(&b);
    if (!selected && (c == ']' || c == ')' || c == '}') && next == c) {
        gtk_text_iter_forward_char(&b);  // over the one we put
        gtk_text_buffer_place_cursor(buffer, &b);
        return true;
    }
    const auto it = closers.find(c);
    if (it == closers.end()) {
        return false;
    }
    gchar open[8] = {};
    g_unichar_to_utf8(c, open);
    if (selected) {
        gtk_text_buffer_begin_user_action(buffer);
        GtkTextMark* end = gtk_text_buffer_create_mark(buffer, nullptr, &b, false);
        GtkTextMark* start = gtk_text_buffer_create_mark(buffer, nullptr, &a, false);
        gtk_text_buffer_insert(buffer, &a, open, -1);
        gtk_text_buffer_get_iter_at_mark(buffer, &b, end);
        GtkTextMark* inner = gtk_text_buffer_create_mark(buffer, nullptr, &b, true);
        gtk_text_buffer_insert(buffer, &b, it->second, -1);
        gtk_text_buffer_get_iter_at_mark(buffer, &a, start);
        gtk_text_buffer_get_iter_at_mark(buffer, &b, inner);
        gtk_text_buffer_select_range(buffer, &a, &b);
        for (auto* m: {end, start, inner}) {
            gtk_text_buffer_delete_mark(buffer, m);
        }
        gtk_text_buffer_end_user_action(buffer);
        return true;
    }
    // Without a selection, only brackets: * and _ are lists and names as often as emphasis
    if ((c == '[' || c == '(' || c == '{') && (next == 0 || g_unichar_isspace(next) || next == ']' || next == ')')) {
        gtk_text_buffer_begin_user_action(buffer);
        gtk_text_buffer_insert(buffer, &a, open, -1);
        gtk_text_buffer_insert(buffer, &a, it->second, -1);
        gtk_text_iter_backward_char(&a);
        gtk_text_buffer_place_cursor(buffer, &a);
        gtk_text_buffer_end_user_action(buffer);
        return true;
    }
    return false;
}

bool MarkdownEditor::onKey(GdkEventKey* e) {
    const auto mods = static_cast<GdkModifierType>(e->state & gtk_accelerator_get_default_mod_mask());
    const bool ctrl = mods & GDK_CONTROL_MASK;
    const bool shift = mods & GDK_SHIFT_MASK;
    const bool alt = mods & GDK_MOD1_MASK;
    const guint key = gdk_keyval_to_lower(e->keyval);
    const bool inText = gtk_widget_is_focus(view);

    if (key == GDK_KEY_Escape && gtk_widget_get_visible(findBar) && completionItems.empty()) {
        gtk_widget_hide(findBar);
        focus();
        return true;
    }
    if (key == GDK_KEY_F2) {
        editTitle();
        return true;
    }
    if (ctrl && !alt) {
        switch (key) {
            case GDK_KEY_e:
                if (!shift) {
                    toggleReading();
                    return true;
                }
                break;
            case GDK_KEY_f:
                if (!shift) {
                    showFind(false);
                    return true;
                }
                break;
            case GDK_KEY_h:
                showFind(true);
                return true;
            default:
                break;
        }
    }
    if (!inText || reading) {
        return false;
    }
    if (!completionItems.empty() && !ctrl && !alt) {
        auto* list = GTK_LIST_BOX(completionList);
        auto* row = gtk_list_box_get_selected_row(list);
        const int at = row ? gtk_list_box_row_get_index(row) : 0;
        switch (key) {
            case GDK_KEY_Down:
            case GDK_KEY_Up:
                if (auto* next = gtk_list_box_get_row_at_index(list, at + (key == GDK_KEY_Down ? 1 : -1))) {
                    gtk_list_box_select_row(list, next);
                }
                return true;
            case GDK_KEY_Return:
            case GDK_KEY_KP_Enter:
            case GDK_KEY_Tab:
                complete();
                return true;
            case GDK_KEY_Escape:
                hideCompletion();
                return true;
            default:
                break;
        }
    }
    const bool isEnter = key == GDK_KEY_Return || key == GDK_KEY_KP_Enter;
    if (isEnter && (ctrl || alt)) {
        return followAtCursor(ctrl);
    }
    if (ctrl && !alt) {
        int first = 0;
        int last = 0;
        cursorLines(first, last);
        switch (key) {
            case GDK_KEY_b:
                wrap("**");
                return true;
            case GDK_KEY_i:
                wrap("*");
                return true;
            case GDK_KEY_k:
                insertLink();
                return true;
            case GDK_KEY_slash:
                wrap("%%");
                return true;
            case GDK_KEY_l:
                if (!shift) {
                    for (int n = first; n <= last; ++n) {
                        toggleTask(n);
                    }
                    return true;
                }
                return false;
            case GDK_KEY_d:
                deleteParagraph();
                return true;
            case GDK_KEY_bracketright:
                indent(true);
                return true;
            case GDK_KEY_bracketleft:
                indent(false);
                return true;
            default:
                return false;
        }
    }
    if (alt) {
        return false;
    }
    if (isEnter && !shift) {
        return enter();
    }
    if (key == GDK_KEY_ISO_Left_Tab || (key == GDK_KEY_Tab && shift)) {
        indent(false);
        return true;
    }
    if (key == GDK_KEY_Tab) {
        int first = 0;
        int last = 0;
        cursorLines(first, last);
        bool empty = false;
        if (first != last || !markdown::continuation(lineText(first), empty).empty()) {
            indent(true);
            return true;
        }
        return false;
    }
    const gunichar c = gdk_keyval_to_unicode(e->keyval);
    return c && pair(c);
}

// ================================================================ around the text

bool MarkdownEditor::canUndo() const { return !path.empty() && gtk_source_buffer_can_undo(GTK_SOURCE_BUFFER(buffer)); }
bool MarkdownEditor::canRedo() const { return !path.empty() && gtk_source_buffer_can_redo(GTK_SOURCE_BUFFER(buffer)); }
void MarkdownEditor::undo() {
    if (canUndo() && !reading) {
        gtk_source_buffer_undo(GTK_SOURCE_BUFFER(buffer));
    }
}
void MarkdownEditor::redo() {
    if (canRedo() && !reading) {
        gtk_source_buffer_redo(GTK_SOURCE_BUFFER(buffer));
    }
}

void MarkdownEditor::toggleReading() {
    reading = !reading;
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), !reading);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), !reading);
    hideCompletion();
    restyle();
}

void MarkdownEditor::focus() {
    gtk_editable_select_region(GTK_EDITABLE(title), 0, 0);
    gtk_widget_grab_focus(view);
}

void MarkdownEditor::editTitle() {
    gtk_widget_grab_focus(title);
    gtk_editable_select_region(GTK_EDITABLE(title), 0, -1);
}

void MarkdownEditor::insert(const std::string& text) {
    if (reading) {
        toggleReading();
    }
    gtk_text_buffer_insert_at_cursor(buffer, text.c_str(), -1);
}

void MarkdownEditor::scrollToLine(int line) {
    GtkTextIter it;
    gtk_text_buffer_get_iter_at_line(buffer, &it, line);
    gtk_text_buffer_place_cursor(buffer, &it);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(view), gtk_text_buffer_get_insert(buffer), 0, true, 0, 0.2);
}

void MarkdownEditor::scrollToHeading(const std::string& heading) {
    for (size_t n = 0; n < lines.size(); ++n) {
        State state = lines[n].before;
        for (const auto& s: markdown::parseLine(lines[n].text, state)) {
            if (s.kind == Kind::HEADING &&
                StringUtils::trim(lines[n].text.substr(s.start + static_cast<size_t>(s.value))) == heading) {
                scrollToLine(static_cast<int>(n));
                return;
            }
        }
    }
}

void MarkdownEditor::showFind(bool replace) {
    GtkTextIter a;
    GtkTextIter b;
    gtk_widget_show(findBar);
    gtk_widget_set_visible(replaceRow, replace);
    if (gtk_text_buffer_get_selection_bounds(buffer, &a, &b) && gtk_text_iter_get_line(&a) == gtk_text_iter_get_line(&b)) {
        gchar* t = gtk_text_buffer_get_text(buffer, &a, &b, true);
        gtk_entry_set_text(GTK_ENTRY(findEntry), t);
        g_free(t);
    }
    gtk_widget_grab_focus(findEntry);
    gtk_editable_select_region(GTK_EDITABLE(findEntry), 0, -1);
}

void MarkdownEditor::find(bool forward, bool fromStart) {
    const std::string what = gtk_entry_get_text(GTK_ENTRY(findEntry));
    gtk_label_set_text(GTK_LABEL(findCount), "");
    if (what.empty()) {
        return;
    }
    GtkTextIter a;
    GtkTextIter b;
    GtkTextIter start;
    GtkTextIter end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    gtk_text_buffer_get_selection_bounds(buffer, &a, &b);
    const auto flags = static_cast<GtkTextSearchFlags>(GTK_TEXT_SEARCH_CASE_INSENSITIVE | GTK_TEXT_SEARCH_TEXT_ONLY);
    GtkTextIter from = fromStart ? a : forward ? b : a;
    GtkTextIter m1;
    GtkTextIter m2;
    bool found = forward ? gtk_text_iter_forward_search(&from, what.c_str(), flags, &m1, &m2, nullptr) :
                           gtk_text_iter_backward_search(&from, what.c_str(), flags, &m1, &m2, nullptr);
    if (!found) {
        found = forward ? gtk_text_iter_forward_search(&start, what.c_str(), flags, &m1, &m2, nullptr) :
                          gtk_text_iter_backward_search(&end, what.c_str(), flags, &m1, &m2, nullptr);
    }
    if (!found) {
        gtk_label_set_text(GTK_LABEL(findCount), _("Not found"));
        return;
    }
    int total = 0;
    int index = 0;
    for (GtkTextIter i = start, x, y; gtk_text_iter_forward_search(&i, what.c_str(), flags, &x, &y, nullptr); i = y) {
        ++total;
        if (gtk_text_iter_compare(&x, &m1) <= 0) {
            index = total;
        }
    }
    gtk_label_set_text(GTK_LABEL(findCount), (std::to_string(index) + "/" + std::to_string(total)).c_str());
    gtk_text_buffer_select_range(buffer, &m1, &m2);
    gtk_text_view_scroll_to_mark(GTK_TEXT_VIEW(view), gtk_text_buffer_get_insert(buffer), 0.1, false, 0, 0);
}

void MarkdownEditor::replaceOne() {
    GtkTextIter a;
    GtkTextIter b;
    if (reading) {
        return;
    }
    if (gtk_text_buffer_get_selection_bounds(buffer, &a, &b)) {
        gchar* t = gtk_text_buffer_get_text(buffer, &a, &b, true);
        gchar* x = g_utf8_casefold(t, -1);
        gchar* y = g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(findEntry)), -1);
        if (*y && g_strcmp0(x, y) == 0) {
            gtk_text_buffer_begin_user_action(buffer);
            gtk_text_buffer_delete(buffer, &a, &b);
            gtk_text_buffer_insert(buffer, &a, gtk_entry_get_text(GTK_ENTRY(replaceEntry)), -1);
            gtk_text_buffer_place_cursor(buffer, &a);
            gtk_text_buffer_end_user_action(buffer);
        }
        g_free(t);
        g_free(x);
        g_free(y);
    }
    find(true, false);
}

void MarkdownEditor::replaceAll() {
    const std::string what = gtk_entry_get_text(GTK_ENTRY(findEntry));
    if (what.empty() || reading) {
        return;
    }
    int count = 0;
    GtkTextIter i;
    GtkTextIter a;
    GtkTextIter b;
    const auto flags = static_cast<GtkTextSearchFlags>(GTK_TEXT_SEARCH_CASE_INSENSITIVE | GTK_TEXT_SEARCH_TEXT_ONLY);
    gtk_text_buffer_begin_user_action(buffer);
    gtk_text_buffer_get_start_iter(buffer, &i);
    while (gtk_text_iter_forward_search(&i, what.c_str(), flags, &a, &b, nullptr)) {
        gtk_text_buffer_delete(buffer, &a, &b);
        gtk_text_buffer_insert(buffer, &a, gtk_entry_get_text(GTK_ENTRY(replaceEntry)), -1);
        i = a;
        ++count;
    }
    gtk_text_buffer_end_user_action(buffer);
    gtk_label_set_text(GTK_LABEL(findCount), FS(_F("{1} replaced") % count).c_str());
}
