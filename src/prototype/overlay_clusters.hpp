#pragma once
#include "renderer.hpp"

namespace okuread::prototype {
// A shared budget spans all monitors. Refusal affects visual presentation only;
// the immutable full snapshot remains available in the reading document.
struct ClusterBudget {
    unsigned windows{128};
    std::uint64_t pixels{32ULL*1024*1024};
};
struct OverlayCluster {
    SnapshotPage page;
    RenderPlan plan;
    std::vector<size_t> source_indices;
};
struct ClusterLayout {
    std::vector<OverlayCluster> clusters;
    unsigned omitted_words{};
    double preparation_ms{};
};
// Split an already shaped monitor plan. No OCR, font layout or source-colour
// estimation occurs here. Global protection/overlap decisions are preserved.
ClusterLayout build_overlay_clusters(const SnapshotPage& page,const RenderPlan& plan,ClusterBudget& budget);
}
