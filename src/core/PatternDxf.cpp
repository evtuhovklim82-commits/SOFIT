#include "PatternDxf.h"
#include <QCoreApplication>
#include "PieceMarkings.h"
#include "EntityPath.h"
#include "DxfImport.h"
#include "Production.h"

#include <QLineF>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <map>
#include <set>
#include <tuple>
#include <limits>
#include <QMap>
#include <QPainterPath>
#include <QPolygonF>
#include <QRectF>
#include <QSaveFile>
#include <QTextStream>
#include <algorithm>
#include <cmath>
#include <QStringList>

namespace opc {
namespace {
class DxfWriter {
public:
    explicit DxfWriter(QTextStream& stream) : stream_(stream) {}

    template<class T>
    void group(int code, const T& value) { stream_ << code << '\n' << value << '\n'; }

    void section(const char* name) {
        group(0, "SECTION");
        group(2, name);
    }

    void point(int code, QPointF position, bool planar = false) {
        group(code, position.x());
        group(code + 10, -position.y());
        if (!planar)
            group(code + 20, 0);
    }

    void entity(const char* type, const QString& layer, const char* subclass) {
        group(0, type);
        group(100, "AcDbEntity");
        group(8, layer);
        group(100, subclass);
    }

    void polyline(const QString& layer, const QPolygonF& vertices, bool closed) {
        if (vertices.size() < 2)
            return;
        entity("LWPOLYLINE", layer, "AcDbPolyline");
        group(90, vertices.size());
        group(70, closed ? 1 : 0);
        for (const auto& vertex : vertices)
            point(10, vertex, true);
    }

    void apparelPolyline(const QString& layer, const QPolygonF& points, bool closed) {
        if (points.size() < 2)
            return;
        entity("POLYLINE", layer, "AcDb2dPolyline");
        group(66, 1);
        point(10, {});
        group(70, closed ? 1 : 0);
        for (const auto& vertex : points) {
            entity("VERTEX", layer, "AcDbVertex");
            group(100, "AcDb2dVertex");
            point(10, vertex);
            group(70, 0);
        }
        group(0, "SEQEND");
        group(8, layer);
    }

    void line(const QString& layer, QPointF start, QPointF end) {
        entity("LINE", layer, "AcDbLine");
        point(10, start);
        point(11, end);
    }

    void lines(const QString& layer, const QPainterPath& path) {
        for (qsizetype i = 1; i < path.elementCount(); ++i) {
            if (path.elementAt(i).isLineTo())
                line(layer, path.elementAt(i - 1), path.elementAt(i));
        }
    }

