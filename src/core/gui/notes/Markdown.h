/*
 * Kaede
 *
 * Reads Markdown as Obsidian writes it, one line at a time. No GTK here.
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace markdown {

enum class Kind {
    HEADING,  ///< level in `value`
    BOLD,
    ITALIC,
    STRIKE,
    HIGHLIGHT,
    CODE,
    CODE_BLOCK,
    MATH,
    QUOTE,
    RULE,
    BULLET,  ///< "-", "*" or "+"
    NUMBER,  ///< "1."
    TASK,    ///< "[ ]" or "[x]"
    DONE,    ///< the text of a finished task
    LINK,    ///< target in `target`
    WEB_LINK,
    EMBED,  ///< target in `target`
    TAG,
    COMMENT,
    FRONT_MATTER,
    MARKER  ///< syntax, hidden unless the cursor is on the line
};

/// Bytes [start, end) of the line
struct Span {
    size_t start;
    size_t end;
    Kind kind;
    int value = 0;
    std::string target{};
};

/// What the lines before left open
enum class State { TEXT, START, FENCE, MATH_BLOCK, FRONT_MATTER };

/// @param state in: the state before the line. out: the state after it. The first line of a file starts with START.
std::vector<Span> parseLine(std::string_view line, State& state);

struct Target {
    std::string file;
    std::string heading;
};
/// "Folder/Note#Heading|alias" in parts, without the alias
Target splitTarget(std::string_view inside);

/// The LaTeX of a formula, without its dollars. `display` is set for "$$".
std::string formulaOf(std::string_view text, bool& display);

/// Where "[[inside]]" links are in a whole text, outside code. The spans are those of `inside`.
std::vector<Span> findLinks(std::string_view text);

/// What Enter should start the next line with: "- ", "3. ", "- [ ] ", "> "… `emptyItem` is set when the line has a
/// marker and nothing else, which is how a list ends.
std::string continuation(std::string_view line, bool& emptyItem);

}  // namespace markdown
