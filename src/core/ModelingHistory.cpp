#include "ContourModeling.h"
#include <QCoreApplication>
#include "Production.h"
#include "PieceMarkings.h"

#include <QHash>
#include <QLineF>
#include <QSet>
#include <QTransform>
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <utility>

namespace opc {
namespace {
constexpr std::array operationKeys{
    std::pair{ContourOperation::SpreadAtCrossing, "spread-at-crossing"},
    std::pair{ContourOperation::FreeAllowanceT, "free-allowance-t"},
    std::pair{ContourOperation::Cut, "cut"},
    std::pair{ContourOperation::Spread, "spread"},
    std::pair{ContourOperation::TransferDartToOutlet, "transfer-dart"},
    std::pair{ContourOperation::MoveOpenDart, "move-open-dart"},
    std::pair{ContourOperation::SplitDart, "split-dart"},
    std::pair{ContourOperation::MergeDarts, "merge-darts"},
    std::pair{ContourOperation::Pleat, "pleat"},
    std::pair{ContourOperation::PleatWithTabs, "pleat-with-tabs"},
    std::pair{ContourOperation::Gather, "gather"},
    std::pair{ContourOperation::Relief, "relief"},
    std::pair{ContourOperation::Yoke, "yoke"},
};

bool placed(const ProductionData& production, qsizetype piece) {
    return std::ranges::any_of(production.placements, [piece](const auto& p) { return p.piece == piece; });
}

QVector<QString> pieceObjects(const QVector<Entity>& entities, qsizetype piece) {
    QVector<QString> names;
    for (const auto& entity : entities) {
        if (entity.piece == piece && !isDrillPoint(entity)
            && !(entity.layer == Layer::Construction && entity.dxfLayer == pieceSymbolLayer))
            names.append(entity.draftName);
    }
    std::ranges::sort(names);
    return names;
}

// Record which named endpoints meet, and the order in which each oriented edge
// meets the guide ends. This guards the identity of output edges as sizes change.
QVector<QString> boundaryTopology(const PatternDocument& source, const QVector<qsizetype>& guides) {
    constexpr double tolerance = 1e-6;
    const auto& entities = source.entities();
    QVector<QString> topology;
    for (const auto& edge : entities) {
        if (edge.layer != Layer::Main)
            continue;
        const auto direction = edge.b - edge.a;
        const double length = std::hypot(direction.x(), direction.y());
        if (length <= tolerance)
            return {};
        const auto unit = direction / length;
        QVector<std::pair<double, QString>> hits;
        const auto endpoint = [&](QPointF point, const QString& id, bool interior) {
            const auto offset = point - edge.a;
            const auto distance = QPointF::dotProduct(offset, unit);
            const QPointF projection = edge.a + distance * unit;
            if (QLineF(point, edge.a).length() <= tolerance)
                hits.append({0, id});
            else if (QLineF(point, edge.b).length() <= tolerance)
                hits.append({length, id});
            else if (interior) {
                if (edge.shape == Shape::Curve) {
                    if (const auto t = contourEdgeParameter(edge, point))
                        hits.append({*t * length, id});
                } else if (distance > tolerance && distance < length - tolerance
                           && QLineF(point, projection).length() <= tolerance) {
                    hits.append({distance, id});
                }
            }
        };
        for (qsizetype i = 0; i < entities.size(); ++i) {
            const auto& other = entities[i];
            if (other.layer == Layer::Main) {
                endpoint(other.a, QStringLiteral("e%1a").arg(i), false);
                endpoint(other.b, QStringLiteral("e%1b").arg(i), false);
            }
        }
        for (qsizetype i = 0; i < guides.size(); ++i) {
            const auto& guide = entities[guides[i]];
            endpoint(guide.a, QStringLiteral("g%1a").arg(i), true);
            endpoint(guide.b, QStringLiteral("g%1b").arg(i), true);
        }
        std::ranges::sort(hits);
        QStringList order;
        for (const auto& hit : hits)
            order.append(hit.second);
        topology.append(order.join(u','));
    }
    return topology;
}
}

QString contourOperationKey(ContourOperation operation) {
    for (const auto& [value, key] : operationKeys) {
        if (value == operation)
            return QString::fromLatin1(key);
    }
    return {};
}

std::optional<ContourOperation> contourOperationFromKey(const QString& key) {
    for (const auto& [value, name] : operationKeys) {
        if (key == QLatin1String(name))
            return value;
    }
    return {};
}

bool PatternDocument::appendSilhouette(qsizetype piece, double axisFraction, double topScale,
                                       double bottomScale, QString* error, double lengthScale) {
    if (piece < 0 || piece >= pieces_.size() || placed(production_, piece)) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", "Choose a formula piece without fabric placements.");
        return false;
    }

