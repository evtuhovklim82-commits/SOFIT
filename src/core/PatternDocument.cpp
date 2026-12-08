#include "PatternDocument.h"
#include <QCoreApplication>
#include "ContourModeling.h"
#include "Production.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <algorithm>
#include <utility>
#include <cmath>

namespace opc {
namespace {
constexpr int legacyEnvelopeVersion = 14;
constexpr int productEnvelopeVersion = 15;
constexpr int repeatEnvelopeVersion = 16;
constexpr int flawEnvelopeVersion = 17;
constexpr int shrinkageEnvelopeVersion = 18;
constexpr int pieceShrinkageEnvelopeVersion = 19;
constexpr int bevelEnvelopeVersion = 20;
constexpr int libraryEnvelopeVersion = 21;
constexpr int sizeCutEnvelopeVersion = 22;
constexpr int gradedMarksEnvelopeVersion = 23;
constexpr int allowanceProfilesEnvelopeVersion = 24;
constexpr int projectVersion = 25;
constexpr int productMediaEnvelopeVersion = 26;
constexpr int roundCornersEnvelopeVersion = 27;
constexpr int stableHistoryEnvelopeVersion = 28;
constexpr int sourceMetadataEnvelopeVersion = 29;
constexpr int measurementTargetEnvelopeVersion = 30;
constexpr qint64 maxProjectBytes = 64 * 1024 * 1024;

bool validNotches(const QVector<double>& notches) {
    return notches.size() <= 100 && std::ranges::all_of(notches, [](double position) {
        return position >= 0 && position <= 1;
    });
}

bool validSymbols(const QVector<EdgeSymbol>& symbols) {
    return symbols.size() <= 100 && std::ranges::all_of(symbols, validEdgeSymbol);
}

QJsonArray encodeEdgeSymbols(const QVector<EdgeSymbol>& symbols) {
    QJsonArray result;
    for (const auto& mark : symbols)
        result.append(QJsonArray{int(mark.type), mark.fraction, mark.sizeMm, mark.insetMm, mark.fromCutOutline});
    return result;
}

bool decodeEdgeNotches(const QJsonValue& encoded, QVector<double>& notches) {
    const auto positions = encoded.toArray();
    if (!encoded.isArray() || positions.size() > 100)
        return false;
    for (const auto& value : positions)
        notches.append(value.toDouble(-1));
    return validNotches(notches);
}

bool decodeEdgeSymbols(const QJsonValue& encoded, QVector<EdgeSymbol>& symbols) {
    const auto entries = encoded.toArray();
    if (!encoded.isArray() || entries.size() > 100)
        return false;
    for (const auto& entry : entries) {
        const auto values = entry.toArray();
        if (values.size() != 5 || !values[4].isBool())
            return false;
        symbols.append({PieceSymbol(values[0].toInt(-1)), values[1].toDouble(-1),
            values[2].toDouble(-1), values[3].toDouble(-1), values[4].toBool()});
    }
    return validSymbols(symbols);
}

QDir projectDirectory(const QString& path) {
    QFileInfo project(path);
    // QSaveFile follows symlinks, including a link to a new file.
    for (int remaining = 127; remaining > 0 && project.isSymLink(); --remaining)
        project.setFile(project.symLinkTarget());
    const auto directory = project.absoluteDir();
    const auto canonical = directory.canonicalPath();
    return canonical.isEmpty() ? directory : QDir(canonical);
}

bool validLibraryPath(const QString& path, const QString& name) {
    return !path.isEmpty() && path.size() <= 4096 && QDir::isRelativePath(path)
        && !path.contains(u':') && !path.contains(u'\\') && !path.contains(QChar::Null)
        && QDir::cleanPath(path) == path && QFileInfo(path).fileName() == name
        && name.endsWith(QStringLiteral(".sofit"), Qt::CaseInsensitive);
}

QString payloadDigest(const QByteArray& bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString canonicalContourName(const QString& name) {
    // SOFIT 1.8 could save the numeric UTF-16 values in generated cut edge names.
    static const QRegularExpression legacySeam(QStringLiteral("\\A(@[1-9][0-9]*:seam-)(65|66)\\z"));
    const auto match = legacySeam.match(name);
    if (!match.hasMatch())
        return name;
    return match.captured(1) + (match.captured(2) == QStringLiteral("65") ? u'A' : u'B');
}

QString shapeName(Shape shape) {
    switch (shape) {
    case Shape::Point: return QStringLiteral("point");
    case Shape::Line: return QStringLiteral("line");
    case Shape::Rectangle: return QStringLiteral("rectangle");
    case Shape::Circle: return QStringLiteral("circle");
    case Shape::Curve: return QStringLiteral("quadratic");
    }
    return {};
}

QJsonArray coordinates(const Entity& entity) {
    QJsonArray result{entity.a.x(), entity.a.y()};
    if (entity.shape != Shape::Point) {
        result.append(entity.b.x());
        result.append(entity.b.y());
    }
    if (entity.shape == Shape::Curve) {
        result.append(entity.control.x());
        result.append(entity.control.y());
    }
    return result;
}
QJsonObject saveDraft(const ParametricDraft& draft) {
    QJsonArray measurements, parameters, points, edges;
    for (const auto& entry : draft.measurements)
        measurements.append(QJsonObject{{"name", entry.name}, {"mm", entry.mm}});
    for (const auto& entry : draft.parameters)
        parameters.append(QJsonObject{{"name", entry.name}, {"formula", entry.formula}});
    for (const auto& entry : draft.points)
        points.append(QJsonObject{{"name", entry.name}, {"x", entry.x}, {"y", entry.y}});
    for (const auto& entry : draft.edges)
        edges.append(QJsonObject{{"name", entry.name}, {"start", entry.start}, {"end", entry.end},
                                 {"control", entry.control}});
    return {{"measurements", measurements}, {"parameters", parameters}, {"points", points}, {"edges", edges}};
}

bool loadDraft(const QJsonObject& data, ParametricDraft& draft) {
    const auto measurements = data.value("measurements");
    const auto parameters = data.value("parameters");
    const auto points = data.value("points");
    const auto edges = data.value("edges");
    if (!measurements.isArray() || !parameters.isArray() || !points.isArray() || !edges.isArray())
        return false;
    for (const auto& value : measurements.toArray()) {
        const auto row = value.toObject();
        if (!row.value("name").isString() || !row.value("mm").isDouble())
            return false;
        draft.measurements.append({row.value("name").toString(), row.value("mm").toDouble()});
    }
    for (const auto& value : parameters.toArray()) {
        const auto row = value.toObject();
        if (!row.value("name").isString() || !row.value("formula").isString())
            return false;
        draft.parameters.append({row.value("name").toString(), row.value("formula").toString()});
    }
    for (const auto& value : points.toArray()) {
        const auto row = value.toObject();
        if (!row.value("name").isString() || !row.value("x").isString() || !row.value("y").isString())
            return false;
        draft.points.append({row.value("name").toString(), row.value("x").toString(), row.value("y").toString()});
    }
    for (const auto& value : edges.toArray()) {
        const auto row = value.toObject();
        if (!row.value("name").isString() || !row.value("start").isString()
            || !row.value("end").isString() || !row.value("control").isString())
            return false;
        draft.edges.append({row.value("name").toString(), row.value("start").toString(),
                            row.value("end").toString(), row.value("control").toString()});
    }
    return true;
}

}

QJsonArray PatternDocument::saveSeamLinks(const QVector<SeamLink>& seamLinks) {
    const auto saveNames = [](const QVector<QString>& names) {
        QJsonArray array;
        for (const auto& name : names)
            array.append(name);
        return array;
    };
    QJsonArray links;
    for (const auto& link : seamLinks) {
        QJsonObject record{
            {"first", saveNames(link.first)}, {"second", saveNames(link.second)},
            {"reverseFirst", link.reverseFirst}, {"reverseSecond", link.reverseSecond},
            {"ease", link.targetEaseMm}, {"tolerance", link.toleranceMm}, {"notches", link.notchPairs}
        };
        if (link.allowanceMm)
            record.insert("allowance", *link.allowanceMm);
        if (link.roundPairedEnds)
            record.insert("roundPairedEnds", true);
        if (link.pairedCornerEnd)
            record.insert("pairedCornerEnd", link.pairedCornerEnd);
        if (!link.gradedLengthMeasurement.isEmpty())
            record.insert("gradedLengthMeasurement", link.gradedLengthMeasurement);
        const auto saveSpans = [&](const QString& key, const auto& spans) {
            if (spans.isEmpty())
                return;
            QJsonObject ranges;
            for (auto it = spans.cbegin(); it != spans.cend(); ++it)
                ranges.insert(it.key(), QJsonArray{it->first, it->second});
            record.insert(key, ranges);
        };
        saveSpans("firstSpan", link.firstSpan);
        saveSpans("secondSpan", link.secondSpan);
        const auto saveIntervals = [&](const QString& key, const auto& sizes) {
            if (sizes.isEmpty())
                return;
            QJsonObject ranges;
            for (auto it = sizes.cbegin(); it != sizes.cend(); ++it) {
                QJsonArray entries;
                for (const auto& [start, end] : it.value())
                    entries.append(QJsonArray{start, end});
                ranges.insert(it.key(), entries);
            }
            record.insert(key, ranges);
        };
        saveIntervals("firstIntervals", link.firstIntervals);
        saveIntervals("secondIntervals", link.secondIntervals);
        links.append(record);
    }
    return links;
}

QJsonArray PatternDocument::saveModelingHistory(const QVector<ModelingStep>& history) {
    QJsonArray steps;
    for (const auto& step : history) {
        const auto names = [](const QVector<QString>& strings) {
            QJsonArray array;
            for (const auto& string : strings)
                array.append(string);
            return array;
        };
        QJsonObject record{{"objects", names(step.objects)}};
        if (!step.rotationPivot.isEmpty()) {
            record.insert("operation", "rotate-construction");
            record.insert("pivot", step.rotationPivot);
            record.insert("degrees", step.rotationDegrees);
        } else if (step.contour) {
            record.insert("operation", contourOperationKey(*step.contour));
            record.insert("guides", names(step.guides));
            if (step.spreadFormula.isEmpty())
                record.insert("width", step.spreadMm);
            else
                record.insert("width", step.spreadFormula);
            if (!step.outletWeights.isEmpty()) {
                QJsonArray weights;
                for (const double weight : step.outletWeights)
                    weights.append(weight);
                record.insert("outletWeights", weights);
            }
            record.insert("topology", names(step.topology));
            if (step.preserveSpreadEdges)
                record.insert("preserveSpreadEdges", true);
            if (step.followingGuides)
                record.insert("followingGuides", names(*step.followingGuides));
            record.insert("secondPiece", step.secondPiece);
            if (!step.edgeShapes.isEmpty()) {
                QJsonObject shapes;
                for (auto shape = step.edgeShapes.cbegin(); shape != step.edgeShapes.cend(); ++shape)
                    shapes.insert(shape.key(), QJsonArray{shape->x(), shape->y()});
                record.insert("edgeShapes", shapes);
            }
            if (step.identity)
                record.insert("identity", step.identity);
        } else {
            record.insert("operation", step.lengthScale == 1 ? "silhouette" : "silhouette-length");
            if (step.lengthScale != 1)
                record.insert("length", step.lengthScale);
            record.insert("axis", step.axisFraction);
            record.insert("top", step.topScale);
            record.insert("bottom", step.bottomScale);
        }
        steps.append(record);
    }
    return steps;
}

namespace {
bool encodeSeamMetadata(const Entity& entity, QJsonObject& object, QString* error) {
    if (entity.seamAllowanceMm) {
        if (!std::isfinite(*entity.seamAllowanceMm) || *entity.seamAllowanceMm < 0) {
            if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid edge allowance");
            return false;
        }
        object.insert("edgeAllowanceMm", *entity.seamAllowanceMm);
    }
    if (!entity.allowanceProfiles.isEmpty()) {
        QJsonObject profiles;
        for (auto it = entity.allowanceProfiles.cbegin(); it != entity.allowanceProfiles.cend(); ++it) {
            QJsonArray profile;
            double previous = -1;
            for (const auto& [start, width] : it.value()) {
                if (!std::isfinite(start) || start <= previous || start >= 1
                    || (profile.isEmpty() && start != 0) || !std::isfinite(width) || width < 0) {
                    if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid edge allowance profile");
                    return false;
                }
                profile.append(QJsonArray{start, width});
                previous = start;
            }
            if (profile.isEmpty() || profile.size() > 2048) {
                if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid edge allowance profile");
                return false;
            }
            profiles.insert(it.key(), profile);
        }
        object.insert("edgeAllowanceProfiles", profiles);
    }
    if (!entity.seamNotches.isEmpty()) {
        if (!validNotches(entity.seamNotches)) {
            if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid edge notch position");
            return false;
        }
        QJsonArray positions;
        for (const auto position : entity.seamNotches)
            positions.append(position);
        object.insert("edgeNotches", positions);
    }
    if (entity.bevelAtStart)
        object.insert("bevelAtStart", *entity.bevelAtStart);
    if (entity.bevelAtEnd)
        object.insert("bevelAtEnd", *entity.bevelAtEnd);
    if (!entity.seamSymbols.isEmpty()) {
        if (!validSymbols(entity.seamSymbols)) {
            if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid edge symbols");
            return false;
        }
        object.insert("edgeSymbols", encodeEdgeSymbols(entity.seamSymbols));
    }
    if (!entity.gradedMarks.isEmpty()) {
        QJsonObject gradedMarks;
        for (auto mark = entity.gradedMarks.cbegin(); mark != entity.gradedMarks.cend(); ++mark) {
            if (mark.key().isEmpty() || !validNotches(mark->notches) || !validSymbols(mark->symbols)) {
                if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid graded edge marks");
                return false;
            }
            QJsonArray notches;
            for (const auto position : mark->notches)
                notches.append(position);
            gradedMarks.insert(mark.key(), QJsonArray{notches, encodeEdgeSymbols(mark->symbols)});
        }
        object.insert("gradedEdgeMarks", gradedMarks);
    }
    return true;
}

bool decodeSeamMetadata(const QJsonObject& fields, Entity& entity, bool native, bool seamFormat, QString* error) {
    const auto shape = entity.shape;
    const auto fail = [error](const QString& detail) {
        if (error)
            *error = detail;
        return false;
    };
    if (seamFormat && (fields.contains("edgeAllowanceMm") || fields.contains("edgeNotches"))) {
        if (shape != Shape::Line && shape != Shape::Curve)
            return fail(QCoreApplication::translate("PatternDocument", "Edge metadata requires a line or curve"));
        if (fields.contains("edgeAllowanceMm")) {
            const auto width = fields.value("edgeAllowanceMm").toDouble(-1);
            if (!std::isfinite(width) || width < 0)
                return fail(QCoreApplication::translate("PatternDocument", "Invalid edge allowance"));
            entity.seamAllowanceMm = width;
        }
        if (fields.contains("edgeNotches") && !decodeEdgeNotches(fields.value("edgeNotches"), entity.seamNotches))
            return fail(QCoreApplication::translate("PatternDocument", "Invalid edge notches"));
    }
    if (fields.contains("edgeAllowanceProfiles")) {
        const auto profiles = fields.value("edgeAllowanceProfiles").toObject();
        if (!native || !seamFormat || profiles.isEmpty() || entity.layer != Layer::Main
            || entity.piece < 0 || (shape != Shape::Line && shape != Shape::Curve))
            return fail(QCoreApplication::translate("PatternDocument", "Invalid edge allowance profiles"));
        for (auto it = profiles.constBegin(); it != profiles.constEnd(); ++it) {
            const auto entries = it.value().toArray();
            if (entries.isEmpty() || entries.size() > 2048)
                return fail(QCoreApplication::translate("PatternDocument", "Invalid edge allowance profile"));
            auto& profile = entity.allowanceProfiles[it.key()];
            double previous = -1;
            for (const auto entry : entries) {
                const auto pair = entry.toArray();
                if (pair.size() != 2)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid edge allowance section"));
                const auto start = pair[0].toDouble(-1);
                const auto width = pair[1].toDouble(-1);
                if (!std::isfinite(start) || start <= previous || start >= 1
                    || (profile.isEmpty() && start != 0) || !std::isfinite(width) || width < 0)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid edge allowance section"));
                profile.append({start, width});
                previous = start;
            }
        }
    }
    if (fields.contains("bevelAtStart") || fields.contains("bevelAtEnd")) {
        if (!native || !seamFormat || entity.layer != Layer::Main
            || entity.piece < 0 || (shape != Shape::Line && shape != Shape::Curve)
            || (fields.contains("bevelAtStart") && !fields.value("bevelAtStart").isBool())
            || (fields.contains("bevelAtEnd") && !fields.value("bevelAtEnd").isBool()))
            return fail(QCoreApplication::translate("PatternDocument", "Invalid corner override"));
        if (fields.contains("bevelAtStart"))
            entity.bevelAtStart = fields.value("bevelAtStart").toBool();
        if (fields.contains("bevelAtEnd"))
            entity.bevelAtEnd = fields.value("bevelAtEnd").toBool();
    }
    const bool acceptsEdgeMarks = native && seamFormat && entity.layer == Layer::Main
        && entity.piece >= 0 && (shape == Shape::Line || shape == Shape::Curve);
    if (fields.contains("edgeSymbols")
        && (!acceptsEdgeMarks || !decodeEdgeSymbols(fields.value("edgeSymbols"), entity.seamSymbols)))
        return fail(QCoreApplication::translate("PatternDocument", "Invalid edge symbols"));
    if (fields.contains("gradedEdgeMarks")) {
        const auto marks = fields.value("gradedEdgeMarks").toObject();
        if (!acceptsEdgeMarks || !fields.value("gradedEdgeMarks").isObject())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid graded edge marks"));
        for (auto mark = marks.constBegin(); mark != marks.constEnd(); ++mark) {
            const auto values = mark.value().toArray();
            EdgeMarks decoded;
            if (mark.key().isEmpty() || values.size() != 2 || !decodeEdgeNotches(values[0], decoded.notches)
                || !decodeEdgeSymbols(values[1], decoded.symbols))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid graded edge marks"));
            entity.gradedMarks.insert(mark.key(), std::move(decoded));
        }
    }
    return true;
}
}

void PatternDocument::replace(qsizetype index, Entity entity) {
    const auto& previous = entities_[index];
    if (entity.layer != Layer::Main || entity.piece < 0
        || (entity.shape != Shape::Line && entity.shape != Shape::Curve)) {
        entity.gradedMarks.clear();
    } else {
        for (auto marks = entity.gradedMarks.begin(); marks != entity.gradedMarks.end(); ++marks) {
            if (entity.seamNotches != previous.seamNotches)
                marks->notches = entity.seamNotches;
            if (entity.seamSymbols != previous.seamSymbols)
                marks->symbols = entity.seamSymbols;
        }
        entity.gradedMarks.removeIf([&](QMap<QString, EdgeMarks>::iterator entry) {
            return entry->notches == entity.seamNotches && entry->symbols == entity.seamSymbols;
        });
    }
    entities_[index] = std::move(entity);
}

bool PatternDocument::save(const QString& path, QString* error) const {
    if (error)
        error->clear();
    QJsonArray objects;
    bool hasSeamData = false;
    bool hasAnchoredEdgeData = false;
    bool hasGradedMarks = false;
    for (const auto& entity : entities_) {
        if (entity.layer != Layer::Main && entity.layer != Layer::Construction) {
            if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid object layer");
            return false;
        }
        const bool cornerOverride = entity.bevelAtStart.has_value() || entity.bevelAtEnd.has_value();
        const bool anchoredEdgeData = !entity.allowanceProfiles.isEmpty() || cornerOverride || !entity.seamSymbols.isEmpty() || !entity.gradedMarks.isEmpty();
        if (anchoredEdgeData && (entity.layer != Layer::Main || entity.piece < 0)) {
            if (error) *error = QCoreApplication::translate("PatternDocument", "Anchored edge metadata requires a piece boundary");
            return false;
        }
        if ((entity.seamAllowanceMm || !entity.seamNotches.isEmpty() || anchoredEdgeData)
            && entity.shape != Shape::Line && entity.shape != Shape::Curve) {
            if (error) *error = QCoreApplication::translate("PatternDocument", "Edge metadata requires a line or curve");
            return false;
        }
        QJsonObject object{{"type", shapeName(entity.shape)}, {"coordinates", coordinates(entity)},
                           {"piece", entity.piece}, {"layer", entity.layer == Layer::Main ? "main" : "construction"}};
        if (!entity.dxfLayer.isEmpty())
            object.insert("dxfLayer", entity.dxfLayer);
        if (!entity.draftName.isEmpty())
            object.insert("draftName", entity.draftName);
        if (!encodeSeamMetadata(entity, object, error))
            return false;
        hasGradedMarks |= !entity.gradedMarks.isEmpty();
        hasAnchoredEdgeData |= anchoredEdgeData;
        hasSeamData |= entity.seamAllowanceMm.has_value() || !entity.seamNotches.isEmpty() || anchoredEdgeData;
        objects.append(object);
    }
    QJsonArray pieces;
    bool hasPieceShrinkage = false;
    for (const auto& piece : pieces_) {
        QJsonArray notches;
        for (double position : piece.notches)
            notches.append(position);
        QJsonObject record{{"name", piece.name}, {"allowanceMm", piece.allowanceMm},
                           {"cutCount", piece.cutCount}, {"size", piece.size},
                           {"showLabel", piece.showLabel}, {"notches", notches}};
        if (piece.grainAngle)
            record.insert("grainAngle", *piece.grainAngle);
        if (piece.roundAllowanceCorners && piece.bevelAllowanceCorners) {
            if (error)
                *error = QCoreApplication::translate("PatternDocument", "Invalid allowance corner setting");
            return false;
        }
        if (piece.roundAllowanceCorners)
            record.insert("roundAllowanceCorners", true);
        if (piece.bevelAllowanceCorners)
            record.insert("bevelAllowanceCorners", true);
        if (piece.fabricShrinkageOverride) {
            const auto percent = *piece.fabricShrinkageOverride;
            if (!validShrinkage(percent)) {
                if (error) *error = QCoreApplication::translate("PatternDocument", "Invalid piece fabric compensation");
                return false;
            }
            record.insert("fabricShrinkageOverride", QJsonArray{percent.x(), percent.y()});
            hasPieceShrinkage = true;
        }
        pieces.append(record);
    }
    QJsonArray layerVisibility;
    for (bool visible : layerVisibility_)
        layerVisibility.append(visible);
    const bool parametric = draft_ != ParametricDraft{};
    int version = 7;
    if (parametric)
        version = production_.useDraftMeasurements && !production_.sizes.isEmpty() ? 9 : 8;
    QJsonObject root{{"format", "SOFIT"}, {"version", hasContourHistory() ? 12 : !history_.isEmpty() ? 11 : hasSeamData ? 10 : version}, {"objects", objects},
                     {"pieces", pieces}, {"layerVisibility", layerVisibility},
                     {"production", saveProduction(production_)}};
    if (hasSeamData || !history_.isEmpty() || !seamLinks_.isEmpty())
        root.insert("baseVersion", version);
    if (!seamLinks_.isEmpty()) {
        root.insert("linkedBaseVersion", hasContourHistory() ? 12 : !history_.isEmpty() ? 11 : 10);
        root.insert("version", 13);
        root.insert("seamLinks", saveSeamLinks(seamLinks_));
    }
    if (parametric)
        root.insert("parametricDraft", saveDraft(draft_));
    if (!history_.isEmpty())
        root.insert("modelingHistory", saveModelingHistory(history_));
    if (!sizeCuts_.isEmpty()) {
        QJsonArray cuts;
        for (const auto& step : sizeCuts_) {
            QJsonArray guides;
            for (const auto& guide : step.guides)
                guides.append(guide);
            QJsonObject panels;
            for (auto panel = step.panels.cbegin(); panel != step.panels.cend(); ++panel)
                panels.insert(panel.key(), panel.value());
            QJsonArray silhouettes;
            for (auto panel = step.silhouettes.cbegin(); panel != step.silhouettes.cend(); ++panel) {
                for (const auto& shape : panel.value())
                    silhouettes.append(QJsonArray{panel.key(), shape.axisFraction, shape.topScale,
                                                   shape.bottomScale, shape.lengthScale});
            }
            cuts.append(QJsonObject{{"piece", step.piece}, {"guides", guides},
                                    {"countFormula", step.countFormula}, {"panels", panels},
                                    {"silhouettes", silhouettes}});
        }
        root.insert("sizeCutHistory", cuts);
    }
    if (hasContourHistory()) {
        QJsonArray sources;
        for (const auto& source : hiddenSources_) {
            QJsonObject binding{{"name", source.name}, {"piece", source.piece},
                {"layer", source.layer == Layer::Main ? "main" : "construction"}};
            if (source.edgeMetadata) {
                QJsonObject metadata;
                if (!encodeSeamMetadata(*source.edgeMetadata, metadata, error))
                    return false;
                binding.insert("edgeMetadata", metadata);
            }
            sources.append(binding);
        }
        root.insert("modelingSources", sources);
    }
    const auto directory = projectDirectory(path);
    if (!libraryInstances_.isEmpty()) {
        const auto mappedNames = [](const QMap<QString, QString>& map) {
            QJsonObject object;
            for (auto it = map.cbegin(); it != map.cend(); ++it)
                object.insert(it.key(), it.value());
            return object;
        };
        QJsonArray instances;
        for (const auto& instance : libraryInstances_) {
            QJsonObject record{{"sourceName", instance.sourceName}, {"revision", instance.revision},
                {"structure", instance.sourceStructure}, {"formulas", instance.installedFormulas},
                {"measurements", mappedNames(instance.measurements)}, {"parameters", mappedNames(instance.parameters)},
                {"points", mappedNames(instance.points)}, {"edges", mappedNames(instance.edges)}};
            if (!instance.sourcePath.isEmpty()) {
                const auto relative = directory.relativeFilePath(instance.sourcePath);
                if (!validLibraryPath(relative, instance.sourceName)) {
                    if (error)
                        *error = QCoreApplication::translate("PatternDocument", "Save this project on the same volume as its library source '%1'.")
                            .arg(instance.sourceName);
                    return false;
                }
                record.insert("sourcePath", relative);
            }
            instances.append(record);
        }
        root.insert("libraryInstances", instances);
    }
    root.insert("useDraftMeasurements", production_.useDraftMeasurements);
    const auto& info = productInformation_;
    const bool hasProductInformation = info != ProductInformation{};
    if (hasProductInformation) {
        root.insert("productInformation", QJsonObject{{"styleCode", info.styleCode}, {"title", info.title},
            {"revision", info.revision}, {"material", info.material}, {"notes", info.notes}});
    }
    if (info.usesTechPackOptions()) {
        root.insert("techPack", QJsonObject{{"reportTitle", info.reportTitle}, {"billOfMaterials", info.billOfMaterials},
            {"assemblyInstructions", info.assemblyInstructions}, {"includeCuttingQuantities", info.includeCuttingQuantities},
            {"includeSizeMeasurements", info.includeSizeMeasurements}});
    }
    if (info.usesProductMediaOptions()) {
        root.insert("productMedia", QJsonObject{{"photo", QString::fromLatin1(info.photoPng.toBase64())},
            {"sketch", QString::fromLatin1(info.sketchPng.toBase64())},
            {"landscape", info.landscapeReport}, {"mediaAfterNotes", info.mediaAfterNotes}});
    }
    if (!info.finishedMeasurements.isEmpty()) {
        QJsonArray measurements;
        for (const auto& row : info.finishedMeasurements) {
            QJsonObject measurement{{"label", row.label}, {"first", row.first}, {"second", row.second}};
            if (row.targetMm) {
                measurement.insert("targetMm", *row.targetMm);
                measurement.insert("toleranceMm", row.toleranceMm);
            }
            measurements.append(measurement);
        }
        root.insert("finishedMeasurements", measurements);
    }
    const bool hasSeamRepeatPoints = std::ranges::any_of(production_.placements,
        [](const auto& placement) { return !placement.repeatEdge.isEmpty(); });
    const bool transportsGuides = std::ranges::any_of(history_, [](const auto& step) { return step.followingGuides.has_value(); });
    const bool hasMultipleDartOutlets = std::ranges::any_of(history_, [](const auto& step) {
        return step.contour == ContourOperation::SplitDart && step.guides.size() > 4;
    });
    const bool hasDartWeights = std::ranges::any_of(history_, [](const auto& step) {
        return !step.outletWeights.isEmpty();
    });
    const bool hasBeveledCorners = std::ranges::any_of(pieces_, &Piece::bevelAllowanceCorners);
    const bool hasPleatTabs = std::ranges::any_of(history_, [](const auto& step) {
        return step.contour == ContourOperation::PleatWithTabs;
    });
    const bool hasAllowanceProfiles = std::ranges::any_of(entities_, [](const auto& edge) {
        return !edge.allowanceProfiles.isEmpty();
    });
    const bool hasIntervals = std::ranges::any_of(seamLinks_, [](const auto& link) {
        return !link.firstIntervals.isEmpty() || !link.secondIntervals.isEmpty();
    });
    const auto scoped = [](const auto& entry) { return entry.name.contains(QStringLiteral("local__")); };
    const bool usesLocalScopes = std::ranges::any_of(draft_.measurements, scoped)
        || std::ranges::any_of(draft_.parameters, scoped) || std::ranges::any_of(draft_.points, scoped);
    const int envelopeVersion = std::ranges::any_of(info.finishedMeasurements, [](const auto& measurement) {
        return measurement.targetMm.has_value();
    }) ? measurementTargetEnvelopeVersion : std::ranges::any_of(history_, [](const auto& step) { return step.contour == ContourOperation::FreeAllowanceT || step.preserveSpreadEdges; }) ||
        std::ranges::any_of(hiddenSources_, [](const auto& source) { return source.edgeMetadata.has_value(); })
        ? sourceMetadataEnvelopeVersion : usesLocalScopes || std::ranges::any_of(seamLinks_, &SeamLink::roundPairedEnds) || std::ranges::any_of(history_, [](const auto& step) { return step.identity != 0 || !step.edgeShapes.isEmpty() || step.contour == ContourOperation::SpreadAtCrossing; })
        ? stableHistoryEnvelopeVersion
        : std::ranges::any_of(pieces_, &Piece::roundAllowanceCorners) ? roundCornersEnvelopeVersion
        : info.usesProductMediaOptions() ? productMediaEnvelopeVersion
        : hasIntervals ? projectVersion
        : hasAllowanceProfiles ? allowanceProfilesEnvelopeVersion
        : hasGradedMarks ? gradedMarksEnvelopeVersion
        : !sizeCuts_.isEmpty() ? sizeCutEnvelopeVersion
        : hasAnchoredEdgeData || hasPleatTabs || !libraryInstances_.isEmpty() ? libraryEnvelopeVersion
        : hasDartWeights || hasBeveledCorners ? bevelEnvelopeVersion
        : hasPieceShrinkage || hasMultipleDartOutlets ? pieceShrinkageEnvelopeVersion
        : transportsGuides || !production_.fabricShrinkagePercent.isNull() ? shrinkageEnvelopeVersion
        : hasSeamRepeatPoints || !production_.fabricFlaws.isEmpty()
        || !info.finishedMeasurements.isEmpty() ? flawEnvelopeVersion
        : info.usesTechPackOptions() || !production_.fabricRepeatMm.isNull() ? repeatEnvelopeVersion
        : hasProductInformation || production_.pieceClearanceMm != 0 ? productEnvelopeVersion : legacyEnvelopeVersion;
    const auto payload = QJsonDocument(root).toJson(QJsonDocument::Compact);
    const QJsonObject envelope{{"format", "SOFIT"}, {"version", envelopeVersion},
                               {"payload", QString::fromUtf8(payload)}, {"sha256", payloadDigest(payload)}};
    const auto data = QJsonDocument(envelope).toJson();
    if (data.size() > maxProjectBytes) {
        if (error) *error = QCoreApplication::translate("PatternDocument", "Project exceeds the 64 MiB file limit");
        return false;
    }
    // Exercise the same structural validation and modeling replay used by Open.
    PatternDocument validated;
    if (!validated.loadPayload(QJsonDocument::fromJson(payload).object(), true, directory, error))
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

bool PatternDocument::load(const QString& path, QString* error) {
    if (error)
        error->clear();
    auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    QFile file(path);
    if (!QFileInfo(file).isFile())
        return fail(QCoreApplication::translate("PatternDocument", "Project is missing or is not a regular file"));
    if (!file.open(QIODevice::ReadOnly))
        return fail(file.errorString());
    if (file.size() > maxProjectBytes)
        return fail(QCoreApplication::translate("PatternDocument", "Project exceeds the 64 MiB file limit"));
    const auto bytes = file.read(maxProjectBytes + 1);
    if (file.error() != QFileDevice::NoError)
        return fail(file.errorString());
    if (bytes.size() > maxProjectBytes)
        return fail(QCoreApplication::translate("PatternDocument", "Project exceeds the 64 MiB file limit"));

    QJsonParseError parseError;
    const auto json = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return fail(QCoreApplication::translate("PatternDocument", "Invalid project JSON at byte %1: %2")
                    .arg(parseError.offset).arg(parseError.errorString()));
    if (!json.isObject())
        return fail(QCoreApplication::translate("PatternDocument", "Project JSON must contain an object"));
    const auto root = json.object();
    if (root.value("format") == QStringLiteral("SOFIT") && root.value("version").toDouble() > measurementTargetEnvelopeVersion)
        return fail(QCoreApplication::translate("PatternDocument", "This project requires a newer version of SOFIT"));
    const auto directory = projectDirectory(path);
    const auto envelopeVersion = root.value("version").toDouble();
    if (root.value("format") != QStringLiteral("SOFIT")
        || (envelopeVersion != measurementTargetEnvelopeVersion && envelopeVersion != sourceMetadataEnvelopeVersion && envelopeVersion != stableHistoryEnvelopeVersion && envelopeVersion != roundCornersEnvelopeVersion && envelopeVersion != productMediaEnvelopeVersion && envelopeVersion != projectVersion && envelopeVersion != allowanceProfilesEnvelopeVersion
            && envelopeVersion != gradedMarksEnvelopeVersion
            && envelopeVersion != sizeCutEnvelopeVersion
            && envelopeVersion != libraryEnvelopeVersion && envelopeVersion != bevelEnvelopeVersion
            && envelopeVersion != pieceShrinkageEnvelopeVersion
            && envelopeVersion != shrinkageEnvelopeVersion
            && envelopeVersion != flawEnvelopeVersion
            && envelopeVersion != repeatEnvelopeVersion
            && envelopeVersion != productEnvelopeVersion
            && envelopeVersion != legacyEnvelopeVersion))
        return loadPayload(root, false, directory, error);

    const auto payload = root.value("payload").toString().toUtf8();
    if (payload.isEmpty() || root.value("sha256").toString() != payloadDigest(payload))
        return fail(QCoreApplication::translate("PatternDocument", "Project integrity check failed (SHA-256 mismatch)"));
    const auto decoded = QJsonDocument::fromJson(payload);
    if (!decoded.isObject())
        return fail(QCoreApplication::translate("PatternDocument", "Invalid project payload"));
    return loadPayload(decoded.object(), true, directory, error);
}

bool PatternDocument::loadPayload(const QJsonObject& root, bool native, const QDir& directory, QString* error) {
    auto fail = [error](const QString& message) {
        if (error) *error = message;
        return false;
    };
    const auto format = root.value("format").toString();
    const bool linkedFormat = root.value("version").toDouble() == 13;
    const auto fileVersion = root.value(linkedFormat ? "linkedBaseVersion" : "version").toDouble();
    if (linkedFormat && fileVersion != 10 && fileVersion != 11 && fileVersion != 12)
        return fail(QCoreApplication::translate("PatternDocument", "Invalid linked document version"));
    const bool topologyFormat = fileVersion == 12;
    const bool historyFormat = fileVersion == 11 || topologyFormat;
    const bool seamFormat = fileVersion == 10 || historyFormat;
    const auto version = root.value(seamFormat ? "baseVersion" : "version").toDouble();
    if (seamFormat && (version < (historyFormat ? 8 : 7) || version > 9))
        return fail(QCoreApplication::translate("PatternDocument", "Invalid base document version"));
    const bool legacy = version == 1 && (format == "SOFIT" || format == "OpenPatternCAD");
    const bool current = format == "SOFIT" && version >= 2 && version <= 9 && std::trunc(version) == version;
    const auto objects = root.value(legacy ? "segments" : "objects");
    if ((native && (!current || version < 7)) || (!legacy && !current) || !objects.isArray())
        return fail(QCoreApplication::translate("PatternDocument", "Unsupported document format"));

    std::array<bool, 3> layerVisibility{true, true, true};
    QVector<Piece> pieces;
    if (version >= 4) {
        const auto visibility = root.value("layerVisibility").toArray();
        if (visibility.size() != static_cast<qsizetype>(layerVisibility.size()))
            return fail(QCoreApplication::translate("PatternDocument", "Invalid layer visibility"));
        for (qsizetype i = 0; i < visibility.size(); ++i) {
            if (!visibility[i].isBool())
                return fail(QCoreApplication::translate("PatternDocument", "Invalid layer visibility"));
            layerVisibility[i] = visibility[i].toBool();
        }
        const auto list = root.value("pieces");
        if (!list.isArray())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid pieces list"));
        for (const auto& value : list.toArray()) {
            const auto piece = value.toObject();
            const auto name = piece.value("name").toString().trimmed();
            const auto allowance = piece.value("allowanceMm").toDouble(-1);
            if (name.isEmpty() || !std::isfinite(allowance) || allowance < 0)
                return fail(QCoreApplication::translate("PatternDocument", "Invalid piece"));
            Piece parsedPiece{name, allowance};
            if (version >= 5) {
                const auto count = piece.value("cutCount").toInt();
                const auto positions = piece.value("notches");
                if (count < 1 || count > 9999 || !piece.value("size").isString()
                    || !piece.value("showLabel").isBool() || !positions.isArray()
                    || positions.toArray().size() > 100)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid piece markings"));
                parsedPiece.cutCount = count;
                parsedPiece.size = piece.value("size").toString();
                parsedPiece.showLabel = piece.value("showLabel").toBool();
                for (const auto& position : positions.toArray()) {
                    const double percent = position.toDouble(-1);
                    if (!(percent >= 0 && percent < 100))
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid notch position"));
                    parsedPiece.notches.append(percent);
                }
                if (piece.contains("grainAngle")) {
                    const double angle = piece.value("grainAngle").toDouble(-1);
                    if (!(angle >= 0 && angle < 360))
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid grainline angle"));
                    parsedPiece.grainAngle = angle;
                }
            }
            if (piece.contains("bevelAllowanceCorners") && !piece.value("bevelAllowanceCorners").isBool())
                return fail(QCoreApplication::translate("PatternDocument", "Invalid allowance corner setting"));
            parsedPiece.bevelAllowanceCorners = piece.value("bevelAllowanceCorners").toBool();
            if (piece.contains("roundAllowanceCorners")) {
                if (!piece.value("roundAllowanceCorners").isBool())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid allowance corner setting"));
                parsedPiece.roundAllowanceCorners = piece.value("roundAllowanceCorners").toBool();
                if (parsedPiece.roundAllowanceCorners && parsedPiece.bevelAllowanceCorners)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid allowance corner setting"));
            }
            if (piece.contains("fabricShrinkageOverride")) {
                const auto axes = piece.value("fabricShrinkageOverride").toArray();
                if (axes.size() != 2 || !axes[0].isDouble() || !axes[1].isDouble())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid piece fabric compensation"));
                const QPointF percent(axes[0].toDouble(), axes[1].toDouble());
                if (!validShrinkage(percent))
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid piece fabric compensation"));
                parsedPiece.fabricShrinkageOverride = percent;
            }
            pieces.append(std::move(parsedPiece));
        }
    }

    QVector<Entity> parsed;
    QSet<QString> draftNames;
    for (const auto& object : objects.toArray()) {
        const auto fields = object.toObject();
        const auto type = fields.value("type").toString();
        Shape shape = Shape::Line;
        if (!legacy) {
            if (type == "point") shape = Shape::Point;
            else if (type == "rectangle") shape = Shape::Rectangle;
            else if (version >= 3 && type == "circle") shape = Shape::Circle;
            else if (version >= 3 && type == "quadratic") shape = Shape::Curve;
            else if (type != "line") return fail(QCoreApplication::translate("PatternDocument", "Unknown object type"));
        }

        const auto values = legacy ? object.toArray() : fields.value("coordinates").toArray();
        const int coordinateCount = shape == Shape::Point ? 2 : shape == Shape::Curve ? 6 : 4;
        if (values.size() != coordinateCount)
            return fail(QCoreApplication::translate("PatternDocument", "Invalid object coordinates"));
        for (const auto& value : values) {
            if (!value.isDouble() || !std::isfinite(value.toDouble()))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid coordinate"));
        }
        const QPointF a(values[0].toDouble(), values[1].toDouble());
        const auto b = shape == Shape::Point ? a : QPointF(values[2].toDouble(), values[3].toDouble());
        QPointF control;
        if (shape == Shape::Curve)
            control = QPointF(values[4].toDouble(), values[5].toDouble());
        Entity entity{shape, a, b, control};
        if (version >= 4) {
            const auto piece = fields.value("piece").toDouble(-2);
            const auto layer = fields.value("layer").toString();
            if (!std::isfinite(piece) || piece < -1 || piece >= pieces.size()
                || std::trunc(piece) != piece || (layer != "main" && layer != "construction"))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid object piece or layer"));
            entity.piece = static_cast<qsizetype>(piece);
            entity.layer = layer == "main" ? Layer::Main : Layer::Construction;
        }
        if (fields.contains("dxfLayer")) {
            const auto sourceLayer = fields.value("dxfLayer");
            if (!sourceLayer.isString() || sourceLayer.toString().contains(QRegularExpression("[\\x00-\\x1f]")))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid DXF source layer"));
            entity.dxfLayer = sourceLayer.toString();
        }
        if ((version >= 8 || linkedFormat || native) && fields.contains("draftName")) {
            entity.draftName = fields.value("draftName").toString();
            if (topologyFormat && entity.draftName.startsWith(u'@'))
                entity.draftName = canonicalContourName(entity.draftName);
            if (entity.draftName.isEmpty() || draftNames.contains(entity.draftName))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid or duplicate parametric object name"));
            draftNames.insert(entity.draftName);
        }
        if (!decodeSeamMetadata(fields, entity, native, seamFormat, error))
            return false;
        parsed.append(entity);
    }
    ProductionData production;
    if (version >= 6 && !loadProduction(root.value("production").toObject(), pieces.size(), production))
        return fail(QCoreApplication::translate("PatternDocument", "Invalid grading or fabric layout data"));

    PatternDocument loaded;
    if (native && root.contains("productInformation")) {
        const auto info = root.value("productInformation").toObject();
        for (const auto* field : {"styleCode", "title", "revision", "material", "notes"}) {
            if (!info.value(QLatin1String(field)).isString())
                return fail(QCoreApplication::translate("PatternDocument", "Invalid product information"));
        }
        loaded.productInformation_ = {info.value("styleCode").toString(), info.value("title").toString(),
            info.value("revision").toString(), info.value("material").toString(), info.value("notes").toString()};
    }
    if (native && root.contains("techPack")) {
        const auto pack = root.value("techPack").toObject();
        if (!pack.value("reportTitle").isString() || !pack.value("billOfMaterials").isString()
            || !pack.value("assemblyInstructions").isString() || !pack.value("includeCuttingQuantities").isBool()
            || !pack.value("includeSizeMeasurements").isBool())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid tech pack options"));
        auto& info = loaded.productInformation_;
        info.reportTitle = pack.value("reportTitle").toString();
        info.billOfMaterials = pack.value("billOfMaterials").toString();
        info.assemblyInstructions = pack.value("assemblyInstructions").toString();
        info.includeCuttingQuantities = pack.value("includeCuttingQuantities").toBool();
        info.includeSizeMeasurements = pack.value("includeSizeMeasurements").toBool();
    }
    if (native && root.contains("productMedia")) {
        const auto media = root.value("productMedia").toObject();
        auto& info = loaded.productInformation_;
        const auto read = [&](const char* key, QByteArray& image) {
            const auto value = media.value(QLatin1String(key));
            if (!value.isString() || value.toString().size() > 8 * 1024 * 1024)
                return false;
            const auto decoded = QByteArray::fromBase64Encoding(value.toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || !validProductImage(decoded.decoded))
                return false;
            image = decoded.decoded;
            return true;
        };
        if (!read("photo", info.photoPng) || !read("sketch", info.sketchPng)
            || !media.value("landscape").isBool() || !media.value("mediaAfterNotes").isBool())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid product images or report layout"));
        info.landscapeReport = media.value("landscape").toBool();
        info.mediaAfterNotes = media.value("mediaAfterNotes").toBool();
    }
    if (native && root.contains("finishedMeasurements")) {
        const auto measurements = root.value("finishedMeasurements").toArray();
        if (!root.value("finishedMeasurements").isArray() || measurements.size() > 100)
            return fail(QCoreApplication::translate("PatternDocument", "Invalid finished measurement table"));
        QSet<QString> labels;
        for (const auto& value : measurements) {
            const auto row = value.toObject();
            FinishedMeasurement item{row.value("label").toString(), row.value("first").toString(),
                                     row.value("second").toString()};
            if (item.label.trimmed().isEmpty() || labels.contains(item.label)
                || item.first.isEmpty() || item.second.isEmpty() || item.first == item.second
                || item.first.size() > 64 || item.second.size() > 64)
                return fail(QCoreApplication::translate("PatternDocument", "Invalid finished measurement reference"));
            if (row.contains("targetMm") || row.contains("toleranceMm")) {
                const auto target = row.value("targetMm");
                const auto tolerance = row.value("toleranceMm");
                if (!target.isDouble() || !tolerance.isDouble() || !std::isfinite(target.toDouble())
                    || !std::isfinite(tolerance.toDouble()) || target.toDouble() < 0
                    || tolerance.toDouble() < 0 || target.toDouble() > 100000 || tolerance.toDouble() > 100000)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid finished measurement target"));
                item.targetMm = target.toDouble();
                item.toleranceMm = tolerance.toDouble();
            }
            labels.insert(item.label);
            loaded.productInformation_.finishedMeasurements.append(std::move(item));
        }
    }
    loaded.production_ = std::move(production);
    loaded.entities_ = std::move(parsed);
    loaded.pieces_ = std::move(pieces);
    loaded.layerVisibility_ = layerVisibility;
    // Version 8 stored size measurements for reference only.
    loaded.production_.useDraftMeasurements = version != 8 || loaded.production_.sizes.isEmpty();
    if (native) {
        const auto mode = root.value("useDraftMeasurements");
        if (!mode.isBool())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid size measurement mode"));
        loaded.production_.useDraftMeasurements = mode.toBool();
    }
    if (historyFormat) {
        const auto steps = root.value("modelingHistory").toArray();
        if (steps.isEmpty())
            return fail(QCoreApplication::translate("PatternDocument", "Missing modeling history"));
        QSet<qsizetype> identities;
        for (const auto& value : steps) {
            const auto entry = value.toObject();
            const auto operation = entry.value("operation").toString();
            ModelingStep step;
            const auto readNames = [](const QJsonValue& value, QVector<QString>& names) {
                if (!value.isArray() || value.toArray().isEmpty())
                    return false;
                for (const auto& name : value.toArray()) {
                    if (!name.isString() || name.toString().isEmpty())
                        return false;
                    names.append(name.toString());
                }
                return true;
            };
            if (!readNames(entry.value("objects"), step.objects))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid modeling object names"));
            if (operation == "rotate-construction") {
                step.rotationPivot = entry.value("pivot").toString();
                if (step.rotationPivot.isEmpty() || !entry.value("degrees").isDouble())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid construction rotation step"));
                step.rotationDegrees = entry.value("degrees").toDouble();
            } else if (operation == "silhouette" || operation == "silhouette-length") {
                if (operation == "silhouette-length")
                    step.lengthScale = entry.value("length").toDouble(-1);
                step.axisFraction = entry.value("axis").toDouble(-1);
                step.topScale = entry.value("top").toDouble(-1);
                step.bottomScale = entry.value("bottom").toDouble(-1);
            } else {
                if (!topologyFormat || !(step.contour = contourOperationFromKey(operation)))
                    return fail(QCoreApplication::translate("PatternDocument", "Unknown modeling operation"));
                const auto widthValue = entry.value("width");
                const auto width = widthValue.toDouble(-1);
                const auto formula = widthValue.toString().trimmed();
                const bool validWidth = widthValue.isDouble() ? std::isfinite(width) && width >= 0
                    : !formula.isEmpty() && usesSpreadWidth(*step.contour);
                const auto panel = entry.value("secondPiece").toDouble(-2);
                if (!readNames(entry.value("guides"), step.guides)
                    || !readNames(entry.value("topology"), step.topology)
                    || !validWidth
                    || panel < -1 || panel >= loaded.pieces_.size() || std::trunc(panel) != panel)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid contour modeling step"));
                if (entry.contains("followingGuides")) {
                    const auto following = entry.value("followingGuides");
                    if (!usesSpreadWidth(*step.contour) || !following.isArray()
                        || (!following.toArray().isEmpty() && !readNames(following, step.followingGuides.emplace())))
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid following guides"));
                    if (!step.followingGuides)
                        step.followingGuides.emplace();
                }
                if (entry.contains("outletWeights")) {
                    const auto weights = entry.value("outletWeights").toArray();
                    const bool crossing = *step.contour == ContourOperation::SpreadAtCrossing;
                    if (crossing ? weights.size() != 4 : *step.contour != ContourOperation::SplitDart
                        || !validDartOutletCount(step.guides.size()) || weights.size() != step.guides.size() - 2)
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid dart outlet weights"));
                    for (const auto& weight : weights) {
                        if (!weight.isDouble() || !std::isfinite(weight.toDouble())
                            || (crossing ? weight.toDouble() < 0 || weight.toDouble() > 10 : weight.toDouble() <= 0))
                            return fail(QCoreApplication::translate("PatternDocument", "Invalid dart outlet weight"));
                        step.outletWeights.append(weight.toDouble());
                    }
                }
                if (entry.contains("preserveSpreadEdges")) {
                    if (*step.contour != ContourOperation::Spread || !entry.value("preserveSpreadEdges").isBool())
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid contour modeling step"));
                    step.preserveSpreadEdges = entry.value("preserveSpreadEdges").toBool();
                }
                step.spreadMm = widthValue.isDouble() ? width : 0;
                step.spreadFormula = formula;
                step.secondPiece = static_cast<qsizetype>(panel);
                if (entry.contains("identity")) {
                    step.identity = entry.value("identity").toInt();
                    if (step.identity <= 0)
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid contour modeling step"));
                }
                const auto identity = step.outputIdentity(loaded.history_.size());
                if (identities.contains(identity))
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid contour modeling step"));
                identities.insert(identity);
                if (entry.contains("edgeShapes")) {
                    if (!entry.value("edgeShapes").isObject())
                        return fail(QCoreApplication::translate("PatternDocument", "Invalid contour modeling step"));
                    const auto shapes = entry.value("edgeShapes").toObject();
                    for (auto shape = shapes.begin(); shape != shapes.end(); ++shape) {
                        const auto coordinates = shape.value().toArray();
                        if (coordinates.size() != 2 || !coordinates[0].isDouble() || !coordinates[1].isDouble())
                            return fail(QCoreApplication::translate("PatternDocument", "Invalid contour modeling step"));
                        step.edgeShapes.insert(shape.key(), {coordinates[0].toDouble(), coordinates[1].toDouble()});
                    }
                }


            }
            if (topologyFormat) {
                step.rotationPivot = canonicalContourName(step.rotationPivot);
                for (auto& name : step.objects)
                    name = canonicalContourName(name);
                for (auto& name : step.guides)
                    name = canonicalContourName(name);
            }
            loaded.history_.append(std::move(step));
        }
    }
    if (topologyFormat) {
        if (std::ranges::none_of(loaded.history_, [](const auto& step) { return step.contour.has_value(); }))
            return fail(QCoreApplication::translate("PatternDocument", "Missing contour modeling steps"));
        const auto sources = root.value("modelingSources").toArray();
        if (sources.isEmpty() && std::ranges::any_of(loaded.history_, [](const auto& step) {
                return step.contour && step.contour != ContourOperation::FreeAllowanceT;
            }))
            return fail(QCoreApplication::translate("PatternDocument", "Missing modeling sources"));
        QSet<QString> names = draftNames;
        for (const auto& value : sources) {
            const auto entry = value.toObject();
            const auto name = entry.value("name").toString();
            const auto piece = entry.value("piece").toDouble(-2);
            const auto layer = entry.value("layer").toString();
            if (name.isEmpty() || name.startsWith(u'@') || names.contains(name)
                || piece < -1 || piece >= loaded.pieces_.size() || std::trunc(piece) != piece
                || (layer != "main" && layer != "construction"))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid modeling source binding"));
            names.insert(name);
            SourceBinding binding{name, static_cast<qsizetype>(piece),
                                  layer == "main" ? Layer::Main : Layer::Construction};
            if (entry.contains("edgeMetadata")) {
                if (!native || binding.layer != Layer::Main || binding.piece < 0 ||
                    !entry.value("edgeMetadata").isObject())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid modeling source binding"));
                Entity metadata{Shape::Line, {}, {}, {}, binding.piece, binding.layer};
                if (!decodeSeamMetadata(entry.value("edgeMetadata").toObject(), metadata, true, true, error))
                    return false;
                binding.edgeMetadata = std::move(metadata);
            }
            loaded.hiddenSources_.append(std::move(binding));
        }
    }
    QVector<SeamLink> decodedLinks;
    const bool earlyLinks = std::ranges::any_of(loaded.history_, [](const auto& step) {
        return step.contour == ContourOperation::FreeAllowanceT;
    });
    if (linkedFormat) {
        const auto links = root.value("seamLinks").toArray();
        if (links.isEmpty())
            return fail(QCoreApplication::translate("PatternDocument", "Missing seam links"));
        const auto readNames = [](const QJsonValue& value, QVector<QString>& result) {
            for (const auto& item : value.toArray()) {
                if (!item.isString() || item.toString().isEmpty())
                    return false;
                result.append(item.toString());
            }
            return !result.isEmpty();
        };
        for (const auto& value : links) {
            const auto record = value.toObject();
            SeamLink link;
            const auto count = record.value("notches").toDouble(-1);
            if (!readNames(record.value("first"), link.first) || !readNames(record.value("second"), link.second)
                || !record.value("reverseFirst").isBool() || !record.value("reverseSecond").isBool()
                || !record.value("ease").isDouble() || !record.value("tolerance").isDouble()
                || count < 0 || count > 20 || std::trunc(count) != count)
                return fail(QCoreApplication::translate("PatternDocument", "Invalid seam link"));
            link.reverseFirst = record.value("reverseFirst").toBool();
            link.reverseSecond = record.value("reverseSecond").toBool();
            link.targetEaseMm = record.value("ease").toDouble();
            link.toleranceMm = record.value("tolerance").toDouble();
            link.notchPairs = static_cast<int>(count);
            if (record.contains("allowance")) {
                if (!record.value("allowance").isDouble())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid shared seam allowance"));
                link.allowanceMm = record.value("allowance").toDouble();
            }
            if (record.contains("roundPairedEnds")) {
                if (!record.value("roundPairedEnds").isBool())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid allowance corner setting"));
                link.roundPairedEnds = record.value("roundPairedEnds").toBool();
            }
            if (record.contains("pairedCornerEnd")) {
                link.pairedCornerEnd = record.value("pairedCornerEnd").toInt(-1);
                if (link.pairedCornerEnd < 1 || link.pairedCornerEnd > 2 || !link.roundPairedEnds)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid allowance corner setting"));
            }
            if (record.contains("gradedLengthMeasurement")) {
                if (!record.value("gradedLengthMeasurement").isString())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid graded seam measurement"));
                link.gradedLengthMeasurement = record.value("gradedLengthMeasurement").toString();
            }
            const auto readSpans = [&](const QString& key, auto& spans) {
                if (!record.contains(key))
                    return true;
                if (!record.value(key).isObject())
                    return false;
                const auto ranges = record.value(key).toObject();
                for (auto it = ranges.constBegin(); it != ranges.constEnd(); ++it) {
                    const auto span = it.value().toArray();
                    if (span.size() != 2 || !span[0].isDouble() || !span[1].isDouble())
                        return false;
                    spans.insert(it.key(), {span[0].toDouble(), span[1].toDouble()});
                }
                return true;
            };
            if (!readSpans("firstSpan", link.firstSpan) || !readSpans("secondSpan", link.secondSpan))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid partial seam interval"));
            const auto readIntervals = [&](const QString& key, auto& sizes) {
                if (!record.contains(key))
                    return true;
                const auto ranges = record.value(key).toObject();
                if (ranges.isEmpty())
                    return false;
                for (auto it = ranges.constBegin(); it != ranges.constEnd(); ++it) {
                    for (const auto entry : it.value().toArray()) {
                        const auto pair = entry.toArray();
                        if (pair.size() != 2 || !pair[0].isDouble() || !pair[1].isDouble())
                            return false;
                        sizes[it.key()].append({pair[0].toDouble(), pair[1].toDouble()});
                    }
                    if (!sizes.contains(it.key()))
                        return false;
                }
                return true;
            };
            if (!readIntervals("firstIntervals", link.firstIntervals)
                || !readIntervals("secondIntervals", link.secondIntervals))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid sewing intervals"));
            if (!validSeamLink(link) || decodedLinks.contains(link) ||
                (!link.gradedLengthMeasurement.isEmpty() &&
                 std::ranges::any_of(decodedLinks, [&](const auto& previous) {
                    return previous.gradedLengthMeasurement == link.gradedLengthMeasurement;
                 })))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid seam link"));
            decodedLinks.append(std::move(link));
        }
        if (earlyLinks)
            loaded.seamLinks_ = decodedLinks;
    }
    if (version >= 8) {
        ParametricDraft draft;
        if (!loadDraft(root.value("parametricDraft").toObject(), draft))
            return fail(QCoreApplication::translate("PatternDocument", "Invalid parametric draft"));
        QString draftError;
        for (const auto& source : loaded.hiddenSources_) {
            if (std::ranges::find(draft.edges, source.name, &DraftEdge::name) == draft.edges.end())
                return fail(QCoreApplication::translate("PatternDocument", "Unknown modeling source binding '%1'").arg(source.name));
        }
        const auto storedObjects = loaded.entities_;
        if (!loaded.setParametricDraft(std::move(draft), &draftError))
            return fail(draftError);
        if (loaded.entities_.size() != storedObjects.size())
            return fail(QCoreApplication::translate("PatternDocument", "Parametric object list does not match the draft"));
        if (topologyFormat) {
            QHash<QString, Entity> replayed;
            for (const auto& entity : loaded.entities_) {
                if (!entity.draftName.isEmpty())
                    replayed.insert(entity.draftName, entity);
            }
            loaded.entities_ = storedObjects;
            for (auto& stored : loaded.entities_) {
                if (stored.draftName.isEmpty())
                    continue;
                const auto generated = replayed.constFind(stored.draftName);
                if (generated == replayed.cend() || stored.shape != generated->shape
                    || stored.piece != generated->piece || stored.layer != generated->layer)
                    return fail(QCoreApplication::translate("PatternDocument", "Parametric object list does not match the replayed draft"));
                const auto sourceLayer = stored.dxfLayer;
                stored = generated.value();
                stored.dxfLayer = sourceLayer;
                replayed.remove(stored.draftName);
            }
            if (!replayed.isEmpty())
                return fail(QCoreApplication::translate("PatternDocument", "Missing replayed parametric objects"));
        } else {
            for (qsizetype i = 0; i < storedObjects.size(); ++i) {
                const auto& stored = storedObjects[i];
                auto& generated = loaded.entities_[i];
                if (stored.draftName != generated.draftName || stored.shape != generated.shape)
                    return fail(QCoreApplication::translate("PatternDocument", "Parametric object list does not match the draft"));
                generated.dxfLayer = stored.dxfLayer;
            }
        }
    }
    if (!earlyLinks) {
        for (auto& link : decodedLinks) {
            if (!loaded.addSeamLink(std::move(link), error))
                return false;
        }
    }
    if (root.contains("libraryInstances")) {
        const auto instances = root.value("libraryInstances");
        if (!native || version < 8 || !instances.isArray())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid library instance list"));
        const auto readBindings = [](const QJsonValue& value, QMap<QString, QString>& bindings) {
            static const QRegularExpression identifier(QStringLiteral("\\A[A-Za-z_][A-Za-z_0-9]{0,63}\\z"));
            if (!value.isObject())
                return false;
            QSet<QString> destinations;
            const auto object = value.toObject();
            for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                const auto target = it.value().toString();
                if (!identifier.match(it.key()).hasMatch() || !identifier.match(target).hasMatch()
                    || destinations.contains(target))
                    return false;
                destinations.insert(target);
                bindings.insert(it.key(), target);
            }
            return true;
        };
        static const QRegularExpression digestPattern(QStringLiteral("\\A[0-9a-f]{64}\\z"));
        for (const auto& value : instances.toArray()) {
            const auto record = value.toObject();
            LibraryInstance instance;
            instance.sourceName = record.value("sourceName").toString();
            instance.revision = record.value("revision").toString();
            instance.sourceStructure = record.value("structure").toString();
            instance.installedFormulas = record.value("formulas").toString();
            if (instance.sourceName.trimmed().isEmpty() || instance.sourceName.size() > 255
                || !digestPattern.match(instance.revision).hasMatch()
                || !digestPattern.match(instance.sourceStructure).hasMatch()
                || !digestPattern.match(instance.installedFormulas).hasMatch()
                || !readBindings(record.value("measurements"), instance.measurements)
                || !readBindings(record.value("parameters"), instance.parameters)
                || !readBindings(record.value("points"), instance.points) || instance.points.isEmpty()
                || !readBindings(record.value("edges"), instance.edges))
                return fail(QCoreApplication::translate("PatternDocument", "Invalid library instance record"));
            if (record.contains("sourcePath")) {
                const auto relative = record.value("sourcePath").toString();
                if (!validLibraryPath(relative, instance.sourceName))
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid relative library path"));
                instance.sourcePath = QDir::cleanPath(directory.absoluteFilePath(relative));
            }
            loaded.libraryInstances_.append(std::move(instance));
        }
    }
    if (root.contains("sizeCutHistory")) {
        const auto cuts = root.value("sizeCutHistory").toArray();
        if (!native || cuts.isEmpty() || cuts.size() > loaded.pieces_.size())
            return fail(QCoreApplication::translate("PatternDocument", "Invalid variable cut history"));
        QSet<qsizetype> used;
        const auto pieceIndex = [&](const QJsonValue& value) -> qsizetype {
            const auto index = value.toDouble(-1);
            return index >= 0 && index < loaded.pieces_.size() && std::trunc(index) == index
                ? static_cast<qsizetype>(index) : -1;
        };
        for (const auto& cut : cuts) {
            const auto row = cut.toObject();
            SizeCutStep step;
            step.piece = pieceIndex(row.value("piece"));
            step.countFormula = row.value("countFormula").toString();
            const auto guides = row.value("guides").toArray();
            if (step.piece < 0 || step.countFormula.isEmpty() || step.countFormula.size() > 4096
                || guides.isEmpty() || guides.size() > maxCrossingGuides)
                return fail(QCoreApplication::translate("PatternDocument", "Invalid variable cut inputs"));
            for (const auto& guide : guides) {
                if (!guide.isString())
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid variable cut guide"));
                step.guides.append(guide.toString());
            }
            const auto panels = row.value("panels").toObject();
            static const QRegularExpression key(QStringLiteral("\\Aroot(?:/[1-8]\\.[1-9][0-9]*){0,128}\\z"));
            for (auto panel = panels.constBegin(); panel != panels.constEnd(); ++panel) {
                const auto index = pieceIndex(panel.value());
                if (index < 0 || used.contains(index) || !key.match(panel.key()).hasMatch()
                    || (index != step.piece && std::ranges::any_of(loaded.entities_, [index](const auto& entity) {
                        return entity.piece == index;
                    })))
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid variable cut panel identifier"));
                used.insert(index);
                step.panels.insert(panel.key(), index);
            }
            if (step.panels.value(QStringLiteral("root"), -1) != step.piece)
                return fail(QCoreApplication::translate("PatternDocument", "The root panel must retain the source piece identifier"));
            for (const auto& value : row.value("silhouettes").toArray()) {
                const auto fields = value.toArray();
                if (fields.size() != 5)
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid cut panel silhouette"));
                const auto panel = pieceIndex(fields[0]);
                const PanelSilhouette shape{fields[1].toDouble(-1), fields[2].toDouble(-1),
                                            fields[3].toDouble(-1), fields[4].toDouble(-1)};
                const auto scale = [](double ratio) { return ratio >= 0.2 && ratio <= 5; };
                if (std::ranges::find(step.panels, panel) == step.panels.end()
                    || step.silhouettes.value(panel).size() >= 64 || !(shape.axisFraction >= 0 && shape.axisFraction <= 1)
                    || !scale(shape.topScale) || !scale(shape.bottomScale) || !scale(shape.lengthScale))
                    return fail(QCoreApplication::translate("PatternDocument", "Invalid cut panel silhouette"));
                step.silhouettes[panel].append(shape);
            }
            loaded.sizeCuts_.append(std::move(step));
        }
        const auto storedPanels = loaded.pieces_.size();
        if (!loaded.refreshSizeCutPanels(error) || !loaded.validateSeamLinks(error))
            return false;
        if (loaded.pieces_.size() != storedPanels)
            return fail(QCoreApplication::translate("PatternDocument", "The variable cut history is missing panel identifiers"));
    }
    *this = std::move(loaded);
    return true;
}
}
