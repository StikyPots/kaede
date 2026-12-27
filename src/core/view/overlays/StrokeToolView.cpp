#include "StrokeToolView.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <numeric>

#include "control/tools/StrokeHandler.h"
#include "model/LineStyle.h"
#include "model/Stroke.h"
#include "util/Assert.h"
#include "util/Color.h"
#include "util/PairView.h"
#include "util/Range.h"
#include "util/raii/CairoWrappers.h"  // for CairoSaveGuard
#include "view/Repaintable.h"
#include "view/StrokeViewHelper.h"

using namespace xoj::view;

StrokeToolView::StrokeToolView(const StrokeHandler* strokeHandler, const Stroke& stroke, Repaintable* parent):
        BaseStrokeToolView(parent, stroke), strokeHandler(strokeHandler), pointBuffer(stroke.getPointVector()) {
    this->registerToPool(strokeHandler->getViewPool());
    parent->flagDirtyRegion(Range(stroke.getBoundingBox()));
}

StrokeToolView::~StrokeToolView() noexcept {
    if (predictionTimeout) {
        g_source_remove(predictionTimeout);
    }
    this->unregisterFromPool();
}

bool StrokeToolView::isViewOf(const OverlayBase* overlay) const { return overlay == this->strokeHandler; }

void StrokeToolView::draw(cairo_t* cr) const {

    std::vector<Point> pts = this->flushBuffer();
    if (pts.empty()) {
        // The input sequence has probably been cancelled. This view should soon be deleted
        return;
    }
    // pts.front() is the last point we painted on the mask during the last iteration (see flushBuffer())

    if (!mask.isInitialized()) {
        // Initialize the mask on first call
        mask = createMask(cr);
        if (!mask.isInitialized()) {
            /*
             * The user might be drawing on a page that is not visible at all:
             * e.g. https://github.com/xournalpp/xournalpp/pull/4158#issuecomment-1385954494
             */
            return;
        }
    }

    xoj::util::CairoSaveGuard saveGuard(cr);
    cairo_set_operator(cr, this->cairoOp);

    this->drawFilling(cr, pts);  // Noop in the base class.

    Util::cairo_set_source_argb(cr, strokeColor);

    if (pts.size() > 1) {
        // Draw the new segments on the mask
        if (pts.front().z == Point::NO_PRESSURE) {
            StrokeViewHelper::drawNoPressure(this->mask.get(), pts, this->strokeWidth, this->lineStyle,
                                             this->dashOffset);
            if (this->lineStyle.hasDashes()) {
                // Keep the offset up to date, so we do not have to redraw the entire stroke every time.
                PairView segments(pts);
                this->dashOffset =
                        std::transform_reduce(segments.begin(), segments.end(), this->dashOffset, std::plus<>(),
                                              [](auto& seg) { return seg.front().lineLengthTo(seg.back()); });
            }
        } else {
            this->dashOffset =
                    StrokeViewHelper::drawWithPressure(this->mask.get(), pts, this->lineStyle, this->dashOffset);
        }
    } else if (this->singleDot) {
        this->drawDot(this->mask.get(), pts.back());
    }

    this->mask.blitTo(cr);
    this->drawPrediction(cr);
}

void StrokeToolView::on(StrokeToolView::AddPointRequest, const Point& p) {
    this->singleDot = false;
    xoj_assert(!this->pointBuffer.empty());  // front() is the last point we painted on the mask (see flushBuffer())
    Point lastPoint = this->pointBuffer.back();
    this->pointBuffer.emplace_back(p);
    this->parent->flagDirtyRegion(this->getRepaintRange(lastPoint, p));
    this->predict(p);
}

void StrokeToolView::on(StrokeToolView::ThickenFirstPointRequest, double newWidth) {
    xoj_assert(newWidth > 0.0);
    xoj_assert(this->pointBuffer.size() == 1);
    Point& p = this->pointBuffer.back();
    xoj_assert(p.z <= newWidth);  // Thicken means thicken
    p.z = newWidth;
    Range rg = Range(p.x, p.y);
    rg.addPadding(0.5 * newWidth);
    this->parent->flagDirtyRegion(rg);
}

void StrokeToolView::deleteOn(StrokeToolView::CancellationRequest, const Range& rg) {
    this->pointBuffer.clear();
    this->parent->drawAndDeleteToolView(this, rg.unite(this->forgetPrediction()));
}

void StrokeToolView::on(StrokeToolView::StrokeReplacementRequest, const Stroke& newStroke) {
    if (this->mask.isInitialized()) {
        // only wipe mask it actually exists (the view has already been drawn at least once)
        this->mask.wipe();
    }
    if (const Range old = this->forgetPrediction(); !old.empty()) {
        this->parent->flagDirtyRegion(old);
    }
    this->samples.clear();
    this->pointBuffer = newStroke.getPointVector();
    this->dashOffset = 0;
    this->strokeWidth = newStroke.getWidth();
    xoj_assert(this->strokeColor == strokeColorWithAlpha(newStroke));
    xoj_assert(this->lineStyle == newStroke.getLineStyle());
}

