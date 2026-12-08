#pragma once
#include "renderer.hpp"
#include <QWidget>
#include <memory>

class QAccessibleInterface;

namespace okuread::prototype {
struct SpatialWord { int begin{},end{};QPolygonF plate; };
struct SpatialText {
    QString text;QVector<QRectF> characters;std::vector<SpatialWord> words;
    void build(const SnapshotPage& page,const RenderPlan& plan);
    [[nodiscard]] int offset(QPointF local) const;
};
class Canvas final:public QWidget {
public:
    enum class Surface { alpha,shaped_plates };
    struct Presentation { unsigned planned_words{},spatial_words{},visible_plate_candidates{},paint_events{}; };
    explicit Canvas(Surface surface=Surface::alpha);~Canvas() override;
    SnapshotPage page;RenderPlan plan;SpatialText spatial;bool excluded{},reading_target{};double accessibility_ms{};unsigned native_failure_stage{};
    bool prepare();
    // Adopt geometry split from one monitor plan; never shape each cluster again.
    bool prepare(SnapshotPage prepared_page,RenderPlan prepared_plan);
    void recolor();bool position_native();bool set_reading_target(bool enabled);
    // Native desktop coordinates, including captions and borders. These holes
    // apply to painting, HWND input regions and accessibility point discovery.
    bool exclude_own_windows(const QVector<QRect>& desktop_rectangles);
    void publish_accessibility();
    [[nodiscard]] bool accessibility_ready() const;
    [[nodiscard]] int accessible_document_count() const;
    [[nodiscard]] QAccessibleInterface* accessible_document(int index) const;
    [[nodiscard]] QAccessibleInterface* accessible_document_at(const QPoint& point) const;
    [[nodiscard]] QRect accessible_character(int offset) const;
    [[nodiscard]] int accessible_offset(const QPoint& point) const;
    [[nodiscard]] Presentation presentation() const { return presentation_; }
protected:
    bool nativeEvent(const QByteArray&,void*,qintptr*) override;
    void paintEvent(QPaintEvent*) override;
private:
    bool prepare_accessibility();
    bool apply_region();
    QRegion blocked_;
    bool native_policy_initialized_{};
    Surface surface_;
    Presentation presentation_;
    struct Accessibility;std::unique_ptr<Accessibility> accessibility_;
};
}
