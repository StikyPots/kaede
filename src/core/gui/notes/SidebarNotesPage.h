/*
 * Kaede
 *
 * Sidebar page with the folder of notes
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <functional>
#include <string>
#include <vector>

#include <gio/gio.h>
#include <gtk/gtk.h>

#include "gui/IconNameHelper.h"
#include "gui/sidebar/AbstractSidebarPage.h"
#include "util/raii/GObjectSPtr.h"

#include "NotesFolder.h"

class SidebarNotesPage: public AbstractSidebarPage {
public:
    explicit SidebarNotesPage(Control* control);
    ~SidebarNotesPage() override;

    void enableSidebar() override;
    void disableSidebar() override;
    void layout() override;
    std::string getName() override;
    std::string getIconName() override;
    bool hasData() override;
    GtkWidget* getWidget() override;
    void setTmpDisabled(bool disabled) override;
    void documentChanged(DocumentChangeType type) override;

    /// Reads the folder again. Open folders stay open.
    void refresh();
    /// Shows which note is open
    void selectCurrent();

private:
    class Workspace* workspace() const;
    void fill(const std::vector<NotesFolder::Entry>& entries, GtkTreeIter* parent);
    void watch(const fs::path& folder);
    void refreshSoon();
    void chooseFolder();
    void showMenu(double x, double y);
    void askName(const char* title, const std::string& initial, const char* button,
                 std::function<void(std::string)> then);
    void rename(const fs::path& path);
    void moveToTrash(const fs::path& path);
    void newFolder(const fs::path& parent);

    /// The path in the row, and whether it is a folder
    fs::path pathAt(GtkTreePath* row, bool* folder);
    /// Folder where new things go: the selected one, or the folder of the selected note
    fs::path targetFolder();

    NotesFolder folder;
    IconNameHelper iconNameHelper;

    xoj::util::WidgetSPtr box;
    GtkWidget* folderLabel = nullptr;
    GtkWidget* newButton = nullptr;
    GtkWidget* stack = nullptr;
    GtkWidget* tree = nullptr;
    GtkTreeStore* store = nullptr;

    std::vector<xoj::util::GObjectSPtr<GFileMonitor>> monitors;
    guint refreshTimer = 0;
};
