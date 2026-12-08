#include <algorithm>
#include "Modeling.h"
#include "PieceGeometry.h"

#include <cmath>
#include <limits>

namespace opc {
namespace {
constexpr double endpointTolerance = 1e-6;

double distance(QPointF first, QPointF second) {
    return std::hypot(first.x() - second.x(), first.y() - second.y());
}

bool validPoint(QPointF point) {
    return std::abs(point.x()) <= 1e8 && std::abs(point.y()) <= 1e8;
}

bool validEdge(const Entity& edge) {
    return (edge.shape == Shape::Line || edge.shape == Shape::Curve)
        && validPoint(edge.a) && validPoint(edge.b)
        && (edge.shape == Shape::Line || validPoint(edge.control))
        && distance(edge.a, edge.b) > endpointTolerance;
}

QPointF interpolate(QPointF first, QPointF second, double t) {
    return {std::lerp(first.x(), second.x(), t), std::lerp(first.y(), second.y(), t)};
}

bool freeEndpoint(const PatternDocument& document, qsizetype index, QPointF point) {
    const auto& edge = document.entities()[index];
    for (qsizetype i = 0; i < document.entities().size(); ++i) {
        const auto& other = document.entities()[i];
        if (i == index || other.layer != edge.layer || other.piece != edge.piece)
            continue;
        if (other.shape == Shape::Line || other.shape == Shape::Curve || other.shape == Shape::Rectangle) {
            if (distance(point, other.a) <= endpointTolerance
                || distance(point, other.b) <= endpointTolerance)
                return false;
        }
        if (other.shape == Shape::Rectangle
            && (distance(point, {other.a.x(), other.b.y()}) <= endpointTolerance
                || distance(point, {other.b.x(), other.a.y()}) <= endpointTolerance))
            return false;
    }
    return true;
}
}

double transportedArcFraction(const Entity& before, const Entity& after, double fraction) {
    if (before.shape != Shape::Curve || after.shape != Shape::Curve || fraction <= 0 || fraction >= 1)
        return fraction;
    const auto prefixLength = [](const Entity& edge, double t) {
        const auto control = edge.a + t * (edge.control - edge.a);
        const auto right = edge.control + t * (edge.b - edge.control);
        return seamLength({Shape::Curve, edge.a, control + t * (right - control), control}).value_or(0);
    };
    const auto sourceLength = seamLength(before);
    const auto targetLength = seamLength(after);
    if (!sourceLength || !targetLength || *sourceLength <= 0 || *targetLength <= 0)
        return fraction;
    double lower = 0, upper = 1;
    for (int i = 0; i < 32; ++i) {
        const double middle = (lower + upper) / 2;
        if (prefixLength(before, middle) < *sourceLength * fraction)
            lower = middle;
        else
            upper = middle;
    }
    return std::clamp(prefixLength(after, (lower + upper) / 2) / *targetLength, 0., 1.);
}

void transportEdgeMarks(const Entity& before, Entity& after) {
    const auto map = [&](double value) { return transportedArcFraction(before, after, value); };
    for (auto& notch : after.seamNotches)
        notch = map(notch);
    for (auto& symbol : after.seamSymbols)
        symbol.fraction = map(symbol.fraction);
    for (auto& marks : after.gradedMarks) {
        for (auto& notch : marks.notches)
            notch = map(notch);
        for (auto& symbol : marks.symbols)
            symbol.fraction = map(symbol.fraction);
    }
    for (auto& profile : after.allowanceProfiles) {
        for (auto& [position, width] : profile)
            position = map(position);
    }
}

std::optional<EdgePair> splitEdge(const Entity& edge, double t, SplitMarkPolicy policy) {
    if (!validEdge(edge) || !(t > 0 && t < 1))
        return std::nullopt;

    EdgePair result{edge, edge};
    QPointF seam = interpolate(edge.a, edge.b, t);
    if (edge.shape == Shape::Curve) {
        result[0].control = interpolate(edge.a, edge.control, t);
        result[1].control = interpolate(edge.control, edge.b, t);
        seam = interpolate(result[0].control, result[1].control, t);
    }
    result[0].b = result[1].a = seam;
    if (edge.seamSourceArc) {
        const auto& arc = *edge.seamSourceArc;
        const auto left = interpolate(arc.a, arc.control, t);
        const auto right = interpolate(arc.control, arc.b, t);
        const auto join = arc.curved ? interpolate(left, right, t) : interpolate(arc.a, arc.b, t);
        result[0].seamSourceArc = SeamSourceArc{arc.a, join, left, arc.curved};
        result[1].seamSourceArc = SeamSourceArc{join, arc.b, right, arc.curved};
    }
    if (!edge.seamSourceName.isEmpty()) {
        const auto split = std::lerp(edge.seamSourceStart, edge.seamSourceEnd, edge.seamSourceReversed ? 1 - t : t);
        if (edge.seamSourceReversed)
            result[0].seamSourceStart = result[1].seamSourceEnd = split;
        else
            result[0].seamSourceEnd = result[1].seamSourceStart = split;
    }

    if (!validEdge(result[0]) || !validEdge(result[1]))
        return std::nullopt;
    const auto leftLength = seamLength(result[0]);
    const auto rightLength = seamLength(result[1]);
    if (!leftLength || !rightLength)
        return std::nullopt;
    const auto join = *leftLength / (*leftLength + *rightLength);
    const auto distribute = [&](const EdgeMarks& marks, EdgeMarks& left, EdgeMarks& right) {
        const auto place = [&](double fraction, auto add) {
            if (std::abs(fraction - join) <= 1e-9) {
                if (policy == SplitMarkPolicy::RejectAtJoin)
                    return false;
                add(right, 0);
                return true;
            }
            if (fraction < join)
                add(left, fraction / join);
            else
                add(right, (fraction - join) / (1 - join));
            return true;
        };
        for (const auto fraction : marks.notches)
            if (!place(fraction, [](EdgeMarks& part, double value) { part.notches.append(value); }))
                return false;
        for (auto symbol : marks.symbols) {
            if (!place(symbol.fraction, [&](EdgeMarks& part, double value) {
                    symbol.fraction = value;
                    part.symbols.append(symbol);
                }))
                return false;
        }
        return true;
    };
    EdgeMarks left, right;
    if (!distribute({edge.seamNotches, edge.seamSymbols}, left, right))
        return std::nullopt;
    result[0].seamNotches = std::move(left.notches);
    result[0].seamSymbols = std::move(left.symbols);
    result[1].seamNotches = std::move(right.notches);
    result[1].seamSymbols = std::move(right.symbols);
    result[0].bevelAtEnd.reset();
    result[1].bevelAtStart.reset();
    result[0].gradedMarks.clear();
    result[1].gradedMarks.clear();
    for (auto size = edge.gradedMarks.cbegin(); size != edge.gradedMarks.cend(); ++size) {
        left = {};
        right = {};
        if (!distribute(size.value(), left, right))
            return std::nullopt;
        result[0].gradedMarks.insert(size.key(), std::move(left));
        result[1].gradedMarks.insert(size.key(), std::move(right));
    }
    for (auto& part : result)
        part.allowanceProfiles.clear();
    for (auto size = edge.allowanceProfiles.cbegin(); size != edge.allowanceProfiles.cend(); ++size) {
        if (size->isEmpty())
            continue;
        auto& first = result[0].allowanceProfiles[size.key()];
        auto& second = result[1].allowanceProfiles[size.key()];
        double rightWidth = size->front().second;
        for (const auto& [start, width] : *size) {
            if (start < join - 1e-9)
                first.append({start / join, width});
            if (start <= join + 1e-9)
                rightWidth = width;
        }
        second.append({0, rightWidth});
        for (const auto& [start, width] : *size) {
            if (start > join + 1e-9)
                second.append({(start - join) / (1 - join), width});
        }
    }
    return result;
}

std::optional<EdgePair> joinEdges(const PatternDocument& document, qsizetype first,
                                  qsizetype second, double maxGapMm) {
    const auto& entities = document.entities();
    if (first < 0 || second < 0 || first >= entities.size() || second >= entities.size()
        || first == second || !std::isfinite(maxGapMm) || maxGapMm <= endpointTolerance)
        return std::nullopt;

    EdgePair joined{entities[first], entities[second]};
    if (!validEdge(joined[0]) || !validEdge(joined[1])
        || !joined[0].draftName.isEmpty() || !joined[1].draftName.isEmpty()
        || joined[0].piece != joined[1].piece || joined[0].layer != joined[1].layer)
        return std::nullopt;

    double bestGap = std::numeric_limits<double>::infinity();
    QPointF* firstEnd = nullptr;
    QPointF* secondEnd = nullptr;
    bool ambiguous = false;
    for (auto* a : {&joined[0].a, &joined[0].b}) {
        if (!freeEndpoint(document, first, *a))
            continue;
        for (auto* b : {&joined[1].a, &joined[1].b}) {
            const auto gap = distance(*a, *b);
            if (gap <= endpointTolerance || gap > maxGapMm || !freeEndpoint(document, second, *b))
                continue;
            if (gap < bestGap - endpointTolerance) {
                bestGap = gap;
                firstEnd = a;
                secondEnd = b;
                ambiguous = false;
            } else if (std::abs(gap - bestGap) <= endpointTolerance) {
                ambiguous = true;
            }
        }
    }
    if (!firstEnd || ambiguous)
        return std::nullopt;

    *firstEnd = *secondEnd = interpolate(*firstEnd, *secondEnd, 0.5);
    if (!validEdge(joined[0]) || !validEdge(joined[1]))
        return std::nullopt;
    return joined;
}

std::optional<Entity> tangentCurve(const Entity& reference, const Entity& curve) {
    if (!validEdge(reference) || !validEdge(curve) || curve.shape != Shape::Curve
        || !curve.draftName.isEmpty() || reference.layer != curve.layer || reference.piece != curve.piece)
        return {};
    std::optional<QPointF> shared;
    QPointF inward;
    for (const auto point : {curve.a, curve.b}) {
        for (const auto refEnd : {reference.a, reference.b}) {
            if (distance(point, refEnd) > endpointTolerance)
                continue;
            if (shared)
                return {};
            shared = point;
            inward = (reference.shape == Shape::Curve ? reference.control
                : refEnd == reference.a ? reference.b : reference.a) - refEnd;
        }
    }
    if (!shared)
        return {};
    const double magnitude = distance(inward, {});
    const double handle = distance(curve.control, *shared);
    if (magnitude <= endpointTolerance || handle <= endpointTolerance)
        return {};
    auto adjusted = curve;
    adjusted.control = *shared - inward * (handle / magnitude);
    const auto far = *shared == curve.a ? curve.b : curve.a;
    if (distance(far, adjusted.control) <= endpointTolerance)
        return {};
    const auto chord = far - *shared;
    const auto control = adjusted.control - *shared;
    const double cross = control.x() * chord.y() - control.y() * chord.x();
    if (std::abs(cross) <= endpointTolerance * distance(chord, {})) {
        const double along = QPointF::dotProduct(chord, control);
        if (along <= 0 || along > QPointF::dotProduct(chord, chord))
            return {};
    }
    return validEdge(adjusted) ? std::optional(adjusted) : std::nullopt;
}

std::optional<Entity> tangentCurveBetween(const Entity& first, const Entity& second, const Entity& curve) {
    if (!validEdge(curve) || curve.shape != Shape::Curve || !curve.draftName.isEmpty())
        return {};
    const auto away = [&](const Entity& edge, QPointF endpoint, QPointF opposite) -> std::optional<QPointF> {
        if (!validEdge(edge) || edge.piece != curve.piece || edge.layer != curve.layer
            || distance(edge.a, opposite) <= endpointTolerance || distance(edge.b, opposite) <= endpointTolerance)
            return {};
        const bool atStart = distance(edge.a, endpoint) <= endpointTolerance;
        const bool atEnd = distance(edge.b, endpoint) <= endpointTolerance;
        if (atStart == atEnd)
            return {};
        const QPointF origin = atStart ? edge.a : edge.b;
        const QPointF inner = edge.shape == Shape::Curve ? edge.control : atStart ? edge.b : edge.a;
        const auto magnitude = distance(origin, inner);
        return magnitude > endpointTolerance ? std::optional((origin - inner) / magnitude) : std::nullopt;
    };
    auto start = away(first, curve.a, curve.b);
    auto end = away(second, curve.b, curve.a);
    if (!start || !end) {
        start = away(second, curve.a, curve.b);
        end = away(first, curve.b, curve.a);
    }
    if (!start || !end)
        return {};
    const auto cross = [](QPointF u, QPointF v) { return u.x() * v.y() - u.y() * v.x(); };
    const double denominator = cross(*start, *end);
    auto adjusted = curve;
    if (std::abs(denominator) < 1e-10) {
        const auto chord = curve.b - curve.a;
        if (std::abs(cross(chord, *start)) > endpointTolerance
            || QPointF::dotProduct(chord, *start) <= 0 || QPointF::dotProduct(chord, *end) >= 0)
            return {};
        adjusted.control = interpolate(curve.a, curve.b, 0.5);
    } else {
        const auto chord = curve.b - curve.a;
        const double firstDistance = cross(chord, *end) / denominator;
        const double secondDistance = cross(chord, *start) / denominator;
        if (firstDistance <= endpointTolerance || secondDistance <= endpointTolerance)
            return {};
        adjusted.control = curve.a + *start * firstDistance;
    }
    return validEdge(adjusted) ? std::optional(adjusted) : std::nullopt;
}

std::optional<PatternDocument> editGeometry(const PatternDocument& document, qsizetype index,
                                            QPointF a, QPointF b, QPointF control, bool moveConnected) {
    const auto& entities = document.entities();
    if (index < 0 || index >= entities.size())
        return std::nullopt;
    const auto& original = entities[index];
    auto replacement = original;
    replacement.a = a;
    replacement.b = original.shape == Shape::Point ? a : b;
    if (original.shape == Shape::Curve)
        replacement.control = control;

    if (!original.draftName.isEmpty()
        || (original.shape == Shape::Point ? !validPoint(a) : !validEdge(replacement)))
        return std::nullopt;
    for (const auto& rule : document.production().rules) {
        if (rule.piece == original.piece)
            return std::nullopt;
    }

    auto updated = document;
    updated.replace(index, replacement);
    if (!moveConnected || original.piece < 0)
        return updated;

    // Match the old geometry so moving both ends cannot chain through a new position.
    const auto move = [&](QPointF point) {
        if (a != original.a && distance(point, original.a) <= endpointTolerance)
            return a;
        if (original.shape != Shape::Point && b != original.b
            && distance(point, original.b) <= endpointTolerance)
            return b;
        return point;
    };
    for (qsizetype i = 0; i < entities.size(); ++i) {
        const auto& entity = entities[i];
        if (i == index || entity.piece != original.piece || entity.layer != original.layer)
            continue;
        if (entity.shape == Shape::Rectangle || entity.shape == Shape::Circle) {
            if (move(entity.a) != entity.a || move(entity.b) != entity.b)
                return std::nullopt;
            if (entity.shape == Shape::Rectangle) {
                const QPointF c(entity.a.x(), entity.b.y());
                const QPointF d(entity.b.x(), entity.a.y());
                if (move(c) != c || move(d) != d)
                    return std::nullopt;
            }
            continue;
        }
        auto moved = entity;
        moved.a = move(entity.a);
        moved.b = entity.shape == Shape::Point ? moved.a : move(entity.b);
        if (moved.a == entity.a && moved.b == entity.b)
            continue;
        if (!entity.draftName.isEmpty() || (entity.shape != Shape::Point && !validEdge(moved)))
            return std::nullopt;
        updated.replace(i, moved);
    }
    return updated;
}

std::optional<EdgePair> dartLegs(QPointF first, QPointF apex, QPointF second) {
    if (!validPoint(first) || !validPoint(apex) || !validPoint(second)
        || distance(first, second) <= endpointTolerance)
        return std::nullopt;

    const auto base = second - first;
    const auto height = apex - first;
    const double cross = base.x() * height.y() - base.y() * height.x();
    if (std::abs(cross) <= distance(first, second) * endpointTolerance)
        return std::nullopt;

    return EdgePair{Entity{Shape::Line, first, apex, {}, -1, Layer::Construction},
                    Entity{Shape::Line, apex, second, {}, -1, Layer::Construction}};
}
}
