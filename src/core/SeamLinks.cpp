#include "PatternDocument.h"
#include <QCoreApplication>

#include "PieceGeometry.h"
#include "Modeling.h"
#include "Production.h"

#include <QSet>
#include <QLineF>
#include <algorithm>
#include <cmath>
#include <utility>

namespace opc {
bool PatternDocument::validSeamLink(const SeamLink& link) {
    if (link.pairedCornerEnd < 0 || link.pairedCornerEnd > 2 || (link.pairedCornerEnd && !link.roundPairedEnds))
        return false;

    if (link.first.isEmpty() || link.second.isEmpty()
        || !std::isfinite(link.targetEaseMm) || !std::isfinite(link.toleranceMm)
        || (link.allowanceMm && (!std::isfinite(*link.allowanceMm) || *link.allowanceMm < 0))
        || link.toleranceMm < 0 || link.notchPairs < 0 || link.notchPairs > 20)
        return false;
    for (const auto* spans : {&link.firstSpan, &link.secondSpan}) {
        if (!spans->isEmpty() && !spans->contains(QString{}))
            return false;
        for (const auto& [start, end] : *spans)
            if (!(start >= 0 && start < end && end <= 1))
                return false;
    }
    for (const auto* sizes : {&link.firstIntervals, &link.secondIntervals}) {
        if (!sizes->isEmpty() && !sizes->contains(QString{}))
            return false;
        for (const auto& intervals : *sizes) {
            if (intervals.isEmpty() || intervals.size() > 100)
                return false;
            double previous = 0;
            for (const auto& [start, end] : intervals) {
                if (!(start >= previous && start < end && end <= 1))
                    return false;
                previous = end;
            }
        }
    }
    QSet<QString> names;
    for (const auto* section : {&link.first, &link.second}) {
        for (const auto& name : *section) {
            if (name.isEmpty() || names.contains(name))
                return false;
            names.insert(name);
        }
    }
    return true;
}

namespace {
std::optional<SeamSection> resolveSection(const PatternDocument& document,
                                          const QHash<QString, qsizetype>& indices,
                                          const QHash<QString, QVector<qsizetype>>& fragments,
                                          const QVector<QString>& names, bool reverseFirst) {
    if (std::ranges::any_of(names, [&](const auto& name) { return fragments.contains(name); })) {
        SeamSection section;
        QPointF previous;
        for (const auto& name : names) {
            auto group = fragments.value(name);
            if (group.isEmpty()) {
                const auto index = indices.value(name, -1);
                if (index < 0)
                    return {};
                group.append(index);
            }
            std::ranges::sort(group, {}, [&](qsizetype index) {
                const auto& edge = document.entities()[index];
                return std::pair{edge.seamSourceStart, !edge.seamSourceBridge};
            });
            const auto& head = document.entities()[group.front()];
            const auto& tail = document.entities()[group.back()];
            bool reversed = reverseFirst;
            if (!section.edges.isEmpty()) {
                const auto headStart = head.seamSourceReversed ? head.b : head.a;
                const auto tailEnd = tail.seamSourceReversed ? tail.a : tail.b;
                const auto meets = [](QPointF a, QPointF b) { return QLineF(a, b).length() <= 1e-6; };
                const bool startsHere = meets(previous, headStart), endsHere = meets(previous, tailEnd);
                if (startsHere && endsHere)
                    return {};
                reversed = endsHere;
                if (!startsHere && !endsHere) {
                    // Several successive spreads can insert a chain between named edges.
                    // Traverse only unambiguous unnamed bridges on the same piece.
                    while (true) {
                        const bool atHead = meets(previous, headStart), atTail = meets(previous, tailEnd);
                        if (atHead || atTail) {
                            if (atHead && atTail)
                                return {};
                            reversed = atTail;
                            break;
                        }
                        std::optional<SeamEdge> bridge;
                        QPointF bridgeEnd;
                        for (qsizetype i = 0; i < document.entities().size(); ++i) {
                            const auto& edge = document.entities()[i];
                            if (!edge.seamSourceBridge || !edge.seamSourceName.isEmpty() || edge.piece != head.piece
                                || std::ranges::any_of(section.edges, [i](const SeamEdge& segment) {
                                    return segment.index == i;
                                }))
                                continue;
                            const bool forward = meets(previous, edge.a);
                            const bool backward = meets(previous, edge.b);
                            if (!forward && !backward)
                                continue;
                            const auto length = seamLength(edge);
                            if (bridge || forward == backward || !length || *length <= 1e-6)
                                return {};
                            bridge = SeamEdge{i, *length, !forward};
                            bridgeEnd = forward ? edge.b : edge.a;
                        }
                        if (!bridge)
                            return {};
                        section.edges.append(*bridge);
                        section.lengthMm += bridge->lengthMm;
                        previous = bridgeEnd;
                    }
                }
            }
            if (reversed)
                std::ranges::reverse(group);
            for (const auto index : group) {
                const auto& edge = document.entities()[index];
                const auto length = seamLength(edge);
                const bool reverseEdge = reversed != edge.seamSourceReversed;
                const auto start = reverseEdge ? edge.b : edge.a;
                if (!length || *length <= 1e-6 || edge.piece < 0 || edge.piece >= document.pieces().size()
                    || edge.layer != Layer::Main
                    || (!section.edges.isEmpty() && QLineF(previous, start).length() > 1e-6))
                    return {};
                section.edges.append({index, *length, reverseEdge});
                section.lengthMm += *length;
                previous = reverseEdge ? edge.a : edge.b;
            }
        }
        return section;
    }
    QVector<qsizetype> ordered;
    for (const auto& name : names) {
        const auto index = indices.value(name, -1);
        if (index < 0)
            return {};
        ordered.append(index);
    }
    auto section = measureSeamSection(document, ordered);
    if (!section)
        return {};
    if (section->edges.front().index != ordered.front()
        || section->edges.front().reversed != reverseFirst) {
        std::ranges::reverse(section->edges);
        for (auto& edge : section->edges)
            edge.reversed = !edge.reversed;
    }
    for (qsizetype i = 0; i < ordered.size(); ++i) {
        if (section->edges[i].index != ordered[i])
            return {};
    }
    if (section->edges.front().reversed != reverseFirst)
        return {};
    const auto piece = document.entities()[ordered.front()].piece;
    if (piece < 0 || piece >= document.pieces().size())
        return {};
    return section;
}
}

SeamLinkReport PatternDocument::inspectSeamLinks() const {
    SeamLinkReport report;
    if (seamLinks_.isEmpty())
        return report;
    QHash<QString, qsizetype> indices;
    QHash<QString, QVector<qsizetype>> fragments;
    for (qsizetype i = 0; i < entities_.size(); ++i) {
        const auto& name = entities_[i].draftName;
        if (!entities_[i].seamSourceName.isEmpty())
            fragments[entities_[i].seamSourceName].append(i);
        if (!name.isEmpty())
            indices.insert(name, indices.contains(name) ? -1 : i);
    }
    struct WidthRange {
        double start, end, width;
        qsizetype link;
    };
    QHash<qsizetype, QVector<WidthRange>> overrides;
    using Intervals = QVector<QPair<double, double>>;
    const auto selected = [&](const auto& intervals, const auto& span) {
        return intervals.value(projectedSize_, intervals.value(QString{},
            Intervals{span.value(projectedSize_, span.value(QString{}, {0., 1.}))}));
    };
    const auto transportIntervals = [&](const SeamSection& section, const Intervals& intervals) {
        struct Segment {
            SeamEdge edge;
            double length;
            std::optional<Entity> source;
        };
        QVector<Segment> segments;
        double sourceLength = 0;
        bool transformed = false;
        for (const auto& part : section.edges) {
            const auto& edge = entities_[part.index];
            Segment segment{part, edge.seamSourceBridge ? 0. : part.lengthMm, {}};
            if (const auto& arc = edge.seamSourceArc) {
                segment.source = Entity{arc->curved ? Shape::Curve : Shape::Line, arc->a, arc->b, arc->control};
                segment.length = seamLength(*segment.source).value_or(segment.length);
            }
            transformed |= segment.source.has_value() || edge.seamSourceBridge;
            sourceLength += segment.length;
            segments.append(std::move(segment));
        }
        if (!transformed || sourceLength <= 0)
            return intervals;
        const auto project = [&](double fraction, bool beginning) {
            if (fraction <= 0 || fraction >= 1)
                return fraction;
            double remaining = fraction * sourceLength;
            double offset = 0;
            for (const auto& segment : segments) {
                if (segment.length > 0 && (remaining < segment.length - 1e-8 ||
                    (!beginning && remaining <= segment.length + 1e-8))) {
                    auto local = std::clamp(remaining / segment.length, 0., 1.);
                    const bool reversed = segment.edge.reversed;
                    if (segment.source) {
                        local = transportedArcFraction(*segment.source, entities_[segment.edge.index],
                                                       reversed ? 1 - local : local);
                        if (reversed)
                            local = 1 - local;
                    }
                    return std::clamp((offset + local * segment.edge.lengthMm) / section.lengthMm, 0., 1.);
                }
                remaining -= segment.length;
                offset += segment.edge.lengthMm;
            }
            return 1.;
        };
        Intervals result;
        for (const auto& [start, end] : intervals)
            result.append({project(start, true), project(end, false)});
        return result;
    };
    const auto covered = [](const Intervals& intervals) {
        double total = 0;
        for (const auto& [start, end] : intervals)
            total += end - start;
        return total;
    };
    const auto locate = [&](const SeamSection& section, const Intervals& intervals, double at)
            -> std::optional<std::pair<qsizetype, double>> {
        for (const auto& [start, end] : intervals) {
            if (at < end - start) {
                const auto fraction = start + at;
                if (const auto interior = section.notchAt(fraction))
                    return interior;
                // A synthetic split of one source edge may carry a mark on
                // its junction. An original junction remains ambiguous.
                double distance = 0;
                for (qsizetype i = 1; i < section.edges.size(); ++i) {
                    const auto& before = section.edges[i - 1];
                    const auto& after = section.edges[i];
                    distance += before.lengthMm;
                    if (std::abs(distance - fraction * section.lengthMm) > 1e-6)
                        continue;
                    const auto& source = entities_[before.index].seamSourceName;
                    if (!source.isEmpty() && source == entities_[after.index].seamSourceName)
                        return std::pair{after.index, after.reversed ? 1. : 0.};
                }
                return {};
            }
            at -= end - start;
        }
        return {};
    };
    for (const auto& link : seamLinks_) {
        auto& check = report.checks.emplaceBack();
        const auto first = resolveSection(*this, indices, fragments, link.first, link.reverseFirst);
        const auto second = resolveSection(*this, indices, fragments, link.second, link.reverseSecond);
        if (!first || !second) {
            check.error = QCoreApplication::translate("SeamLinks", "A linked seam edge is missing or the sewing chain changed.");
            continue;
        }
        const auto a = transportIntervals(*first, selected(link.firstIntervals, link.firstSpan));
        const auto b = transportIntervals(*second, selected(link.secondIntervals, link.secondSpan));
        const auto complete = [](const Intervals& intervals) {
            return intervals.size() == 1 && intervals.front().first == 0 && intervals.front().second == 1;
        };
        if (link.roundPairedEnds && (!complete(a) || !complete(b))) {
            check.error = QCoreApplication::translate("SeamLinks", "Paired corners require complete seam sections.");
            continue;
        }
        const auto aLength = covered(a), bLength = covered(b);
        check.firstMm = first->lengthMm * aLength;
        check.secondMm = second->lengthMm * bLength;
        check.withinTolerance = std::abs(check.secondMm - check.firstMm - link.targetEaseMm) <= link.toleranceMm;
        QVector<std::pair<qsizetype, double>> positions;
        for (int i = 1; i <= link.notchPairs; ++i) {
            const auto fraction = static_cast<double>(i) / (link.notchPairs + 1);
            const auto left = locate(*first, a, aLength * fraction);
            const auto right = locate(*second, b, bLength * fraction);
            if (!left || !right) {
                check.error = QCoreApplication::translate("SeamLinks", "A linked notch falls on a seam junction. Adjust the notch count or the seam.");
                break;
            }
            positions.append(*left);
            positions.append(*right);
        }
        if (!check.error.isEmpty())
            continue;
        const auto collect = [&](const SeamSection& section, const Intervals& intervals) {
            double offset = 0;
            for (const auto& edge : section.edges) {
                report.pieces.insert(entities_[edge.index].piece);
                if (link.allowanceMm) {
                    for (const auto& [start, end] : intervals) {
                        const auto lower = std::clamp((start * section.lengthMm - offset) / edge.lengthMm, 0., 1.);
                        const auto upper = std::clamp((end * section.lengthMm - offset) / edge.lengthMm, 0., 1.);
                        if (lower + 1e-9 < upper)
                            overrides[edge.index].append({edge.reversed ? 1 - upper : lower,
                                edge.reversed ? 1 - lower : upper, *link.allowanceMm, report.checks.size() - 1});
                    }
                }
                offset += edge.lengthMm;
            }
        };
        collect(*first, a);
        collect(*second, b);
        if (link.roundPairedEnds) {
            const auto collectCorners = [&](const SeamSection& section) {
                const auto& start = section.edges.front();
                const auto& end = section.edges.back();
                if (link.pairedCornerEnd != 2)
                    (start.reversed ? report.roundedEnds : report.roundedStarts).insert(start.index);
                if (link.pairedCornerEnd != 1)
                    (end.reversed ? report.roundedStarts : report.roundedEnds).insert(end.index);
            };
            collectCorners(*first);
            collectCorners(*second);
        }

        for (const auto& [index, fraction] : positions) {
            auto& notches = report.notches[index];
            if (std::ranges::none_of(notches, [fraction](double existing) {
                    return std::abs(existing - fraction) < 1e-9;
                }))
                notches.append(fraction);
        }
    }
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it) {
        const auto& entity = entities_[it.key()];
        const auto inherited = entity.seamAllowanceMm.value_or(pieces_[entity.piece].allowanceMm);
        const auto base = entity.allowanceProfiles.value(projectedSize_,
            entity.allowanceProfiles.value(QString{}, {{0., inherited}}));
        QVector<double> boundaries{0};
        for (const auto& [start, width] : base)
            boundaries.append(start);
        for (const auto& range : it.value()) {
            boundaries.append(range.start);
            if (range.end < 1)
                boundaries.append(range.end);
        }
        std::ranges::sort(boundaries);
        QVector<QPair<double, double>> profile;
        for (qsizetype i = 0; i < boundaries.size(); ++i) {
            const auto start = boundaries[i];
            const auto end = i + 1 < boundaries.size() ? boundaries[i + 1] : 1.;
            if (end - start <= 1e-9)
                continue;
            const auto middle = (start + end) / 2;
            double width = inherited;
            for (const auto& [at, value] : base) {
                if (at > middle)
                    break;
                width = value;
            }
            const WidthRange* first = nullptr;
            bool conflict = false;
            for (const auto& range : it.value()) {
                if (range.start <= middle && middle < range.end) {
                    if (!first)
                        first = &range;
                    conflict |= first->width != range.width;
                }
            }
            if (conflict) {
                for (const auto& range : it.value()) {
                    if (range.start <= middle && middle < range.end)
                        report.checks[range.link].error = QCoreApplication::translate("SeamLinks", "Conflicting seam allowances overlap on edge '%1'.").arg(entity.draftName);
                }
            } else if (first) {
                width = first->width;
            }
            if (profile.isEmpty() || profile.back().second != width)
                profile.append({profile.isEmpty() ? 0. : start, width});
        }
        if (profile.size() == 1)
            report.allowances.insert(it.key(), profile.front().second);
        else if (!profile.isEmpty())
            report.allowanceProfiles.insert(it.key(), profile);
    }
    return report;
}

