/*
 * Kaede
 *
 * A formula written in LaTeX, drawn by MicroTeX (third_party/microtex, MIT licence)
 *
 * @license GNU GPLv2 or later
 */
#pragma once

#include <memory>
#include <string>

#include <cairo.h>

#include "filesystem.h"

class Formula {
public:
    ~Formula();

    /// Where the fonts are. Needed once, before anything else.
    static void setResources(const fs::path& path);

    /// @param tex without the dollars
    /// @param size of the text around, in pixels
    /// @param display on its own line, with large sums and fractions
    /// @return null if it can't be read. Kept, so asking again costs nothing.
    static std::shared_ptr<const Formula> get(const std::string& tex, double size, bool display);

    double getWidth() const { return width; }
    /// Above and below the line the text sits on
    double getAscent() const { return ascent; }
    double getDescent() const { return descent; }

    /// @param y the line the text sits on
    void draw(cairo_t* cr, double x, double y, double red, double green, double blue) const;

private:
    Formula();
    struct Render;
    std::unique_ptr<Render> render;
    double width = 0;
    double ascent = 0;
    double descent = 0;
};
