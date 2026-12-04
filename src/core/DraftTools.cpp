#include "DraftTools.h"

#include "PieceGeometry.h"
#include "ContourModeling.h"
#include "Production.h"
#include <QCoreApplication>
#include <algorithm>
#include <cmath>

namespace opc {
namespace {
QString uniquePrefix(const ParametricDraft& draft, const QString& root) {
    for (int id = 1; ; ++id) {
        const auto prefix = root + QString::number(id) + u'_';
        const auto used = [&](const auto& items) {
            return std::ranges::any_of(items, [&](const auto& item) { return item.name.startsWith(prefix); });
        };
        if (!used(draft.points) && !used(draft.edges) && !used(draft.measurements) && !used(draft.parameters))
            return prefix;
    }
}

bool hasManualEndpointGrade(const PatternDocument& document, const Entity& edge) {
    return std::ranges::any_of(document.production().rules, [&](const auto& rule) {
        return rule.piece == edge.piece && (rule.point == edge.a || rule.point == edge.b);
    });
}

QString number(double value) {
    return QString::number(value, 'g', 16);
}
}

bool setDraftEdgeRise(PatternDocument& document, qsizetype index, double riseMm, QString& error, double controlFraction) {
    const auto fail = [&] {
        error = QCoreApplication::translate("DraftTools", "Choose a line or quadratic curve whose new shape is valid in all sizes.");
        return false;
    };
    if (index < 0 || index >= document.entities().size() || !std::isfinite(riseMm) || std::abs(riseMm) > 10000
        || !(controlFraction >= -2 && controlFraction <= 3))
        return fail();
    const auto& original = document.entities()[index];
    if (hasManualEndpointGrade(document, original))
        return fail();
    const auto acceptable = [&](const PatternDocument& before, const PatternDocument& after) {
        return original.piece < 0 || analyzePiece(before, original.piece).error != ContourError::None
            || analyzePiece(after, original.piece).error == ContourError::None;
    };
    if (original.shape != Shape::Line && original.shape != Shape::Curve)
        return fail();
    if (original.draftName.isEmpty()) {
        const QPointF chord = original.b - original.a;
        const auto length = std::hypot(chord.x(), chord.y());
        if (!(length > 0) || !std::isfinite(length))
            return fail();
        auto replacement = original;
        replacement.shape = riseMm == 0 ? Shape::Line : Shape::Curve;
        replacement.control = riseMm == 0 ? QPointF{} : original.a + controlFraction * chord
            + (2 * riseMm / length) * QPointF(-chord.y(), chord.x());
        auto candidate = document;
        candidate.replace(index, replacement);
        if (!acceptable(document, candidate))
            return fail();
        for (const auto& size : document.production().sizes) {
            if (!acceptable(gradedPattern(document, size.name), gradedPattern(candidate, size.name)))
                return fail();
        }
        document = std::move(candidate);
        return true;
    }
    if (original.draftName.startsWith(u'@'))
        return document.reshapeContourOutput(original.draftName, riseMm, controlFraction, &error);
    auto draft = document.parametricDraft();
    auto edge = std::ranges::find(draft.edges, original.draftName, &DraftEdge::name);
    if (edge == draft.edges.end())
        return fail();
    const auto oldControl = edge->control;
    if (riseMm == 0) {
        edge->control.clear();
    } else {
        const auto prefix = uniquePrefix(draft, QStringLiteral("curve"));
        const auto a = edge->start;
        const auto b = edge->end;
        const auto dx = QStringLiteral("(%1.x-%2.x)").arg(b, a);
        const auto dy = QStringLiteral("(%1.y-%2.y)").arg(b, a);
        const auto len = QStringLiteral("positive(sqrt(%1*%1+%2*%2))").arg(dx, dy);
        const auto amplitude = number(2 * riseMm);
        const auto fraction = number(controlFraction);
        const auto x = QStringLiteral("%1.x+(%2)*%3-(%4)*%5/%6").arg(a, fraction, dx, amplitude, dy, len);
        const auto y = QStringLiteral("%1.y+(%2)*%3+(%4)*%5/%6").arg(a, fraction, dy, amplitude, dx, len);
        edge->control = prefix + QStringLiteral("control");
        draft.points.append({edge->control, x, y});
    }
    const auto newControl = edge->control;
    auto candidate = document;
    if (!candidate.setParametricDraft(std::move(draft), &error))
        return false;
    // Keep an old control point because other formulas or edges may use it.
    if (!newControl.isEmpty() && newControl != oldControl) {
        for (qsizetype i = 0; i < candidate.entities().size(); ++i) {
            auto entity = candidate.entities()[i];
            if (entity.draftName == newControl) {
                entity.layer = Layer::Construction;
                entity.piece = original.piece;
                candidate.replace(i, entity);
                break;
            }
        }
    }
    if (!acceptable(document, candidate))
        return fail();
    for (const auto& size : document.production().sizes) {
        if (!acceptable(gradedPattern(document, size.name), gradedPattern(candidate, size.name)))
            return fail();
    }
    document = std::move(candidate);
    return true;
}

bool addCoordinatedFasteners(PatternDocument& document, qsizetype first, qsizetype second,
                            int count, double lengthMm, double widthMm, bool reverseSecond, QString& error) {
    const auto fail = [&] {
        error = QCoreApplication::translate("DraftTools", "Choose two original straight formula edges on different pieces. The strips must fit in every size.");
        return false;
    };
    if (first < 0 || second < 0 || first >= document.entities().size() || second >= document.entities().size()
        || count < 1 || count > 15 || !(lengthMm > 0 && lengthMm <= 10000) || !(widthMm > 0 && widthMm <= 10000))
        return fail();
    if (!document.modelingHistory().isEmpty() || !document.sizeCutHistory().isEmpty())
        return fail();
    const auto& a = document.entities()[first];
    const auto& b = document.entities()[second];
    if (a.piece < 0 || b.piece < 0 || a.piece == b.piece || hasManualEndpointGrade(document, a)
        || hasManualEndpointGrade(document, b))
        return fail();
    auto draft = document.parametricDraft();
    const auto aEdge = std::ranges::find(draft.edges, a.draftName, &DraftEdge::name);
    const auto bEdge = std::ranges::find(draft.edges, b.draftName, &DraftEdge::name);
    if (aEdge == draft.edges.end() || bEdge == draft.edges.end() || !aEdge->control.isEmpty() || !bEdge->control.isEmpty())
        return fail();
    const auto firstEdge = *aEdge;
    const auto secondEdge = *bEdge;
    const auto prefix = uniquePrefix(draft, QStringLiteral("fastener"));
    const auto length = prefix + QStringLiteral("length");
    const auto width = prefix + QStringLiteral("width");
    draft.measurements.append({length, lengthMm});
    draft.measurements.append({width, widthMm});

    const auto add = [&](QString side, QString start, QString end) {
        const auto dx = side + QStringLiteral("dx");
        const auto dy = side + QStringLiteral("dy");
        const auto span = side + QStringLiteral("span");
        const auto gap = side + QStringLiteral("gap");
        draft.parameters.append({dx, end + QStringLiteral(".x-") + start + QStringLiteral(".x")});
        draft.parameters.append({dy, end + QStringLiteral(".y-") + start + QStringLiteral(".y")});
        draft.parameters.append({span, QStringLiteral("positive(sqrt(%1*%1+%2*%2))").arg(dx, dy)});
        draft.parameters.append({gap, QStringLiteral("positive(%1-%2*positive(%3))/%4").arg(span).arg(count).arg(length).arg(count + 1)});
        for (int i = 0; i < count; ++i) {
            const auto part = side + QString::number(i + 1) + u'_';
            const auto distance = QStringLiteral("(%1*%2+%3*%4)").arg(i + 1).arg(gap).arg(i).arg(length);
            const auto half = QStringLiteral("positive(%1)/2").arg(width);
            const QStringList corners{"start_l", "end_l", "end_r", "start_r"};
            for (int corner = 0; corner < 4; ++corner) {
                const auto t = corner == 1 || corner == 2 ? QStringLiteral("(%1+%2)").arg(distance, length) : distance;
                const auto sign = corner < 2 ? QStringLiteral("+") : QStringLiteral("-");
                const auto x = QStringLiteral("%1.x+(%2*%3%4%5*(-%6))/%7").arg(start, t, dx, sign, half, dy, span);
                const auto y = QStringLiteral("%1.y+(%2*%3%4%5*%6)/%7").arg(start, t, dy, sign, half, dx, span);
                draft.points.append({part + corners[corner], x, y});
                draft.edges.append({part + QStringLiteral("edge%1").arg(corner + 1), part + corners[corner],
                                    part + corners[(corner + 1) % 4], {}});
            }
        }
    };
    const auto firstPrefix = prefix + QStringLiteral("a_");
    const auto secondPrefix = prefix + QStringLiteral("b_");
    add(firstPrefix, firstEdge.start, firstEdge.end);
    add(secondPrefix, reverseSecond ? secondEdge.end : secondEdge.start,
        reverseSecond ? secondEdge.start : secondEdge.end);
    auto candidate = document;
    if (!candidate.setParametricDraft(std::move(draft), &error))
        return false;
    for (qsizetype i = 0; i < candidate.entities().size(); ++i) {
        auto entity = candidate.entities()[i];
        if (!entity.draftName.startsWith(prefix))
            continue;
        entity.piece = entity.draftName.startsWith(firstPrefix) ? a.piece : b.piece;
        entity.layer = Layer::Construction;
        if (entity.shape == Shape::Line)
            entity.dxfLayer = QStringLiteral("SOFIT_SYMBOL");
        candidate.replace(i, entity);
    }
    document = std::move(candidate);
    return true;
}
bool addAutomaticDrape(PatternDocument& document, qsizetype first, qsizetype second, int count,
                       const QString& total, bool reverseSecond, QString& error, bool correctCrossings) {
    const auto fail = [&] {
        error = QCoreApplication::translate("DraftTools", "Choose two distinct formula edges of the same piece and two to twelve slashes.");
        return false;
    };
    if (first < 0 || second < 0 || first >= document.entities().size() || second >= document.entities().size()
        || first == second || count < 2 || count > 12)
        return fail();
    const auto& a = document.entities()[first];
    const auto& b = document.entities()[second];
    if (a.piece < 0 || a.piece != b.piece || a.layer != Layer::Main || b.layer != Layer::Main
        || hasManualEndpointGrade(document, a) || hasManualEndpointGrade(document, b))
        return fail();
    auto draft = document.parametricDraft();
    const auto left = std::ranges::find(draft.edges, a.draftName, &DraftEdge::name);
    const auto right = std::ranges::find(draft.edges, b.draftName, &DraftEdge::name);
    if (left == draft.edges.end() || right == draft.edges.end())
        return fail();
    if (correctCrossings) {
        const auto crossing = [count](const Entity& firstEdge, const Entity& secondEdge, bool reverse) {
            const auto point = [](const Entity& edge, double t) {
                if (edge.shape == Shape::Line)
                    return (1 - t) * edge.a + t * edge.b;
                const auto u = 1 - t;
                return u * u * edge.a + 2 * t * u * edge.control + t * t * edge.b;
            };
            const auto at = [&](double t) {
                return QLineF(point(firstEdge, t), point(secondEdge, reverse ? 1 - t : t));
            };
            for (int i = 1; i < count; ++i) {
                const auto guide = at(double(i) / (count + 1));
                for (int j = i + 1; j <= count; ++j) {
                    if (guide.intersects(at(double(j) / (count + 1))) == QLineF::BoundedIntersection)
                        return true;
                }
            }
            return false;
        };
        if (crossing(a, b, reverseSecond) && !crossing(a, b, !reverseSecond))
            reverseSecond = !reverseSecond;
    }
    const auto prefix = uniquePrefix(draft, QStringLiteral("slash"));
    const DraftEdge boundaries[]{*left, *right};
    const auto coordinate = [](const DraftEdge& edge, const QString& axis, double t) {
        const auto start = number((1 - t) * (edge.control.isEmpty() ? 1 : 1 - t));
        const auto end = number(t * (edge.control.isEmpty() ? 1 : t));
        auto formula = QStringLiteral("%1*%2.%3+%4*%5.%3").arg(start, edge.start, axis, end, edge.end);
        if (!edge.control.isEmpty())
            formula += QStringLiteral("+%1*%2.%3").arg(number(2 * t * (1 - t)), edge.control, axis);
        return formula;
    };
    QVector<QString> guides;
    for (int i = 1; i <= count; ++i) {
        const auto name = prefix + QString::number(i);
        const auto from = name + u'A';
        const auto to = name + u'B';
        const double t = double(i) / (count + 1);
        const double u = reverseSecond ? 1 - t : t;
        draft.points += QVector<DraftPoint>{{from, coordinate(boundaries[0], "x", t), coordinate(boundaries[0], "y", t)},
            {to, coordinate(boundaries[1], "x", u), coordinate(boundaries[1], "y", u)}};
        draft.edges.append({name, from, to, {}});
        guides.append(name);
    }
    auto candidate = document;
    if (!candidate.setParametricDraft(draft, &error))
        return false;
    for (qsizetype i = 0; i < candidate.entities().size(); ++i) {
        auto entity = candidate.entities()[i];
        if (entity.draftName.startsWith(prefix)) {
            entity.layer = Layer::Construction;
            candidate.replace(i, entity);
        }
    }
    if (!candidate.appendDistributedDrape(a.piece, guides, total, QVector<double>(count, 1),
                                            QVector<ContourOperation>(count, ContourOperation::Spread), &error))
        return false;
    document = std::move(candidate);
    return true;
}
bool addTAllowanceCorner(PatternDocument& document, qsizetype boundary, qsizetype guide, QString& error) {
    const auto fail = [&] {
        error = QCoreApplication::translate("DraftTools", "Choose a sewing edge with a positive allowance and one named cross-cut guide.");
        return false;
    };
    if (boundary < 0 || boundary >= document.entities().size() || guide < 0 || guide >= document.entities().size())
        return fail();
    const auto& seam = document.entities()[boundary];
    const auto& slash = document.entities()[guide];
    if (seam.piece < 0 || (seam.shape != Shape::Line && seam.shape != Shape::Curve) || seam.layer != Layer::Main
        || slash.layer != Layer::Construction || slash.draftName.isEmpty()
        || document.pieces()[seam.piece].allowanceMm <= 0)
        return fail();
    auto candidate = document;
    if (!candidate.appendContour(seam.piece, ContourOperation::Cut, {guide}, 0, &error))
        return false;
    const auto position = candidate.modelingHistory().size() - 1;
    const auto identity = candidate.modelingHistory().back().outputIdentity(position);
    const auto prefix = QStringLiteral("@%1:seam-").arg(identity);
    const auto& entities = candidate.entities();
    const auto a = std::ranges::find(entities, prefix + u'A', &Entity::draftName);
    const auto b = std::ranges::find(entities, prefix + u'B', &Entity::draftName);
    if (a == entities.end() || b == entities.end())
        return fail();
    const auto inside = [&](QPointF point) {
        const auto position = contourEdgeParameter(seam, point);
        return position && *position > 1e-6 && *position < 1 - 1e-6;
    };
    if (inside(a->a) == inside(a->b))
        return fail();
    SeamLink corner{{a->draftName}, {b->draftName}, false, QLineF(a->a, b->b).length() < 1e-6, 0, 0.01};
    corner.roundPairedEnds = true;
    corner.pairedCornerEnd = inside(a->a) ? 1 : 2;
    if (!candidate.addSeamLink(corner, &error))
        return false;
    document = std::move(candidate);
    return true;
}
}
