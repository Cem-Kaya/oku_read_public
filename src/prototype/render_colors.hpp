// Derived from pinned OkuFlow renderer/StableLineColors at c0e33a22bcdd9e711a114d3c155134b36242534d.
// See third_party/okuflow/LICENSE. Deliberate change: 7:1 for saturated paper too.
#pragma once
#include <QColor>
#include <algorithm>
#include <cmath>
namespace okuread::prototype {
struct LineColors { QColor foreground,background; };
inline qreal RelativeLuminance(const QColor& color)
{
    const auto channel = [](qreal c) {
        return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF()) +
           0.0722 * channel(color.blueF());
}

inline LineColors ReadableColors(const LineColors &measured) {
    const auto contrast = [](const QColor &a, const QColor &b) {
        const qreal x = RelativeLuminance(a), y = RelativeLuminance(b);
        return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
    };
    const int spread = std::max({measured.foreground.red(), measured.foreground.green(),
                                 measured.foreground.blue()}) -
                       std::min({measured.foreground.red(), measured.foreground.green(),
                                 measured.foreground.blue()});
    // A small chroma spread is common in nominally neutral compressed video:
    // AA picks up the paper/board tint. Treat it as one solid black/white ink
    // instead of alternating white, cyan and green from word to word. Keep
    // clearly chromatic, already-readable ink (e.g. a yellow UI label).
    if (spread >= 64 && contrast(measured.foreground, measured.background) >= 7.0)
        return measured; // already readable chromatic ink retains its hue
    const bool darkText =
        RelativeLuminance(measured.foreground) <= RelativeLuminance(measured.background);
    LineColors result{darkText ? QColor(Qt::black) : QColor(Qt::white), measured.background};
    const double sourceContrast = contrast(result.foreground, result.background);
    if (sourceContrast >= 7.0)
        return result;
    const QColor endpoint = darkText ? QColor(Qt::white) : QColor(Qt::black);
    const auto mix = [&](double amount) {
        return QColor::fromRgbF(
            measured.background.redF() * (1.0 - amount) + endpoint.redF() * amount,
            measured.background.greenF() * (1.0 - amount) + endpoint.greenF() * amount,
            measured.background.blueF() * (1.0 - amount) + endpoint.blueF() * amount);
    };
    double low = 0.0, high = 1.0;
    for (int i = 0; i < 16; ++i) {
        const double middle = (low + high) * 0.5;
        if (contrast(result.foreground, mix(middle)) >= 7.0)
            high = middle;
        else
            low = middle;
    }
    result.background = mix(high);
    return result;
}

inline LineColors StableLineColors(LineColors measured, const LineColors *previous = nullptr) {
    // A fixed 64-level brightness grid, not a per-frame fitted palette. Scaling
    // RGB together retains hue; the camera image itself is never posterized.
    const int value = std::max(
        {measured.background.red(), measured.background.green(), measured.background.blue()});
    if (value > 0) {
        const int snapped =
            static_cast<int>(std::lround(std::round(value * 63.0 / 255.0) * 255.0 / 63.0));
        measured.background = QColor(measured.background.red() * snapped / value,
                                     measured.background.green() * snapped / value,
                                     measured.background.blue() * snapped / value);
    }
    if (previous) {
        const auto difference = [](const QColor &a, const QColor &b) {
            return std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()),
                             std::abs(a.blue() - b.blue())});
        };
        const auto polarity = [](const LineColors &pair) {
            return qGray(pair.foreground.rgb()) < qGray(pair.background.rgb());
        };
        if (polarity(measured) == polarity(*previous) &&
            difference(measured.foreground, previous->foreground) <= 8 &&
            difference(measured.background, previous->background) <= 8)
            return *previous;
    }
    return measured;
}
}
