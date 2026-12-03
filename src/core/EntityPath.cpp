#include "EntityPath.h"
#include <QLineF>
#include <tuple>
#include <cmath>
#include <map>
#include <utility>

namespace opc {
QVector<qsizetype> coincidentObjects(const QVector<Entity>& entities, const QVector<bool>& visible) {
    using Position = std::pair<double, double>;
    using Key = std::tuple<Shape, Position, Position, Position>;
    if (entities.size() != visible.size())
        return {};
    std::map<Key, qsizetype> first;
    QVector<qsizetype> duplicates;
    for (qsizetype i = 0; i < entities.size(); ++i) {
        if (!visible[i])
            continue;
        const auto& e = entities[i];
        Position a{e.a.x(), e.a.y()};
        Position b{e.b.x(), e.b.y()};
        Position control;
        if (e.shape == Shape::Point) {
            b = {};
        } else if (e.shape == Shape::Circle) {
            b = {QLineF(e.a, e.b).length(), 0};
        } else if (e.shape == Shape::Rectangle) {
            const QRectF frame = QRectF(e.a, e.b).normalized();
            a = {frame.left(), frame.top()};
            b = {frame.right(), frame.bottom()};
        } else {
            if (b < a)
                std::swap(a, b);
            if (e.shape == Shape::Curve)
                control = {e.control.x(), e.control.y()};
        }
        if (!std::isfinite(a.first) || !std::isfinite(a.second) ||
            !std::isfinite(b.first) || !std::isfinite(b.second) ||
            !std::isfinite(control.first) || !std::isfinite(control.second))
            continue;
        auto [found, inserted] = first.try_emplace({e.shape, a, b, control}, i);
        if (!inserted) {
            if (found->second >= 0) {
                duplicates.append(found->second);
                found->second = -1;
            }
            duplicates.append(i);
        }
    }
    return duplicates;
}


QPainterPath entityPath(const Entity& entity) {
    QPainterPath path;
    switch (entity.shape) {
    case Shape::Point:
        path.addEllipse(entity.a, 3, 3);
        break;
    case Shape::Line:
        if (entity.a.x() == entity.b.x() && entity.a.y() == entity.b.y())
            path.addEllipse(entity.a, 0.25, 0.25);
        else {
            path.moveTo(entity.a);
            path.lineTo(entity.b);
        }
        break;
    case Shape::Rectangle:
        path.addRect(QRectF(entity.a, entity.b).normalized());
        break;
    case Shape::Circle: {
        const qreal radius = QLineF(entity.a, entity.b).length();
        path.addEllipse(entity.a, radius, radius);
        break;
    }
    case Shape::Curve:
        path.moveTo(entity.a);
        path.quadTo(entity.control, entity.b);
        break;
    }
    return path;
}
}
