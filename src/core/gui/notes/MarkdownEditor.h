/*
 * Kaede
 *
 * Editor for typed notes. The Markdown stays in the text: it is shown finished, and its signs come back on the line
 * being written.
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <functional>
#include <map>
#include <string>
#include <vector>

#include <gtk/gtk.h>

#include "util/raii/GObjectSPtr.h"

#include "Markdown.h"
#include "NotesFolder.h"

class MarkdownEditor {
public:
    struct Callbacks {
        std::function<void(const std::string& link, bool newTab)> openLink;
        std::function<void(const fs::path& to)> rename;
        std::function<void()> changed;  ///< text, undo or saved state
        std::function<void(const std::string& message)> error;
        std::function<bool(const fs::path& note, int width, int height, xoj::util::GObjectSPtr<GdkPixbuf>& out)> preview;
    };

    MarkdownEditor(NotesFolder* folder, Callbacks callbacks);
    ~MarkdownEditor();

    GtkWidget* getWidget() const { return box; }

    bool open(const fs::path& path);
    /// Saves if needed, then lets go of the file. False if the text could not be saved: the note then stays open.
    bool close();
    bool save();
    const fs::path& getPath() const { return path; }
    /// The file was renamed
    void setPath(const fs::path& path);
    bool isModified() const { return modified; }

    bool canUndo() const;
    bool canRedo() const;
    void undo();
    void redo();
    void showFind(bool replace);
    void toggleReading();
    void editTitle();
    void focus();
    void insert(const std::string& text);
    /// Goes to a line, or to a heading
    void scrollToLine(int line);
    void scrollToHeading(const std::string& heading);
    /// Reads the file again if another program changed it, and refreshes pictures
    void refresh();

    /// Shortcuts of the editor. True if the key was used.
    bool onKey(GdkEventKey* event);

private:
    struct Line {
        std::string text;
        markdown::State before = markdown::State::TEXT;
        bool active = false;
        bool operator==(const Line&) const = default;
    };
    struct Picture {
        xoj::util::GObjectSPtr<GdkPixbuf> image;
        fs::path path;
    };

    void createTags();
    void updateColours();
    void restyleSoon();
    void restyle();
    void restyleLine(int n, const Line& line);
    void draw(cairo_t* cr);
    const Picture& picture(const std::string& target, int width);
    std::string getText() const;
    std::string lineText(int n) const;
    void cursorLines(int& first, int& last) const;
    bool loadFrom(const std::string& text);

    /// Puts `mark` around the selection or the word, or takes it away
    void wrap(const std::string& mark);
    void toggleTask(int line);
    void indent(bool more);
    void insertLink();
    void deleteParagraph();
    bool enter();
    bool pair(gunichar c);
    bool followAtCursor(bool newTab);
    /// The link under a point of the text, if any
    bool linkAt(double x, double y, std::string& target, markdown::Kind& kind, int& taskLine);
    void follow(const std::string& target, markdown::Kind kind, bool newTab);

    void updateCompletion();
    void complete();
    void hideCompletion();

    void find(bool forward, bool fromStart);
    void replaceOne();
    void replaceAll();

    void commitTitle();
    void layoutMargins(int width);

    NotesFolder* folder;
    Callbacks call;

    fs::path path;
    std::string saved;  ///< what the file held when we last read or wrote it
    bool modified = false;
    bool loading = false;
    bool reading = false;

    GtkWidget* box;
    GtkWidget* title;
    GtkWidget* scroll;
    GtkWidget* view;
    GtkTextBuffer* buffer;
    std::map<std::string, GtkTextTag*> tags;
    std::vector<Line> lines;
    std::map<std::string, Picture> pictures;
    int textWidth = 600;

    GtkWidget* findBar;
    GtkWidget* findEntry;
    GtkWidget* findCount;
    GtkWidget* replaceRow;
    GtkWidget* replaceEntry;

    GtkWidget* completion;
    GtkWidget* completionList;
    std::vector<std::string> completionItems;

    guint restyleSource = 0;
    guint saveSource = 0;

    // The press in progress
    bool pressOnLink = false;
    bool pressNewTab = false;
    std::string pressTarget;
    markdown::Kind pressKind = markdown::Kind::LINK;
};
