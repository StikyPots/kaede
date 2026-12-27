cmake_minimum_required(VERSION 3.12)
cmake_policy(VERSION 3.12)

file(GLOB_RECURSE xournalpp_sources *.cpp *.h)

if(NOT ENABLE_AUDIO)
    list(FILTER xournalpp_sources EXCLUDE REGEX "${PROJECT_SOURCE_DIR}/src/core/audio/.*" )
    list(FILTER xournalpp_sources EXCLUDE REGEX "${PROJECT_SOURCE_DIR}/src/core/control/AudioController.cpp" )
endif()
set(xournalpp_include_dirs "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(xournalpp-core STATIC ${xournalpp_sources})
target_compile_features(xournalpp-core PUBLIC ${PROJECT_CXX_FEATURES})
target_compile_features(xournalpp-core PUBLIC cxx_std_20)
target_link_libraries(xournalpp-core
        PRIVATE xoj::util microtex ${xournalpp_LDFLAGS}
        PUBLIC xoj::defaults xoj::external_modules
        )
target_include_directories(xournalpp-core PUBLIC ${xournalpp_include_dirs})
add_library(xoj::core ALIAS xournalpp-core)

# Compiled in groups: most of the time goes into reading the same headers again
set_target_properties(xournalpp-core PROPERTIES UNITY_BUILD ON UNITY_BUILD_BATCH_SIZE 10)
# These use names that others in their group use too, or have macros that would reach the others
set_source_files_properties(
        audio/PortAudioProducer.cpp
        control/layer/LayerController.cpp
        control/settings/Settings.cpp
        control/tools/TextEditor.cpp
        control/xojfile/XmlParser.cpp
        gui/MainWindow.cpp
        gui/dialog/ButtonConfigGui.cpp
        gui/dialog/DeviceClassConfigGui.cpp
        gui/dialog/DeviceTestingArea.cpp
        gui/dialog/ExportDialog.cpp
        gui/dialog/ExtEdLatexDialog.cpp
        gui/dialog/GotoDialog.cpp
        gui/dialog/IntEdLatexDialog.cpp
        gui/dialog/LatexSettingsPanel.cpp
        gui/dialog/LinkDialog.cpp
        gui/dialog/PageTemplateDialog.cpp
        gui/dialog/PluginDialog.cpp
        gui/dialog/PluginDialogEntry.cpp
        gui/dialog/RenameLayerDialog.cpp
        gui/dialog/SelectOpacityDialog.cpp
        gui/dialog/SettingsDialog.cpp
        gui/dialog/SettingsDialogPaletteTab.cpp
        gui/dialog/ToolbarManageDialog.cpp
        gui/dialog/backgroundSelect/BackgroundSelectDialogBase.cpp
        gui/menus/menubar/RecentDocumentsSubmenu.cpp
        gui/menus/menubar/ToolbarSelectionSubmenu.cpp
        gui/menus/popoverMenus/PageTypeSelectionPopover.cpp
        gui/menus/popoverMenus/PageTypeSelectionPopoverGridOnly.cpp
        gui/notes/Formula.cpp
        gui/notes/NotesFolder.cpp
        gui/notes/QuickSwitcher.cpp
        gui/notes/SidebarNotesPage.cpp
        gui/notes/Workspace.cpp
        gui/sidebar/previews/page/SidebarPreviewPages.cpp
        gui/toolbarMenubar/SeparatorItem.cpp
        gui/toolbarMenubar/SpacerItem.cpp
        model/Stroke.cpp
        pdf/base/QPdfExport.cpp
        PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
