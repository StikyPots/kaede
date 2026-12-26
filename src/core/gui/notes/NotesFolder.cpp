#include "NotesFolder.h"

#include <algorithm>
#include <memory>

#include <glib.h>

#include "control/settings/Settings.h"
#include "util/PathUtil.h"
#include "util/StringUtils.h"

namespace {
constexpr auto SETTINGS_ELEMENT = "notesFolder";
constexpr int MAX_DEPTH = 8;
constexpr size_t MAX_ENTRIES = 5000;

std::string u8(const fs::path& p) { return std::string(char_cast(p.u8string())); }

void scan(const fs::path& folder, std::vector<NotesFolder::Entry>& out, int depth, size_t& count) {
    std::error_code err;
    for (auto it = fs::directory_iterator(folder, fs::directory_options::skip_permission_denied, err);
         !err && it != fs::directory_iterator(); it.increment(err)) {
        const fs::path path = it->path();
        if (count >= MAX_ENTRIES) {
            return;
        }
        if (u8(path.filename()).starts_with('.')) {
            continue;
        }
        std::error_code e;
        // Linked folders are skipped: they could lead back here
        if (it->is_directory(e) && !it->is_symlink(e)) {
            ++count;
            NotesFolder::Entry entry{path, u8(path.filename()), true, {}};
            if (depth < MAX_DEPTH) {
                scan(path, entry.children, depth + 1, count);
            }
            out.push_back(std::move(entry));
        } else if (it->is_regular_file(e)) {
            const bool note = NotesFolder::isNote(path);
            // "x.xopp.bg.pdf" is the attached background of x.xopp, not a document of its own
            if (note || (Util::hasPdfFileExt(path) && u8(path.filename()).find(".xopp.") == std::string::npos)) {
                ++count;
                out.push_back({path, u8(note ? path.stem() : path.filename()), false, {}});
            }
        }
    }
    auto key = [](const std::string& s) {
        gchar* k = g_utf8_collate_key_for_filename(s.c_str(), -1);
        std::string r = k;
        g_free(k);
        return r;
    };
    std::sort(out.begin(), out.end(), [&](const auto& a, const auto& b) {
        return a.isFolder != b.isFolder ? a.isFolder : key(a.name) < key(b.name);
    });
}

void flatten(std::vector<NotesFolder::Entry>& in, std::vector<NotesFolder::Entry>& out) {
    for (auto& e: in) {
        if (e.isFolder) {
            flatten(e.children, out);
        } else {
            out.push_back(std::move(e));
        }
    }
}
}  // namespace

NotesFolder::NotesFolder(Settings* settings): settings(settings) {}

fs::path NotesFolder::getPath() const {
    std::string saved;
    if (settings->getCustomElement(SETTINGS_ELEMENT).getString("path", saved) && !saved.empty()) {
        return fs::path(saved);
    }
    const char* documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
    return fs::path(documents ? documents : g_get_home_dir()) / "Notes";
}

void NotesFolder::setPath(const fs::path& path) {
    settings->getCustomElement(SETTINGS_ELEMENT).setString("path", u8(path));
    settings->customSettingsChanged();
}

std::vector<NotesFolder::Entry> NotesFolder::list() const {
    std::vector<Entry> out;
    size_t count = 0;
    scan(getPath(), out, 0, count);
    return out;
}

std::vector<NotesFolder::Entry> NotesFolder::listFlat() const {
    auto tree = list();
    std::vector<Entry> out;
    flatten(tree, out);
    return out;
}

bool NotesFolder::isNote(const fs::path& path) {
    const auto ext = path.extension();
    return ext == ".xopp" || ext == ".xoj";
}

bool NotesFolder::hasAttachments(const fs::path& path) {
    const std::string prefix = u8(path.filename()) + ".";
    std::error_code err;
    for (auto it = fs::directory_iterator(path.parent_path(), err); !err && it != fs::directory_iterator();
         it.increment(err)) {
        if (u8(it->path().filename()).starts_with(prefix)) {
            return true;
        }
    }
    return false;
}

std::string NotesFolder::cleanName(const std::string& name) {
    std::string out;
    for (char c: name) {
        if (static_cast<unsigned char>(c) >= 0x20 && std::string_view("/\\:*?\"<>|").find(c) == std::string_view::npos) {
            out += c;
        }
    }
    // No hidden files, no spaces around, and short enough for every file system
    const auto first = out.find_first_not_of(" .");
    if (first == std::string::npos) {
        return {};
    }
    out = out.substr(first, out.find_last_not_of(" .") - first + 1);
    if (out.size() > 180) {
        const char* end = g_utf8_find_prev_char(out.c_str(), out.c_str() + 180);
        out.resize(static_cast<size_t>(end - out.c_str()));
    }
    return out;
}

fs::path NotesFolder::freePath(const fs::path& folder, std::string name) {
    name = cleanName(name);
    if (name.empty()) {
        name = "Untitled";
    }
    std::error_code err;
    for (int i = 1;; ++i) {
        const auto path = folder / fs::path(name + (i > 1 ? " " + std::to_string(i) : "") + ".xopp");
        if (!fs::exists(path, err)) {
            return path;
        }
    }
}
