#include "PatternDxf.h"
#include <QCoreApplication>
#include "PieceMarkings.h"
#include "EntityPath.h"
#include "Production.h"

#include <QLineF>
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

    void symbol(const QPainterPath& path) {
        // Flatten compensated circles to within 0.01 mm.
        const auto zoom = QTransform::fromScale(100, 100);
        const auto unzoom = QTransform::fromScale(0.01, 0.01);
        for (const auto& stroke : path.toSubpathPolygons(zoom))
            polyline(pieceSymbolLayer, unzoom.map(stroke), false);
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
    stream.setRealNumberPrecision(16);
    DxfWriter dxf(stream);
    writeHeader(dxf, {"0", "1", "4", "5", "7", "8", "11", "13", "14"});
    const auto text = [&](const QString& value, double y = 0) {
        dxf.entity("TEXT", QStringLiteral("1"), "AcDbText");
        dxf.point(10, {0, y});
        dxf.group(40, 2.5);
        dxf.group(1, dxfText(value));
    };
    const auto apparelPolygon = [&](const QString& layer, const QPolygonF& points, bool closed) {
        if (points.size() < 2)
            return;
        dxf.entity("POLYLINE", layer, "AcDb2dPolyline");
        dxf.group(66, 1);
        dxf.point(10, {});
        dxf.group(70, closed ? 1 : 0);
        for (const auto& vertex : points) {
            dxf.entity("VERTEX", layer, "AcDbVertex");
            dxf.group(100, "AcDb2dVertex");
            dxf.point(10, vertex);
            dxf.group(70, 0);
        }
        dxf.group(0, "SEQEND");
        dxf.group(8, layer);
    };
    const auto blockName = [](qsizetype i) { return QStringLiteral("SOFIT_%1").arg(i + 1); };
    const auto pieceSize = [&](const Piece& piece) {
        return size.isEmpty() ? (piece.size.isEmpty() ? QStringLiteral("BASE") : piece.size) : size;
    };
    const auto polygon = [&](const QString& layer, QPolygonF points, bool closed) {
        if (closed && points.size() > 1 && points.first() == points.last())
            points.removeLast();
        apparelPolygon(layer, points, closed);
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
                const auto layer = QStringList{"4", "5", "11", "14"}.contains(entity.dxfLayer)
                    ? entity.dxfLayer : QStringLiteral("8");
                if (layer == "4" && entity.shape == Shape::Line) {
                    dxf.entity("POINT", "4", "AcDbPoint");
                    dxf.point(10, entity.a, true);
                    dxf.group(30, QLineF(entity.a, entity.b).length());
                    dxf.group(50, QLineF(entity.a, entity.b).angle());
                } else if (layer == "5" && entity.shape == Shape::Line) {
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
                     const ProductionData& data, QString& error) {
    const auto report = cuttingReport(document, data);
    const auto& usage = report.usage;
    if (!report.canExport(data.fabricWidth)) {
        error = QCoreApplication::translate("PatternDxf", "The fabric layout must contain valid copies within the fabric and meet overlap, clearance, flaw, repeat, orientation and fold checks.");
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
    QStringList layers{"0", "CUT", "FOLD", "GRAINLINE", "FABRIC", "NOTCH", drillLayer};
    if (std::ranges::any_of(document.entities(), [](const auto& entity) {
            return (entity.layer == Layer::Construction && entity.dxfLayer == pieceSymbolLayer)
                || !entity.seamSymbols.isEmpty();
        }))
        layers.append(pieceSymbolLayer);
    writeHeader(dxf, layers);
    dxf.section("ENTITIES");
    dxf.polyline("FABRIC", QPolygonF(QRectF(0, 0, data.fabricWidth, usage.length)), true);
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
        dxf.polyline("CUT", outline.translated(placement.position), !onFold);
        dxf.lines("NOTCH", geometry.notches.translated(placement.position));
        for (const auto& symbol : geometry.symbols) {
            if (!symbolFitsContour(symbol, geometry.cut)) {
                error = QCoreApplication::translate("PatternDxf", "A production symbol is outside its cutting contour.");
                return false;
            }
            dxf.symbol(symbol.translated(placement.position));
        }
        for (const auto& point : geometry.drillPoints) {
            if (!geometry.cut.containsPoint(point, Qt::OddEvenFill)) {
                error = QCoreApplication::translate("PatternDxf", "A drill point is outside its cutting contour.");
                return false;
            }
            dxf.entity("POINT", drillLayer, "AcDbPoint");
            dxf.point(10, point + placement.position);
        }
        if (onFold)
            dxf.line("FOLD", geometry.fold.p1() + placement.position, geometry.fold.p2() + placement.position);
        if (document.pieces()[placement.piece].grainAngle)
            dxf.line("GRAINLINE", geometry.grain.p1() + placement.position, geometry.grain.p2() + placement.position);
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
