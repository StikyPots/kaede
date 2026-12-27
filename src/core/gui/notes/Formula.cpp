#include "Formula.h"

#include <cmath>
#include <map>
#include <set>
#include <string_view>
#include <tuple>
#include <vector>

#include <cairo-ft.h>
#include <ft2build.h>
#include <glib.h>
#include <pango/pangocairo.h>
#include FT_FREETYPE_H

// MicroTeX
#include "core/formula.h"
#include "latex.h"
#include "render.h"

namespace {
fs::path resources;

std::string narrow(const std::wstring& s) {
    std::string out;
    for (wchar_t c: s) {
        gchar b[8] = {};
        if (c && g_unichar_validate(static_cast<gunichar>(c))) {
            out.append(b, static_cast<size_t>(g_unichar_to_utf8(static_cast<gunichar>(c), b)));
        }
    }
    return out;
}

std::wstring widen(const std::string& s) {
    std::wstring out;
    for (const gchar* p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        out += static_cast<wchar_t>(g_utf8_get_char(p));
    }
    return out;
}

/// Font files stay loaded until the end: there are about thirty
cairo_font_face_t* loadFace(const std::string& file) {
    static std::map<std::string, cairo_font_face_t*> faces;
    if (auto it = faces.find(file); it != faces.end()) {
        return it->second;
    }
    static FT_Library library = [] {
        FT_Library l = nullptr;
        FT_Init_FreeType(&l);
        return l;
    }();
    FT_Face face = nullptr;
    cairo_font_face_t* result = nullptr;
    if (library && FT_New_Face(library, file.c_str(), 0, &face) == 0) {
        result = cairo_ft_font_face_create_for_ft_face(face, FT_LOAD_NO_HINTING);
    } else {
        g_warning("Can't load the font %s", file.c_str());
    }
    return faces[file] = result;
}

class FileFont: public tex::Font {
public:
    FileFont(cairo_font_face_t* face, std::string family, int style, float size):
            face(face), family(std::move(family)), style(style), size(size) {}

    float getSize() const override { return size; }
    tex::sptr<tex::Font> deriveFont(int s) const override {
        return tex::sptrOf<FileFont>(face, family, s, size);
    }
    bool operator==(const tex::Font& o) const override {
        const auto& f = static_cast<const FileFont&>(o);
        return face == f.face && family == f.family && style == f.style && size == f.size;
    }
    bool operator!=(const tex::Font& o) const override { return !(*this == o); }

    cairo_font_face_t* face;
    std::string family;
    int style;
    float size;
};

class Graphics: public tex::Graphics2D {
public:
    explicit Graphics(cairo_t* cr): cr(cr), defaultFont(nullptr, "sans-serif", tex::PLAIN, 20) {
        font = &defaultFont;
        Graphics::setColor(tex::black);
        Graphics::setStroke(tex::Stroke());
    }