void StrokeToolView::deleteOn(StrokeToolView::FinalizationRequest, const Range& rg) {
    this->parent->drawAndDeleteToolView(this, rg.unite(this->forgetPrediction()));
}

void StrokeToolView::predict(const Point& p) {
    constexpr gint64 WINDOW = 28'000;        // what is looked at, in microseconds
    constexpr gint64 AHEAD = 16'000;         // how far to go: about one frame
    constexpr double MAX_PIXELS = 24;        // on the screen, whatever the speed
    constexpr guint STOPPED = 40;            // without news for this long (ms), the pen has stopped

    if (const Range old = this->forgetPrediction(); !old.empty()) {
        this->parent->flagDirtyRegion(old);
    }
    // Only for plain pens: over a highlighter the overlap would show
    if (!predictionEnabled || strokeColor.alpha != 255U || lineStyle.hasDashes() || cairoOp != CAIRO_OPERATOR_OVER) {
        return;
    }
    const gint64 now = g_get_monotonic_time();
    samples.push_back({p.x, p.y, now});
    std::erase_if(samples, [&](const Sample& s) { return now - s.time > WINDOW; });
    const size_t n = samples.size();
    if (n < 4 || now - samples.front().time < 8'000) {
        return;  // too little to tell where it goes
    }
    // Speed over each half: going straight, they agree
    const auto speed = [&](size_t a, size_t b) {
        const double t = std::max<double>(1, static_cast<double>(samples[b].time - samples[a].time));
        return std::pair{(samples[b].x - samples[a].x) / t, (samples[b].y - samples[a].y) / t};
    };
    const auto [ux, uy] = speed(0, n / 2);
    const auto [vx, vy] = speed(n / 2 - 1, n - 1);
    const double u = std::hypot(ux, uy);
    const double v = std::hypot(vx, vy);
    if (u <= 0 || v <= 0) {
        return;
    }
    // In a turn, or when slowing down, go less far; in a sharp one, not at all
    const double agree = (ux * vx + uy * vy) / (u * v);
    if (agree < 0.5) {
        return;
    }
    const double zoom = this->parent->getZoom();
    const double length = std::min(v * AHEAD * agree * std::min(1.0, v / u), MAX_PIXELS / zoom);
    if (length * zoom < 1) {
        return;
    }
    prediction = {p, Point(p.x + vx / v * length, p.y + vy / v * length, p.z)};
    this->parent->flagDirtyRegion(this->getRepaintRange(prediction[0], prediction[1]));
    predictionTimeout = g_timeout_add(
            STOPPED,
            +[](gpointer d) -> gboolean {
                auto* self = static_cast<StrokeToolView*>(d);
                self->predictionTimeout = 0;
                if (const Range old = self->forgetPrediction(); !old.empty()) {
                    self->parent->flagDirtyRegion(old);
                }
                return G_SOURCE_REMOVE;
            },
            this);
}

Range StrokeToolView::forgetPrediction() {
    if (predictionTimeout) {
        g_source_remove(predictionTimeout);
        predictionTimeout = 0;
    }
    Range rg;
    if (prediction.size() == 2) {
        rg = this->getRepaintRange(prediction[0], prediction[1]);
        rg.addPadding(1);
    }
    prediction.clear();
    return rg;
}

void StrokeToolView::drawPrediction(cairo_t* cr) const {
    if (prediction.size() != 2) {
        return;
    }
    Util::cairo_set_source_argb(cr, strokeColor);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, prediction[0].z == Point::NO_PRESSURE ? this->strokeWidth : prediction[0].z);
    cairo_move_to(cr, prediction[0].x, prediction[0].y);
    cairo_line_to(cr, prediction[1].x, prediction[1].y);
    cairo_stroke(cr);
}

auto StrokeToolView::getRepaintRange(const Point& lastPoint, const Point& addedPoint) const -> Range {
    const double width = lastPoint.z == Point::NO_PRESSURE ? this->strokeWidth : lastPoint.z;
    Range rg(lastPoint.x, lastPoint.y);
    rg.addPoint(addedPoint.x, addedPoint.y);
    rg.addPadding(0.5 * width);
    return rg;
}

void StrokeToolView::drawDot(cairo_t* cr, const Point& p) const {
    cairo_set_line_width(cr, p.z == Point::NO_PRESSURE ? this->strokeWidth : p.z);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, p.x, p.y);
    cairo_line_to(cr, p.x, p.y);
    cairo_stroke(cr);
}

std::vector<Point> StrokeToolView::flushBuffer() const {
    std::vector<Point> pts;
    std::swap(this->pointBuffer, pts);
    if (!pts.empty()) {
        // Keep the last point in the buffer - to be used in the next iteration
        this->pointBuffer.emplace_back(pts.back());
    }
    return pts;
}
