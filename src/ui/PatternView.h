#pragma once
#include <QGraphicsView>
#include <QColor>
#include <QPolygonF>
#include <optional>
#include "../core/PatternDocument.h"
#include <QPainterPath>

class QGraphicsPathItem;
class QRubberBand;

class PatternView : public QGraphicsView {
    Q_OBJECT
public:
    enum class Tool { Select, Point, Line, Rectangle, Circle, Curve, Dart, Measure };
    explicit PatternView(QGraphicsScene* scene, QWidget* parent = nullptr);
    void setTool(Tool tool);
    Tool tool() const { return tool_; }
    void setSnapToGrid(bool enabled);
    void setSnapToObjects(bool enabled);
    void cancelDrawing();
    void replaceEntity(qsizetype index, const opc::Entity& entity);
    void selectEntities(const QVector<qsizetype>& indices);
    bool entityVisible(qsizetype index) const;
    void setEntityVisible(qsizetype index, bool visible);
    void applyLayers(const opc::PatternDocument& document, const QVector<QPolygonF>& allowances,
                     const QVector<QPainterPath>& markings = {});
    void applyCanvasPalette();
    void highlightCoincident(bool enabled);
    void setSizeOverlays(const QVector<QPair<QPainterPath, QColor>>& overlays);
    void previewDraftDrag(const QVector<opc::Entity>& entities);
    void setEntities(const QVector<opc::Entity>& entities);
    void insertEntity(qsizetype index, const opc::Entity& entity);
    void removeEntity(qsizetype index);
    void fitDrawing();
    void zoomAtCenter(qreal factor);
    QVector<qsizetype> selectedIndices() const;

signals:
    void entityDrawn(const opc::Entity& entity);
    void dartDrawn(const opc::Entity& first, const opc::Entity& second);
    void dartRejected();
    void cursorPositionChanged(const QPointF& position);
    void cursorLeftCanvas();
    void zoomChanged(qreal pixelsPerMillimeter);
    void measured(qreal distance);
    void geometryEditRequested();
    void selectionMenuRequested(const QPoint& globalPosition, const QVector<qsizetype>& objects);
    void draftDragPreviewRequested(qsizetype index, const QPointF& offset);
    void entityMoved(qsizetype index, const QPointF& offset);

protected:
    void changeEvent(QEvent* event) override;
    bool viewportEvent(QEvent* event) override;
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    QGraphicsItem* objectAt(const QPoint& position) const;
    QPointF drawingPoint(QPointF scenePoint) const;
    void updateCursorPosition(const QPoint& viewportPoint);
    void updatePreview();
    opc::Entity draftEntity(const QPointF& point) const;
    void moveView(const QPointF& scenePoint, const QPoint& viewportPoint);
    void zoomAt(qreal factor, const QPoint& anchor);
    void updateEntityStyle(qsizetype index);

    Tool tool_ = Tool::Select;
    bool snapToGrid_ = false;
    bool snapToObjects_ = true;
    bool panning_ = false;
    QRubberBand* selectionBand_;
    std::optional<QPoint> selectionStart_;
    QPoint lastPanPosition_;
    QPointF cursorScenePosition_;
    std::optional<QPointF> start_;
    std::optional<QPointF> secondPoint_;
    std::optional<QPointF> dragStart_;
    QPoint dragPressPosition_;
    qsizetype dragIndex_ = -1;
    QVector<opc::Entity> entities_;
    QGraphicsPathItem* coincidenceHighlight_ = nullptr;
    QGraphicsPathItem* draftDragPreview_ = nullptr;
    QGraphicsPathItem* preview_ = nullptr;
    QVector<QGraphicsPathItem*> items_;
    QVector<bool> entityVisibility_;
    QVector<QGraphicsPathItem*> allowances_;
    QVector<QGraphicsPathItem*> sizeOverlays_;
    bool mainVisible_ = true;
    bool constructionVisible_ = true;
};
