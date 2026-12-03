#include "EntityPath.h"
#include <QLineF>
#include <tuple>
#include <algorithm>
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


QVector<QLineF> overlappingLineSpans(const QVector<Entity>& entities, const QVector<bool>& visible) {
    constexpr double tolerance = 0.001; // millimeters
    struct Segment { QPointF a, b; QRectF bounds; double length; };
    QVector<Segment> lines;
    if (entities.size() != visible.size())
        return {};
    for (qsizetype i = 0; i < entities.size(); ++i) {
        const auto& edge = entities[i];
        if (!visible[i] || edge.shape != Shape::Line)
            continue;
        const double length = QLineF(edge.a, edge.b).length();
        if (length > tolerance && std::isfinite(length))
            lines.append({edge.a, edge.b, QRectF(edge.a, edge.b).normalized(), length});
    }
    std::ranges::sort(lines, {}, [](const Segment& line) { return line.bounds.left(); });
    QVector<QLineF> spans;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const auto& line = lines[i];
        const QPointF direction = (line.b - line.a) / line.length;
        const QPointF normal(-direction.y(), direction.x());
        QVector<QPair<double, double>> intervals;
        for (qsizetype j = i + 1; j < lines.size(); ++j) {
            const auto& other = lines[j];
            if (other.bounds.left() > line.bounds.right() + tolerance)
                break;
            if (other.bounds.top() > line.bounds.bottom() + tolerance ||
                other.bounds.bottom() < line.bounds.top() - tolerance)
                continue;
            const auto a = other.a - line.a;
            const auto b = other.b - line.a;
            if (std::abs(QPointF::dotProduct(a, normal)) > tolerance ||
                std::abs(QPointF::dotProduct(b, normal)) > tolerance)
                continue;
            const auto t0 = QPointF::dotProduct(a, direction);
            const auto t1 = QPointF::dotProduct(b, direction);
            const auto start = std::max(0., std::min(t0, t1));
            const auto end = std::min(line.length, std::max(t0, t1));
            if (end - start > tolerance)
                intervals.append({start, end});
        }
        // Merge overlaps on this reference edge before adding the visual paths.
        std::ranges::sort(intervals);
        for (qsizetype j = 0; j < intervals.size();) {
            const auto start = intervals[j].first;
            auto end = intervals[j++].second;
            while (j < intervals.size() && intervals[j].first <= end)
                end = std::max(end, intervals[j++].second);
            spans.append({line.a + start * direction, line.a + end * direction});
        }
    }
    return spans;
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
