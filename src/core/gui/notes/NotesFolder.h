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
    static fs::path freePath(const fs::path& folder, std::string name, const char* extension = ".xopp");
    /// Removes what cannot be in a file name
    static std::string cleanName(const std::string& name);
    /// Handwritten: .xopp or .xoj
    static bool isNote(const fs::path& path);
    /// Typed: .md
    static bool isText(const fs::path& path);
    /// Notes with an attached PDF or images keep them in "<file name>.<something>" next to them
    static bool hasAttachments(const fs::path& path);

    /// The file a [[link]] points at, or an empty path. Without an extension: a note first, then the closest name.
    /// `anyFile` also finds pictures and other files, by name.
    fs::path resolve(const std::string& link, bool anyFile = false) const;

    /// Every typed note, for searches
    std::vector<Entry> listTexts() const;

    /// What a file holds, if it is UTF-8 text of a reasonable size
    static bool readText(const fs::path& path, std::string& text);
    /// Writes to another file first, then swaps: a crash never leaves half a note
    static bool writeText(const fs::path& path, const std::string& text, std::string& error);

private:
    Settings* settings;
};
