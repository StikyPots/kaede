/*
 * Kaede
 *
 * The folder that holds the notes: listing, creating, renaming
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <string>
#include <vector>

#include "filesystem.h"

class Settings;

class NotesFolder {
public:
    struct Entry {
        fs::path path;
        std::string name;  ///< What the user sees: no extension for notes
        bool isFolder = false;
        std::vector<Entry> children;
    };

    explicit NotesFolder(Settings* settings);

    fs::path getPath() const;
    void setPath(const fs::path& path);

    /// Folders first, then notes and PDFs, both in natural order. Hidden files are left out.
    std::vector<Entry> list() const;
    /// The same notes without the folders
    std::vector<Entry> listFlat() const;

    /// "Untitled", "Untitled 2"… : a path in `folder` that no file uses. Never overwrites anything.
    static fs::path freePath(const fs::path& folder, std::string name);
    /// Removes what cannot be in a file name
    static std::string cleanName(const std::string& name);
    static bool isNote(const fs::path& path);
    /// Notes with an attached PDF or images keep them in "<file name>.<something>" next to them
    static bool hasAttachments(const fs::path& path);

private:
    Settings* settings;
};
