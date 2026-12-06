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
    const auto append = [&](const QPointF& start, const QPointF& finish) {
        const double segmentLength = QLineF(start, finish).length();
        if (segmentLength > tolerance && std::isfinite(segmentLength))
            lines.append({start, finish, QRectF(start, finish).normalized(), segmentLength});
    };
    for (qsizetype i = 0; i < entities.size(); ++i) {
        const auto& edge = entities[i];
        if (!visible[i])
            continue;
        if (edge.shape == Shape::Rectangle) {
            const QRectF frame = QRectF(edge.a, edge.b).normalized();
            if (!frame.isEmpty()) {
                append(frame.topLeft(), frame.topRight());
                append(frame.topRight(), frame.bottomRight());
                append(frame.bottomRight(), frame.bottomLeft());
                append(frame.bottomLeft(), frame.topLeft());
            }
            continue;
        }
        if (edge.shape != Shape::Line && edge.shape != Shape::Curve)
            continue;
        QPointF start = edge.a;
        QPointF finish = edge.b;
        if (edge.shape == Shape::Curve) {
            // A collinear quadratic may reverse direction within its parameter interval.
            auto axis = edge.b - edge.a;
            if (std::hypot(axis.x(), axis.y()) <= tolerance)
                axis = edge.control - edge.a;
            const double length = std::hypot(axis.x(), axis.y());
            if (!std::isfinite(length) || length <= tolerance)
                continue;
            axis /= length;
            const QPointF normal(-axis.y(), axis.x());
            const auto displacement = edge.control - edge.a;
            if (std::abs(QPointF::dotProduct(displacement, normal)) > tolerance)
                continue;
            const double control = QPointF::dotProduct(displacement, axis);
            const double end = QPointF::dotProduct(edge.b - edge.a, axis);
            double low = std::min(0., end), high = std::max(0., end);
            const double derivative = 2 * control - end;
            if (std::abs(derivative) > tolerance) {
                const double t = control / derivative;
                if (t > 0 && t < 1) {
                    const double extremum = 2 * t * (1 - t) * control + t * t * end;
                    low = std::min(low, extremum);
                    high = std::max(high, extremum);
                }
            }
            start += low * axis;
            finish = edge.a + high * axis;
        }
        append(start, finish);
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

QPainterPath overlappingCurveSpans(const QVector<Entity>& entities, const QVector<bool>& visible) {
    constexpr double tolerance = 0.001;
    struct Arc {
        QPointF origin, linear, quadratic;
        QRectF bounds;

        QPointF at(double t) const { return origin + t * (linear + t * quadratic); }
        QPointF tangent(double t) const { return linear + 2 * t * quadratic; }
    };
    const auto length = [](QPointF v) { return std::hypot(v.x(), v.y()); };
    const auto cross = [](QPointF a, QPointF b) { return a.x() * b.y() - a.y() * b.x(); };
    QVector<Arc> arcs;
    if (entities.size() != visible.size())
        return {};
    for (qsizetype i = 0; i < entities.size(); ++i) {
        const auto& edge = entities[i];
        if (!visible[i] || edge.shape != Shape::Curve)
            continue;
        const QPointF first = edge.control - edge.a;
        const QPointF chord = edge.b - edge.a;
        const QPointF quadratic = chord - 2 * first;
        const auto bend = std::abs(cross(first, chord));
        if (!std::isfinite(bend) || bend <= tolerance * length(chord) || length(chord) <= tolerance)
            continue;
        arcs.append({edge.a, 2 * first, quadratic, entityPath(edge).boundingRect()});
    }
    std::ranges::sort(arcs, {}, [](const Arc& arc) { return arc.bounds.left(); });
    QPainterPath result;
    for (qsizetype i = 0; i < arcs.size(); ++i) {
        const auto& arc = arcs[i];
        const double magnitude = length(arc.quadratic);
        const QPointF axis = arc.quadratic / magnitude;
        QVector<QPair<double, double>> intervals;
        for (qsizetype j = i + 1; j < arcs.size(); ++j) {
            const auto& other = arcs[j];
            if (other.bounds.left() > arc.bounds.right() + tolerance)
                break;
            if (other.bounds.bottom() < arc.bounds.top() - tolerance ||
                other.bounds.top() > arc.bounds.bottom() + tolerance)
                continue;
            // Under t = start + scale*s the quadratic coefficient scales by scale squared.
            const double scaleSquared = QPointF::dotProduct(other.quadratic, axis) / magnitude;
            if (scaleSquared <= 0)
                continue;
            const double scaleMagnitude = std::sqrt(scaleSquared);
            for (double scale : {scaleMagnitude, -scaleMagnitude}) {
                const double start = QPointF::dotProduct(other.linear / scale - arc.linear, axis) / (2 * magnitude);
                const double finish = start + scale;
                const double low = std::max(0., std::min(start, finish));
                const double high = std::min(1., std::max(start, finish));
                if (!(high > low) || length(arc.at(high) - arc.at(low)) <= tolerance)
                    continue;
                // Verify all three Bézier points to reject curves that only cross or touch.
                const auto first = arc.at(start);
                if (!(length(first - other.origin) <= tolerance &&
                      length(first + (scale / 2) * arc.tangent(start) - other.at(0) - other.linear / 2) <= tolerance &&
                      length(arc.at(finish) - other.at(1)) <= tolerance))
                    continue;
                intervals.append({low, high});
                break;
            }
        }
        std::ranges::sort(intervals);
        for (qsizetype j = 0; j < intervals.size();) {
            const double start = intervals[j].first;
            auto end = intervals[j++].second;
            while (j < intervals.size() && intervals[j].first <= end)
                end = std::max(end, intervals[j++].second);
            const auto point = arc.at(start);
            result.moveTo(point);
            result.quadTo(point + ((end - start) / 2) * arc.tangent(start), arc.at(end));
        }
    }
    return result;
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
