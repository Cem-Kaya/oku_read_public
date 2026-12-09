// Derived from pinned OkuFlow renderer/StableLineColors at c0e33a22bcdd9e711a114d3c155134b36242534d.
// See third_party/okuflow/LICENSE. Deliberate change: 7:1 for saturated paper too.
#pragma once
#include <QColor>
namespace okuread::prototype {
struct LineColors { QColor foreground,background; };
}
