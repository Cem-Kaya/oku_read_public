#pragma once
#include "snapshot.hpp"
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPolygonF>
#include <QRegion>

namespace okuread::prototype {
struct Glyph {
    QPainterPath path;QTransform to_source;QPolygonF plate;LineColors colors,source_colors;
    QVector<QRectF> character_ink;
    bool drawable{},has_source_colors{};
};
struct RenderPlan {
    std::vector<Glyph> glyphs;QRegion clip;bool complete{true};unsigned omitted{};double preparation_ms{};
    std::array<double,4> stage_ms{};unsigned shaped_words{},shape_cache_hits{};
    // Theme changes recolor existing geometry without font layout or OCR.
    void apply_palette(const QPalette& palette,bool high_contrast);
    void paint(QPainter& painter) const;
};
// Source geometry is immutable. Build font metrics, shared line sizing, colors
// and four-corner maps once; presentation applies only the monitor/DPI mapping.
RenderPlan build_render_plan(const SnapshotPage& page,const QPalette& palette,bool high_contrast=false);
// Initialize the fixed UI font before showing controls. This one-time startup
// cost is measured separately from the bounded per-snapshot layout.
double prepare_render_fonts();
void clear_render_cache();
}
