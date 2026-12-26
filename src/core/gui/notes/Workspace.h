/*
 * Kaede
 *
 * What is open: the tabs, where we were before, and whether the window shows a drawing or a typed note
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <gtk/gtk.h>

#include "MarkdownEditor.h"
#include "NotesFolder.h"

class MainWindow;
class QuickSwitcher;

class Workspace {
public:
    /// @param canvas what shows the drawings. It moves into the stack that also holds the text editor.
    Workspace(MainWindow* win, GtkBox* parent, GtkWidget* canvas, GtkOverlay* overlay);
    ~Workspace();

    /// Opens any note, drawing or PDF, in the current tab unless asked otherwise. What was open is saved.
    void open(const fs::path& path, bool newTab = false);
    /// Follows "[[link]]". A note that does not exist yet is created.
    void openLink(const std::string& link, bool newTab);
    void openAt(const fs::path& path, int line, bool newTab);
    void newText(const fs::path& folder, const std::string& name = {}, bool newTab = false);
    void newDrawing(const fs::path& path, bool newTab = false);
    void rename(fs::path from, fs::path to);
    /// A file went to the trash
    void forget(fs::path path);

    /// The keyboard goes to what is shown
    void focusContent();

    bool isTextOpen() const { return textOpen; }
    fs::path current() const;
    /// Saves the typed note. False if it could not.
    bool flush();
    /// Brings back the tabs of the last session, and opens `wanted`, or else the note that was open
    void restore(const fs::path& wanted = {});

    /// The drawing was replaced: it is what the window shows now
    void drawingReplaced();
    /// Its name or its saved state may have changed
    void drawingUpdated();
    /// The files of the folder changed
    void filesChanged();

    /// General shortcuts. True if the key was used.
    bool onKey(GdkEventKey* event);
    QuickSwitcher* getSwitcher() const { return switcher.get(); }
    NotesFolder& getFolder() { return folder; }

private:
    void addActions();
    void openNow(const fs::path& path, bool newTab);
    void showText(const fs::path& path);
    /// Runs `then` once this typed note is shown, now or after the drawing is saved
    void afterOpening(const fs::path& path, std::function<void()> then);
    void showDrawing();
    void arrived(const fs::path& path);
    void go(int delta);
    void updateTabs();
    void updateHeader();
    void saveSession();
    void closeTab(size_t index);
    void selectTab(size_t index);
    void reopenTab();
    void insertDrawing();
    void updateLinks(const fs::path& from, const fs::path& to);
    void setDrawingActions(bool enabled);
    bool preview(const fs::path& note, int width, int height, xoj::util::GObjectSPtr<GdkPixbuf>& out);

    MainWindow* win;
    NotesFolder folder;
    std::unique_ptr<MarkdownEditor> editor;
    std::unique_ptr<QuickSwitcher> switcher;

    GtkWidget* tabBar;
    GtkWidget* tabBox;
    GtkWidget* stack;
    bool textOpen = false;
    std::map<std::string, bool> actionsBefore;
    std::vector<GtkWidget*> hiddenToolbars;

    std::vector<fs::path> tabs;
    size_t active = 0;
    bool nextInNewTab = false;
    std::vector<fs::path> closed;
    std::pair<fs::path, std::function<void()>> waiting;
    fs::path shown;  ///< last path given to arrived()
    bool settled = false;   ///< `shown` is what the window shows
    bool restored = false;  ///< until then, the tabs of the last session are still to be read

    std::vector<fs::path> history;
    size_t position = 0;
    bool travelling = false;
};
