/*
 * Kaede
 *
 * Type a few letters to open a note, create one, or run any command of the menus
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <string>
#include <vector>

#include <gtk/gtk.h>

#include "util/raii/GVariantSPtr.h"

#include "NotesFolder.h"

class MainWindow;
class Workspace;

class QuickSwitcher {
public:
    enum Mode {
        NOTES,      ///< open a note, or create it
        COMMANDS,   ///< everything in the menus, and what only has a shortcut
        SEARCH,     ///< lines of all the typed notes
        BACKLINKS,  ///< notes that link to this one
    };

    QuickSwitcher(MainWindow* win, Workspace* workspace, GtkOverlay* overlay);

    void toggle(Mode mode, bool newTab = false);
    bool isVisible() const;

    /// How well `query` matches `text`: -1 if it does not, higher is better. Accents and case do not count.
    static int score(const std::string& query, const std::string& text);

private:
    struct Item {
        enum Kind { NOTE, CREATE, COMMAND, LINE } kind;
        std::string label;
        std::string detail;
        fs::path path;
        std::string action;
        xoj::util::GVariantSPtr target;
        int score = 0;
        int line = 0;
    };

    void show();
    void searchTexts(const std::string& query);
    void collectBacklinks();
    void hide();
    void update();
    void run(size_t index, bool newTab);
    void move(int delta);
    void collectCommands(GMenuModel* menu, const std::string& prefix);
    void addCommands();

    MainWindow* win;
    Workspace* workspace;
    Mode mode = NOTES;
    bool inNewTab = false;
    /// The typed notes, read once each time the search opens
    std::vector<std::pair<NotesFolder::Entry, std::string>> texts;
    GtkWidget* backdrop;
    GtkWidget* entry;
    GtkWidget* list;
    GtkWidget* scroll;
    std::vector<Item> all;
    std::vector<Item> shown;
};