    void setColor(tex::color c) override {
        colour = c;
        cairo_set_source_rgba(cr, tex::color_r(c) / 255.0, tex::color_g(c) / 255.0, tex::color_b(c) / 255.0,
                              tex::color_a(c) / 255.0);
    }
    tex::color getColor() const override { return colour; }
    void setStroke(const tex::Stroke& s) override {
        stroke = s;
        cairo_set_line_width(cr, static_cast<double>(s.lineWidth));
        cairo_set_line_cap(cr, s.cap == tex::CAP_ROUND  ? CAIRO_LINE_CAP_ROUND :
                               s.cap == tex::CAP_SQUARE ? CAIRO_LINE_CAP_SQUARE :
                                                          CAIRO_LINE_CAP_BUTT);
        cairo_set_line_join(cr, s.join == tex::JOIN_ROUND ? CAIRO_LINE_JOIN_ROUND :
                                s.join == tex::JOIN_BEVEL ? CAIRO_LINE_JOIN_BEVEL :
                                                            CAIRO_LINE_JOIN_MITER);
        cairo_set_miter_limit(cr, static_cast<double>(s.miterLimit));
    }
    const tex::Stroke& getStroke() const override { return stroke; }
    void setStrokeWidth(float w) override {
        stroke.lineWidth = w;
        cairo_set_line_width(cr, static_cast<double>(w));
    }
    const tex::Font* getFont() const override { return font; }
    void setFont(const tex::Font* f) override { font = static_cast<const FileFont*>(f); }
    void translate(float x, float y) override { cairo_translate(cr, static_cast<double>(x), static_cast<double>(y)); }
    void scale(float x, float y) override {
        scaleX *= x;
        scaleY *= y;
        cairo_scale(cr, static_cast<double>(x), static_cast<double>(y));
    }
    void rotate(float a) override { cairo_rotate(cr, static_cast<double>(a)); }
    void rotate(float a, float x, float y) override {
        translate(x, y);
        rotate(a);
        translate(-x, -y);
    }
    void reset() override { scaleX = scaleY = 1; }
    float sx() const override { return scaleX; }
    float sy() const override { return scaleY; }
    void drawChar(wchar_t c, float x, float y) override { drawText(std::wstring(1, c), x, y); }
    void drawText(const std::wstring& t, float x, float y) override {
        if (font && font->face) {
            cairo_set_font_face(cr, font->face);
            cairo_set_font_size(cr, static_cast<double>(font->size));
            cairo_move_to(cr, static_cast<double>(x), static_cast<double>(y));
            cairo_show_text(cr, narrow(t).c_str());
            cairo_new_path(cr);
        }
    }
    void drawLine(float x1, float y1, float x2, float y2) override {
        cairo_move_to(cr, static_cast<double>(x1), static_cast<double>(y1));
        cairo_line_to(cr, static_cast<double>(x2), static_cast<double>(y2));
        cairo_stroke(cr);
    }
    void drawRect(float x, float y, float w, float h) override {
        rectangle(x, y, w, h);
        cairo_stroke(cr);
    }
    void fillRect(float x, float y, float w, float h) override {
        rectangle(x, y, w, h);
        cairo_fill(cr);
    }
    void drawRoundRect(float x, float y, float w, float h, float rx, float ry) override {
        roundRectangle(x, y, w, h, std::max(rx, ry));
        cairo_stroke(cr);
    }
    void fillRoundRect(float x, float y, float w, float h, float rx, float ry) override {
        roundRectangle(x, y, w, h, std::max(rx, ry));
        cairo_fill(cr);
    }

    cairo_t* cr;

private:
    void rectangle(float x, float y, float w, float h) {
        cairo_rectangle(cr, static_cast<double>(x), static_cast<double>(y), static_cast<double>(w),
                        static_cast<double>(h));
    }
    void roundRectangle(double x, double y, double w, double h, double r) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
        cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
        cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
        cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
        cairo_close_path(cr);
    }

    tex::color colour = 0;
    tex::Stroke stroke;
    FileFont defaultFont;
    const FileFont* font;
    float scaleX = 1;
    float scaleY = 1;
};

/// Text MicroTeX has no glyphs for, such as accents in \text{}
class Words: public tex::TextLayout {
public:
    Words(const std::wstring& text, const FileFont& font) {
        static cairo_t* scratch = [] {
            auto* s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
            auto* c = cairo_create(s);
            cairo_surface_destroy(s);
            return c;
        }();
        layout = pango_cairo_create_layout(scratch);
        auto* d = pango_font_description_new();
        pango_font_description_set_family(d, font.family.empty() ? "serif" : font.family.c_str());
        pango_font_description_set_absolute_size(d, static_cast<double>(font.size) * PANGO_SCALE);
        pango_font_description_set_weight(d, font.style & tex::BOLD ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL);
        pango_font_description_set_style(d, font.style & tex::ITALIC ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL);
        pango_layout_set_font_description(layout, d);
        pango_font_description_free(d);
        pango_layout_set_text(layout, narrow(text).c_str(), -1);
    }
    ~Words() { g_object_unref(layout); }

    void getBounds(tex::Rect& r) override {
        PangoRectangle p;
        pango_layout_get_extents(layout, nullptr, &p);
        r.x = 0;
        r.y = -static_cast<float>(pango_layout_get_baseline(layout)) / PANGO_SCALE;
        r.w = static_cast<float>(p.width) / PANGO_SCALE;
        r.h = static_cast<float>(p.height) / PANGO_SCALE;
    }
    void draw(tex::Graphics2D& g, float x, float y) override {
        auto* cr = static_cast<Graphics&>(g).cr;
        cairo_move_to(cr, static_cast<double>(x),
                      static_cast<double>(y) - pango_layout_get_baseline(layout) / static_cast<double>(PANGO_SCALE));
        pango_cairo_show_layout(cr, layout);
        cairo_new_path(cr);
    }

private:
    PangoLayout* layout;
};

