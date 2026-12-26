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

class QuickSwitcher {
public:
    QuickSwitcher(MainWindow* win, GtkOverlay* overlay);

    void toggle();

    /// How well `query` matches `text`: -1 if it does not, higher is better. Accents and case do not count.
    static int score(const std::string& query, const std::string& text);

private:
    struct Item {
        enum Kind { NOTE, CREATE, COMMAND } kind;
        std::string label;
        std::string detail;
        fs::path path;
        std::string action;
        xoj::util::GVariantSPtr target;
        int score = 0;
    };

    void show();
    void hide();
    void update();
    void run(size_t index);
    void move(int delta);
    void collectCommands(GMenuModel* menu, const std::string& prefix);

    MainWindow* win;
    NotesFolder folder;
    GtkWidget* backdrop;
    GtkWidget* entry;
    GtkWidget* list;
    GtkWidget* scroll;
    std::vector<Item> all;
    std::vector<Item> shown;
};