bool PatternDocument::validateSeamLinks(QString* error) const {
    if (seamLinks_.isEmpty())
        return true;
    const auto validate = [&](const PatternDocument& pattern, const QString& size) {
        const auto report = pattern.inspectSeamLinks();
        if (report.checks.size() != seamLinks_.size()) {
            if (error)
                *error = QCoreApplication::translate("SeamLinks", "Size '%1': linked seams could not be recalculated.").arg(size);
            return false;
        }
        for (qsizetype i = 0; i < report.checks.size(); ++i) {
            if (!report.checks[i].error.isEmpty()) {
                if (error)
                    *error = QCoreApplication::translate("SeamLinks", "%1 · Seam link %2: %3").arg(size).arg(i + 1).arg(report.checks[i].error);
                return false;
            }
            if (!seamLinks_[i].gradedLengthMeasurement.isEmpty() && !report.checks[i].withinTolerance) {
                if (error)
                    *error = QCoreApplication::translate("SeamLinks", "%1 · Seam link %2: the fitted curve no longer matches its driving chain.")
                        .arg(size).arg(i + 1);
                return false;
            }
        }
        // Validate against the actual cutting contour, including the shared widths.
        for (qsizetype piece = 0; piece < pattern.pieces().size(); ++piece) {
            if (!report.pieces.contains(piece))
                continue;
            const auto geometry = analyzePiece(pattern, piece);
            if (geometry.error != ContourError::None || geometry.allowanceFailed) {
                if (error)
                    *error = QCoreApplication::translate("SeamLinks", "%1 · %2: a linked piece has an invalid contour or cut outline.")
                        .arg(size, pattern.pieces()[piece].name);
                return false;
            }
        }
        return true;
    };
    if (!validate(sizeCuts_.isEmpty() ? *this : gradedPattern(*this, {}), QCoreApplication::translate("SeamLinks", "Base pattern")))
        return false;
    for (const auto& size : production_.sizes) {
        if (!validate(gradedPattern(*this, size.name), size.name))
            return false;
    }
    return true;
}