/// \\ce{SO4^2- + 2H+ -> H2SO4}, as chemists write it, in terms MicroTeX knows
std::string chemistry(const std::string& s) {
    std::string out = "\\mathrm{";
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const auto closes = [](char c) { return g_ascii_isalpha(c) || c == ')' || c == ']'; };
    for (size_t i = 0; i < s.size();) {
        const auto rest = std::string_view(s).substr(i);
        const char before = i ? s[i - 1] : ' ';
        bool arrow = false;
        for (auto [sign, command, labelled]:
             {std::tuple{"<=>", "\\rightleftharpoons", ""}, {"<->", "\\leftrightarrow", ""},
              {"->", "\\longrightarrow", "\\xrightarrow"}, {"<-", "\\longleftarrow", "\\xleftarrow"}}) {
            if (!rest.starts_with(sign)) {
                continue;
            }
            i += std::string_view(sign).size();
            const auto close = i < s.size() && s[i] == '[' ? s.find(']', i) : std::string::npos;
            if (close != std::string::npos && *labelled) {
                out += std::string("\\;") + labelled + "{" + s.substr(i + 1, close - i - 1) + "}\\;";
                i = close + 1;
            } else {
                out += std::string("\\;") + command + "\\;";
            }
            arrow = true;
            break;
        }
        if (arrow) {
            continue;
        }
        const char c = s[i];
        const bool ends = i + 1 >= s.size() || s[i + 1] == ' ' || s[i + 1] == ')' || s[i + 1] == ']';
        if (digit(c) && closes(before)) {
            size_t j = i;
            while (j < s.size() && digit(s[j])) {
                ++j;
            }
            out += "_{" + s.substr(i, j - i) + "}";
            i = j;
        } else if (c == '^' && i + 1 < s.size() && s[i + 1] != '{') {
            size_t j = i + 1;
            while (j < s.size() && (digit(s[j]) || s[j] == '+' || s[j] == '-')) {
                ++j;
            }
            out += "^{" + s.substr(i + 1, j - i - 1) + "}";
            i = std::max(j, i + 1);
        } else if ((c == '+' || c == '-') && ends && (closes(before) || digit(before))) {
            out += c == '+' ? "^{+}" : "^{-}";
            ++i;
        } else if (c == ' ') {
            out += "\\;";
            ++i;
        } else {
            out += c;
            ++i;
        }
    }
    return out + "}";
}

/// Every brace, \\begin and \\left has its other half: a formula still being typed usually has not
bool isComplete(const std::string& s) {
    // Of no use in notes, and MicroTeX lets them redefine or read things
    static const std::set<std::string> refused{"def",         "newcommand",   "renewcommand", "newenvironment",
                                               "char",        "unicode",      "input",        "includegraphics",
                                               "multicolumn", "renewenvironment", "multirow", "newcolumntype",
                                               "DeclareMathOperator", "st"};
    std::vector<std::string> open;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{') {
            open.emplace_back("{");
        } else if (s[i] == '}') {
            if (open.empty() || open.back() != "{") {
                return false;
            }
            open.pop_back();
        } else if (s[i] == '\\') {
            if (i + 1 >= s.size()) {
                return false;
            }
            size_t j = i + 1;
            while (j < s.size() && g_ascii_isalpha(s[j])) {
                ++j;
            }
            const auto word = s.substr(i + 1, j - i - 1);
            if (refused.count(word)) {
                return false;
            }
            if (word == "left") {
                open.emplace_back("left");
            } else if (word == "begin") {
                const auto close = s.find('}', j);
                if (j >= s.size() || s[j] != '{' || close == std::string::npos) {
                    return false;
                }
                open.push_back(s.substr(j, close - j));
                j = close + 1;
            } else if (word == "right" || word == "end") {
                const auto close = word == "end" ? s.find('}', j) : j;
                if (close == std::string::npos || open.empty() ||
                    open.back() != (word == "end" ? s.substr(j, close - j) : "left")) {
                    return false;
                }
                open.pop_back();
                j = word == "end" ? close + 1 : j;
            }
            i = std::max(j, i + 2) - 1;
        }
    }
    return open.empty();
}

