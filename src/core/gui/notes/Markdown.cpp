#include "Markdown.h"

#include <algorithm>
#include <cctype>

namespace markdown {
namespace {
constexpr auto npos = std::string_view::npos;

bool isSpace(char c) { return c == ' ' || c == '\t'; }
bool isDigit(char c) { return c >= '0' && c <= '9'; }
/// Letters, digits, and anything that is not ASCII
bool isWord(char c) { return static_cast<unsigned char>(c) >= 0x80 || std::isalnum(static_cast<unsigned char>(c)); }

size_t skipSpaces(std::string_view s, size_t i) {
    while (i < s.size() && isSpace(s[i])) {
        ++i;
    }
    return i;
}

struct Prefix {
    size_t bullet = npos;  ///< start of the list marker
    size_t bulletEnd = npos;
    bool numbered = false;
    size_t task = npos;  ///< start of "[ ]"
    bool done = false;
    size_t text = 0;  ///< where the text starts
};

/// The list marker at `i`, if any
Prefix listPrefix(std::string_view s, size_t i) {
    Prefix p;
    p.text = i;
    size_t j = skipSpaces(s, i);
    size_t end = j;
    if (j < s.size() && (s[j] == '-' || s[j] == '*' || s[j] == '+')) {
        end = j + 1;
    } else {
        while (end < s.size() && isDigit(s[end]) && end - j < 9) {
            ++end;
        }
        if (end == j || end >= s.size() || (s[end] != '.' && s[end] != ')')) {
            return p;
        }
        ++end;
        p.numbered = true;
    }
    if (end >= s.size() || !isSpace(s[end])) {
        return p;
    }
    p.bullet = j;
    p.bulletEnd = end;
    p.text = end + 1;
    if (p.text + 2 < s.size() && s[p.text] == '[' && s[p.text + 2] == ']' && s[p.text + 1] != '[' &&
        (p.text + 3 == s.size() || isSpace(s[p.text + 3]))) {
        p.task = p.text;
        p.done = s[p.text + 1] != ' ';
        p.text = std::min(s.size(), p.text + 4);
    }
    return p;
}

bool isRule(std::string_view s) {
    char mark = 0;
    int count = 0;
    for (char c: s) {
        if (isSpace(c)) {
            continue;
        }
        if ((c != '-' && c != '*' && c != '_') || (mark && c != mark)) {
            return false;
        }
        mark = c;
        ++count;
    }
    return count >= 3;
}

/// Next `token` in [i, end) that can close an emphasis: not after a space, not escaped, not in code
size_t findCloser(std::string_view s, size_t i, size_t end, std::string_view token) {
    for (size_t j = i; j + token.size() <= end; ++j) {
        if (s[j] == '\\') {
            ++j;
            continue;
        }
        if (s[j] == '`') {
            const auto close = s.substr(0, end).find('`', j + 1);
            if (close != npos) {
                j = close;
                continue;
            }
        }
        if (s.substr(j, token.size()) != token || j == i || isSpace(s[j - 1])) {
            continue;
        }
        if (token.size() == 1) {
            // A single * does not close on half of a **
            if (j + 1 < end && s[j + 1] == token[0]) {
                ++j;
                continue;
            }
            if (token[0] == '_' && j + 1 < s.size() && isWord(s[j + 1])) {
                continue;
            }
        } else if (j + 2 < end && s[j + 2] == token[0] && (token[0] == '*' || token[0] == '_')) {
            ++j;  // "***": the inner one closes first
        }
        return j;
    }
    return npos;
}

void inlines(std::string_view s, size_t i, size_t end, std::vector<Span>& out) {
    const auto marker = [&](size_t a, size_t b) { out.push_back({a, b, Kind::MARKER}); };
    while (i < end) {
        const char c = s[i];
        const auto rest = s.substr(i, end - i);
        if (c == '\\' && i + 1 < end && std::ispunct(static_cast<unsigned char>(s[i + 1]))) {
            marker(i, i + 1);
            i += 2;
            continue;
        }
        if (c == '`') {
            size_t n = 1;
            while (i + n < end && s[i + n] == '`') {
                ++n;
            }
            const auto close = s.substr(0, end).find(std::string(n, '`'), i + n);
            if (close != npos) {
                marker(i, i + n);
                out.push_back({i + n, close, Kind::CODE});
                marker(close, close + n);
                i = close + n;
            } else {
                i += n;
            }
            continue;
        }
        const bool embed = rest.starts_with("![[");
        if (embed || rest.starts_with("[[")) {
            const size_t start = i + (embed ? 3 : 2);
            const auto close = s.substr(0, end).find("]]", start);
            if (close != npos && close > start) {
                const auto inside = s.substr(start, close - start);
                const auto bar = inside.find('|');
                const std::string target(inside.substr(0, bar));
                const size_t shown = bar == npos || bar + 1 == inside.size() ? start : start + bar + 1;
                marker(i, shown);
                out.push_back({shown, close, embed ? Kind::EMBED : Kind::LINK, 0, target});
                marker(close, close + 2);
                i = close + 2;
                continue;
            }
        }
        if (c == '[' || rest.starts_with("![")) {
            const size_t start = i + (c == '!' ? 2 : 1);
            int depth = 1;
            size_t j = start;
            for (; j < end; ++j) {
                if (s[j] == '\\') {
                    ++j;
                } else if (s[j] == '[') {
                    ++depth;
                } else if (s[j] == ']' && --depth == 0) {
                    break;
                }
            }
            if (j < end && j + 1 < end && s[j + 1] == '(') {
                int parens = 1;
                size_t k = j + 2;
                for (; k < end; ++k) {
                    if (s[k] == '(') {
                        ++parens;
                    } else if (s[k] == ')' && --parens == 0) {
                        break;
                    }
                }
                if (k < end) {
                    std::string target(s.substr(j + 2, k - j - 2));
                    // [text](<file with spaces.md> "title")
                    if (const auto quote = target.find(" \""); quote != std::string::npos) {
                        target.resize(quote);
                    }
                    if (target.size() > 1 && target.front() == '<' && target.back() == '>') {
                        target = target.substr(1, target.size() - 2);
                    }
                    marker(i, start);
                    if (j > start) {
                        out.push_back({start, j, c == '!' ? Kind::EMBED : Kind::WEB_LINK, 0, target});
                        if (c != '!') {
                            inlines(s, start, j, out);
                        }
                    } else {
                        out.push_back({start, k, c == '!' ? Kind::EMBED : Kind::WEB_LINK, 0, target});
                    }
                    marker(j, k + 1);
                    i = k + 1;
                    continue;
                }
            }
        }
        if ((c == 'h') && (rest.starts_with("https://") || rest.starts_with("http://")) &&
            (i == 0 || !isWord(s[i - 1]))) {
            size_t j = i;
            while (j < end && !isSpace(s[j]) && s[j] != '<' && s[j] != '>' && s[j] != '"') {
                ++j;
            }
            while (j > i && (std::string_view(".,;:!?)*_").find(s[j - 1]) != npos)) {
                --j;
            }
            out.push_back({i, j, Kind::WEB_LINK, 0, std::string(s.substr(i, j - i))});
            i = j;
            continue;
        }
        if (c == '$') {
            const std::string token = rest.starts_with("$$") ? "$$" : "$";
            const size_t start = i + token.size();
            const auto close = s.substr(0, end).find(token, start);
            // "5 $ and 6 $" is money
            if (close != npos && close > start && !isSpace(s[start]) && !isSpace(s[close - 1]) &&
                (close + token.size() >= s.size() || !isDigit(s[close + token.size()]))) {
                out.push_back({i, close + token.size(), Kind::MATH});
                i = close + token.size();
                continue;
            }
        }
        if (rest.starts_with("%%")) {
            const auto close = s.substr(0, end).find("%%", i + 2);
            const size_t stop = close == npos ? end : close + 2;
            out.push_back({i, stop, Kind::COMMENT});
            i = stop;
            continue;
        }
        if (c == '#' && (i == 0 || isSpace(s[i - 1]))) {
            size_t j = i + 1;
            bool number = true;
            while (j < end && (isWord(s[j]) || s[j] == '_' || s[j] == '-' || s[j] == '/')) {
                number &= isDigit(s[j]);
                ++j;
            }
            if (!number) {
                out.push_back({i, j, Kind::TAG});
                i = j;
                continue;
            }
        }
        bool found = false;
        for (auto [token, kind]: {std::pair<std::string_view, Kind>{"**", Kind::BOLD},
                                  {"__", Kind::BOLD},
                                  {"~~", Kind::STRIKE},
                                  {"==", Kind::HIGHLIGHT},
                                  {"*", Kind::ITALIC},
                                  {"_", Kind::ITALIC}}) {
            if (!rest.starts_with(token)) {
                continue;
            }
            const size_t start = i + token.size();
            if (start >= end || isSpace(s[start]) || (c == '_' && i > 0 && isWord(s[i - 1]))) {
                break;
            }
            const auto close = findCloser(s, start, end, token);
            if (close != npos && close > start) {
                marker(i, start);
                out.push_back({start, close, kind});
                inlines(s, start, close, out);
                marker(close, close + token.size());
                i = close + token.size();
                found = true;
                break;
            }
            // Alone: neither bold nor, by halves, italic
            i += token.size();
            found = true;
            break;
        }
        if (!found) {
            ++i;
        }
    }
}
}  // namespace

std::vector<Span> parseLine(std::string_view line, State& state) {
    std::vector<Span> out;
    const size_t first = skipSpaces(line, 0);
    const auto trimmed = line.substr(first);

    if (state == State::FRONT_MATTER) {
        out.push_back({0, line.size(), Kind::FRONT_MATTER});
        if (trimmed.starts_with("---")) {
            state = State::TEXT;
        }
        return out;
    }
    if (state == State::START) {
        state = State::TEXT;
        if (line == "---") {
            state = State::FRONT_MATTER;
            out.push_back({0, line.size(), Kind::FRONT_MATTER});
            return out;
        }
    }
    const bool fence = trimmed.starts_with("```") || trimmed.starts_with("~~~");
    if (state == State::FENCE) {
        out.push_back({0, line.size(), Kind::CODE_BLOCK});
        if (fence) {
            state = State::TEXT;
        }
        return out;
    }
    if (fence && trimmed.find("```", 3) == npos) {
        state = State::FENCE;
        out.push_back({0, line.size(), Kind::CODE_BLOCK});
        return out;
    }
    if (state == State::MATH_BLOCK) {
        out.push_back({0, line.size(), Kind::MATH});
        if (trimmed.find("$$") != npos) {
            state = State::TEXT;
        }
        return out;
    }
    if (trimmed.starts_with("$$") && trimmed.find("$$", 2) == npos) {
        state = State::MATH_BLOCK;
        out.push_back({0, line.size(), Kind::MATH});
        return out;
    }
    if (isRule(line)) {
        out.push_back({0, line.size(), Kind::RULE});
        return out;
    }

    size_t text = 0;
    // Quotes, possibly nested, may hold lists and headings
    if (trimmed.starts_with(">")) {
        size_t i = first;
        while (i < line.size() && line[i] == '>') {
            i = i + 1 < line.size() && isSpace(line[i + 1]) ? i + 2 : i + 1;
        }
        out.push_back({0, line.size(), Kind::QUOTE});
        out.push_back({0, i, Kind::MARKER});
        text = i;
    }
    size_t level = 0;
    while (text + level < line.size() && line[text + level] == '#') {
        ++level;
    }
    if (level >= 1 && level <= 6 && text + level < line.size() && isSpace(line[text + level])) {
        const size_t start = skipSpaces(line, text + level);
        out.push_back({text, line.size(), Kind::HEADING, static_cast<int>(level)});
        // A heading with no text yet keeps its mark, or the line would vanish
        if (start < line.size()) {
            out.push_back({text, start, Kind::MARKER});
        }
        inlines(line, start, line.size(), out);
        return out;
    }
    const auto p = listPrefix(line, text);
    if (p.bullet != npos) {
        out.push_back({p.bullet, p.bulletEnd, p.numbered ? Kind::NUMBER : Kind::BULLET});
        if (p.task != npos) {
            out.push_back({p.task, p.task + 3, Kind::TASK, p.done ? 1 : 0});
            if (p.done && p.text < line.size()) {
                out.push_back({p.text, line.size(), Kind::DONE});
            }
        }
        text = p.text;
    }
    inlines(line, text, line.size(), out);
    return out;
}

std::string formulaOf(std::string_view text, bool& display) {
    const auto trim = [&]() {
        const auto a = text.find_first_not_of(" \t\r\n");
        text = a == npos ? "" : text.substr(a, text.find_last_not_of(" \t\r\n") - a + 1);
    };
    trim();
    display = text.starts_with("$$");
    const size_t n = display ? 2 : 1;
    if (text.size() < 2 * n || !text.starts_with('$') || !text.ends_with(display ? "$$" : "$")) {
        return {};
    }
    text = text.substr(n, text.size() - 2 * n);
    trim();
    return std::string(text);
}

Target splitTarget(std::string_view inside) {
    inside = inside.substr(0, inside.find('|'));
    const auto hash = inside.find('#');
    Target t{std::string(inside.substr(0, hash)), hash == npos ? "" : std::string(inside.substr(hash + 1))};
    const auto trim = [](std::string& s) {
        const auto a = s.find_first_not_of(" \t");
        s = a == std::string::npos ? "" : s.substr(a, s.find_last_not_of(" \t") - a + 1);
    };
    trim(t.file);
    trim(t.heading);
    return t;
}

std::vector<Span> findLinks(std::string_view text) {
    std::vector<Span> out;
    State state = State::START;
    size_t begin = 0;
    while (begin <= text.size()) {
        const size_t end = std::min(text.find('\n', begin), text.size());
        auto line = text.substr(begin, end - begin);
        if (line.ends_with('\r')) {
            line.remove_suffix(1);
        }
        for (const auto& s: parseLine(line, state)) {
            // [[…]] only: what comes before the shown part is "[[" or "[[target|"
            if (s.kind != Kind::LINK && s.kind != Kind::EMBED) {
                continue;
            }
            const auto open = line.rfind("[[", s.start);
            const auto close = line.find("]]", s.start);
            if (open != npos && close != npos && line.substr(open + 2, s.target.size()) == s.target) {
                out.push_back({begin + open + 2, begin + close, s.kind, 0, s.target});
            }
        }
        begin = end + 1;
    }
    return out;
}

std::string continuation(std::string_view line, bool& emptyItem) {
    emptyItem = false;
    std::string out;
    size_t i = skipSpaces(line, 0);
    if (i < line.size() && line[i] == '>') {
        while (i < line.size() && line[i] == '>') {
            i = i + 1 < line.size() && isSpace(line[i + 1]) ? i + 2 : i + 1;
        }
        out = std::string(line.substr(0, i));
        if (!isSpace(out.back())) {
            out += ' ';
        }
    } else {
        i = 0;
    }
    const auto p = listPrefix(line, i);
    if (p.bullet != npos && !isRule(line)) {
        out += line.substr(i, p.bullet - i);
        const auto mark = line.substr(p.bullet, p.bulletEnd - p.bullet);
        if (p.numbered) {
            out += std::to_string(std::stol(std::string(mark.substr(0, mark.size() - 1))) + 1) + mark.back();
        } else {
            out += mark;
        }
        out += p.task != npos ? " [ ] " : " ";
        i = p.text;
    }
    emptyItem = !out.empty() && skipSpaces(line, std::min(i, line.size())) == line.size();
    return out;
}

}  // namespace markdown