    void symbol(const QPainterPath& path, const QString& layer = pieceSymbolLayer) {
        // Flatten compensated circles to within 0.01 mm.
        const auto zoom = QTransform::fromScale(100, 100);
        const auto unzoom = QTransform::fromScale(0.01, 0.01);
        for (const auto& stroke : path.toSubpathPolygons(zoom))
            polyline(layer, unzoom.map(stroke), false);
    }

private:
    QTextStream& stream_;
};

void writeHeader(DxfWriter& dxf, const QStringList& layers) {
    dxf.section("HEADER");
    dxf.group(9, "$ACADVER");
    dxf.group(1, "AC1015");
    dxf.group(9, "$INSUNITS");
    dxf.group(70, 4);
    dxf.group(9, "$MEASUREMENT");
    dxf.group(70, 1);
    dxf.group(0, "ENDSEC");

    dxf.section("TABLES");
    dxf.group(0, "TABLE");
    dxf.group(2, "LAYER");
    dxf.group(5, "32");
    dxf.group(100, "AcDbSymbolTable");
    dxf.group(70, layers.size());
    for (const auto& layer : layers) {
        dxf.group(0, "LAYER");
        dxf.group(100, "AcDbSymbolTableRecord");
        dxf.group(100, "AcDbLayerTableRecord");
        dxf.group(2, layer);
        dxf.group(70, 0);
        dxf.group(62, 7);
        dxf.group(6, "CONTINUOUS");
    }
    dxf.group(0, "ENDTAB");
    dxf.group(0, "ENDSEC");
}

QString dxfText(const QString& text) {
    QString escaped;
    for (const QChar character : text) {
        const unsigned code = character.unicode();
        if (code < 32 || code > 126 || character == '\\' || character == '%')
            escaped += QStringLiteral("\\U+%1").arg(code, 4, 16, QLatin1Char('0')).toUpper();
        else
            escaped += character;
    }
    return escaped;
}
}

bool exportApparelDxf(const QString& path, const PatternDocument& document,
                      const QString& size, QString& error, bool astm) {
    QVector<PieceGeometry> outlines;
    for (qsizetype i = 0; i < document.pieces().size(); ++i) {
        const auto outline = analyzePiece(document, i);
        if (outline.error != ContourError::None || outline.allowanceFailed) {
            error = QCoreApplication::translate("PatternDxf", "Cannot export an invalid cutting or sewing contour: %1.")
                .arg(document.pieces()[i].name);
            return false;
        }
        outlines.append(outline);
    }
    if (outlines.isEmpty()) {
        error = QCoreApplication::translate("PatternDxf", "The project has no pieces to export.");
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    QTextStream stream(&file);
    stream.setRealNumberPrecision(17);
    DxfWriter dxf(stream);
    writeHeader(dxf, {"0", "1", "4", "5", "6", "7", "8", "9", "10", "11", "13", "14"});
    const auto text = [&](const QString& value, double y = 0) {
        dxf.entity("TEXT", QStringLiteral("1"), "AcDbText");
        dxf.point(10, {0, y});
        dxf.group(40, 2.5);
        dxf.group(1, dxfText(value));
    };
    const auto blockName = [](qsizetype i) { return QStringLiteral("SOFIT_%1").arg(i + 1); };
    const auto pieceSize = [&](const Piece& piece) {
        return size.isEmpty() ? (piece.size.isEmpty() ? QStringLiteral("BASE") : piece.size) : size;
    };
    const auto polygon = [&](const QString& layer, QPolygonF points, bool closed) {
        if (closed && points.size() > 1 && points.first() == points.last())
            points.removeLast();
        dxf.apparelPolyline(layer, points, closed);
    };
    const auto flatten = [&](const QString& layer, const QPainterPath& geometry) {
        const auto zoom = QTransform::fromScale(100, 100);
        const auto unzoom = QTransform::fromScale(0.01, 0.01);
        for (const auto& stroke : geometry.toSubpathPolygons(zoom))
            polygon(layer, unzoom.map(stroke), false);
    };
    dxf.section("BLOCKS");
    for (qsizetype i = 0; i < outlines.size(); ++i) {
        const auto& outline = outlines[i];
        const auto& piece = document.pieces()[i];
        const bool hasAllowance = !outline.allowance.isEmpty();
        const auto marks = buildPieceMarkings(piece, outline, hasAllowance);
        if (marks.invalidAnchoredSymbols || marks.notchesMissingCutOutline) {
            error = QCoreApplication::translate("PatternDxf", "Cannot place an export mark on the contour: %1.").arg(piece.name);
            return false;
        }
        dxf.entity("BLOCK", "0", "AcDbBlockBegin");
        dxf.group(2, blockName(i));
        dxf.group(70, 0);
        dxf.point(10, {});
        dxf.group(3, blockName(i));
        text(QStringLiteral("Piece Name: ") + piece.name, 0);
        text(QStringLiteral("Size: ") + pieceSize(piece), 4);
        text(QStringLiteral("Quantity: %1").arg(piece.cutCount) + (astm ? QStringLiteral(",0") : QString{}), 8);
        polygon("1", hasAllowance ? outline.allowance : outline.contour, true);
        if (hasAllowance)
            polygon("14", outline.contour, true);
        if (marks.grainline.elementCount() >= 2)
            dxf.line("7", marks.grainline.elementAt(0), marks.grainline.elementAt(1));
        for (qsizetype point = 1; point < marks.notches.elementCount(); ++point) {
            if (!marks.notches.elementAt(point).isLineTo())
                continue;
            const QPointF a = marks.notches.elementAt(point - 1);
            const QPointF b = marks.notches.elementAt(point);
            dxf.entity("POINT", "4", "AcDbPoint");
            // The on-screen tick straddles the boundary. An exchange slit starts
            // on the cutting outline and points into the fabric.
            const QLineF slit((2 * a + b) / 3, a);
            dxf.point(10, slit.p1(), true);
            dxf.group(30, slit.length());
            dxf.group(50, slit.angle());
        }
        for (const auto& entity : document.entities()) {
            if (entity.piece != i || entity.layer != Layer::Construction || entity.dxfLayer == "7"
                || (entity.dxfLayer == "14" && hasAllowance))
                continue;
            if (entity.shape == Shape::Point) {
                // SKETCH construction points are not instructions to drill.
                if (entity.dxfLayer == "DRILL" || entity.dxfLayer == "13") {
                    dxf.entity("POINT", "13", "AcDbPoint");
                    dxf.point(10, entity.a);
                }
            } else {
                const auto layer = QStringList{"4", "5", "6", "9", "10", "11", "14"}.contains(entity.dxfLayer)
                    ? entity.dxfLayer : QStringLiteral("8");
                if (layer == "4" && entity.shape == Shape::Line) {
                    dxf.entity("POINT", "4", "AcDbPoint");
                    dxf.point(10, entity.a, true);
                    dxf.group(30, QLineF(entity.a, entity.b).length());
                    dxf.group(50, QLineF(entity.a, entity.b).angle());
                } else if (QStringList{"5", "6", "9", "10"}.contains(layer) && entity.shape == Shape::Line) {
                    dxf.line(layer, entity.a, entity.b);
                } else {
                    flatten(layer, entityPath(entity));
                }
            }
        }
        for (const auto& stroke : marks.anchoredSymbols)
            flatten("8", stroke);
        dxf.entity("ENDBLK", "0", "AcDbBlockEnd");
    }
    dxf.group(0, "ENDSEC");
    dxf.section("ENTITIES");
    text(astm ? QStringLiteral("ASTM/D13Proposal 1 Version: D 6673-04") : QStringLiteral("Product: SOFIT"), 0);
    text(QStringLiteral("Units: METRIC"), 4);
    text(QStringLiteral("Sample Size: ") + pieceSize(document.pieces().front()), 8);
    for (qsizetype i = 0; i < outlines.size(); ++i) {
        dxf.entity("INSERT", "1", "AcDbBlockReference");
        dxf.group(2, blockName(i));
        dxf.point(10, {});
    }
    dxf.group(0, "ENDSEC");
    dxf.group(0, "EOF");
    stream.flush();
    if (stream.status() == QTextStream::Ok && file.commit()) {
        error.clear();
        return true;
    }
    error = file.errorString();
    return false;
}

bool exportGradedApparelDxf(const QString& path, const PatternDocument& document, QString& error) {
    const auto fail = [&](QString message) {
        error = std::move(message);
        return false;
    };
    const QFileInfo target(path);
    const auto rulTarget = target.absolutePath() + u'/' + target.completeBaseName() + QStringLiteral(".rul");
    if (QFileInfo::exists(path) || QFileInfo::exists(rulTarget))
        return fail(QCoreApplication::translate("PatternDxf", "Choose a new name. The DXF or RUL file already exists."));
    const auto& sizes = document.production().sizes;
    if (sizes.isEmpty() || sizes.size() > 99)
        return fail(QCoreApplication::translate("PatternDxf", "DXF + RUL export requires between 1 and 99 graded sizes."));
    ExchangeGradeTable table;
    table.name = QStringLiteral("SOFIT-GRADE");
    const auto sample = std::ranges::find_if(sizes, [&](const auto& size) {
        return size.source == exchangeSampleSource && !document.pieces().isEmpty()
            && std::ranges::all_of(document.pieces(), [&](const auto& piece) { return piece.size == size.name; });
    });
    if (sample == sizes.cend()) {
        table.sampleSize = QStringLiteral("BASE");
        while (std::ranges::any_of(sizes, [&](const auto& size) { return size.name == table.sampleSize; }))
            table.sampleSize += u'_';
        table.sizes.append(table.sampleSize);
    } else {
        table.sampleSize = sample->name;
    }
    for (const auto& size : sizes)
        table.sizes.append(size.name);
    if (table.sizes.size() < 2)
        return fail(QCoreApplication::translate("PatternDxf", "DXF + RUL export requires between 1 and 99 graded sizes."));

    QStringList projectionOrder{table.sampleSize};
    for (const auto& size : table.sizes) {
        if (size != table.sampleSize)
            projectionOrder.append(size);
    }
    QVector<qsizetype> tableOrder;
    for (const auto& size : table.sizes)
        tableOrder.append(projectionOrder.indexOf(size));

    QTemporaryDir staging(target.absolutePath() + QStringLiteral("/.sofit-exchange-XXXXXX"));
    if (!staging.isValid())
        return fail(staging.errorString());
    QVector<DxfDrawing> drawings;
    const auto projection = staging.filePath(QStringLiteral("projection.dxf"));
    for (qsizetype i = 0; i < projectionOrder.size(); ++i) {
        const auto size = i == 0 && sample == sizes.cend() ? QString{} : projectionOrder[i];
        if (!exportApparelDxf(projection, gradedPattern(document, size), projectionOrder[i], error))
            return false;
        auto drawing = readDxf(projection, error);
        if (!drawing)
            return false;
        if (drawing->pieceMetadata.size() != document.pieces().size()
            || drawing->skipped.contains(QStringLiteral("BLOCK 1")))
            return fail(QCoreApplication::translate("PatternDxf", "Cannot match the contours of every piece across sizes."));
        drawings.append(std::move(*drawing));
    }
    const auto stagedDxf = staging.filePath(QStringLiteral("pattern.dxf"));
    const auto stagedRul = staging.filePath(QStringLiteral("pattern.rul"));
    QFile dxfFile(stagedDxf);
    if (!dxfFile.open(QIODevice::WriteOnly))
        return fail(dxfFile.errorString());
    QTextStream stream(&dxfFile);
    stream.setRealNumberPrecision(17);
    DxfWriter dxf(stream);
    writeHeader(dxf, {"0", "1", "4", "6", "7", "8", "9", "10", "11", "13", "14"});
    const auto flip = [](QPointF p) { return QPointF(p.x(), -p.y()); };
    const auto text = [&](const QString& layer, const QString& value, QPointF point) {
        dxf.entity("TEXT", layer, "AcDbText");
        dxf.point(10, flip(point));
        dxf.group(40, 2.5);
        dxf.group(1, dxfText(value));
    };
    const auto blockName = [](qsizetype i) { return QStringLiteral("SOFIT_%1").arg(i + 1); };
    const auto pathPoints = [](const DxfPath& path) {
        QPolygonF points{path.entities.front().a};
        if (path.entities.front().shape != Shape::Point) {
            for (const auto& edge : path.entities)
                points.append(edge.b);
        }
        return points;
    };
    const auto blocks = [](const DxfDrawing& drawing) {
        QMap<qsizetype, QVector<const DxfPath*>> result;
        for (const auto& path : drawing.paths) {
            // Generated deltas are in global DXF axes.
            if (path.layer != "5")
                result[path.contour].append(&path);
        }
        return result.values();
    };
    QVector<QList<QVector<const DxfPath*>>> allPaths;
    for (const auto& drawing : drawings)
        allPaths.append(blocks(drawing));

    qsizetype totalVertices = 0;
    dxf.section("BLOCKS");
    for (qsizetype i = 0; i < document.pieces().size(); ++i) {
        const auto& piece = document.pieces()[i];
        const auto mismatch = [&] {
            return fail(QCoreApplication::translate("PatternDxf", "Cannot match geometry across sizes on piece %1. Use individual DXF files.")
                        .arg(piece.name));
        };
        dxf.entity("BLOCK", "0", "AcDbBlockBegin");
        dxf.group(2, blockName(i));
        dxf.group(70, 0);
        dxf.point(10, {});
        dxf.group(3, blockName(i));
        text("1", QStringLiteral("Piece Name: ") + piece.name, {});
        text("1", QStringLiteral("Size Name: ") + table.sampleSize, {0, 4});
        text("1", QStringLiteral("Quantity: %1,0").arg(piece.cutCount), {0, 8});
        using PointKey = std::pair<double, double>;
        std::map<PointKey, int> assigned;
        std::set<std::tuple<QString, double, double>> used;
        const auto emitRule = [&](const QString& layer, const QVector<QPointF>& positions) {
            const auto first = positions.front();
            const auto key = PointKey{first.x(), first.y()};
            QVector<QPointF> offsets;
            for (const auto index : tableOrder)
                offsets.append(positions[index] - first);
            auto it = assigned.find(key);
            if (it != assigned.end()) {
                const auto& existing = table.deltas[it->second];
                for (qsizetype j = 0; j < existing.size(); ++j) {
                    if (QLineF(existing[j], offsets[j]).length() > 0.000001)
                        return false;
                }
            } else {
                const int next = int(table.deltas.size()) + 1;
                it = assigned.emplace(key, next).first;
                table.deltas.insert(next, std::move(offsets));
            }
            if (used.insert({layer, first.x(), first.y()}).second)
                text(layer, QStringLiteral("# %1").arg(it->second), first);
            return true;
        };
        for (const auto& parts : allPaths) {
            if (i >= parts.size() || parts[i].size() != allPaths.front()[i].size())
                return mismatch();
        }
        std::map<PointKey, QVector<QPointF>> landmarks;
        for (qsizetype j = 0; j < allPaths.front()[i].size(); ++j) {
            const auto& base = *allPaths.front()[i][j];
            if (base.layer == "4")
                continue;
            QVector<QPolygonF> coordinates;
            for (const auto& parts : allPaths) {
                if (parts[i][j]->layer != base.layer)
                    return mismatch();
                coordinates.append(pathPoints(*parts[i][j]));
            }
            if (!std::ranges::all_of(coordinates, [&](const auto& points) {
                return points.size() == coordinates.front().size();
            }))
                continue;
            for (qsizetype k = 0; k < coordinates.front().size(); ++k) {
                QVector<QPointF> aligned;
                for (const auto& points : coordinates)
                    aligned.append(points[k]);
                const auto point = aligned.front();
                landmarks.try_emplace(PointKey{point.x(), point.y()}, std::move(aligned));
            }
        }
        for (qsizetype j = 0; j < allPaths.front()[i].size(); ++j) {
            const auto& base = *allPaths.front()[i][j];
            QVector<QPolygonF> coordinates;
            for (const auto& parts : allPaths) {
                const auto& path = *parts[i][j];
                if (path.layer != base.layer || path.closed != base.closed
                    || path.entities.front().shape != base.entities.front().shape
                    || std::ranges::any_of(path.entities, [](const auto& entity) {
                        return entity.shape != Shape::Line && entity.shape != Shape::Point;
                    }))
                    return mismatch();
                coordinates.append(pathPoints(path));
            }
            const auto wire = base.layer;
            if (base.entities.front().shape == Shape::Point || wire == "4") {
                if (wire == "4") {
                    if (base.entities.size() != 1)
                        return mismatch();
                    const auto& line = base.entities.front();
                    dxf.entity("POINT", wire, "AcDbPoint");
                    dxf.point(10, flip(line.a), true);
                    dxf.group(30, QLineF(line.a, line.b).length());
                    dxf.group(50, QLineF(flip(line.a), flip(line.b)).angle());
                } else {
                    dxf.entity("POINT", wire, "AcDbPoint");
                    dxf.point(10, flip(coordinates.front().front()));
                }
                QVector<QPointF> anchors;
                for (const auto& points : coordinates)
                    anchors.append(points.front());
                if (!emitRule(wire, anchors))
                    return mismatch();
                ++totalVertices;
                continue;
            }

            const auto writePath = [&](const QVector<QVector<QPointF>>& positions) {
                QPolygonF outline;
                for (const auto& points : positions)
                    outline.append(flip(points.front()));
                if (QStringList{"6", "7", "9", "10"}.contains(wire) && outline.size() == 2)
                    dxf.line(wire, outline[0], outline[1]);
                else
                    dxf.apparelPolyline(wire, outline, base.closed);
                return wire == "6" || std::ranges::all_of(positions, [&](const auto& points) { return emitRule(wire, points); });
            };
            const auto sameVertices = std::ranges::all_of(coordinates, [&](const auto& points) {
                return points.size() == coordinates.front().size();
            });
            if (sameVertices) {
                QVector<QVector<QPointF>> positions;
                auto count = coordinates.front().size() - (base.closed ? 1 : 0);
                if (count > 2048 || totalVertices + count > 18000)
                    return fail(QCoreApplication::translate("PatternDxf", "Combined grading exceeds the DXF vertex limit. Export fewer sizes."));
                totalVertices += count;
                for (qsizetype k = 0; k < count; ++k) {
                    QVector<QPointF> aligned;
                    for (const auto& points : coordinates)
                        aligned.append(points[k]);
                    positions.append(std::move(aligned));
                }
                if (!writePath(positions))
                    return mismatch();
                continue;
            }

            // The curve approximation can have different vertex counts at each
            // size. Use every size's breakpoints on a shared normalized length
            // grid so corners and the vectorized geometry survive the mapping.
            QVector<QVector<double>> stations;
            QVector<double> grid;
            double shortest = std::numeric_limits<double>::infinity();
            for (const auto& points : coordinates) {
                QVector<double> cumulative{0.};
                for (qsizetype k = 1; k < points.size(); ++k)
                    cumulative.append(cumulative.back() + QLineF(points[k - 1], points[k]).length());
                const auto length = cumulative.back();
                if (length <= 0.000001)
                    return mismatch();
                shortest = std::min(shortest, length);
                for (auto& distance : cumulative)
                    distance /= length;
                stations.append(std::move(cumulative));
            }
            const auto stationAt = [](const QPolygonF& path, const QVector<double>& distances, QPointF point)
                -> std::optional<double> {
                for (qsizetype k = 1; k < path.size(); ++k) {
                    const auto edge = path[k] - path[k - 1];
                    const double squared = QPointF::dotProduct(edge, edge);
                    if (squared == 0)
                        continue;
                    const auto t = std::clamp(QPointF::dotProduct(point - path[k - 1], edge) / squared, 0., 1.);
                    if (QLineF(path[k - 1] + t * edge, point).length() < 0.000001)
                        return distances[k - 1] + t * (distances[k] - distances[k - 1]);
                }
                return {};
            };
            QVector<QVector<double>> anchors(coordinates.size(), QVector<double>{0.});
            for (qsizetype k = 1; k + 1 < coordinates.front().size(); ++k) {
                const auto point = coordinates.front()[k];
                const auto match = landmarks.find({point.x(), point.y()});
                if (match == landmarks.end())
                    continue;
                QVector<double> aligned{stations.front()[k]};
                for (qsizetype m = 1; m < coordinates.size(); ++m) {
                    const auto candidate = stationAt(coordinates[m], stations[m], match->second[m]);
                    if (!candidate || *candidate <= anchors[m].back() || *candidate >= 1)
                        break;
                    aligned.append(*candidate);
                }
                if (aligned.size() == coordinates.size()) {
                    for (qsizetype m = 0; m < aligned.size(); ++m)
                        anchors[m].append(aligned[m]);
                }
            }
            for (auto& anchor : anchors)
                anchor.append(1.);
            for (qsizetype m = 0; m < stations.size(); ++m) {
                for (auto& station : stations[m]) {
                    const auto& from = anchors[m];
                    const auto& to = anchors.front();
                    const auto upper = std::upper_bound(from.cbegin(), from.cend(), station);
                    const auto next = std::min<qsizetype>(upper - from.cbegin(), from.size() - 1);
                    const auto previous = next - 1;
                    const auto ratio = (station - from[previous]) / (from[next] - from[previous]);
                    station = to[previous] + ratio * (to[next] - to[previous]);
                }
                grid += stations[m];
            }
            std::ranges::sort(grid);
            QVector<double> stationsToWrite{0.};
            for (const auto station : grid) {
                if ((station - stationsToWrite.back()) * shortest > 0.00001
                    && (1 - station) * shortest > 0.00001)
                    stationsToWrite.append(station);
            }
            if (!base.closed)
                stationsToWrite.append(1.);
            if (stationsToWrite.size() > 2048 || totalVertices + stationsToWrite.size() > 18000)
                return fail(QCoreApplication::translate("PatternDxf", "Combined grading exceeds the DXF vertex limit. Export fewer sizes."));
            totalVertices += stationsToWrite.size();

            QVector<QVector<QPointF>> positions;
            for (const auto station : stationsToWrite) {
                QVector<QPointF> aligned;
                for (qsizetype k = 0; k < coordinates.size(); ++k) {
                    const auto& breaks = stations[k];
                    const auto upper = std::upper_bound(breaks.cbegin(), breaks.cend(), station);
                    const auto next = std::min<qsizetype>(upper - breaks.cbegin(), breaks.size() - 1);
                    const auto previous = next - 1;
                    const auto fraction = (station - breaks[previous]) / (breaks[next] - breaks[previous]);
                    aligned.append(coordinates[k][previous] + fraction * (coordinates[k][next] - coordinates[k][previous]));
                }
                positions.append(std::move(aligned));
            }
            if (!writePath(positions))
                return mismatch();
        }
        dxf.entity("ENDBLK", "0", "AcDbBlockEnd");
    }
    dxf.group(0, "ENDSEC");
    dxf.section("ENTITIES");
    text("1", QStringLiteral("ASTM/D13Proposal 1 Version: D 6673-04"), {});
    text("1", QStringLiteral("Units: METRIC"), {0, 4});
    text("1", QStringLiteral("Sample Size: ") + table.sampleSize, {0, 8});
    text("1", QStringLiteral("Grade Rule Table: ") + table.name, {0, 12});
    for (qsizetype i = 0; i < document.pieces().size(); ++i) {
        dxf.entity("INSERT", "1", "AcDbBlockReference");
        dxf.group(2, blockName(i));
        dxf.point(10, {});
    }
    dxf.group(0, "ENDSEC");
    dxf.group(0, "EOF");
    stream.flush();
    if (stream.status() != QTextStream::Ok)
        return fail(dxfFile.errorString());
    dxfFile.close();
    if (!writeExchangeGradeTable(stagedRul, table, error, 9))
        return false;
    // Do not publish a pair that the supported model cannot reconstruct.
    const auto drawing = readDxf(stagedDxf, error);
    if (!drawing)
        return false;
    const auto rules = readExchangeGradeTable(stagedRul, error);
    qsizetype stationary;
    if (!rules || !drawing->appendGradedTo({}, *rules, stationary, error))
        return false;
    if (!QFile::rename(stagedRul, rulTarget))
        return fail(QCoreApplication::translate("PatternDxf", "Could not publish the grade rule file."));
    if (!QFile::rename(stagedDxf, path)) {
        QFile::remove(rulTarget);
        return fail(QCoreApplication::translate("PatternDxf", "Could not publish the DXF file."));
    }
    error.clear();
    return true;
}

bool exportPatternDxf(const QString& path, const PatternDocument& document,
                      const QVector<bool>& visibility, const QVector<PieceGeometry>& geometry,
                      QString& error) {
    if (visibility.size() != document.entities().size() || geometry.size() != document.pieces().size()) {
        error = QCoreApplication::translate("PatternDxf", "Export geometry does not match the document.");
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    QTextStream stream(&file);
    stream.setRealNumberPrecision(16);
    DxfWriter dxf(stream);
    QStringList layers{"0", "MAIN", "CONSTRUCTION", "ALLOWANCE", "NOTCH", "GRAINLINE", "LABEL"};
    QSet<QString> layerKeys;
    for (const auto& layer : layers)
        layerKeys.insert(layer.toCaseFolded());
    for (qsizetype i = 0; i < visibility.size(); ++i) {
        const auto& entity = document.entities()[i];
        if (!visibility[i] || !document.layerVisible(entity.layer) || entity.dxfLayer.isEmpty())
            continue;
        const auto name = dxfText(entity.dxfLayer);
        const auto key = name.toCaseFolded();
        if (!layerKeys.contains(key)) {
            layers.append(name);
            layerKeys.insert(key);
        }
    }
    if (std::ranges::any_of(geometry, [](const PieceGeometry& item) { return !item.symbolAnchors.isEmpty(); })
        && !layerKeys.contains(pieceSymbolLayer.toCaseFolded()))
        layers.append(pieceSymbolLayer);
    writeHeader(dxf, layers);

    dxf.section("ENTITIES");
    QVector<bool> visiblePieces(geometry.size(), false);
    for (qsizetype i = 0; i < visibility.size(); ++i) {
        const auto& item = document.entities()[i];
        if (!visibility[i] || !document.layerVisible(item.layer))
            continue;
        if (item.piece >= 0 && item.layer == Layer::Main)
            visiblePieces[item.piece] = true;
        const auto layer = item.dxfLayer.isEmpty()
            ? (item.layer == Layer::Main ? QStringLiteral("MAIN") : QStringLiteral("CONSTRUCTION"))
            : dxfText(item.dxfLayer);
        switch (item.shape) {
        case Shape::Point:
            dxf.entity("POINT", layer, "AcDbPoint");
            dxf.point(10, item.a);
            break;
        case Shape::Line:
            dxf.line(layer, item.a, item.b);
            break;
        case Shape::Circle:
            dxf.entity("CIRCLE", layer, "AcDbCircle");
            dxf.point(10, item.a);
            dxf.group(40, QLineF(item.a, item.b).length());
            break;
        case Shape::Rectangle: {
            const auto rect = QRectF(item.a, item.b).normalized();
            dxf.polyline(layer, {rect.topLeft(), rect.topRight(), rect.bottomRight(), rect.bottomLeft()}, true);
            break;
        }
        case Shape::Curve:
            dxf.entity("SPLINE", layer, "AcDbSpline");
            dxf.group(70, 8);
            dxf.group(71, 2);
            dxf.group(72, 6);
            dxf.group(73, 3);
            dxf.group(74, 0);
            for (int knot : {0, 0, 0, 1, 1, 1})
                dxf.group(40, knot);
            for (const auto& control : {item.a, item.control, item.b})
                dxf.point(10, control);
            break;
        }
    }

    for (qsizetype i = 0; i < geometry.size(); ++i) {
        if (document.layerVisible(Layer::Allowance))
            dxf.polyline("ALLOWANCE", geometry[i].allowance, true);
        if (!visiblePieces[i])
            continue;
        const auto marks = buildPieceMarkings(document.pieces()[i], geometry[i],
                                              document.layerVisible(Layer::Allowance));
        if (marks.invalidAnchoredSymbols) {
            error = QCoreApplication::translate("PatternDxf", "An edge symbol lies outside its sewing or cutting contour.");
            return false;
        }
        for (const auto& symbol : marks.anchoredSymbols)
            dxf.symbol(symbol);
        dxf.lines("NOTCH", marks.notches);
        dxf.lines("GRAINLINE", marks.grainline);
        if (!marks.label.isEmpty()) {
            dxf.entity("TEXT", "LABEL", "AcDbText");
            dxf.point(10, marks.labelOrigin);
            dxf.group(40, 3);
            dxf.group(1, dxfText(marks.label));
            dxf.group(72, 1);
            dxf.point(11, marks.labelOrigin);
            dxf.group(100, "AcDbText");
            dxf.group(73, 0);
        }
    }
    dxf.group(0, "ENDSEC");
    dxf.group(0, "EOF");
    stream.flush();
    if (stream.status() != QTextStream::Ok || !file.commit()) {
        error = file.errorString();
        return false;
    }
    error.clear();
    return true;
}
bool exportFabricDxf(const QString& path, const PatternDocument& document,
                     const ProductionData& data, QString& error, const QMap<QString, QString>& layerNames) {
    const auto report = cuttingReport(document, data);
    const auto& usage = report.usage;
    if (!report.canExport(data.fabricWidth)) {
        error = QCoreApplication::translate("PatternDxf", "The fabric layout must contain valid copies within the fabric and meet overlap, clearance, flaw, repeat, orientation and fold checks.");
        return false;
    }
    const auto mapped = [&](const QString& name) { return layerNames.value(name, name); };
    const QStringList roles{"CUT", "FOLD", "GRAINLINE", "FABRIC", "NOTCH", drillLayer, pieceSymbolLayer};
    const QRegularExpression allowed(QStringLiteral("^[A-Za-z0-9_-]{1,31}$"));
    QStringList layers{"0"};
    QSet<QString> used{"0"};
    for (const auto& role : roles) {
        const auto layer = mapped(role);
        if (layer.isEmpty() && role != "CUT")
            continue;
        if (!allowed.match(layer).hasMatch() || used.contains(layer.toUpper())) {
            error = QCoreApplication::translate("PatternDxf", "Use unique layer names of 1–31 ASCII letters, digits, hyphens or underscores. The cut layer is required.");
            return false;
        }
        used.insert(layer.toUpper());
        layers.append(layer);
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    QTextStream stream(&file);
    stream.setRealNumberPrecision(16);
    DxfWriter dxf(stream);
    writeHeader(dxf, layers);
    dxf.section("ENTITIES");
    if (!mapped("FABRIC").isEmpty())
        dxf.polyline(mapped("FABRIC"), QPolygonF(QRectF(0, 0, data.fabricWidth, usage.length)), true);
    QMap<QString, PatternDocument> graded;
    for (const auto& placement : data.placements) {
        if (!graded.contains(placement.size))
            graded.insert(placement.size, gradedPattern(document, placement.size, nullptr, GradeEdgeNames::Preserve));
        const auto geometry = fabricPiece(graded.constFind(placement.size).value(), placement, true, data.fabricShrinkagePercent);
        const bool onFold = !geometry.fold.isNull();
        auto outline = onFold ? openFoldContour(geometry.cut, geometry.fold) : geometry.cut;
        if (outline.size() < 3) {
            error = QCoreApplication::translate("PatternDxf", "Could not separate a cutting contour from its fold line.");
            return false;
        }
        if (!onFold && outline.front() == outline.back())
            outline.removeLast();
        dxf.polyline(mapped("CUT"), outline.translated(placement.position), !onFold);
        if (!mapped("NOTCH").isEmpty())
            dxf.lines(mapped("NOTCH"), geometry.notches.translated(placement.position));
        for (const auto& symbol : geometry.symbols) {
            if (!symbolFitsContour(symbol, geometry.cut)) {
                error = QCoreApplication::translate("PatternDxf", "A production symbol is outside its cutting contour.");
                return false;
            }
            if (!mapped(pieceSymbolLayer).isEmpty())
                dxf.symbol(symbol.translated(placement.position), mapped(pieceSymbolLayer));
        }
        for (const auto& point : geometry.drillPoints) {
            if (!geometry.cut.containsPoint(point, Qt::OddEvenFill)) {
                error = QCoreApplication::translate("PatternDxf", "A drill point is outside its cutting contour.");
                return false;
            }
            if (!mapped(drillLayer).isEmpty()) {
                dxf.entity("POINT", mapped(drillLayer), "AcDbPoint");
                dxf.point(10, point + placement.position);
            }
        }
        if (onFold && !mapped("FOLD").isEmpty())
            dxf.line(mapped("FOLD"), geometry.fold.p1() + placement.position, geometry.fold.p2() + placement.position);
        if (document.pieces()[placement.piece].grainAngle && !mapped("GRAINLINE").isEmpty())
            dxf.line(mapped("GRAINLINE"), geometry.grain.p1() + placement.position, geometry.grain.p2() + placement.position);
    }
    dxf.group(0, "ENDSEC");
    dxf.group(0, "EOF");
    stream.flush();
    if (stream.status() != QTextStream::Ok || !file.commit()) {
        error = file.errorString();
        return false;
    }
    return true;
}

}