    ModelingStep step{pieceObjects(entities_, piece), axisFraction, topScale, bottomScale};
    auto candidate = *this;
    step.lengthScale = lengthScale;
    candidate.history_.append(std::move(step));
    if (!candidate.setParametricDraft(draft_, error))
        return false;
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::hasContourHistory() const {
    return !hiddenSources_.isEmpty() || std::ranges::any_of(history_, [](const auto& step) {
        return step.contour == ContourOperation::FreeAllowanceT;
    });
}

bool PatternDocument::appendContour(qsizetype piece, ContourOperation operation,
                                    const QVector<qsizetype>& guides, double spreadMm, QString* error, const QString& spreadFormula,
                                    const std::optional<QVector<QString>>& followingGuides,
                                    const QVector<double>& outletWeights, int identity) {
    const auto fail = [error](const QString& message) {
        if (error)
            *error = message;
        return false;
    };
    if (piece < 0 || piece >= pieces_.size() || placed(production_, piece))
        return fail(QCoreApplication::translate("ModelingHistory", "Choose a formula piece without fabric placements."));
    if (!pieces_[piece].notches.isEmpty())
        return fail(QCoreApplication::translate("ModelingHistory", "Clear perimeter notches before changing the contour."));
    if (!std::isfinite(spreadMm) || spreadMm < 0)
        return fail(QCoreApplication::translate("ModelingHistory", "Invalid modeling width."));
    if (contourOperationKey(operation).isEmpty())
        return fail(QCoreApplication::translate("ModelingHistory", "Unknown contour operation."));

    ModelingStep step;
    step.objects = pieceObjects(entities_, piece);
    step.contour = operation;
    step.spreadMm = spreadMm;
    step.spreadFormula = spreadFormula.trimmed();
    step.followingGuides = followingGuides;
    step.outletWeights = outletWeights;
    step.preserveSpreadEdges = operation == ContourOperation::Spread &&
        std::ranges::any_of(entities_, [&](const auto& entity) {
            return entity.piece == piece && entity.layer == Layer::Main &&
                (entity.seamAllowanceMm || !entity.seamNotches.isEmpty() || !entity.seamSymbols.isEmpty()
                    || !entity.gradedMarks.isEmpty() || !entity.allowanceProfiles.isEmpty() ||
                    entity.bevelAtStart || entity.bevelAtEnd ||
                    std::ranges::any_of(seamLinks_, [&](const auto& link) {
                        return link.first.contains(entity.draftName) || link.second.contains(entity.draftName);
                    }));
        });
    QSet<qsizetype> identities;
    for (qsizetype i = 0; i < history_.size(); ++i) {
        if (history_[i].contour)
            identities.insert(history_[i].outputIdentity(i));
    }
    if (identity < 0 || (identity && identities.contains(identity)))
        return fail(QCoreApplication::translate("ModelingHistory", "Invalid contour modeling step."));
    if (!identity && identities.contains(history_.size() + 1)) {
        auto available = history_.size() + 2;
        while (identities.contains(available))
            ++available;
        identity = int(available);
    }
    step.identity = identity;

    if (!step.spreadFormula.isEmpty() && !usesSpreadWidth(operation))
        return fail(QCoreApplication::translate("ModelingHistory", "A width formula requires a spread, pleat or gather."));
    for (auto index : guides) {
        if (index < 0 || index >= entities_.size() || entities_[index].draftName.isEmpty())
            return fail(QCoreApplication::translate("ModelingHistory", "Choose named formula objects for the modeling guides."));
        step.guides.append(entities_[index].draftName);
    }

    auto candidate = *this;
    if (dividesPiece(operation)) {
        auto panel = pieces_[piece];
        panel.name += operation == ContourOperation::Yoke ? QStringLiteral(" · Yoke")
            : operation == ContourOperation::Relief ? QStringLiteral(" · Relief panel") : QStringLiteral(" · B");
        step.secondPiece = candidate.pieces_.size();
        candidate.pieces_.append(panel);
    }
    candidate.history_.append(step);
    // Capture connectivity from a replay of the formulas, including prior steps.
    if (!candidate.captureContourTopology(step, error))
        return false;
    candidate.history_.last().topology = step.topology;
    for (const auto& entity : entities_) {
        if (operation != ContourOperation::FreeAllowanceT && !entity.draftName.isEmpty() && !entity.draftName.startsWith(u'@')
            && (step.objects.contains(entity.draftName) || step.guides.contains(entity.draftName))
            && (!followingGuides || !followingGuides->contains(entity.draftName))) {
            SourceBinding binding{entity.draftName, entity.piece, entity.layer};
            if ((operation == ContourOperation::Spread || operation == ContourOperation::SpreadAtCrossing)
                && entity.layer == Layer::Main && (entity.shape == Shape::Line || entity.shape == Shape::Curve) &&
                (entity.seamAllowanceMm || !entity.seamNotches.isEmpty() || !entity.seamSymbols.isEmpty()
                    || !entity.gradedMarks.isEmpty() || !entity.allowanceProfiles.isEmpty() || entity.bevelAtStart || entity.bevelAtEnd))
                binding.edgeMetadata = entity;
            candidate.hiddenSources_.append(std::move(binding));
        }
    }
    if (!candidate.setParametricDraft(draft_, error))
        return false;
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::appendDrape(qsizetype piece, const QVector<QString>& guides,
                                  const QVector<double>& widths, ContourOperation finish, QString* error) {
    QVector<QString> formulas;
    for (const auto width : widths)
        formulas.append(QString::number(width, 'g', 17));
    return appendDrapeFormulas(piece, guides, formulas, finish, error);
}

bool PatternDocument::appendDrapeFormulas(qsizetype piece, const QVector<QString>& guides,
                                          const QVector<QString>& widths, ContourOperation finish, QString* error) {
    QVector<ContourOperation> operations(guides.size(), ContourOperation::Spread);
    if (!operations.isEmpty())
        operations.last() = finish;
    return appendDrapeFormulas(piece, guides, widths, operations, error);
}

bool PatternDocument::appendDrapeFormulas(qsizetype piece, const QVector<QString>& guides,
                                          const QVector<QString>& widths,
                                          const QVector<ContourOperation>& operations, QString* error) {
    if (guides.size() < 2 || guides.size() != widths.size() || guides.size() != operations.size()
        || !std::ranges::all_of(operations, usesSpreadWidth)) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", "Choose at least two named slash guides and give each a width.");
        return false;
    }
    auto candidate = *this;
    for (qsizetype i = 0; i < guides.size(); ++i) {
        const auto& objects = candidate.entities();
        const auto guide = std::ranges::find(objects, guides[i], &Entity::draftName);
        if (guides[i].isEmpty() || guide == objects.end()) {
            if (error)
                *error = QCoreApplication::translate("ModelingHistory", "Slash %1: the guide is missing or already consumed.").arg(i + 1);
            return false;
        }
        const auto following = guides.sliced(i + 1);
        QString stepError;
        const auto width = widths[i].trimmed();
        if (width.isEmpty()) {
            if (error)
                *error = QCoreApplication::translate("ModelingHistory", "Slash %1: enter a width or formula.").arg(i + 1);
            return false;
        }
        bool constant;
        const auto number = width.toDouble(&constant);
        if (!candidate.appendContour(piece, operations[i], {guide - objects.begin()},
                                     constant ? number : 0, &stepError, constant ? QString{} : width, following)) {
            if (error)
                *error = QCoreApplication::translate("ModelingHistory", "Slash %1 (%2): %3").arg(i + 1).arg(guides[i], stepError);
            return false;
        }
    }
    if (!candidate.validateParametricSizes(candidate.production(), error))
        return false;
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::appendDistributedDrape(qsizetype piece, const QVector<QString>& guides, const QString& total,
                                             const QVector<double>& weights, const QVector<ContourOperation>& operations,
                                             QString* error) {
    const auto sum = std::accumulate(weights.cbegin(), weights.cend(), 0.0);
    if (total.trimmed().isEmpty() || guides.size() != weights.size() || !std::isfinite(sum)
        || !std::ranges::all_of(weights, [](double weight) { return std::isfinite(weight) && weight > 0; })) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", "Enter a total width formula and a positive weight for each slash.");
        return false;
    }
    QVector<QString> expressions;
    expressions.reserve(weights.size());
    for (const double weight : weights)
        expressions.append(QStringLiteral("(%1)*%2").arg(total.trimmed(), QString::number(weight / sum, 'g', 17)));
    return appendDrapeFormulas(piece, guides, expressions, operations, error);
}

bool PatternDocument::appendRotation(const QVector<qsizetype>& selection, qsizetype pivot,
                                     double degrees, QString* error) {
    const auto fail = [error](const QString& message) {
        if (error)
            *error = message;
        return false;
    };
    if (!production_.placements.isEmpty())
        return fail(QCoreApplication::translate("ModelingHistory", "Clear the fabric layout before adding a rotation."));
    if (pivot < 0 || pivot >= entities_.size() || entities_[pivot].draftName.isEmpty())
        return fail(QCoreApplication::translate("ModelingHistory", "Choose a named formula point as the rotation pivot."));

    ModelingStep step;
    step.rotationPivot = entities_[pivot].draftName;
    step.rotationDegrees = degrees;
    for (const auto index : selection) {
        if (index < 0 || index >= entities_.size() || entities_[index].draftName.isEmpty())
            return fail(QCoreApplication::translate("ModelingHistory", "Select named formula construction objects to rotate."));
        step.objects.append(entities_[index].draftName);
    }
    std::ranges::sort(step.objects);
    auto candidate = *this;
    candidate.history_.append(std::move(step));
    if (!candidate.setParametricDraft(draft_, error))
        return false;
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::applyModelingSequence(const PatternDocument& source, QString* error) {
    const auto fail = [error](const QString& message) {
        if (error)
            *error = message;
        return false;
    };
    if (history_.size() >= source.history_.size())
        return fail(QCoreApplication::translate("ModelingHistory", "В исходном проекте нет дополнительных операций."));
    if (!std::equal(history_.cbegin(), history_.cend(), source.history_.cbegin()))
        return fail(QCoreApplication::translate("ModelingHistory", "История текущего проекта должна совпадать с началом исходной истории."));
    if (!production_.placements.isEmpty())
        return fail(QCoreApplication::translate("ModelingHistory", "Перед применением операций очистите раскладку."));

    auto candidate = *this;
    const auto findObject = [&candidate](const QString& name) -> qsizetype {
        const auto found = std::ranges::find(std::as_const(candidate.entities_), name, &Entity::draftName);
        return found == candidate.entities_.cend() ? -1 : found - candidate.entities_.cbegin();
    };
    for (qsizetype i = history_.size(); i < source.history_.size(); ++i) {
        const auto& step = source.history_[i];
        QString detail;
        const auto stepError = [&](const QString& message) {
            return fail(QCoreApplication::translate("ModelingHistory", "Операция %1: %2").arg(i + 1).arg(message));
        };
        if (!step.rotationPivot.isEmpty()) {
            QVector<qsizetype> selection;
            for (const auto& name : step.objects)
                selection.append(findObject(name));
            if (!candidate.appendRotation(selection, findObject(step.rotationPivot), step.rotationDegrees, &detail))
                return stepError(detail);
            continue;
        }

        const auto anchor = step.objects.isEmpty() ? -1 : findObject(step.objects.front());
        if (anchor < 0)
            return stepError(QStringLiteral("Не найдена исходная геометрия."));
        const auto piece = candidate.entities_[anchor].piece;
        auto names = step.objects;
        std::ranges::sort(names);
        if (piece < 0 || names != pieceObjects(candidate.entities_, piece))
            return stepError(QStringLiteral("Состав именованных объектов детали изменился."));
        if (!step.contour) {
            if (!candidate.appendSilhouette(piece, step.axisFraction, step.topScale, step.bottomScale,
                                            &detail, step.lengthScale))
                return stepError(detail);
            continue;
        }

        QVector<qsizetype> guides;
        for (const auto& name : step.guides)
            guides.append(findObject(name));
        if (!candidate.appendContour(piece, *step.contour, guides, step.spreadMm, &detail, step.spreadFormula, step.followingGuides, step.outletWeights, step.identity))
            return stepError(detail);
        if (candidate.history_.back().topology != step.topology)
            return stepError(QStringLiteral("Связи между контуром и направляющими изменились."));
        if (!step.edgeShapes.isEmpty()) {
            candidate.history_.back().edgeShapes = step.edgeShapes;
            if (!candidate.setParametricDraft(candidate.draft_, &detail))
                return stepError(detail);
        }
    }
    *this = std::move(candidate);
    if (error)
        error->clear();
    return true;
}

bool PatternDocument::editModelingStep(qsizetype index, const ModelingStep& settings, QString* error) {
    const auto fail = [error](const QString& message) {
        if (error)
            *error = message;
        return false;
    };
    if (index < 0 || index >= history_.size())
        return fail(QCoreApplication::translate("ModelingHistory", "Choose a modeling step."));
    auto candidate = *this;
    auto& step = candidate.history_[index];
    if (!step.rotationPivot.isEmpty()) {
        if (!settings.rotationPivot.isEmpty())
            step.rotationPivot = settings.rotationPivot;
        step.rotationDegrees = settings.rotationDegrees;
    } else if (!step.contour) {
        step.axisFraction = settings.axisFraction;
        step.topScale = settings.topScale;
        step.bottomScale = settings.bottomScale;
        step.lengthScale = settings.lengthScale;
    } else if (usesSpreadWidth(*step.contour) || *step.contour == ContourOperation::SplitDart) {
        step.spreadMm = settings.spreadMm;
        step.outletWeights = settings.outletWeights;
        step.spreadFormula = settings.spreadFormula.trimmed();
        if (!step.spreadFormula.isEmpty() && !usesSpreadWidth(*step.contour))
            return fail(QCoreApplication::translate("ModelingHistory", "A width formula requires a spread, pleat or gather."));
    } else {
        return fail(QCoreApplication::translate("ModelingHistory", "This step has no numeric settings."));
    }
    if (step == history_[index]) {
        if (error)
            error->clear();
        return true;
    }
    if (!production_.placements.isEmpty())
        return fail(QCoreApplication::translate("ModelingHistory", "Clear the fabric layout before editing the construction history."));
    if (!candidate.setParametricDraft(draft_, error))
        return false;
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::reshapeContourOutput(const QString& name, double riseMm, double fraction, QString* error) {
    auto candidate = *this;
    for (qsizetype i = 0; i < history_.size(); ++i) {
        auto& step = candidate.history_[i];
        const auto prefix = QStringLiteral("@%1:").arg(step.outputIdentity(i));
        if (!step.contour || !name.startsWith(prefix))
            continue;
        step.edgeShapes.insert(name, QPointF(riseMm, fraction));
        if (!candidate.setParametricDraft(draft_, error))
            return false;
        *this = std::move(candidate);
        return true;
    }
    if (error)
        *error = QCoreApplication::translate("ModelingHistory", "The procedural edge has no editable producer.");
    return false;
}

bool PatternDocument::repeatContourStep(qsizetype index, qsizetype piece, const QVector<qsizetype>& selection, QString* error) {
    if (index >= 0 && index < history_.size()) {
        const auto step = history_[index];
        if (step.contour == ContourOperation::FreeAllowanceT)
            return appendContour(piece, *step.contour, selection, 0, error);
        const auto transported = step.followingGuides ? step.followingGuides->size() : 0;
        if (step.contour && selection.size() == step.guides.size() + transported) {
            const QSet<qsizetype> unique(selection.begin(), selection.end());
            if (unique.size() == selection.size()
                && std::ranges::all_of(selection, [this](qsizetype i) {
                    return i >= 0 && i < entities_.size() && entities_[i].layer == Layer::Construction
                        && !entities_[i].draftName.isEmpty();
                })) {
                auto following = step.followingGuides;
                if (following) {
                    following->clear();
                    for (const auto i : selection.sliced(step.guides.size()))
                        following->append(entities_[i].draftName);
                }
                return appendContour(piece, *step.contour, selection.first(step.guides.size()), step.spreadMm, error,
                                     step.spreadFormula, following, step.outletWeights);
            }
        }
    }
    if (error)
        *error = QCoreApplication::translate("ModelingHistory", "Choose distinct named replacements for all guides.");
    return false;
}

bool PatternDocument::removeModelingPanel(qsizetype piece, QString* error) {
    const bool occupied = piece >= pieces_.size() || placed(production_, piece)
        || std::ranges::any_of(production_.rules, [piece](const auto& rule) { return rule.piece == piece; })
        || std::ranges::any_of(entities_, [piece](const auto& entity) {
            return entity.piece == piece && !entity.draftName.startsWith(u'@');
        })
        || std::ranges::any_of(hiddenSources_, [piece](const auto& binding) { return binding.piece == piece; })
        || isSizeCutPiece(piece);
    if (occupied) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", "Remove the extra panel's manual objects, grade rules and placements first.");
        return false;
    }
    const auto remap = [piece](qsizetype& index) {
        if (index > piece)
            --index;
    };
    pieces_.removeAt(piece);
    production_.removePiece(piece);
    entities_.removeIf([piece](const auto& entity) { return entity.piece == piece; });
    for (auto& entity : entities_)
        remap(entity.piece);
    for (auto& binding : hiddenSources_)
        remap(binding.piece);
    for (auto& step : history_)
        remap(step.secondPiece);
    for (auto& step : sizeCuts_) {
        remap(step.piece);
        for (auto& panel : step.panels)
            remap(panel);
        decltype(step.silhouettes) shapes;
        for (auto entry = step.silhouettes.cbegin(); entry != step.silhouettes.cend(); ++entry) {
            auto index = entry.key();
            remap(index);
            shapes.insert(index, entry.value());
        }
        step.silhouettes = std::move(shapes);
    }
    return true;
}

bool PatternDocument::changeModelingHistory(qsizetype index, HistoryChange change, QString* error) {
    const auto fail = [error](const char* message) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", message);
        return false;
    };
    if (index < 0 || index >= history_.size())
        return fail(QT_TRANSLATE_NOOP("ModelingHistory", "Choose a modeling step."));
    if (!production_.placements.isEmpty())
        return fail(QT_TRANSLATE_NOOP("ModelingHistory", "Clear the fabric layout before editing the construction history."));
    if (change == HistoryChange::Delete && index == history_.size() - 1)
        return removeLastModelingStep(error);
    auto candidate = *this;
    auto& steps = candidate.history_;
    // Freeze legacy output names before changing step positions.
    for (qsizetype i = 0; i < steps.size(); ++i) {
        if (steps[i].contour && !steps[i].identity)
            steps[i].identity = int(i + 1);
    }
    if (change == HistoryChange::MoveEarlier || change == HistoryChange::MoveLater) {
        const auto adjacent = index + (change == HistoryChange::MoveEarlier ? -1 : 1);
        if (adjacent < 0 || adjacent >= steps.size())
            return fail(QT_TRANSLATE_NOOP("ModelingHistory", "The step cannot move past this boundary."));
        steps.swapItemsAt(index, adjacent);
    } else {
        if (steps[index].contour && change == HistoryChange::Duplicate)
            return fail(QT_TRANSLATE_NOOP("ModelingHistory", "This edit would change the identity of a contour operation."));
        if (change == HistoryChange::Duplicate) {
            const auto copy = steps[index];
            steps.insert(index + 1, copy);
        } else {
            const auto removed = steps.takeAt(index);
            if (removed.secondPiece >= 0 && !candidate.removeModelingPanel(removed.secondPiece, error))
                return false;
        }
    }
    if (!candidate.setParametricDraft(draft_, error))
        return false;
    candidate.hiddenSources_.removeIf([&](const SourceBinding& source) {
        return std::ranges::find(candidate.entities_, source.name, &Entity::draftName) != candidate.entities_.end();
    });
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::removeLastModelingStep(QString* error) {
    if (history_.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", "There is no modeling step to remove.");
        return false;
    }
    auto candidate = *this;
    const auto removed = candidate.history_.takeLast();
    if (!removed.rotationPivot.isEmpty() && !production_.placements.isEmpty()) {
        if (error)
            *error = QCoreApplication::translate("ModelingHistory", "Clear the fabric layout before removing the rotation.");
        return false;
    }
    if (removed.secondPiece >= 0 && !candidate.removeModelingPanel(removed.secondPiece, error))
        return false;
    if (!candidate.setParametricDraft(draft_, error))
        return false;
    candidate.hiddenSources_.removeIf([&](const SourceBinding& source) {
        return std::ranges::find(candidate.entities_, source.name, &Entity::draftName) != candidate.entities_.end();
    });
    *this = std::move(candidate);
    return true;
}

bool PatternDocument::replayModeling(QVector<Entity>& entities, const ProductionData& production,
                                    const ParametricDraft& draft, QString* error, ModelingStep* capture, const QString& size) const {
    QHash<QString, Entity> outputMetadata;
    if (hasContourHistory()) {
        for (const auto& entity : entities_) {
            if (entity.draftName.startsWith(u'@'))
                outputMetadata.insert(entity.draftName, entity);
        }
    }
    for (qsizetype i = 0; i < history_.size(); ++i) {
        const auto& step = history_[i];
        const auto fail = [&](const QString& detail) {
            if (error)
                *error = QCoreApplication::translate("ModelingHistory", "Modeling step %1 (%2): %3").arg(i + 1)
                    .arg(!step.rotationPivot.isEmpty() ? QStringLiteral("rotate-construction")
                         : step.contour ? contourOperationKey(*step.contour) : QStringLiteral("silhouette"), detail);
            return false;
        };
        if (step.objects.isEmpty())
            return fail(QCoreApplication::translate("ModelingHistory", "No named source objects."));
        QHash<QString, qsizetype> objects;
        for (qsizetype j = 0; j < entities.size(); ++j) {
            if (!entities[j].draftName.isEmpty())
                objects.insert(entities[j].draftName, j);
        }
        if (!step.rotationPivot.isEmpty()) {
            if (!std::isfinite(step.rotationDegrees) || std::abs(step.rotationDegrees) > 360)
                return fail(QCoreApplication::translate("ModelingHistory", "Enter an angle from −360 to 360 degrees."));
            const auto pivotIndex = objects.value(step.rotationPivot, -1);
            if (pivotIndex < 0 || entities[pivotIndex].shape != Shape::Point)
                return fail(QCoreApplication::translate("ModelingHistory", "Rotation pivot '%1' is missing or is no longer a point.")
                            .arg(step.rotationPivot));
            const auto pivot = entities[pivotIndex];
            QTransform rotation;
            rotation.rotate(step.rotationDegrees);
            const auto map = [&](QPointF point) { return pivot.a + rotation.map(point - pivot.a); };
            QSet<QString> rotated;
            for (const auto& name : step.objects) {
                const auto index = objects.value(name, -1);
                if (index < 0 || name == step.rotationPivot || rotated.contains(name))
                    return fail(QCoreApplication::translate("ModelingHistory", "Invalid rotation target '%1'.").arg(name));
                auto& entity = entities[index];
                if (entity.layer != Layer::Construction
                    || (entity.shape != Shape::Point && entity.shape != Shape::Line && entity.shape != Shape::Curve))
                    return fail(QCoreApplication::translate("ModelingHistory", "'%1' must be a construction point, line or curve.").arg(name));
                if (pivot.piece >= 0 && entity.piece != pivot.piece)
                    return fail(QCoreApplication::translate("ModelingHistory", "Choose an unassigned pivot or a pivot on the target's piece."));
                if (std::ranges::any_of(production.rules, [&](const auto& rule) {
                        return rule.piece == entity.piece || rule.piece == pivot.piece;
                    }))
                    return fail(QCoreApplication::translate("ModelingHistory", "Use measurement grading for the pivot and the rotated objects."));
                entity.a = map(entity.a);
                entity.b = entity.shape == Shape::Point ? entity.a : map(entity.b);
                if (entity.shape == Shape::Curve)
                    entity.control = map(entity.control);
                rotated.insert(name);
            }
            continue;
        }

        if (step.contour == ContourOperation::FreeAllowanceT) {
            if (step.guides.size() != 2 || step.secondPiece != -1 || !step.edgeShapes.isEmpty())
                return fail(QCoreApplication::translate("ModelingHistory", "Invalid free T junction."));
            const auto boundary = objects.value(step.guides[0], -1);
            const auto guide = objects.value(step.guides[1], -1);
            auto view = *this;
            view.entities_ = entities;
            view.projectedSize_ = size;
            if (!size.isEmpty()) {
                for (auto& edge : view.entities_) {
                    if (edge.allowanceProfiles.contains(size))
                        edge.allowanceProfiles[QString{}] = edge.allowanceProfiles.value(size);
                }
            }
            const auto piece = boundary >= 0 ? entities[boundary].piece : -1;
            auto result = freeAllowanceT(view, piece, boundary, guide);
            if (!result)
                return fail(QCoreApplication::translate("ModelingHistory", "The directed guide must leave the piece through the selected seam and meet a valid cut outline."));
            const QStringList topology{QStringLiteral("free-allowance-t")};
            if (capture && i == history_.size() - 1)
                capture->topology = topology;
            else if (step.topology != topology)
                return fail(QCoreApplication::translate("ModelingHistory", "Invalid free T junction."));
            result->draftName = QStringLiteral("@%1:1").arg(step.outputIdentity(i));
            entities.append(std::move(*result));
            continue;
        }

        const auto anchor = objects.value(step.objects.first(), -1);
        if (anchor < 0)
            return fail(QCoreApplication::translate("ModelingHistory", "Source object '%1' is missing.").arg(step.objects.first()));
        const auto piece = entities[anchor].piece;
        auto names = step.objects;
        std::ranges::sort(names);
        if (piece < 0 || piece >= pieces_.size() || names != pieceObjects(entities, piece)
            || names.first().isEmpty() || std::adjacent_find(names.begin(), names.end()) != names.end())
            return fail(QCoreApplication::translate("ModelingHistory", "The piece's named object membership changed."));

        const auto hasRules = [&](qsizetype p) {
            return std::ranges::any_of(production.rules, [p](const auto& rule) { return rule.piece == p; });
        };
        if (hasRules(piece) || (step.secondPiece >= 0 && hasRules(step.secondPiece)))
            return fail(QCoreApplication::translate("ModelingHistory", "Use size measurements for this piece. Remove its manual grade rules."));

        PatternDocument working;
        working.pieces().append(pieces_[piece]);
        QVector<qsizetype> indices;
        QVector<qsizetype> guideIndices;
        QHash<QString, qsizetype> local;
        const auto append = [&](qsizetype index) {
            auto entity = entities[index];
            local.insert(entity.draftName, working.entities().size());
            indices.append(index);
            entity.piece = entity.piece == piece ? 0 : -1;
            if ((step.contour == ContourOperation::SpreadAtCrossing || step.preserveSpreadEdges) && entity.layer == Layer::Main
                && entity.seamSourceName.isEmpty())
                entity.seamSourceName = entity.draftName;
            entity.draftName.clear();
            working.insert(working.entities().size(), entity);
        };
        QVector<qsizetype> toTransport;
        for (const auto& name : step.objects) {
            const auto index = objects.value(name);
            const auto& entity = entities[index];
            if (step.followingGuides && entity.layer == Layer::Construction
                && (step.followingGuides->contains(name) || name.startsWith(u'@'))
                && !step.guides.contains(name)) {
                toTransport.append(index);
                continue;
            }
            append(index);
        }
        if (step.followingGuides) {
            QSet<QString> seen;
            for (const auto& name : *step.followingGuides) {
                const auto index = objects.value(name, -1);
                if (index < 0 || seen.contains(name) || step.guides.contains(name)
                    || entities[index].layer != Layer::Construction
                    || (entities[index].piece != piece && entities[index].piece != -1))
                    return fail(QCoreApplication::translate("ModelingHistory", "Invalid or repeated following guide '%1'.").arg(name));
                seen.insert(name);
                if (entities[index].piece == -1)
                    toTransport.append(index);
            }
        }
        if (!step.contour) {
            if (!(step.axisFraction >= 0 && step.axisFraction <= 1))
                return fail(QCoreApplication::translate("ModelingHistory", "Invalid axis."));
            for (const auto& entity : working.entities()) {
                if (entity.shape != Shape::Line && entity.shape != Shape::Curve && entity.shape != Shape::Point)
                    return fail(QCoreApplication::translate("ModelingHistory", "The piece must contain formula lines, curves or points."));
            }
            const auto bounds = analyzePiece(working, 0).bounds;
            const auto result = shapeSilhouette(working, 0, std::lerp(bounds.left(), bounds.right(), step.axisFraction),
                                                step.topScale, step.bottomScale, step.lengthScale);
            if (!result.edit)
                return fail(result.error);
            for (qsizetype j = 0; j < indices.size(); ++j) {
                const auto& shaped = result.edit->document.entities()[j];
                auto& entity = entities[indices[j]];
                entity.a = shaped.a;
                entity.b = shaped.b;
                entity.control = shaped.control;
            }
            continue;
        }

        for (const auto& name : step.guides) {
            const auto index = objects.value(name, -1);
            if (index < 0 || (entities[index].piece != -1 && entities[index].piece != piece))
                return fail(QCoreApplication::translate("ModelingHistory", "Guide '%1' is missing or belongs to a different piece.").arg(name));
            if (!local.contains(name))
                append(index);
            guideIndices.append(local.value(name));
        }
        for (qsizetype j = 0; j < working.entities().size(); ++j) {
            const auto& entity = working.entities()[j];
            if (entity.shape != Shape::Line && !(supportsCurvedBoundary(*step.contour)
                && entity.shape == Shape::Curve))
                return fail(QCoreApplication::translate("ModelingHistory", "Contour history requires compatible source edges and guides."));
        }

        const auto target = step.secondPiece;
        const bool split = dividesPiece(*step.contour);
        if ((split && (target <= piece || target >= pieces_.size())) || (!split && target != -1))
            return fail(QCoreApplication::translate("ModelingHistory", "Invalid output piece."));
        if (split && (std::ranges::any_of(entities, [target](const auto& e) { return e.piece == target; })
                      || pieces_[target].allowanceMm < 0))
            return fail(QCoreApplication::translate("ModelingHistory", "The output piece must be reserved for this step."));

        working.pieces()[0].notches.clear();
        working.pieces()[0].allowanceMm = 0;
        auto width = step.spreadMm;
        if (!step.spreadFormula.isEmpty()) {
            QString detail;
            const auto evaluated = evaluateModelingWidth(draft, step.spreadFormula, &detail);
            if (!evaluated)
                return fail(detail);
            width = *evaluated;
        }
        const auto result = modelContour(working, 0, *step.contour, guideIndices, width, step.outletWeights);
        if (!result.edit)
            return fail(result.error);
        if (!toTransport.isEmpty()) {
            if (!result.edit->spreadMotion)
                return fail(QCoreApplication::translate("ModelingHistory", "Only a spread can transport guides."));
            for (const auto index : toTransport) {
                auto& entity = entities[index];
                const auto offset = result.edit->spreadMotion->offsetFor(entity);
                if (!offset)
                    return fail(QCoreApplication::translate("ModelingHistory", "Guide or fold mark '%1' touches or crosses this cut.").arg(entity.draftName));
                entity.a += *offset;
                entity.b += *offset;
                if (entity.shape == Shape::Curve)
                    entity.control += *offset;
            }
        }
        auto topology = boundaryTopology(working, guideIndices);
        if (*step.contour == ContourOperation::SpreadAtCrossing && !topology.isEmpty())
            topology += result.edit->panelKeys;
        if (capture && i == history_.size() - 1) {
            capture->topology = topology;
        } else if (topology.isEmpty() || topology != step.topology) {
            return fail(QCoreApplication::translate("ModelingHistory", "Contour or guide connectivity changed."));
        }

        const auto& modeled = result.edit->document.entities();
        auto validated = result.edit->document;
        validated.pieces()[0] = pieces_[piece];
        if (split)
            validated.pieces()[1] = pieces_[target];
        qsizetype appliedShapes = 0;
        QVector<Entity> outputs;
        for (qsizetype j = 0; j < modeled.size(); ++j) {
            auto entity = modeled[j];
            const auto localPiece = entity.piece;
            entity.piece = localPiece == 0 ? piece : target;
            entity.draftName = QStringLiteral("@%1:%2").arg(step.outputIdentity(i)).arg(j + 1);
            const auto lastInPanel = j + 1 == modeled.size() || modeled[j + 1].piece != localPiece;
            if (split && lastInPanel)
                entity.draftName = QStringLiteral("@%1:seam-%2").arg(step.outputIdentity(i)).arg(QChar(localPiece == 0 ? u'A' : u'B'));
            const auto metadata = outputMetadata.constFind(entity.draftName);
            if (metadata != outputMetadata.cend()) {
                if (metadata->piece != entity.piece || metadata->layer != entity.layer)
                    return fail(QCoreApplication::translate("ModelingHistory", "A generated edge was reassigned or moved to another layer."));
                if (!entity.seamSourceMetadata) {
                    entity.seamAllowanceMm = metadata->seamAllowanceMm;
                    entity.seamNotches = metadata->seamNotches;
                    entity.seamSymbols = metadata->seamSymbols;
                    entity.gradedMarks = metadata->gradedMarks;
                    entity.allowanceProfiles = metadata->allowanceProfiles;
                    entity.bevelAtStart = metadata->bevelAtStart;
                    entity.bevelAtEnd = metadata->bevelAtEnd;
                }
                entity.dxfLayer = metadata->dxfLayer;
            }
            const auto shape = step.edgeShapes.constFind(entity.draftName);
            if (shape != step.edgeShapes.cend()) {
                const auto chord = entity.b - entity.a;
                const auto length = std::hypot(chord.x(), chord.y());
                if (!(length > 0) || (entity.shape != Shape::Line && entity.shape != Shape::Curve)
                    || !(std::abs(shape->x()) <= 10000 && shape->y() >= -2 && shape->y() <= 3))
                    return fail(QCoreApplication::translate("ModelingHistory", "Invalid procedural edge shape."));
                entity.shape = shape->x() == 0 ? Shape::Line : Shape::Curve;
                entity.control = entity.shape == Shape::Line ? QPointF{} : entity.a + shape->y() * chord
                    + (2 * shape->x() / length) * QPointF(-chord.y(), chord.x());
                ++appliedShapes;
            }
            outputs.append(entity);
            entity.piece = localPiece;
            validated.replace(j, entity);
        }
        if (appliedShapes != step.edgeShapes.size())
            return fail(QCoreApplication::translate("ModelingHistory", "A reshaped procedural edge is missing."));
        for (qsizetype j = 0; j < validated.pieces().size(); ++j) {
            const auto geometry = analyzePiece(validated, j);
            if (geometry.error != ContourError::None || geometry.allowanceFailed)
                return fail(QCoreApplication::translate("ModelingHistory", "The resulting contour or seam allowance is invalid."));
        }
        std::ranges::sort(indices, std::greater<>());
        for (auto index : indices)
            entities.removeAt(index);
        entities += outputs;
    }
    return true;
}
}