bool PatternDocument::addSeamLink(SeamLink link, QString* error) {
    if (!validSeamLink(link) || seamLinks_.contains(link)) {
        if (error)
            *error = QCoreApplication::translate("SeamLinks", "A seam link needs distinct named edges and valid settings and must be unique.");
        return false;
    }
    if (!link.gradedLengthMeasurement.isEmpty()
        && (std::ranges::find(draft_.measurements, link.gradedLengthMeasurement, &Measurement::name) == draft_.measurements.end()
            || std::ranges::any_of(seamLinks_, [&](const auto& previous) {
                return previous.gradedLengthMeasurement == link.gradedLengthMeasurement;
            }))) {
        if (error)
            *error = QCoreApplication::translate("SeamLinks", "A graded seam needs its own existing draft measurement.");
        return false;
    }
    auto candidate = *this;
    candidate.seamLinks_.append(std::move(link));
    if (!candidate.validateSeamLinks(error))
        return false;
    seamLinks_ = std::move(candidate.seamLinks_);
    if (error)
        error->clear();
    return true;
}

bool PatternDocument::editSeamLink(qsizetype index, SeamLink link, QString* error) {
    if (index < 0 || index >= seamLinks_.size()
        || !validSeamLink(link) || (seamLinks_[index] != link && seamLinks_.contains(link))) {
        if (error)
            *error = QCoreApplication::translate("SeamLinks", "Choose an existing seam link and unique valid settings.");
        return false;
    }
    auto candidate = *this;
    candidate.seamLinks_[index] = std::move(link);
    if (!candidate.validateSeamLinks(error))
        return false;
    seamLinks_ = std::move(candidate.seamLinks_);
    if (error)
        error->clear();
    return true;
}

bool PatternDocument::removeSeamLink(qsizetype index) {
    if (index < 0 || index >= seamLinks_.size())
        return false;
    seamLinks_.removeAt(index);
    return true;
}
}