/// What people write and MicroTeX does not take as it is
std::string adapt(std::string s, bool display) {
    for (size_t at = 0; (at = s.find("\\ce{", at)) != std::string::npos;) {
        int depth = 1;
        size_t end = at + 4;
        for (; end < s.size() && depth; ++end) {
            depth += s[end] == '{' ? 1 : s[end] == '}' ? -1 : 0;
        }
        const size_t inside = end - at - 4 - (depth ? 0 : 1);
        const auto replaced = chemistry(s.substr(at + 4, inside));
        s.replace(at, end - at, replaced);
        at += replaced.size();
    }
    if (display) {
        // Conditions go under the word when the formula has its own line
        for (const char* word: {"\\lim", "\\max", "\\min", "\\sup", "\\inf"}) {
            const size_t length = std::string_view(word).size();
            for (size_t at = 0; (at = s.find(word, at)) != std::string::npos; at += length) {
                const auto next = s.find_first_not_of(' ', at + length);
                if (next != std::string::npos && s[next] == '_') {
                    s.insert(at + length, "\\limits");
                }
            }
        }
    }
    return s;
}

bool ready() {
    static const bool ok = [] {
        if (resources.empty()) {
            return false;
        }
        try {
            tex::LaTeX::init(resources.string());
            return true;
        } catch (const std::exception& e) {
            g_warning("Formulas are off: %s", e.what());
            return false;
        }
    }();
    return ok;
}
}  // namespace

// What MicroTeX leaves to the program
tex::Font* tex::Font::create(const std::string& file, float size) {
    return new FileFont(loadFace(file), "", tex::PLAIN, size);
}
tex::sptr<tex::Font> tex::Font::_create(const std::string& name, int style, float size) {
    return tex::sptrOf<FileFont>(nullptr, name, style, size);
}
tex::sptr<tex::TextLayout> tex::TextLayout::create(const std::wstring& text, const tex::sptr<tex::Font>& font) {
    return tex::sptrOf<Words>(text, static_cast<const FileFont&>(*font));
}

struct Formula::Render {
    std::unique_ptr<tex::TeXRender> tex;
};

Formula::Formula(): render(std::make_unique<Render>()) {}
Formula::~Formula() = default;

void Formula::setResources(const fs::path& path) { resources = path; }

std::shared_ptr<const Formula> Formula::get(const std::string& tex, double size, bool display) {
    static std::map<std::string, std::shared_ptr<const Formula>> known;
    constexpr size_t MAX_KNOWN = 2000;
    constexpr size_t MAX_LENGTH = 4000;
    size = std::round(size * 4) / 4;
    const std::string key = std::to_string(size) + (display ? "d" : "i") + tex;
    if (auto it = known.find(key); it != known.end()) {
        return it->second;
    }
    if (tex.size() > MAX_LENGTH || !isComplete(tex) || !ready()) {
        return nullptr;
    }
    if (known.size() > MAX_KNOWN) {
        known.clear();
    }
    std::shared_ptr<Formula> f;
    try {
        ::tex::Formula parsed(widen(adapt(tex, display)));
        std::unique_ptr<::tex::TeXRender> r(::tex::TeXRenderBuilder()
                                                    .setStyle(display ? ::tex::TexStyle::display : ::tex::TexStyle::text)
                                                    .setTextSize(static_cast<float>(size))
                                                    .setForeground(::tex::black)
                                                    .build(parsed));
        if (r) {
            r->setInsets(::tex::Insets(0, 0, 0, 0), true);
        }
        if (r && r->getWidth() > 0 && r->getHeight() > 0 && r->getWidth() < 20000 && r->getHeight() < 20000) {
            f.reset(new Formula());
            f->width = r->getWidth();
            f->descent = r->getDepth();
            f->ascent = r->getHeight() - r->getDepth();
            f->render->tex = std::move(r);
        }
    } catch (const std::exception& e) {
        g_debug("Formula \"%s\": %s", tex.c_str(), e.what());
        f.reset();
    }
    return known[key] = f;
}

void Formula::draw(cairo_t* cr, double x, double y, double red, double green, double blue) const {
    const auto byte = [](double v) { return static_cast<int>(std::lround(v * 255)); };
    cairo_save(cr);
    cairo_translate(cr, x, y - ascent);
    render->tex->setForeground(::tex::argb(255, byte(red), byte(green), byte(blue)));
    Graphics g(cr);
    try {
        render->tex->draw(g, 0, 0);
    } catch (const std::exception& e) {
        g_debug("Formula: %s", e.what());
    }
    cairo_restore(cr);
}
