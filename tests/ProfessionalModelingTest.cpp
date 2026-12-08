#include "DraftTools.h"
#include "EntityPath.h"
#include <QBuffer>
#include <QImage>
#include "BodiceDraft.h"
#include "ContourModeling.h"
#include "FittingBlocks.h"
#include "Modeling.h"
#include "NeckFinish.h"
#include "PieceMarkings.h"
#include "PatternDxf.h"
#include "DxfImport.h"
#include "PatternPdf.h"
#include "PatternTemplates.h"
#include "Production.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace opc;

namespace {

void check(bool condition, const QString& message) {
    if (!condition) {
        std::cerr << qPrintable(message) << '\n';
        std::exit(EXIT_FAILURE);
    }
}

bool near(double a, double b) { return std::abs(a - b) < 0.01; }

qsizetype addGuide(PatternDocument& document, QPointF a, QPointF b) {
    const auto index = document.entities().size();
    document.insert(index, {Shape::Line, a, b, {}, -1, Layer::Construction});
    return index;
}

QByteArray readFile(const QString& path) {
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), "Open exported file");
    return file.readAll();
}

void roundTripAndExport(const PatternDocument& document, const QString& size = {}) {
    QTemporaryDir temporary;
    check(temporary.isValid(), "Create temporary directory");
    const auto sofit = temporary.filePath("pattern.sofit");
    QString error;
    PatternDocument loaded;
    if (!document.save(sofit, &error))
        check(false, "Save project: " + error);
    if (!loaded.load(sofit, &error))
        check(false, "Reopen project: " + error);
    check(loaded.parametricDraft() == document.parametricDraft() && loaded.pieces() == document.pieces()
          && loaded.modelingHistory() == document.modelingHistory()
          && loaded.seamLinks() == document.seamLinks()
          && loaded.libraryInstances() == document.libraryInstances()
          && loaded.productInformation() == document.productInformation()
          && saveProduction(loaded.production()) == saveProduction(document.production()),
          "Round trip formulas, size data and piece metadata");
    check(loaded.entities().size() == document.entities().size(), "Round trip all entities");
    for (qsizetype i = 0; i < loaded.entities().size(); ++i) {
        const auto& a = document.entities()[i];
        const auto& b = loaded.entities()[i];
        check(a.shape == b.shape && a.layer == b.layer && a.piece == b.piece && a.draftName == b.draftName
              && a.a == b.a && a.b == b.b && a.control == b.control
              && a.seamAllowanceMm == b.seamAllowanceMm && a.seamNotches == b.seamNotches
              && a.bevelAtStart == b.bevelAtStart && a.bevelAtEnd == b.bevelAtEnd
              && a.seamSymbols == b.seamSymbols && a.gradedMarks == b.gradedMarks
              && a.allowanceProfiles == b.allowanceProfiles,
              "Round trip geometry, construction lines and edge marks");
    }
    const auto drawing = gradedPattern(loaded, size);
    QVector<PieceGeometry> geometry;
    QVector<QPolygonF> allowances;
    for (qsizetype i = 0; i < drawing.pieces().size(); ++i) {
        geometry.append(analyzePiece(drawing, i));
        check(geometry.last().error == ContourError::None && !geometry.last().allowanceFailed,
              "Export only valid contours and requested allowances");
        allowances.append(geometry.last().allowance);
    }
    const QVector<bool> visible(drawing.entities().size(), true);
    const auto pdf = temporary.filePath("pattern.pdf");
    check(exportPatternPdf(pdf, drawing, visible, allowances, {}, error), "Export PDF: " + error);
    const auto grid = patternPdfGrid(drawing, visible, allowances, {}, error);
    const auto pdfBytes = readFile(pdf);
    check(grid && pdfBytes.contains("/Count " + QByteArray::number(grid->width() * grid->height()) + "\n"),
          "Preflight sheet count agrees with the exported PDF");
    check(pdfBytes.startsWith("%PDF-") && pdfBytes.contains("/Type /Page"), "Write tiled PDF pages");
    const auto dxf = temporary.filePath("pattern.dxf");
    check(exportPatternDxf(dxf, drawing, visible, geometry, error), "Export DXF: " + error);
    const auto dxfBytes = readFile(dxf);
    check(dxfBytes.contains("ENTITIES") && dxfBytes.contains("LINE") && dxfBytes.contains("EOF"),
          "Write pattern geometry in DXF");
    if (!drawing.inspectSeamLinks().notches.isEmpty())
        check(dxfBytes.contains("\n0\nLINE\n100\nAcDbEntity\n8\nNOTCH\n"), "Write actual linked notch lines to DXF");
}

void checkModeling() {
    const Entity ref{Shape::Line, {0, 0}, {10, 0}};
    const Entity secondCurve{Shape::Curve, {10, 0}, {40, 15}, {13, 4}};
    const auto tangent = tangentCurve(ref, secondCurve);
    check(tangent && tangent->control == QPointF(15, 0) && tangent->a == secondCurve.a
          && tangent->b == secondCurve.b, "Align the quadratic tangent and keep the five mm handle");
    auto reversed = secondCurve;
    std::swap(reversed.a, reversed.b);
    const Entity begin{Shape::Line, {-5, 0}, {0, 0}};
    const Entity finish{Shape::Line, {10, 10}, {10, 15}};
    Entity transition{Shape::Curve, {0, 0}, {10, 10}, {5, 5}};
    transition.seamNotches = {0.25};
    const auto between = tangentCurveBetween(finish, begin, transition);
    check(between && between->control == QPointF(10, 0)
          && between->seamNotches == transition.seamNotches,
          "Align both endpoints of a quadratic and retain edge metadata");
    check(!tangentCurveBetween(begin, Entity{Shape::Line, {10, 10}, {15, 10}}, transition),
          "Reject parallel noncollinear tangent rays");
    const auto reverseTangent = tangentCurve(ref, reversed);
    check(reverseTangent && reverseTangent->control == QPointF(15, 0),
          "Use the same tangent when the selected quadratic runs in reverse");

    PatternDocument panel;
    panel.pieces().append({"Panel", 4});
    panel.insert(0, {Shape::Rectangle, {0, 0}, {100, 80}, {}, 0});
    const auto slash = addGuide(panel, {50, 0}, {50, 80});
    for (const auto operation : {ContourOperation::Pleat, ContourOperation::Gather}) {
        const auto result = modelContour(panel, 0, operation, {slash}, 24);
        check(result.edit.has_value(), result.error);
        const auto& document = result.edit->document;
        const auto geometry = analyzePiece(document, 0);
        const auto markCount = std::ranges::count(document.entities(), Layer::Construction, &Entity::layer);
        check(near(geometry.bounds.width(), 124) && !geometry.allowance.isEmpty()
              && markCount == (operation == ContourOperation::Pleat ? 3 : 2),
              "Fullness adds exactly the requested width and its construction marks");
        roundTripAndExport(document);
    }
    panel.remove(slash);
    panel.production().sizes.append(PatternSize{"L", {}});
    panel.production().rules.append({"L", 0, {100, 80}, {10, 0}});
    const auto shaped = shapeSilhouette(panel, 0, 0, 0.8, 1.5);
    check(shaped.edit.has_value(), shaped.error);
    const auto& shape = shaped.edit->document;
    const auto base = analyzePiece(shape, 0);
    const auto grade = analyzePiece(gradedPattern(shape, "L"), 0);
    check(near(base.bounds.height(), 80) && near(base.bounds.width(), 150)
          && base.contour.contains(QPointF(80, 0)) && near(grade.bounds.width(), 165)
          && !grade.allowanceFailed, "Narrow the top, flare the hem, and remap the graded corner");
    roundTripAndExport(shape, "L");

    PatternDocument curved;
    curved.pieces().append({"Curved panel", 3});
    curved.insert(0, {Shape::Line, {0, 0}, {100, 0}, {}, 0});
    curved.insert(1, {Shape::Line, {100, 0}, {100, 80}, {}, 0});
    curved.insert(2, {Shape::Curve, {100, 80}, {0, 80}, {50, 100}, 0, Layer::Main, {}, 5, {0.5}});
    curved.insert(3, {Shape::Line, {0, 80}, {0, 0}, {}, 0});
    const auto widened = shapeSilhouette(curved, 0, 50, 1.25, 1.25);
    check(widened.edit.has_value(), widened.error);
    const auto& curve = widened.edit->document.entities()[2];
    const auto wideGeometry = analyzePiece(widened.edit->document, 0);
    check(curve.shape == Shape::Curve && curve.seamAllowanceMm == 5
          && curve.seamNotches == QVector<double>{0.5} && wideGeometry.notchAnchors.size() == 1
          && !wideGeometry.allowance.isEmpty(), "Preserve quadratic edge, custom allowance and notch");
    roundTripAndExport(widened.edit->document);

    panel.pieces()[0].allowanceMm = 0;
    const QPointF apex(50, 35);
    const auto left = addGuide(panel, {40, 0}, apex);
    const auto right = addGuide(panel, apex, {60, 0});
    const auto outlet = addGuide(panel, apex, {100, 40});
    check(!modelContour(panel, 0, ContourOperation::TransferDartToOutlet, {left, right, outlet}).edit,
          "Do not invalidate an existing dart panel grade rule");
    panel.production().rules.clear();
    const auto transferred = modelContour(panel, 0, ContourOperation::TransferDartToOutlet, {left, right, outlet});
    check(transferred.edit.has_value(), transferred.error);
    auto curvedDart = curved;
    auto hem = curvedDart.entities()[2];
    hem.seamAllowanceMm.reset();
    hem.seamNotches.clear();
    curvedDart.replace(2, hem);
    const auto curvedLeft = addGuide(curvedDart, {40, 0}, apex);
    const auto curvedRight = addGuide(curvedDart, apex, {60, 0});
    const auto curvedOutlet = addGuide(curvedDart, apex, {50, 90});
    const auto curvedTransfer = modelContour(curvedDart, 0, ContourOperation::TransferDartToOutlet,
                                             {curvedLeft, curvedRight, curvedOutlet});
    check(curvedTransfer.edit.has_value(), curvedTransfer.error);
    const auto& curvedOutput = curvedTransfer.edit->document;
    double hemLength = 0;
    int curvedEdges = 0;
    for (const auto& edge : curvedOutput.entities()) {
        if (edge.shape == Shape::Curve) {
            hemLength += seamLength(edge).value_or(0);
            ++curvedEdges;
        }
    }
    check(curvedEdges == 2 && std::abs(hemLength - seamLength(hem).value_or(0)) < 0.003,
          "Transfer a dart to the middle of a quadratic edge and preserve both exact subcurves");
    roundTripAndExport(curvedOutput);

    auto splitSource = curvedDart;
    splitSource.pieces()[0].allowanceMm = 0;
    const auto secondOutlet = addGuide(splitSource, apex, {100, 40});
    const auto splitDart = modelContour(splitSource, 0, ContourOperation::SplitDart,
                                        {curvedLeft, curvedRight, curvedOutlet, secondOutlet}, 35);
    check(splitDart.edit.has_value(), "Split dart: " + splitDart.error);
    check(!modelContour(splitSource, 0, ContourOperation::SplitDart,
                        {curvedLeft, curvedRight, curvedOutlet, secondOutlet}, 100).edit,
          "Reject full intake through one outlet in the splitting operation");
    const auto& splitDocument = splitDart.edit->document;
    const auto& splitEdges = splitDocument.entities();
    double splitIntake = 0;
    int dartTips = 0;
    for (qsizetype i = 0; i + 1 < splitEdges.size(); ++i) {
        const auto& a = splitEdges[i];
        const auto& b = splitEdges[i + 1];
        if (a.shape != Shape::Line || b.shape != Shape::Line
            || QLineF(a.b, apex).length() > 13)
            continue;
        check(near(QLineF(a.a, a.b).length(), QLineF(b.a, b.b).length()),
              "Each shortened split dart has equal legs");
        const auto v = a.a - apex, w = b.b - apex;
        const auto intake = std::abs(std::atan2(v.x() * w.y() - v.y() * w.x(), QPointF::dotProduct(v, w)));
        const double share = intake / (2 * std::atan(10.0 / 35));
        check(near(share, 0.35) || near(share, 0.65), "Open each outlet by its own intake share");
        splitIntake += intake;
        ++dartTips;
    }
    check(dartTips == 2 && near(splitIntake, 2 * std::atan(10.0 / 35)),
          "Splitting preserves total angular intake");
    roundTripAndExport(splitDocument);

    const auto thirdOutlet = addGuide(splitSource, apex, {0, 40});
    const auto threeOutlets = modelContour(splitSource, 0, ContourOperation::SplitDart,
        {curvedLeft, curvedRight, curvedOutlet, secondOutlet, thirdOutlet}, 40);
    check(threeOutlets.edit.has_value(), "Split into three outlets: " + threeOutlets.error);
    const auto& multiEdges = threeOutlets.edit->document.entities();
    int primaryOutlets = 0;
    int otherOutlets = 0;
    for (qsizetype i = 0; i + 1 < multiEdges.size(); ++i) {
        const auto& a = multiEdges[i];
        const auto& b = multiEdges[i + 1];
        if (a.shape != Shape::Line || b.shape != Shape::Line || QLineF(a.b, apex).length() > 13)
            continue;
        check(near(QLineF(a.a, a.b).length(), QLineF(b.a, b.b).length()), "Keep equal dart legs");
        const auto v = a.a - apex;
        const auto w = b.b - apex;
        const auto intake = std::abs(std::atan2(v.x() * w.y() - v.y() * w.x(), QPointF::dotProduct(v, w)));
        const auto share = intake / (2 * std::atan(10.0 / 35));
        primaryOutlets += near(share, 0.40);
        otherOutlets += near(share, 0.30);
    }
    check(primaryOutlets == 1 && otherOutlets == 2, "Preserve angular intake with a 40/30/30 split");

    auto mergeSource = panel;
    const auto bottomLeft = addGuide(mergeSource, apex, {45, 80});
    const auto bottomRight = addGuide(mergeSource, apex, {55, 80});
    const auto merged = modelContour(mergeSource, 0, ContourOperation::MergeDarts,
                                     {left, right, bottomLeft, bottomRight, outlet});
    check(merged.edit.has_value(), "Merge darts: " + merged.error);
    QVector<QPointF> legs;
    for (const auto& edge : merged.edit->document.entities()) {
        if (edge.a == apex)
            legs.append(edge.b - apex);
        if (edge.b == apex)
            legs.append(edge.a - apex);
    }
    check(legs.size() == 2 && near(QLineF({}, legs[0]).length(), QLineF({}, legs[1]).length()),
          "Merged dart has two equal legs");
    const auto v = legs[0], w = legs[1];
    check(near(std::abs(std::atan2(v.x() * w.y() - v.y() * w.x(), QPointF::dotProduct(v, w))),
               2 * std::atan(10.0 / 35) + 2 * std::atan(5.0 / 45)),
          "Merging preserves total angular intake");
    roundTripAndExport(merged.edit->document);

    auto open = transferred.edit->document;
    QVector<qsizetype> guides;
    for (qsizetype i = 0; i < open.entities().size(); ++i) {
        const auto& edge = open.entities()[i];
        if (edge.a == apex || edge.b == apex)
            guides.append(i);
    }
    check(guides.size() == 2, "Find the two V edges in the actual cutting contour");
    const auto nextEdge = std::ranges::max_element(open.entities(), {}, [](const Entity& edge) {
        return QLineF(edge.a, edge.b).length();
    });
    const auto nextOutlet = (nextEdge->a + nextEdge->b) / 2;
    guides.append(addGuide(open, apex, nextOutlet));
    const auto moved = modelContour(open, 0, ContourOperation::MoveOpenDart, guides);
    check(moved.edit.has_value(), moved.error);
    const auto outline = analyzePiece(moved.edit->document, 0);
    check(outline.error == ContourError::None && outline.contour.contains(apex)
          && std::ranges::any_of(outline.contour, [nextOutlet](QPointF point) {
              return QLineF(point, nextOutlet).length() < 0.001;
          }), "Close the previous V and open it on a different edge");
    roundTripAndExport(moved.edit->document);
}

PatternDocument formulaPanel(const ParametricDraft& draft, const QStringList& construction) {
    PatternDocument panel;
    QString error;
    check(panel.setParametricDraft(draft, &error), error);
    panel.pieces().append({"Panel"});
    for (qsizetype i = 0; i < panel.entities().size(); ++i) {
        auto entity = panel.entities()[i];
        if (entity.shape != Shape::Line && !(entity.shape == Shape::Curve && construction.contains(entity.draftName)))
            continue;
        if (construction.contains(entity.draftName))
            entity.layer = Layer::Construction;
        else
            entity.piece = 0;
        panel.replace(i, entity);
    }
    return panel;
}

qsizetype namedEdge(const PatternDocument& panel, const QString& name) {
    const auto edge = std::ranges::find(panel.entities(), name, &Entity::draftName);
    check(edge != panel.entities().end(), "Find " + name);
    return edge - panel.entities().begin();
}

void checkSeamLinks() {
    ParametricDraft draft;
    draft.measurements = {{"join_x", 60}, {"width", 100}, {"mate", 100}};
    draft.points = {{"A", "0", "0"}, {"B", "join_x", "0"}, {"C", "width", "0"},
                    {"D", "width", "40"}, {"E", "0", "40"},
                    {"F", "0", "80"}, {"G", "mate", "80"}, {"H", "mate", "130"},
                    {"I", "0", "130"}};
    draft.edges = {{"left_top", "A", "B", {}}, {"right_top", "B", "C", {}},
                   {"right", "C", "D", {}}, {"bottom", "D", "E", {}}, {"left", "E", "A", {}},
                   {"mate_top", "F", "G", {}}, {"mate_right", "G", "H", {}},
                   {"mate_bottom", "H", "I", {}}, {"mate_left", "I", "F", {}}};
    auto panel = formulaPanel(draft, {});
    panel.pieces().append({"Mate", 2});
    panel.pieces()[0].allowanceMm = 2;
    for (qsizetype i = 0; i < panel.entities().size(); ++i) {
        auto entity = panel.entities()[i];
        if (!entity.draftName.startsWith("mate_"))
            continue;
        entity.piece = 1;
        panel.replace(i, entity);
    }
    panel.production().sizes.append({"L", {{"join_x", 40}, {"width", 110}, {"mate", 115}}});
    panel.production().sizes.append({"XL", {{"join_x", 70}, {"width", 125}, {"mate", 125}}});
    const SeamLink link{{"left_top", "right_top"}, {"mate_top"}, false, true, 0, 1, 1, 5};
    QString error;
    check(panel.addSeamLink(link, &error), "Link two sewing chains: " + error);
    check(!panel.addSeamLink(link, &error) && panel.seamLinks().size() == 1,
          "Reject a duplicate sewing link");
    auto conflict = link;
    conflict.allowanceMm = 6;
    check(!panel.addSeamLink(conflict, &error) && error.contains("Conflicting seam allowances"),
          "Reject overlapping links with different shared widths");
    auto revised = link;
    revised.allowanceMm = 4;
    check(panel.editSeamLink(0, revised, &error) && panel.editSeamLink(0, link, &error), error);
    const auto base = panel.inspectSeamLinks();
    check(near(base.allowances.value(namedEdge(panel, "left_top")), 5)
          && near(base.allowances.value(namedEdge(panel, "mate_top")), 5)
          && near(analyzePiece(panel, 0).allowance.boundingRect().top(), -5)
          && near(analyzePiece(panel, 1).allowance.boundingRect().top(), 75)
          && base.checks.front().withinTolerance
          && near(base.notches.value(namedEdge(panel, "left_top")).front(), 50.0 / 60),
          "Put the base midpoint on the first edge of the chain");
    for (int replay = 0; replay < 3; ++replay) {
        const auto large = gradedPattern(panel, "L");
        const auto report = large.inspectSeamLinks();
        check(!report.checks.front().withinTolerance
              && near(report.checks.front().secondMm - report.checks.front().firstMm, 5)
              && !report.notches.contains(namedEdge(large, "left_top"))
              && near(report.notches.value(namedEdge(large, "right_top")).front(), 15.0 / 70)
              && analyzePiece(large, 0).notchAnchors.size() == 1
              && analyzePiece(large, 1).notchAnchors.size() == 1,
              "Recalculate chain position, sewing ease and both marks in every replay");
        const auto extraLarge = gradedPattern(panel, "XL").inspectSeamLinks();
        check(extraLarge.checks.front().withinTolerance, "Use independent size measurements");
        check(panel.setParametricDraft(draft, &error), error);
    }

    auto grades = panel.production();
    grades.sizes[0].measurements["join_x"] = 55;
    check(!panel.validateParametricSizes(grades, &error) && error.contains("L")
          && error.contains("junction") && panel.seamLinks() == QVector<SeamLink>{link},
          "Reject a notch junction specific to one size without committing the change");
    auto broken = draft;
    broken.edges.removeFirst();
    check(!panel.setParametricDraft(broken, &error) && error.contains("Seam link 1")
          && panel.parametricDraft() == draft, "Roll back a formula edit that removes a linked edge");
    check(panel.appendSilhouette(1, 0.5, 1.05, 1.05, &error), error);
    check(!panel.inspectSeamLinks().checks.front().withinTolerance,
          "Report ease from the replayed modeling result");
    roundTripAndExport(panel, "L");
    roundTripAndExport(gradedPattern(panel, "L"));
    check(panel.removeSeamLink(0) && panel.inspectSeamLinks().notches.isEmpty()
          && analyzePiece(panel, 0).notchAnchors.isEmpty(),
          "Remove linked notches without leaving stored edge marks");
}

void checkLinkedTrouserBlock() {
    QString error;
    auto trousers = draftTrousersWithSeamLinks({740, 1000, 40, 60, 195, 270, 600, 1030, 460, 380, 100}, &error);
    check(trousers && trousers->seamLinks().size() == 3, "Create the linked trouser block: " + error);
    auto production = trousers->production();
    production.sizes.append({"L", {{"waist", 820}, {"hip", 1080}, {"length", 1060}, {"knee", 490}}});
    check(trousers->validateParametricSizes(production, &error), error);
    trousers->production() = production;
    const auto grade = gradedPattern(*trousers, "L");
    check(grade.inspectSeamLinks().checks.size() == 3
          && analyzePiece(grade, 0).notchAnchors.size() == 2
          && analyzePiece(grade, 1).notchAnchors.size() == 2,
          "Preconfigured inseam marks follow the size table");
    roundTripAndExport(*trousers, "L");
}

void checkRotationHistory() {
    ParametricDraft draft;
    draft.measurements = {{"width", 100}, {"pivot_offset", 0}};
    draft.points = {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "width"},
                    {"D", "0", "width"}, {"P", "width / 2", "width / 2 + pivot_offset"},
                    {"E", "width / 2", "0"}, {"F", "width / 2", "width"},
                    {"Q", "width * 0.7", "width / 2"}};
    draft.edges = {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
                   {"left", "D", "A", {}}, {"guide", "E", "F", {}}, {"curve", "E", "F", "Q"}};
    auto pattern = formulaPanel(draft, {"guide"});
    const auto curve = namedEdge(pattern, "curve");
    auto edge = pattern.entities()[curve];
    edge.layer = Layer::Construction;
    pattern.replace(curve, edge);
    pattern.production().sizes.append({"L", {{"width", 140}}});
    const auto guide = namedEdge(pattern, "guide");
    const auto pivot = namedEdge(pattern, "P");
    const auto point = namedEdge(pattern, "Q");
    const auto selection = QVector<qsizetype>{guide, point, curve};
    QString error;

    auto distributed = pattern;
    auto crossingDraft = draft;
    crossingDraft.points += QVector<DraftPoint>{{"H1", "0", "width/2"}, {"H2", "width", "width/2"}};
    crossingDraft.edges.append({"transverse", "H1", "H2", {}});
    check(distributed.setParametricDraft(crossingDraft, &error), error);
    const auto horizontal = namedEdge(distributed, "transverse");
    auto transverse = distributed.entities()[horizontal];
    transverse.layer = Layer::Construction;
    distributed.replace(horizontal, transverse);
    check(distributed.addSeamLink(SeamLink{{"top"}, {"bottom"}, false, false, 0, 0.01, 2}, &error),
          "Link the input edges: " + error);
    auto asymmetric = distributed;
    check(asymmetric.appendContour(0, ContourOperation::SpreadAtCrossing,
        {namedEdge(asymmetric, "guide"), horizontal}, 0, &error, "width/5", {}, {0, 2, 1, 3}),
          "Spread with an existing seam link: " + error);
    const auto asymBounds = analyzePiece(gradedPattern(asymmetric, "L"), 0).bounds;
    check(near(asymBounds.left(), -14) && near(asymBounds.top(), 0)
          && near(asymBounds.right(), 182) && near(asymBounds.bottom(), 168),
          "Expand the four guide rays independently without moving their common node");
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto report = gradedPattern(asymmetric, size).inspectSeamLinks();
        check(report.checks.size() == 1 && report.checks.front().error.isEmpty()
              && report.checks.front().withinTolerance && report.notches.size() == 4,
              "Resolve both linked edges through their ordered spread fragments");
    }
    roundTripAndExport(asymmetric, "L");
    auto partial = distributed;
    auto partialSeam = partial.seamLinks().front();
    partialSeam.notchPairs = 0;
    partialSeam.firstIntervals[QString{}] = {{0.05, 0.25}, {0.6, 0.9}};
    check(partial.editSeamLink(0, partialSeam, &error), "Set separate source intervals");
    check(partial.appendContour(0, ContourOperation::SpreadAtCrossing,
        {namedEdge(partial, "guide"), horizontal}, 0, &error, "width/5", {}, {0, 2, 1, 3}), error);
    const auto partialReport = gradedPattern(partial, "L").inspectSeamLinks();
    check(partialReport.checks.size() == 1 && partialReport.checks.front().error.isEmpty()
          && near(partialReport.checks.front().firstMm, 0.2 * 140 * 1.2 + 0.3 * 140 * 1.6),
          "Transport disjoint intervals with independent stretch on each ray");
    roundTripAndExport(partial, "L");

    auto slash = distributed;
    auto slashSeam = slash.seamLinks().front();
    slashSeam.firstIntervals[QString{}] = {{0.4, 0.6}};
    slashSeam.secondIntervals[QString{}] = {{0.4, 0.6}};
    slashSeam.allowanceMm = 5;
    check(slash.editSeamLink(0, slashSeam, &error), "Set linked allowances across a future cut");
    const auto slashTopIndex = namedEdge(slash, "top");
    auto slashTop = slash.entities()[slashTopIndex];
    slashTop.seamSymbols = {{PieceSymbol::Cross, 0.5, 3, 5, false}};
    slash.replace(slashTopIndex, slashTop);
    if (!slash.appendContour(0, ContourOperation::Spread, {namedEdge(slash, "guide")}, 20, &error))
        check(false, "Spread linked edges through the insert: " + error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto evaluated = gradedPattern(slash, size);
        const auto report = evaluated.inspectSeamLinks();
        const auto geometry = analyzePiece(evaluated, 0);
        const double expected = size.isEmpty() ? 40 : 48;
        check(report.checks.size() == 1 && report.checks.front().error.isEmpty()
              && near(report.checks.front().firstMm, expected) && near(report.checks.front().secondMm, expected)
              && geometry.notchAnchors.size() == 4 && !geometry.allowanceFailed && geometry.symbolAnchors.size() == 1,
              "Include the inserted sewing span and transfer allowances, paired notches and a mark on the slash");
    }
    roundTripAndExport(slash, "L");

    auto vertexDraft = crossingDraft;
    vertexDraft.edges[0].end = QStringLiteral("E");
    vertexDraft.edges[2].end = QStringLiteral("F");
    vertexDraft.edges += QVector<DraftEdge>{{"top_second", "E", "B", {}}, {"bottom_second", "F", "D", {}}};
    auto vertexSlash = formulaPanel(vertexDraft, {"guide", "curve", "transverse"});
    vertexSlash.production().sizes = distributed.production().sizes;
    check(vertexSlash.addSeamLink(SeamLink{{"top", "top_second"}, {"bottom", "bottom_second"},
                                          false, false, 0, 0.01, 2}, &error), "Link source chains meeting at the slash vertices");
    if (!vertexSlash.appendContour(0, ContourOperation::Spread, {namedEdge(vertexSlash, "guide")}, 20, &error))
        check(false, "Continue a linked chain through a slash at its existing vertex: " + error);
    const auto vertexReport = gradedPattern(vertexSlash, "L").inspectSeamLinks();
    check(vertexReport.checks.size() == 1 && vertexReport.checks.front().error.isEmpty()
          && near(vertexReport.checks.front().firstMm, 160) && near(vertexReport.checks.front().secondMm, 160),
          "Include a bridge between distinct original edges only when the seam chain traverses it");
    roundTripAndExport(vertexSlash, "L");
    auto chainedBridges = gradedPattern(vertexSlash, "L");
    const auto originalCount = chainedBridges.entities().size();
    int splitBridges = 0;
    for (qsizetype i = 0; i < originalCount; ++i) {
        const auto bridge = chainedBridges.entities()[i];
        if (!bridge.seamSourceBridge || !bridge.seamSourceName.isEmpty())
            continue;
        auto firstHalf = bridge;
        auto secondHalf = bridge;
        firstHalf.b = secondHalf.a = (bridge.a + bridge.b) / 2;
        chainedBridges.replace(i, firstHalf);
        chainedBridges.insert(chainedBridges.entities().size(), secondHalf);
        ++splitBridges;
    }
    const auto chainedReport = chainedBridges.inspectSeamLinks();
    check(splitBridges >= 2 && chainedReport.checks.size() == 1
          && chainedReport.checks.front().error.isEmpty()
          && near(chainedReport.checks.front().firstMm, 160)
          && near(chainedReport.checks.front().secondMm, 160),
          "Resolve a linked seam through successive unnamed bridge fragments");


    auto teeDraft = crossingDraft;
    teeDraft.points += QVector<DraftPoint>{{"TeeA", "width/2", "width/3"}, {"TeeB", "width/2", "width/4"}};
    teeDraft.edges.append({"tee_stem", "TeeA", "TeeB", {}});
    auto freeT = formulaPanel(teeDraft, {"guide", "curve", "transverse", "tee_stem"});
    freeT.production().sizes = distributed.production().sizes;
    freeT.pieces()[0].allowanceMm = 8;
    check(freeT.appendContour(0, ContourOperation::FreeAllowanceT,
        {namedEdge(freeT, "top"), namedEdge(freeT, "tee_stem")}, 0, &error), "Create a T junction without splitting: " + error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto evaluated = gradedPattern(freeT, size, nullptr, GradeEdgeNames::Preserve);
        const auto& stem = evaluated.entities()[namedEdge(evaluated, "@1:1")];
        check(evaluated.pieces().size() == 1 && near(stem.a.y(), 0) && near(stem.b.y(), -8)
              && near(stem.b.x(), size.isEmpty() ? 50 : 70), "Terminate the directed T on the graded cut outline");
    }
    roundTripAndExport(freeT, "L");
    check(freeT.removeLastModelingStep(&error) && freeT.pieces().size() == 1
          && std::ranges::none_of(freeT.entities(), [](const auto& edge) {
              return edge.dxfLayer == QStringLiteral("SOFIT_ALLOWANCE_T");
          }), "Remove a free T without changing the piece contour");

    teeDraft.points.append({"TeeCurve", "width/2", "-20"});
    teeDraft.edges.front().control = QStringLiteral("TeeCurve");
    auto curvedFreeT = formulaPanel(teeDraft, {"guide", "curve", "transverse", "tee_stem"});
    curvedFreeT.production().sizes = distributed.production().sizes;
    const auto curvedBoundary = namedEdge(curvedFreeT, "top");
    auto profiledEdge = curvedFreeT.entities()[curvedBoundary];
    profiledEdge.piece = 0;
    profiledEdge.allowanceProfiles[QString{}] = {{0., 6}, {0.25, 8}};
    profiledEdge.allowanceProfiles[QStringLiteral("L")] = {{0., 6}, {0.25, 10}};
    curvedFreeT.replace(curvedBoundary, profiledEdge);
    curvedFreeT.pieces()[0].allowanceMm = 6;
    if (!curvedFreeT.appendContour(0, ContourOperation::FreeAllowanceT,
        {curvedBoundary, namedEdge(curvedFreeT, "tee_stem")}, 0, &error))
        check(false, "Create a T junction on a curved profiled allowance: " + error);
    const auto curvedGrade = gradedPattern(curvedFreeT, "L", nullptr, GradeEdgeNames::Preserve);
    const auto curvedStem = curvedGrade.entities()[namedEdge(curvedGrade, "@1:1")];
    check(near(curvedStem.a.y(), -10) && std::abs(curvedStem.b.y() + 20) < 0.08,
          "Use the graded profile where the T meets a curved cut edge");
    roundTripAndExport(curvedFreeT, "L");

    auto markedCrossingDraft = crossingDraft;
    markedCrossingDraft.points.append({"TopBend", "width/2", "-20"});
    markedCrossingDraft.edges.front().control = QStringLiteral("TopBend");
    std::ranges::find(markedCrossingDraft.points, QStringLiteral("E"), &DraftPoint::name)->y = QStringLiteral("-10");
    auto markedCrossing = formulaPanel(markedCrossingDraft, {"guide", "curve", "transverse"});
    const auto markedTopIndex = namedEdge(markedCrossing, "top");
    auto markedTop = markedCrossing.entities()[markedTopIndex];
    markedTop.piece = 0;
    markedTop.seamNotches = {0.25, 0.5, 0.75};
    markedTop.seamSymbols = {{PieceSymbol::Cross, 0.5, 2, 4, false}};
    markedCrossing.replace(markedTopIndex, markedTop);
    markedCrossing.production().sizes.append({"L", {{"width", 140}}});
    check(markedCrossing.appendContour(0, ContourOperation::SpreadAtCrossing,
        {namedEdge(markedCrossing, "guide"), namedEdge(markedCrossing, "transverse")}, 0, &error, "width/5", {}, {0, 2, 1, 3}), error);
    const auto expandedMark = analyzePiece(gradedPattern(markedCrossing, "L"), 0);
    check(expandedMark.error == ContourError::None && expandedMark.notchAnchors.size() == 3
          && expandedMark.symbolAnchors.size() == 1, "Split a marked quadratic at the axis and retain its marks");
    roundTripAndExport(markedCrossing, "L");



    auto symmetricSeam = distributed.seamLinks().front();
    symmetricSeam.notchPairs = 1;
    check(distributed.editSeamLink(0, symmetricSeam, &error), "Set linked marks on the source midpoints");
    check(distributed.appendContour(0, ContourOperation::SpreadAtCrossing,
        {namedEdge(distributed, "guide"), horizontal}, 0, &error, "width/5"), "Symmetric spread: " + error);
    const auto expanded = gradedPattern(distributed, "L");
    const auto expandedOutline = analyzePiece(expanded, 0);
    check(expandedOutline.notchAnchors.size() == 2, "Keep matched notches exactly at both simulated cuts");
    const auto box = expandedOutline.bounds;
    check(near(box.width(), 168) && near(box.height(), 168)
          && QLineF(box.center(), QPointF(70, 70)).length() < 0.001,
          "Expand two crossing directions while keeping the graded node fixed");
    roundTripAndExport(distributed, "L");

    auto tee = pattern;
    tee.pieces()[0].allowanceMm = 8;
    check(addTAllowanceCorner(tee, namedEdge(tee, "top"), guide, error)
          && tee.pieces().size() == 2 && tee.seamLinks().size() == 1
          && tee.seamLinks()[0].pairedCornerEnd > 0, "Round one T junction on the selected sewing edge: " + error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto grade = gradedPattern(tee, size);
        const auto links = grade.inspectSeamLinks();
        check(links.roundedEnds.size() + links.roundedStarts.size() == 2
              && !analyzePiece(grade, 0).allowanceFailed && !analyzePiece(grade, 1).allowanceFailed,
              "Round the two corresponding corners only at the selected end in each size");
    }
    roundTripAndExport(tee, "L");
    auto curvedT = draft;
    curvedT.points.append({"TopControl", "width/2", "-20"});
    curvedT.edges.front().control = QStringLiteral("TopControl");
    std::ranges::find(curvedT.points, QStringLiteral("E"), &DraftPoint::name)->y = QStringLiteral("-10");
    auto curvedPanel = formulaPanel(curvedT, {"guide", "curve"});
    const auto curvedTop = namedEdge(curvedPanel, "top");
    auto top = curvedPanel.entities()[curvedTop];
    top.piece = 0;
    curvedPanel.replace(curvedTop, top);
    curvedPanel.pieces()[0].allowanceMm = 8;
    curvedPanel.production().sizes.append({"L", {{"width", 140}}});
    check(addTAllowanceCorner(curvedPanel, curvedTop, namedEdge(curvedPanel, "guide"), error), error);
    roundTripAndExport(curvedPanel, "L");


    auto scopedDraft = draft;
    scopedDraft.measurements += QVector<Measurement>{{"XG1", 10}, {"local__front__X1", 4}, {"local__back__X1", 7}};
    scopedDraft.parameters += QVector<DraftParameter>{{"local__front__Z1", "XG1+X1"}, {"local__back__Z1", "XG1+X1"}};
    auto scoped = formulaPanel(scopedDraft, {"guide", "curve"});
    scoped.production().sizes.append({"L", {{"XG1", 20}, {"local__front__X1", 5}}});
    const auto front = scoped.evaluateSizeFormula("L", "local__front__Z1");
    const auto back = scoped.evaluateSizeFormula("L", "local__back__Z1");
    check(front && back && near(*front, 25) && near(*back, 27) && !scoped.evaluateSizeFormula("L", "X1"),
          "Isolate matching local parameter names while sharing a graded project parameter");
    roundTripAndExport(scoped, "L");

    auto spread = pattern;
    check(addAutomaticDrape(spread, namedEdge(spread, "top"), namedEdge(spread, "bottom"),
                          3, "width/5", true, error), error);
    check(spread.modelingHistory().size() == 3
          && near(analyzePiece(gradedPattern(spread, "L"), 0).bounds.width(), 168),
          "Generate and replay three graded slashes between opposing edges");
    roundTripAndExport(spread, "L");
    const auto recorded = spread.modelingHistory();
    check(!spread.changeModelingHistory(0, HistoryChange::Delete, &error)
          && spread.modelingHistory() == recorded
          && spread.changeModelingHistory(2, HistoryChange::Delete, &error)
          && spread.modelingHistory().size() == 2,
          "Delete a terminal contour operation and roll back deletion of a consumed dependency");

    auto crossing = pattern;
    check(!addAutomaticDrape(crossing, namedEdge(crossing, "top"), namedEdge(crossing, "bottom"),
                           3, "width/5", false, error) && crossing.modelingHistory().isEmpty(),
          "Reject intersecting automatic guides without applying a partial spread");

    check(addAutomaticDrape(crossing, namedEdge(crossing, "top"), namedEdge(crossing, "bottom"),
                          3, "width/5", false, error, true)
          && near(analyzePiece(gradedPattern(crossing, "L"), 0).bounds.width(), 168),
          "Automatically correct crossed endpoint order before generating the slashes");

    check(!pattern.appendRotation({guide, guide}, pivot, 90, &error)
          && !pattern.appendRotation({guide, pivot}, pivot, 90, &error)
          && !pattern.appendRotation({namedEdge(pattern, "top")}, pivot, 90, &error)
          && !pattern.appendRotation(selection, guide, 90, &error)
          && pattern.modelingHistory().isEmpty() && pattern.entities()[guide].a == QPointF(50, 0),
          "Reject invalid or ambiguous selections atomically");
    check(pattern.appendRotation(selection, pivot, 90, &error), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        QVector<qsizetype> sources;
        const auto grade = gradedPattern(pattern, size, &sources);
        const double width = size.isEmpty() ? 100 : 140;
        check(sources.contains(guide) && sources.contains(curve) && sources.contains(point),
              "Keep all transformed geometry in the graded output");
        const auto& line = grade.entities()[sources.indexOf(guide)];
        const auto& quadratic = grade.entities()[sources.indexOf(curve)];
        const auto& control = grade.entities()[sources.indexOf(point)];
        check(QLineF(line.a, {width, width / 2}).length() < 0.001
              && QLineF(line.b, {0, width / 2}).length() < 0.001
              && quadratic.a == line.a && quadratic.b == line.b && quadratic.control == control.a
              && near(control.a.x(), width / 2) && near(control.a.y(), width * 0.7)
              && near(analyzePiece(grade, 0).bounds.width(), width),
              "Rigidly rotate points, lines and curve controls around each size's pivot");
    }
    roundTripAndExport(pattern, "L");
    auto relocated = pattern;
    auto newPivot = pattern.modelingHistory().first();
    newPivot.rotationPivot = QStringLiteral("A");
    check(relocated.editModelingStep(0, newPivot, &error)
          && QLineF(relocated.entities()[guide].a, {0, 50}).length() < 0.001,
          "Replay the selected geometry around a different named origin");
    roundTripAndExport(relocated, "L");
    auto edited = pattern;
    auto settings = pattern.modelingHistory().first();
    settings.rotationDegrees = -90;
    check(edited.editModelingStep(0, settings, &error)
          && edited.entities()[guide].a == pattern.entities()[guide].b, "Replay edited angle from formulas");
    check(edited.removeLastModelingStep(&error) && edited.entities()[guide].a == QPointF(50, 0),
          "Removing rotation restores formula geometry");

    auto reordered = pattern;
    check(reordered.changeModelingHistory(0, HistoryChange::Duplicate, &error), error);
    auto quarterTurn = reordered.modelingHistory().back();
    quarterTurn.rotationDegrees = -45;
    check(reordered.editModelingStep(1, quarterTurn, &error)
          && reordered.changeModelingHistory(1, HistoryChange::MoveEarlier, &error)
          && reordered.modelingHistory().front().rotationDegrees == -45, "Insert and move a replay-safe step");
    roundTripAndExport(reordered, "L");
    check(reordered.changeModelingHistory(0, HistoryChange::Delete, &error)
          && reordered.modelingHistory() == pattern.modelingHistory(), "Delete a step and recompute the remaining history");

    auto withStableOutput = pattern;
    check(withStableOutput.appendRotation({namedEdge(withStableOutput, "Q")},
              namedEdge(withStableOutput, "P"), 15, &error)
          && withStableOutput.appendContour(0, ContourOperation::Cut, {guide}, 0, &error), error);
    const auto outputName = QStringLiteral("@3:seam-A");
    check(withStableOutput.changeModelingHistory(1, HistoryChange::Duplicate, &error)
          && namedEdge(withStableOutput, outputName) >= 0
          && withStableOutput.changeModelingHistory(2, HistoryChange::MoveLater, &error)
          && namedEdge(withStableOutput, outputName) >= 0
          && withStableOutput.changeModelingHistory(3, HistoryChange::Delete, &error),
          "Insert, move and delete an independent step without renaming the cut output: " + error);
    auto removeSplit = withStableOutput;
    check(removeSplit.appendRotation({namedEdge(removeSplit, "Q")}, namedEdge(removeSplit, "P"), 10, &error)
          && removeSplit.changeModelingHistory(2, HistoryChange::Delete, &error)
          && removeSplit.pieces().size() == 1 && removeSplit.modelingHistory().size() == 3
          && analyzePiece(gradedPattern(removeSplit, "L"), 0).error == ContourError::None,
          "Remove a middle cut and replay an independent later operation: " + error);
    roundTripAndExport(removeSplit, "L");
    const auto curvedIndex = namedEdge(withStableOutput, outputName);
    check(setDraftEdgeRise(withStableOutput, curvedIndex, 4, error, 0.4), error);
    const auto sized = gradedPattern(withStableOutput, "L", nullptr, GradeEdgeNames::Preserve);
    check(namedEdge(sized, outputName) >= 0 && sized.entities()[namedEdge(sized, outputName)].shape == Shape::Curve,
          "Retain the procedural output identity and recalculate the new curve in a different size");
    const auto oppositeOutput = QStringLiteral("@3:seam-B");
    withStableOutput.pieces()[0].allowanceMm = 8;
    withStableOutput.pieces()[1].allowanceMm = 6;
    const auto baseline = analyzePiece(withStableOutput, 0).allowance.size();
    SeamLink corners{{outputName}, {oppositeOutput}, false, true, 0, 3, 1};
    corners.roundPairedEnds = true;
    check(withStableOutput.addSeamLink(corners, &error), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto projection = gradedPattern(withStableOutput, size);
        const auto first = analyzePiece(projection, 0);
        const auto second = analyzePiece(projection, 1);
        check(!first.allowanceFailed && !second.allowanceFailed && first.allowance.size() > baseline
              && first.notchAnchors.size() == 1 && second.notchAnchors.size() == 1,
              "Round the linked curves at both ends while retaining markings and unequal allowances");
    }
    corners.firstSpan.insert({}, {0.1, 0.9});
    check(!withStableOutput.editSeamLink(0, corners, &error) && withStableOutput.seamLinks()[0].firstSpan.isEmpty(),
          "Reject a paired rounding operation with partial sections");
    roundTripAndExport(withStableOutput, "L");
    check(withStableOutput.changeModelingHistory(1, HistoryChange::Duplicate, &error), error);
    PatternDocument inserted;
    check(inserted.insertConstruction(withStableOutput, &error)
          && namedEdge(inserted, "@4:seam-A") >= 0
          && inserted.entities()[namedEdge(inserted, "@4:seam-A")].shape == Shape::Curve
          && inserted.seamLinks()[0].roundPairedEnds,
          "Remap a relocated producer, its shape override and linked corners during library insertion: " + error);
    roundTripAndExport(inserted, "L");


    check(pattern.appendContour(0, ContourOperation::Cut, {guide}, 0, &error), error);
    const auto intactHistory = pattern.modelingHistory();
    check(!pattern.changeModelingHistory(1, HistoryChange::Duplicate, &error)
          && pattern.modelingHistory() == intactHistory, "Reject duplication that would reuse a contour output");
    QTemporaryDir sequenceDirectory;
    const auto sequenceFile = sequenceDirectory.filePath("sequence.sofit");
    check(pattern.save(sequenceFile, &error), error);
    PatternDocument savedSequence;
    check(savedSequence.load(sequenceFile, &error), error);
    auto replayed = edited;
    check(replayed.applyModelingSequence(savedSequence, &error), error);
    check(replayed.modelingHistory() == pattern.modelingHistory()
          && replayed.pieces() == pattern.pieces()
          && namedEdge(replayed, "@2:seam-A") >= 0,
          "Replay a saved rotation and the contour cut that depends on its output");
    auto incompatible = edited;
    auto invalidGuide = incompatible.entities()[guide];
    invalidGuide.layer = Layer::Main;
    incompatible.replace(guide, invalidGuide);
    check(!incompatible.applyModelingSequence(savedSequence, &error)
          && incompatible.modelingHistory().isEmpty() && incompatible.pieces().size() == 1,
          "An incompatible operation leaves the destination unchanged");
    const auto original = pattern.modelingHistory();
    const auto stableName = QStringLiteral("@2:seam-A");
    const auto seam = pattern.entities()[namedEdge(pattern, stableName)];
    settings.rotationDegrees = 22.5;
    check(!pattern.editModelingStep(0, settings, &error) && error.contains("Modeling step 2")
          && pattern.modelingHistory() == original
          && pattern.entities()[namedEdge(pattern, stableName)].a == seam.a,
          "An invalid downstream cut rolls back the edited angle, contour and generated references");
    check(!pattern.editModelingStep(0, newPivot, &error)
          && pattern.modelingHistory() == original,
          "Reject a changed pivot when the downstream cut no longer intersects");
    auto incompatibleSizes = pattern.production();
    incompatibleSizes.sizes[0].measurements.insert("pivot_offset", 5);
    check(!pattern.validateParametricSizes(incompatibleSizes, &error) && error.contains("Size 'L'")
          && error.contains("Modeling step 2") && pattern.modelingHistory() == original,
          "A rotated guide that misses the contour in one size rejects the proposed size table");
    auto renamedPivot = draft;
    renamedPivot.points[4].name = "OtherPivot";
    check(!pattern.setParametricDraft(renamedPivot, &error) && error.contains("Rotation pivot")
          && pattern.parametricDraft() == draft && pattern.modelingHistory() == original,
          "A missing pivot leaves the active draft and all history intact");
    roundTripAndExport(pattern, "L");
}

void checkContourHistory() {
    ParametricDraft draft;
    draft.measurements = {{"width", 100}, {"height", 80}, {"cut_y", 30}};
    draft.points = {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "height"},
                    {"D", "0", "height"}, {"E", "0", "cut_y"}, {"F", "width", "cut_y"}};
    draft.edges = {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
                   {"left", "D", "A", {}}, {"cut", "E", "F", {}}};
    auto panel = formulaPanel(draft, {"cut"});
    panel.pieces()[0].allowanceMm = 2;
    panel.production().sizes.append({"L", {{"width", 140}, {"height", 100}, {"cut_y", 40}}});
    QString error;
    for (const auto operation : {ContourOperation::Cut, ContourOperation::Relief, ContourOperation::Yoke}) {
        auto split = panel;
        check(split.appendContour(0, operation, {namedEdge(split, "cut")}, 0, &error), error);
        check(split.pieces().size() == 2, "Create two ordered panels");
        const auto a = namedEdge(split, "@1:seam-A");
        const auto b = namedEdge(split, "@1:seam-B");
        const auto left = split.entities()[a];
        const auto right = split.entities()[b];
        auto linkedSplit = split;
        check(linkedSplit.addSeamLink({{left.draftName}, {right.draftName}, false, true, 0, 1, 2}, &error), error);
        check(!linkedSplit.removeLastModelingStep(&error) && linkedSplit.pieces().size() == 2
              && error.contains("Seam link 1"), "Rollback when a removed split would leave a dangling seam");
        roundTripAndExport(linkedSplit, "L");
        check(left.a == right.b && left.b == right.a && near(*seamLength(left), 100),
              "Create oppositely directed matching seams");
        for (const auto [index, notch] : {std::pair{a, 0.25}, std::pair{b, 0.75}}) {
            auto edge = split.entities()[index];
            edge.seamNotches = {notch};
            split.replace(index, edge);
        }
        const auto graded = gradedPattern(split, "L");
        check(near(*seamLength(graded.entities()[a]), 140)
              && near(*seamLength(graded.entities()[b]), 140)
              && analyzePiece(graded, 0).notchAnchors.size() == 1
              && analyzePiece(graded, 1).notchAnchors.size() == 1,
              "Replay both seams, allowances and marks for the graded size");
        roundTripAndExport(split, "L");

        auto resized = draft;
        resized.measurements[0].mm = 110;
        std::ranges::reverse(resized.edges);
        check(split.setParametricDraft(resized, &error), error);
        check(near(*seamLength(split.entities()[namedEdge(split, "@1:seam-A")]), 110)
              && split.entities()[namedEdge(split, "@1:seam-B")].seamNotches == QVector<double>{0.75},
              "Keep generated edge identities and metadata independent of formula table order");
        check(split.appendSilhouette(1, 0.5, 1.1, 1.1, &error), error);
        check(near(*seamLength(split.entities()[namedEdge(split, "@1:seam-B")]), 121),
              "Compose a silhouette operation on an output panel");
        roundTripAndExport(split, "L");

        auto grading = split.production();
        grading.sizes[0].measurements["cut_y"] = 0;
        check(!split.validateParametricSizes(grading, &error)
              && error.contains("Size 'L'") && error.contains("Modeling step 1"), error);
        auto missing = resized;
        missing.edges.removeFirst();
        check(!split.setParametricDraft(missing, &error) && split.parametricDraft() == resized,
              "Reject a missing formula guide atomically");
        check(split.removeLastModelingStep(&error) && split.removeLastModelingStep(&error), error);
        check(split.pieces().size() == 1 && !split.hasContourHistory() && split.modelingHistory().isEmpty()
              && split.entities()[namedEdge(split, "cut")].layer == Layer::Construction,
              "Removing the split restores the source bindings and removes the second panel");
    }

    for (const auto operation : {ContourOperation::Spread, ContourOperation::Pleat, ContourOperation::Gather}) {
        auto spread = panel;
        check(spread.appendContour(0, operation, {namedEdge(spread, "cut")}, 24, &error), error);
        check(near(analyzePiece(spread, 0).bounds.height(), 104)
              && near(analyzePiece(gradedPattern(spread, "L"), 0).bounds.height(), 124),
              "Apply exactly the fixed added fullness in base and graded sizes");
        check(spread.appendSilhouette(0, 0.5, 1, 1, &error, 1.25), error);
        const auto originalHistory = spread.modelingHistory();
        const auto edgeName = spread.entities()[0].draftName;
        auto settings = originalHistory[0];
        settings.spreadMm = 40;
        check(spread.editModelingStep(0, settings, &error), error);
        check(near(analyzePiece(spread, 0).bounds.height(), 150)
              && near(analyzePiece(gradedPattern(spread, "L"), 0).bounds.height(), 175)
              && spread.entities()[0].draftName == edgeName
              && spread.modelingHistory()[1] == originalHistory[1],
              "Update a prior width and replay the downstream length in both sizes");
        settings = spread.modelingHistory()[1];
        settings.lengthScale = 0;
        check(!spread.editModelingStep(1, settings, &error) && error.contains("Modeling step 2")
              && near(analyzePiece(spread, 0).bounds.height(), 150)
              && spread.modelingHistory()[1] == originalHistory[1],
              "An invalid replay preserves the last valid geometry and history");
        roundTripAndExport(spread, "L");
    }

    auto dependent = panel;
    dependent.production().sizes[0].measurements["cut_y"] = 60;
    check(dependent.appendSilhouette(0, 0.5, 1, 1, &error)
          && dependent.appendContour(0, ContourOperation::Cut, {namedEdge(dependent, "cut")}, 0, &error),
          error);
    const auto before = dependent.modelingHistory();
    auto invalidLength = before[0];
    invalidLength.lengthScale = 0.5;
    check(!dependent.editModelingStep(0, invalidLength, &error) && error.contains("Size 'L'")
          && error.contains("Modeling step 2") && dependent.modelingHistory() == before
          && near(*seamLength(dependent.entities()[namedEdge(dependent, "@2:seam-A")]), 100),
          "A downstream failure isolated to a graded size must roll back the entire edit: " + error);

    auto doubleCut = panel;
    auto twoGuides = draft;
    twoGuides.points += {{"G", "0", "cut_y / 2"}, {"H", "width", "cut_y / 2"}};
    twoGuides.edges.append({"otherCut", "G", "H", {}});
    check(doubleCut.setParametricDraft(twoGuides, &error), error);
    auto guideIndex = namedEdge(doubleCut, "otherCut");
    auto guide = doubleCut.entities()[guideIndex];
    guide.layer = Layer::Construction;
    doubleCut.replace(guideIndex, guide);
    check(doubleCut.appendContour(0, ContourOperation::Yoke, {namedEdge(doubleCut, "cut")}, 0, &error), error);
    const auto upper = analyzePiece(doubleCut, 0).bounds.top() == 0 ? 0 : 1;
    check(doubleCut.appendContour(upper, ContourOperation::Cut,
                                 {namedEdge(doubleCut, "otherCut")}, 0, &error), error);
    check(doubleCut.pieces().size() == 3 && doubleCut.modelingHistory().size() == 2,
          "Replay a second cut on generated edges");
    roundTripAndExport(doubleCut, "L");

    const auto seam = namedEdge(doubleCut, "@2:seam-A");
    auto marked = doubleCut.entities()[seam];
    marked.seamNotches = {0.25};
    doubleCut.replace(seam, marked);
    QTemporaryDir temporary;
    check(temporary.isValid(), "Create a directory for the SOFIT 1.8 compatibility fixture");
    const auto legacyPath = temporary.filePath("numeric-seam-names.sofit");
    check(doubleCut.save(legacyPath, &error), error);
    const auto envelope = QJsonDocument::fromJson(readFile(legacyPath)).object();
    auto legacy = envelope.value("payload").toString().toUtf8();
    legacy.replace("@1:seam-A", "@1:seam-65").replace("@1:seam-B", "@1:seam-66")
          .replace("@2:seam-A", "@2:seam-65").replace("@2:seam-B", "@2:seam-66");
    QFile file(legacyPath);
    check(file.open(QIODevice::WriteOnly) && file.write(legacy) == legacy.size(),
          "Write the numeric seam names produced by SOFIT 1.8");
    file.close();
    PatternDocument reopened;
    check(reopened.load(legacyPath, &error), error);
    check(reopened.modelingHistory() == doubleCut.modelingHistory()
          && reopened.entities()[namedEdge(reopened, "@2:seam-A")].seamNotches == marked.seamNotches,
          "Restore canonical seam references and preserve notches when opening SOFIT 1.8 files");
    roundTripAndExport(reopened, "L");

    check(doubleCut.removeLastModelingStep(&error) && doubleCut.pieces().size() == 2, error);
    check(namedEdge(doubleCut, "@1:seam-A") >= 0 && namedEdge(doubleCut, "@1:seam-B") >= 0
          && doubleCut.entities()[namedEdge(doubleCut, "otherCut")].layer == Layer::Construction,
          "Removing a dependent cut restores the previous stable edges and its guide");

    auto changedTopology = panel;
    auto size = changedTopology.production();
    size.sizes.clear();
    changedTopology.production() = size;
    // At the larger width the cut starts on the top edge and ends on the right;
    // both cuts are geometrically valid but produce different edge identities.
    auto shifting = draft;
    shifting.points[4].x = "width - 100";
    shifting.points[4].y = "cut_y * (width - 140) * (width - 140) / 1600";
    check(changedTopology.setParametricDraft(shifting, &error), error);
    check(changedTopology.appendContour(0, ContourOperation::Cut, {namedEdge(changedTopology, "cut")}, 0, &error),
          error);
    size.sizes.append({"L", {{"width", 140}}});
    check(!changedTopology.validateParametricSizes(size, &error)
          && error.contains("connectivity changed"), error);

    draft.points += {{"P", "width/2", "35"}, {"M1", "width/2-10", "0"}, {"M2", "width/2+10", "0"},
                     {"O", "width", "40"}};
    draft.edges += {{"legA", "M1", "P", {}}, {"legB", "P", "M2", {}}, {"outlet", "P", "O", {}}};
    auto dart = formulaPanel(draft, {"cut", "legA", "legB", "outlet"});
    dart.production().sizes.append({"L", {{"width", 130}, {"height", 85}}});
    check(dart.appendContour(0, ContourOperation::TransferDartToOutlet,
                            {namedEdge(dart, "legA"), namedEdge(dart, "legB"), namedEdge(dart, "outlet")}, 0, &error),
          error);
    check(analyzePiece(dart, 0).contour.contains(QPointF(50, 35))
          && analyzePiece(gradedPattern(dart, "L"), 0).contour.contains(QPointF(65, 35)),
          "Transfer the dart around the formula apex in both sizes");
    roundTripAndExport(dart, "L");

    auto splitDraft = draft;
    splitDraft.points.append({"O2", "width/2", "height"});
    splitDraft.edges.append({"outlet2", "P", "O2", {}});
    auto splitHistory = formulaPanel(splitDraft, {"cut", "legA", "legB", "outlet", "outlet2"});
    splitHistory.production().sizes = dart.production().sizes;
    check(splitHistory.appendContour(0, ContourOperation::SplitDart,
        {namedEdge(splitHistory, "legA"), namedEdge(splitHistory, "legB"),
         namedEdge(splitHistory, "outlet"), namedEdge(splitHistory, "outlet2")}, 35, &error), error);
    check(splitHistory.validateParametricSizes(splitHistory.production(), &error), error);
    const auto originalDarts = analyzePiece(gradedPattern(splitHistory, "L"), 0).contour;
    auto splitSettings = splitHistory.modelingHistory().front();
    splitSettings.spreadMm = 60;
    check(splitHistory.editModelingStep(0, splitSettings, &error), error);
    check(splitHistory.modelingHistory().front().spreadMm == 60
          && analyzePiece(gradedPattern(splitHistory, "L"), 0).contour != originalDarts,
          "Changing a saved dart share replays the outlet geometry for the graded size");
    splitSettings.spreadMm = 100;
    check(!splitHistory.editModelingStep(0, splitSettings, &error)
          && splitHistory.modelingHistory().front().spreadMm == 60, "Keep the previous share on failed replay");
    roundTripAndExport(splitHistory, "L");

    splitDraft.points.append({"O3", "0", "40"});
    splitDraft.edges.append({"outlet3", "P", "O3", {}});
    auto multiHistory = formulaPanel(splitDraft, {"cut", "legA", "legB", "outlet", "outlet2", "outlet3"});
    multiHistory.production().sizes = dart.production().sizes;
    check(multiHistory.appendContour(0, ContourOperation::SplitDart,
        {namedEdge(multiHistory, "legA"), namedEdge(multiHistory, "legB"), namedEdge(multiHistory, "outlet"),
         namedEdge(multiHistory, "outlet2"), namedEdge(multiHistory, "outlet3")}, 40, &error), error);
    const auto equalRemainder = analyzePiece(gradedPattern(multiHistory, "L"), 0).contour;
    auto weighted = multiHistory.modelingHistory().front();
    weighted.outletWeights = {40, 35, 25};
    check(multiHistory.editModelingStep(0, weighted, &error), error);
    check(analyzePiece(gradedPattern(multiHistory, "L"), 0).contour != equalRemainder,
          "Apply independent outlet weights in the graded size");
    weighted.outletWeights[2] = 0;
    check(!multiHistory.editModelingStep(0, weighted, &error)
          && multiHistory.modelingHistory().front().outletWeights == QVector<double>{40, 35, 25},
          "Keep all previous weights when an edit is invalid");
    check(multiHistory.validateParametricSizes(multiHistory.production(), &error), error);
    roundTripAndExport(multiHistory, "L");

    draft.edges.removeFirst();
    draft.edges += {{"topLeft", "A", "M1", {}}, {"topRight", "M2", "B", {}}};
    auto openDart = formulaPanel(draft, {"cut", "outlet"});
    openDart.production().sizes.append({"L", {{"width", 130}, {"height", 85}}});
    check(openDart.appendContour(0, ContourOperation::MoveOpenDart,
                                {namedEdge(openDart, "legA"), namedEdge(openDart, "legB"), namedEdge(openDart, "outlet")},
                                0, &error), error);
    check(analyzePiece(openDart, 0).contour.contains(QPointF(100, 40))
          && analyzePiece(gradedPattern(openDart, "L"), 0).contour.contains(QPointF(130, 40)),
          "Close the formula V and open a new outlet in both sizes");
    roundTripAndExport(openDart, "L");
}

void checkCurvedSpread() {
    const ParametricDraft draft{
        {{"width", 100}, {"height", 80}},
        {},
        {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "height"}, {"D", "0", "height"},
         {"Control", "width / 2", "-20"}, {"E", "width / 2", "-10"}, {"F", "width / 2", "height"}},
        {{"top", "A", "B", "Control"}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
         {"left", "D", "A", {}}, {"guide", "E", "F", {}}}
    };
    for (const auto operation : {ContourOperation::Spread, ContourOperation::Pleat, ContourOperation::Gather}) {
        auto pattern = formulaPanel(draft, {"guide"});
        const auto topIndex = namedEdge(pattern, "top");
        auto top = pattern.entities()[topIndex];
        top.piece = 0;
        pattern.replace(topIndex, top);
        pattern.pieces()[0].allowanceMm = 2;
        pattern.production().sizes.append({"L", {{"width", 120}, {"height", 100}}});
        QString error;
        check(pattern.appendContour(0, operation, {namedEdge(pattern, "guide")}, 20, &error), error);
        check(pattern.validateParametricSizes(pattern.production(), &error), error);
        const auto graded = gradedPattern(pattern, "L");
        const auto geometry = analyzePiece(graded, 0);
        check(geometry.error == ContourError::None && !geometry.allowanceFailed
              && near(geometry.bounds.width(), 140), "Spread the curved seam by 20 mm in the graded size");
        check(std::ranges::count(graded.entities(), Shape::Curve, &Entity::shape) == 2,
              "Keep both exact quadratic halves");
        const auto marks = std::ranges::count_if(graded.entities(), [](const Entity& entity) {
            return entity.shape == Shape::Line && entity.layer == Layer::Construction;
        });
        check(marks == (operation == ContourOperation::Pleat ? 3 : operation == ContourOperation::Gather ? 2 : 0),
              "Keep the correct number of pleat or gathering marks");
        roundTripAndExport(pattern, "L");
    }
}

void checkLinkedPocket() {
    const ParametricDraft draft{
        {{"width", 100}}, {},
        {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "120"}, {"D", "0", "120"}},
        {{"opening", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}}, {"left", "D", "A", {}}}
    };
    auto pattern = formulaPanel(draft, {});
    pattern.production().sizes.append({"L", {{"width", 140}}});
    QString error;
    check(addLinkedSeamPocket(pattern, namedEdge(pattern, "opening"), 170, 2, &error), error);
    for (const auto& [size, width] : {std::pair{QString{}, 100.}, {QStringLiteral("L"), 140.}}) {
        const auto grade = gradedPattern(pattern, size);
        const auto report = grade.inspectSeamLinks();
        const auto& fit = report.checks.back();
        const auto geometry = analyzePiece(grade, 1);
        check(fit.withinTolerance && near(fit.secondMm, width) && geometry.notchAnchors.size() == 2
              && geometry.error == ContourError::None && !geometry.allowanceFailed && near(geometry.bounds.height(), 170),
              "Grade each pocket bag opening together with the corresponding garment seam");
    }
    roundTripAndExport(pattern, "L");
}

void checkVariableSizeCutEvaluation() {
    const ParametricDraft draft{
        {{"width", 100}}, {},
        {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "80"}, {"D", "0", "80"},
         {"E", "0", "40"}, {"F", "width", "40"}, {"G", "width / 2", "0"}, {"H", "width / 2", "80"}},
        {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}}, {"left", "D", "A", {}},
         {"horizontal", "E", "F", {}}, {"vertical", "G", "H", {}}}
    };
    auto source = formulaPanel(draft, {"horizontal", "vertical"});
    source.pieces()[0].allowanceMm = 5;
    source.production().useDraftMeasurements = true;
    source.production().sizes = {{"XS", {{"width", 80}}}, {"L", {{"width", 140}}}};
    const QVector<QString> guides{"horizontal", "vertical"};
    const QString countFormula = "iflt(width, 90, 0, iflt(width, 120, 1, 2))";
    const auto checkSize = [&](const QString& size, qsizetype count, double area) {
        auto cut = evaluateSizeCuts(source, 0, guides, countFormula, size);
        check(cut.edit.has_value(), cut.error);
        const auto& panels = cut.edit->document;
        check(panels.pieces().size() == count && cut.edit->removedEntities.isEmpty(),
              "Evaluate the number of active cuts without changing source object indices");
        double total = 0;
        for (qsizetype i = 0; i < count; ++i) {
            const auto geometry = analyzePiece(panels, i);
            check(geometry.error == ContourError::None && !geometry.allowanceFailed
                  && panels.pieces()[i].allowanceMm == 5, "Keep each panel valid with its allowance");
            total += geometry.bounds.width() * geometry.bounds.height();
        }
        check(near(total, area), "Preserve the area of the graded source piece across the cuts");
        return std::move(cut.edit->document);
    };
    auto variableSleeve = source;
    QString sleeveError;
    check(variableSleeve.insertConstruction(source, &sleeveError), sleeveError);
    const auto back = std::ranges::find_if(variableSleeve.entities(), [](const auto& item) {
        return item.piece == 1 && item.layer == Layer::Main && item.a.y() == 0 && item.b.y() == 0;
    });
    check(back != variableSleeve.entities().end(), "Find the sewing edge on the second body piece");
    const auto backIndex = back - variableSleeve.entities().begin();
    const auto frontIndex = namedEdge(variableSleeve, "top");
    auto markedArmhole = variableSleeve.entities()[frontIndex];
    markedArmhole.seamAllowanceMm = 3;
    markedArmhole.seamSymbols = {{PieceSymbol::Cross, 0.25, 3, 4}};
    variableSleeve.replace(frontIndex, markedArmhole);
    check(addLinkedSleeve(variableSleeve, {namedEdge(variableSleeve, "top")}, {backIndex},
                          {350, 25, 100, 3, 5, 1, true}, false, false, &sleeveError), sleeveError);
    check(variableSleeve.appendSizeCut(0, guides, "iflt(width, 90, 0, 1)", &sleeveError), sleeveError);
    const auto small = gradedPattern(variableSleeve, "XS", nullptr, GradeEdgeNames::Preserve);
    const auto large = gradedPattern(variableSleeve, "L", nullptr, GradeEdgeNames::Preserve);
    for (const auto* grade : {&small, &large}) {
        const auto fit = grade->inspectSeamLinks();
        const auto& carried = grade->entities()[namedEdge(*grade, "top")];
        check(fit.checks.size() == 4 && std::ranges::all_of(fit.checks, &SeamLinkCheck::withinTolerance)
              && carried.seamAllowanceMm == 3 && carried.seamSymbols == markedArmhole.seamSymbols,
              "Carry the seam identity, cap fit, allowance and manufacturing mark across different output counts");
    }
    check(small.entities().size() != large.entities().size()
          && near(small.inspectSeamLinks().checks.front().firstMm, 80)
          && near(large.inspectSeamLinks().checks.front().firstMm, 140),
          "Retain the source sewing identity despite different output counts");
    const auto previousSeams = variableSleeve.seamLinks();
    auto shifted = variableSleeve.parametricDraft();
    for (auto& point : shifted.points)
        if (point.name == "G" || point.name == "H")
            point.x = "width * 0.4";
    check(variableSleeve.setParametricDraft(shifted, &sleeveError), QStringLiteral("variableSleeve.setParametricDraft: ") + sleeveError);
    check(variableSleeve.editSizeCut(0, "2", &sleeveError), QStringLiteral("variableSleeve.editSizeCut: ") + sleeveError);
    check(variableSleeve.seamLinks() == previousSeams, "Preserve the saved sewing links");
    for (const auto& size : {QString{}, QString("XS"), QString("L")}) {
        const auto graded = gradedPattern(variableSleeve, size);
        const auto report = graded.inspectSeamLinks();
        check(report.checks.size() == 4 && std::ranges::all_of(report.checks, &SeamLinkCheck::withinTolerance)
              && std::ranges::count_if(graded.entities(), [](const auto& edge) { return edge.seamSourceName == "top"; }) == 2
              && std::ranges::count_if(graded.entities(), [](const auto& edge) {
                     return edge.seamSourceName == "top" && edge.seamAllowanceMm == 3 && !edge.seamSymbols.isEmpty();
                 }) == 1,
              "Resolve the same seam across two panels and transfer its manufacturing data in every size");
    }
    roundTripAndExport(variableSleeve, "L");

    auto intervals = source;
    SeamLink separated;
    separated.first = {"top"};
    separated.second = {"bottom"};
    separated.firstIntervals.insert(QString{}, {{0.1, 0.3}, {0.6, 0.9}});
    separated.secondIntervals = separated.firstIntervals;
    separated.notchPairs = 2;
    separated.allowanceMm = 6;
    check(intervals.addSeamLink(separated, &sleeveError), QStringLiteral("intervals.addSeamLink: ") + sleeveError);
    SeamLink gap;
    gap.first = {"top"};
    gap.second = {"bottom"};
    gap.firstSpan.insert(QString{}, {0.3, 0.6});
    gap.secondSpan = gap.firstSpan;
    gap.allowanceMm = 8;
    check(intervals.addSeamLink(gap, &sleeveError), QStringLiteral("intervals.addSeamLink: ") + sleeveError);
    auto overlap = gap;
    overlap.firstSpan.insert(QString{}, {0.2, 0.5});
    const auto saved = intervals.seamLinks();
    check(!intervals.editSeamLink(1, overlap, &sleeveError) && intervals.seamLinks() == saved
          && sleeveError.contains("Conflicting seam allowances"), sleeveError);
    for (const auto& size : {QString{}, QString("XS"), QString("L")}) {
        const auto graded = gradedPattern(intervals, size);
        const auto index = namedEdge(graded, "top");
        const auto report = graded.inspectSeamLinks();
        const auto profile = report.allowanceProfiles.value(index);
        check(near(report.checks.front().firstMm, *seamLength(graded.entities()[index]) * 0.5)
              && profile.size() == 5 && profile[1].second == 6 && profile[2].second == 8
              && profile[3].second == 6 && report.notches.value(index).size() == 2
              && !analyzePiece(graded, 0).allowanceFailed,
              "Measure disjoint intervals, position their notches and apply independent adjacent widths");
    }
    roundTripAndExport(intervals, "L");
    auto curvedDraft = draft;
    curvedDraft.points.append({"TopControl", "width / 2", "-20"});
    curvedDraft.edges.front().control = "TopControl";
    for (auto& point : curvedDraft.points) {
        if (point.name == "G") {
            point.x = "width * 0.4";
            point.y = "-9.6";
        } else if (point.name == "H") {
            point.x = "width * 0.4";
        }
    }
    auto curved = formulaPanel(curvedDraft, {"horizontal", "vertical"});
    curved.production().sizes = source.production().sizes;
    curved.pieces()[0].allowanceMm = 5;
    const auto top = namedEdge(curved, "top");
    auto marked = curved.entities()[top];
    marked.piece = 0;
    marked.seamNotches = {0.25, 0.75};
    marked.seamSymbols = {{PieceSymbol::Cross, 0.72}};
    curved.replace(top, marked);
    separated.allowanceMm.reset();
    separated.toleranceMm = 20;
    check(curved.addSeamLink(separated, &sleeveError), QStringLiteral("curved.addSeamLink: ") + sleeveError);
    check(curved.appendSizeCut(0, {"vertical"}, "1", &sleeveError), QStringLiteral("curved.appendSizeCut: ") + sleeveError);
    for (const auto& size : {QString{}, QString("XS"), QString("L")}) {
        const auto graded = gradedPattern(curved, size);
        const auto report = graded.inspectSeamLinks();
        check(report.checks.size() == 1 && report.checks.front().withinTolerance
              && std::ranges::count_if(graded.entities(), [](const auto& edge) {
                  return edge.seamSourceName == "top" && edge.shape == Shape::Curve && edge.seamNotches.size() == 1;
              }) == 2
              && std::ranges::any_of(graded.entities(), [](const auto& edge) {
                  return edge.seamSourceName == "top" && edge.seamSymbols.size() == 1;
              }), "Preserve two exact quadratic fragments, disjoint sewing intervals and marks across grading");
    }
    roundTripAndExport(curved, "L");
    auto combined = intervals;
    check(appendMarkerModel(combined, curved, "L", "Cut model", 1, sleeveError),
          "Import the exported cut pieces without registering their source seam names");
    const auto combinedReport = combined.inspectSeamLinks();
    check(combinedReport.checks.size() == 2 && combinedReport.checks.front().withinTolerance
          && near(combinedReport.checks.front().firstMm, 50)
          && std::ranges::none_of(combined.entities(), [](const auto& edge) { return !edge.seamSourceName.isEmpty(); }),
          "Keep imported cutting contours and marks independent of existing links with the same names");
    roundTripAndExport(combined, "L");
    checkSize("XS", 1, 6400);
    checkSize({}, 2, 8000);
    roundTripAndExport(checkSize("L", 4, 11200));
    check(!evaluateSizeCuts(source, 0, guides, "1.5", "L").edit
          && !evaluateSizeCuts(source, 0, guides, "3", "L").edit
          && !evaluateSizeCuts(source, 0, guides, countFormula, "missing").edit
          && !evaluateSizeCuts(source, 0, {"horizontal", "missing"}, "0", "XS").edit
          && source.pieces().size() == 1 && source.modelingHistory().isEmpty(),
          "Reject invalid counts, sizes and names without changing the source");
    source.production().sizes[1].measurements["width"] = 110;
    checkSize("L", 2, 8800);
    source.production().sizes[1].measurements["width"] = 140;

    QString error;
    check(source.appendSizeCut(0, guides, countFormula, &error), error);
    const auto identities = source.sizeCutHistory().front().panels;
    const auto second = identities.value("root/1.1", -1);
    check(identities.size() == 4 && second > 0
          && analyzePiece(gradedPattern(source, "XS"), second).error == ContourError::Empty
          && analyzePiece(gradedPattern(source, "L"), second).error == ContourError::None,
          "Use the same saved panel identities and activate them by size");
    check(source.appendPanelSilhouette(second, {0.5, 1, 1, 1.2}, &error), error);
    check(near(analyzePiece(gradedPattern(source, {}), second).bounds.height(), 48),
          "Replay subsequent panel modeling in the base size");
    QTemporaryDir directory;
    const auto project = directory.filePath("size-cuts.sofit");
    PatternDocument reopened;
    check(source.save(project, &error) && reopened.load(project, &error)
          && reopened.sizeCutHistory() == source.sizeCutHistory(), error);
    reopened.production().sizes[1].measurements["width"] = 110;
    check(reopened.refreshSizeCutPanels(&error) && reopened.sizeCutHistory().front().panels == identities, error);
    check(near(analyzePiece(gradedPattern(reopened, "L"), second).bounds.height(), 48),
          "Reuse the common panel and its silhouette after the count changes");
    PatternDocument marker;
    check(appendMarkerModel(marker, reopened, "XS", "XS cuts", 1, error)
          && marker.pieces().size() == 1, error);
    reopened.production().placements = {FabricPlacement{0, "XS", {}}, FabricPlacement{second, "L", {}}};
    const auto arranged = arrangeFabric(reopened, reopened.production());
    check(arranged.error == FabricLayoutError::None, "Arrange active panels from different sizes");
    reopened.production().placements = arranged.placements;
    check(!reopened.editSizeCut(0, "0", &error) && reopened.sizeCutHistory().front().countFormula == countFormula,
          "Reject a formula that would strand a saved layout placement");
    check(exportFabricDxf(directory.filePath("layout.dxf"), reopened, reopened.production(), error)
          && exportFabricPdf(directory.filePath("layout.pdf"), reopened, reopened.production(), {}, error), error);
}

void checkSmoothCurveChain() {
    const ParametricDraft draft{
        {{"width", 100}}, {},
        {{"A", "0", "20"}, {"B", "width * 0.35", "0"}, {"C", "width * 0.65", "0"},
         {"D", "width", "20"}, {"E", "width", "80"}, {"F", "0", "80"},
         {"U", "width * 0.1", "2"}, {"V", "width / 2", "-5"}, {"W", "width * 0.9", "2"}},
        {{"left_cap", "A", "B", "U"}, {"mid_cap", "B", "C", "V"}, {"right_cap", "C", "D", "W"},
         {"right", "D", "E", {}}, {"hem", "E", "F", {}}, {"left", "F", "A", {}}}
    };
    auto pattern = formulaPanel(draft, {});
    pattern.production().sizes.append({"L", {{"width", 135}}});
    const QVector<qsizetype> selection{namedEdge(pattern, "left_cap"), namedEdge(pattern, "mid_cap"),
                                       namedEdge(pattern, "right_cap")};
    for (const auto index : selection) {
        auto edge = pattern.entities()[index];
        edge.piece = 0;
        pattern.replace(index, edge);
    }
    QString error;
    auto mixed = pattern;
    const auto side = namedEdge(mixed, "left");
    check(mixed.smoothCurveChain({side, selection.front()}, 0, 0, &error), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto graded = gradedPattern(mixed, size, nullptr, GradeEdgeNames::Preserve);
        const auto& line = graded.entities()[namedEdge(graded, "left")];
        const auto& arc = graded.entities()[namedEdge(graded, "left_cap")];
        check(line.shape == Shape::Line && std::abs(arc.control.x() - line.b.x()) < 1e-6
              && arc.control.y() < line.b.y(), "Use the straight seam direction in the graded mixed chain");
    }
    check(!pattern.smoothCurveChain(selection, 150, 50, &error) && pattern.parametricDraft() == draft,
          "Reject incompatible endpoint directions without editing the curve chain");
    check(pattern.smoothCurveChain(selection, -50, 50, &error), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto grade = gradedPattern(pattern, size, nullptr, GradeEdgeNames::Preserve);
        for (qsizetype i = 1; i < selection.size(); ++i) {
            const auto& left = grade.entities()[selection[i - 1]];
            const auto& right = grade.entities()[selection[i]];
            const auto previous = left.b - left.control;
            const auto next = right.control - right.a;
            check(std::abs(previous.x() * next.y() - previous.y() * next.x()) < 1e-6
                  && QPointF::dotProduct(previous, next) > 0,
                  "Share the tangent direction at both junctions after grading");
        }
    }
    roundTripAndExport(pattern, "L");
}

void checkClosedCurveChain() {
    const ParametricDraft draft{
        {{"width", 100}}, {},
        {{"A", "width / 2", "0"}, {"B", "width", "50"},
         {"C", "width / 2", "100"}, {"D", "0", "50"},
         {"U", "width * 0.9", "10"}, {"V", "width * 0.9", "90"},
         {"W", "width * 0.1", "90"}, {"X", "width * 0.1", "10"}},
        {{"upper_right", "A", "B", "U"}, {"lower_right", "B", "C", "V"},
         {"lower_left", "C", "D", "W"}, {"upper_left", "D", "A", "X"}}
    };
    auto pattern = formulaPanel(draft, {});
    pattern.production().sizes.append({"L", {{"width", 135}}});
    QVector<qsizetype> selection;
    for (const auto& definition : draft.edges) {
        const auto index = namedEdge(pattern, definition.name);
        auto edge = pattern.entities()[index];
        edge.piece = 0;
        pattern.replace(index, edge);
        selection.append(index);
    }
    check(!measureSeamSection(pattern, selection), "Seam matching still requires an open section");
    QString error;
    check(pattern.smoothCurveChain(selection, 0, 0, &error), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto graded = gradedPattern(pattern, size, nullptr, GradeEdgeNames::Preserve);
        for (qsizetype i = 0; i < selection.size(); ++i) {
            const auto& incoming = graded.entities()[selection[i]];
            const auto& outgoing = graded.entities()[selection[(i + 1) % selection.size()]];
            const auto a = incoming.b - incoming.control;
            const auto b = outgoing.control - outgoing.a;
            check(QLineF(incoming.b, outgoing.a).length() < 1e-6 && std::abs(a.x() * b.y() - a.y() * b.x()) < 1e-6
                  && QPointF::dotProduct(a, b) > 0, "Share a tangent at every joint of the graded loop");
        }
    }
    roundTripAndExport(pattern, "L");
}

void checkTrackedConstruction() {
    const ParametricDraft draft{
        {{"width", 100}}, {{"height", "width / 2"}},
        {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "height"}, {"D", "0", "height"}},
        {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}}, {"left", "D", "A", {}}}
    };
    const auto source = formulaPanel(draft, {});
    PatternDocument project;
    ParametricDraft targetDraft;
    targetDraft.measurements = {{"chest", 120}};
    QString error;
    check(project.setParametricDraft(targetDraft, &error), error);
    project.production().sizes.append({"L", {{"chest", 160}}});
    check(project.insertConstruction(source, &error, {{"width", "chest"}}, "panel.sofit"), error);
    check(project.libraryInstances().size() == 1 && project.libraryInstances().front().measurements.value("width") == "chest",
          "Persist the explicit measurement binding in the tracked instance");
    check(project.deriveParametricPiece(0, "Dependent panel", &error), error);
    auto revision = source;
    auto revisionDraft = draft;
    revisionDraft.parameters[0].formula = "width * 0.75";
    revisionDraft.measurements[0].mm = 80;
    check(revision.setParametricDraft(revisionDraft, &error), error);

    QTemporaryDir directory;
    const auto path = directory.filePath("instance.sofit");
    check(project.save(path, &error), error);
    const auto oldRevision = project.libraryInstances().front().revision;
    PatternDocument reopened;
    check(reopened.load(path, &error), error);
    check(reopened.updateLibraryConstruction(0, revision, &error), error);
    check(reopened.libraryInstances().front().revision != oldRevision && reopened.parametricDraft().measurements.front().mm == 120,
          "Update the revision while retaining the current project measurement");
    for (const auto& [size, height] : {std::pair{QString{}, 90.}, {QStringLiteral("L"), 120.}}) {
        const auto grade = gradedPattern(reopened, size);
        check(near(analyzePiece(grade, 0).bounds.height(), height)
              && near(analyzePiece(grade, 1).bounds.height(), height),
              "Replay the installed and dependent contours through the project size table");
    }
    roundTripAndExport(reopened, "L");

    auto auxiliaryDraft = draft;
    auxiliaryDraft.parameters.append(DraftParameter{"offset", "width / 8"});
    auxiliaryDraft.points.append(DraftPoint{"spare", "offset", "20"});
    auxiliaryDraft.edges.append(DraftEdge{"spare_axis", "A", "spare", {}});
    auto auxiliarySource = formulaPanel(auxiliaryDraft, {"spare_axis"});
    check(auxiliarySource.appendSilhouette(0, 0.5, 1, 1, &error, 1.25), error);
    PatternDocument migration;
    check(migration.setParametricDraft(targetDraft, &error), error);
    migration.production().sizes.append({"L", {{"chest", 160}}});
    check(migration.insertConstruction(auxiliarySource, &error, {{"width", "chest"}}, "migration.sofit"), error);
    const auto topId = migration.libraryInstances().front().edges.value("top");
    check(migration.deriveParametricPiece(0, "Downstream", &error), error);

    auto renamedDraft = draft;
    renamedDraft.edges[0].name = "upper";
    auto renamed = formulaPanel(renamedDraft, {});
    check(renamed.appendSilhouette(0, 0.5, 1, 1, &error, 1.25), error);
    auto dependent = migration;
    auto dependsOnRemoved = dependent.parametricDraft();
    dependsOnRemoved.points.append(DraftPoint{"local_anchor", "spare.x", "spare.y"});
    check(dependent.setParametricDraft(dependsOnRemoved, &error), error);
    check(!dependent.updateLibraryConstruction(0, renamed, &error)
          && dependent.parametricDraft() == dependsOnRemoved,
          "Reject deletion when a local point still relies on the removed object");
    check(dependent.updateLibraryConstruction(0, renamed, &error, {{"spare", "A"}}), error);
    const auto& anchor = dependent.entities()[namedEdge(dependent, "local_anchor")];
    check(anchor.a == QPointF{} && !dependent.libraryInstances().front().points.contains("spare"),
          "Redirect a receiving formula to a surviving point before removing the old dependency");
    check(migration.updateLibraryConstruction(0, renamed, &error), error);
    check(migration.libraryInstances().front().edges.value("upper") == topId
          && !migration.libraryInstances().front().edges.contains("spare_axis")
          && !migration.libraryInstances().front().points.contains("spare")
          && !migration.libraryInstances().front().parameters.contains("offset")
          && migration.parametricDraft().measurements.front().mm == 120
          && analyzePiece(gradedPattern(migration, "L"), 1).error == ContourError::None,
          "Keep a renamed outline ID, stage and measurement while deleting unused auxiliaries");

    auto replacedDraft = renamedDraft;
    replacedDraft.edges[0].name = "replacement";
    replacedDraft.points[1].name = "new_corner";
    replacedDraft.points[1].x = "width * 0.98";
    replacedDraft.edges[0].end = "new_corner";
    replacedDraft.edges[1].start = "new_corner";
    auto replacement = formulaPanel(replacedDraft, {});
    check(replacement.appendSilhouette(0, 0.5, 1, 1, &error, 1.25), error);
    check(migration.updateLibraryConstruction(0, replacement, &error,
          {{"upper", "replacement"}, {"B", "new_corner"}}), error);
    check(migration.libraryInstances().front().edges.value("replacement") == topId
          && migration.libraryInstances().front().points.value("new_corner") == "B",
          "Keep receiving identifiers for a declared non-equivalent replacement");
    roundTripAndExport(migration, "L");

    auto modeledSource = source;
    check(modeledSource.appendSilhouette(0, 0.5, 1, 1, &error, 1.25), error);
    auto modeledRevision = revision;
    check(modeledRevision.appendSilhouette(0, 0.5, 1, 1, &error, 1.25), error);
    PatternDocument modeledInstance;
    check(modeledInstance.insertConstruction(modeledSource, &error, {}, "modeled.sofit"), error);
    modeledInstance.production().useDraftMeasurements = true;
    modeledInstance.production().sizes.append({"L", {{"width", 120}}});
    const auto modeledPath = directory.filePath("modeled-instance.sofit");
    check(modeledInstance.save(modeledPath, &error) && modeledInstance.load(modeledPath, &error), error);
    check(modeledInstance.updateLibraryConstruction(0, modeledRevision, &error), error);
    check(near(analyzePiece(modeledInstance, 0).bounds.height(), 93.75)
          && near(analyzePiece(gradedPattern(modeledInstance, "L"), 0).bounds.height(), 112.5),
          "Apply changed formulas and replay the linked construction's existing modeling history");
    auto changedOperation = revision;
    check(changedOperation.appendSilhouette(0, 0.5, 1, 1, &error, 1.5), error);
    const auto updatedFormulas = modeledInstance.parametricDraft();
    check(!modeledInstance.updateLibraryConstruction(0, changedOperation, &error)
          && modeledInstance.parametricDraft() == updatedFormulas,
          "Reject changed source operations without applying partial updates");

    auto localDraft = modeledInstance.parametricDraft();
    localDraft.parameters.append(DraftParameter{"height_factor", "2"});
    localDraft.points.append({"reference", "10", "10"});
    check(modeledInstance.setParametricDraft(localDraft, &error), error);
    auto extendedDraft = modeledRevision.parametricDraft();
    extendedDraft.parameters.append(DraftParameter{"height_factor", "0.8"});
    extendedDraft.parameters.front().formula = "width * height_factor";
    extendedDraft.points.append({"reference", "width / 2", "height"});
    check(modeledRevision.setParametricDraft(extendedDraft, &error), error);
    check(modeledInstance.updateLibraryConstruction(0, modeledRevision, &error), error);
    const auto& mapped = modeledInstance.libraryInstances().front();
    check(mapped.parameters.value("height_factor") == "height_factor_2"
          && mapped.points.value("reference") == "reference_2"
          && near(analyzePiece(modeledInstance, 0).bounds.height(), 100)
          && near(analyzePiece(gradedPattern(modeledInstance, "L"), 0).bounds.height(), 120),
          "Synchronize additive source structure, preserving collisions and procedural grading");
    check(modeledInstance.save(modeledPath, &error) && modeledInstance.load(modeledPath, &error)
          && modeledInstance.updateLibraryConstruction(0, modeledRevision, &error), error);
    check(std::ranges::count(modeledInstance.parametricDraft().points, QStringLiteral("reference_2"), &DraftPoint::name) == 1,
          "Persist bindings and avoid duplicate points on subsequent synchronization");

    auto revisedConnections = modeledRevision.parametricDraft();
    revisedConnections.points.append({"new_corner", "width * 0.9", "0"});
    revisedConnections.edges[0].end = "new_corner";
    revisedConnections.edges[1].start = "new_corner";
    revisedConnections.edges.append(DraftEdge{"construction_axis", "A", "new_corner", {}});
    check(modeledRevision.setParametricDraft(revisedConnections, &error), error);
    const auto axisIndex = namedEdge(modeledRevision, "construction_axis");
    auto newGuide = modeledRevision.entities()[axisIndex];
    newGuide.layer = Layer::Construction;
    modeledRevision.replace(axisIndex, newGuide);
    check(modeledInstance.updateLibraryConstruction(0, modeledRevision, &error), error);
    const auto& rewired = modeledInstance.libraryInstances().front();
    const auto corner = rewired.points.value("new_corner");
    const auto& receivingEdges = modeledInstance.parametricDraft().edges;
    check(!corner.isEmpty()
          && std::ranges::find(receivingEdges, rewired.edges.value("top"), &DraftEdge::name)->end == corner
          && std::ranges::find(receivingEdges, rewired.edges.value("right"), &DraftEdge::name)->start == corner
          && modeledInstance.entities()[namedEdge(modeledInstance, rewired.edges.value("construction_axis"))].layer
             == Layer::Construction
          && analyzePiece(gradedPattern(modeledInstance, "L"), 0).error == ContourError::None,
          "Reconnect retained outline edges to a new source vertex and replay the graded procedure");
    check(modeledInstance.save(modeledPath, &error) && modeledInstance.load(modeledPath, &error), error);

    auto cutDraft = draft;
    cutDraft.points += {{"E", "width / 2", "0"}, {"F", "width / 2", "height"}};
    cutDraft.edges.append({"cut_axis", "E", "F", {}});
    auto cutSource = formulaPanel(cutDraft, {"cut_axis"});
    check(cutSource.appendContour(0, ContourOperation::Cut, {namedEdge(cutSource, "cut_axis")}, 0, &error), error);
    PatternDocument cutInstance;
    check(cutInstance.insertConstruction(cutSource, &error, {}, "split-model.sofit"), error);
    cutInstance.production().useDraftMeasurements = true;
    cutInstance.production().sizes.append({"L", {{"width", 140}}});
    const auto cutSeam = namedEdge(cutInstance, "@1:seam-A");
    auto finished = cutInstance.entities()[cutSeam];
    finished.dxfLayer = "SEAM_JOIN";
    finished.seamNotches = {0.25};
    cutInstance.replace(cutSeam, finished);
    cutDraft.parameters[0].formula = "width * 0.65";
    cutDraft.edges[0].name = "upper";
    auto cutRevision = formulaPanel(cutDraft, {"cut_axis"});
    check(cutRevision.appendContour(0, ContourOperation::Cut, {namedEdge(cutRevision, "cut_axis")}, 0, &error), error);
    check(cutInstance.updateLibraryConstruction(0, cutRevision, &error), error);
    const auto compareCut = [&](const PatternDocument& pattern) {
        const auto grade = gradedPattern(pattern, "L", nullptr, GradeEdgeNames::Preserve);
        const auto& seam = grade.entities()[namedEdge(grade, "@1:seam-A")];
        check(seam.dxfLayer == "SEAM_JOIN" && seam.seamNotches == QVector<double>{0.25}
              && near(QLineF(seam.a, seam.b).length(), 91),
              "Keep the manufactured edge ID, notch and DXF layer after a hidden source edge is renamed");
    };
    compareCut(cutInstance);
    check(cutInstance.save(modeledPath, &error) && cutInstance.load(modeledPath, &error), error);
    compareCut(cutInstance);

    auto brokenSource = revision;
    auto brokenDraft = brokenSource.parametricDraft();
    brokenDraft.points.append({"new_corner", "width * 0.9", "0"});
    brokenDraft.edges[0].end = "new_corner";
    check(brokenSource.setParametricDraft(brokenDraft, &error), error);
    const auto receivingDraft = reopened.parametricDraft();
    check(!reopened.updateLibraryConstruction(0, brokenSource, &error) && reopened.parametricDraft() == receivingDraft,
          "Reject a source connection change that opens a receiving contour");

    auto sewingSource = source;
    auto sewingRevision = revision;
    const SeamLink seam{{"right"}, {"left"}, false, true, 0, 0.1, 1};
    for (auto* sewing : {&sewingSource, &sewingRevision}) {
        check(sewing->addSeamLink(seam, &error), error);
        sewing->production().sizes.append(PatternSize{"M", {}});
        sewing->production().rules.append({"M", 0, {0, 0}, {-2, 0}});
    }
    PatternDocument sewingInstance;
    check(sewingInstance.insertConstruction(sewingSource, &error, {}, "sewing.sofit"), error);
    check(sewingInstance.updateLibraryConstruction(0, sewingRevision, &error), error);
    check(sewingInstance.seamLinks().size() == 1 && sewingInstance.production().rules.size() == 1
          && near(analyzePiece(gradedPattern(sewingInstance, "M"), 0).bounds.left(), -2),
          "Keep existing seam links and manual grading while applying a source formula revision");
    auto splitInstance = sewingInstance;
    const auto rightIndex = namedEdge(splitInstance, "right");
    auto rightWithMarks = splitInstance.entities()[rightIndex];
    rightWithMarks.seamAllowanceMm = 4;
    rightWithMarks.seamNotches = {0.25, 0.75};
    rightWithMarks.seamSymbols = {{PieceSymbol::Cross, 0.75, 3, 6, false}};
    splitInstance.replace(rightIndex, rightWithMarks);
    auto splitDraft = revisionDraft;
    splitDraft.points.append(DraftPoint{"middle_right", "width", "height / 3"});
    splitDraft.edges[1] = {"right_head", "B", "middle_right", {}};
    splitDraft.edges.append(DraftEdge{"right_tail", "middle_right", "C", {}});
    auto splitSource = formulaPanel(splitDraft, {});
    auto splitLink = seam;
    splitLink.first = {"right_head", "right_tail"};
    splitSource.production() = sewingSource.production();
    check(splitSource.addSeamLink(splitLink, &error), error);
    const auto beforeSplit = splitInstance.parametricDraft();
    check(!splitInstance.updateLibraryConstruction(0, splitSource, &error, {},
          {{"right", {"right_tail", "right_head"}}}) && splitInstance.parametricDraft() == beforeSplit,
          "Reject a disconnected split chain atomically");
    check(splitInstance.updateLibraryConstruction(0, splitSource, &error, {},
          {{"right", {"right_head", "right_tail"}}}), error);
    const auto tailId = splitInstance.libraryInstances().front().edges.value("right_tail");
    const auto& head = splitInstance.entities()[namedEdge(splitInstance, "right")];
    const auto& tail = splitInstance.entities()[namedEdge(splitInstance, tailId)];
    check(splitInstance.libraryInstances().front().edges.value("right_head") == "right"
          && splitInstance.seamLinks().front().first == QVector<QString>{"right", tailId}
          && head.seamAllowanceMm == 4 && tail.seamAllowanceMm == 4
          && head.seamNotches.size() == 1 && near(head.seamNotches.front(), 0.75)
          && tail.seamNotches.size() == 1 && near(tail.seamNotches.front(), 0.625)
          && tail.seamSymbols.size() == 1 && near(tail.seamSymbols.front().fraction, 0.625),
          "Split the linked edge while preserving its ID, seam, allowance and manufacturing marks");
    roundTripAndExport(splitInstance, "M");
    auto linkedOutline = source;
    const SeamLink linkedCorner{{"right", "bottom"}, {"left", "top"}, false, false, 0, 0.1, 0};
    check(linkedOutline.addSeamLink(linkedCorner, &error), error);
    PatternDocument chainBatch;
    check(chainBatch.insertConstruction(linkedOutline, &error, {}, "chains.sofit"), error);
    chainBatch.production().sizes = {{"L", {{"width", 120}}}};
    FabricPlacement registration{0, "L", {}};
    registration.repeatEdge = "bottom";
    registration.repeatParameter = 0.8;
    chainBatch.production().placements.append(registration);
    const auto bottomIndex = namedEdge(chainBatch, "bottom");
    auto bottomWithMarks = chainBatch.entities()[bottomIndex];
    bottomWithMarks.seamNotches = {0.7};
    bottomWithMarks.seamSymbols = {{PieceSymbol::Cross, 0.7, 3, 6, false}};
    chainBatch.replace(bottomIndex, bottomWithMarks);
    auto batchDraft = draft;
    batchDraft.points.append(DraftPoint{"right_joint", "width", "height / 3"});
    batchDraft.points.append(DraftPoint{"bottom_joint", "iflt(width, 110, width / 4, width / 3)", "height"});
    batchDraft.edges[1] = {"right_a", "B", "right_joint", {}};
    batchDraft.edges[2] = {"bottom_a", "C", "bottom_joint", {}};
    batchDraft.edges.append(DraftEdge{"right_b", "right_joint", "C", {}});
    batchDraft.edges.append(DraftEdge{"bottom_b", "bottom_joint", "D", {}});
    auto batchRevision = formulaPanel(batchDraft, {});
    auto newCorner = linkedCorner;
    newCorner.first = {"right_a", "right_b", "bottom_a", "bottom_b"};
    check(batchRevision.addSeamLink(newCorner, &error), error);
    const auto oldBatch = chainBatch.parametricDraft();
    check(!chainBatch.updateLibraryConstruction(0, batchRevision, &error, {},
          {{"right", {"right_a", "right_b"}}, {"bottom", {"bottom_b", "bottom_a"}}})
          && chainBatch.parametricDraft() == oldBatch, "Rollback both replacements when one chain is invalid");
    check(chainBatch.updateLibraryConstruction(0, batchRevision, &error, {},
          {{"right", {"right_a", "right_b"}}, {"bottom", {"bottom_a", "bottom_b"}}}), error);
    const auto& migratedIds = chainBatch.libraryInstances().front().edges;
    check(chainBatch.seamLinks().front().first == QVector<QString>{"right", migratedIds.value("right_b"), "bottom", migratedIds.value("bottom_b")}
          && chainBatch.production().placements.front().repeatEdge == migratedIds.value("bottom_b")
          && near(chainBatch.production().placements.front().repeatParameter, 0.4),
          "Migrate adjacent chains in one seam and position the repeat from the selected size");
    const auto markedTail = migratedIds.value("bottom_b");
    const auto checkGradedMarks = [&](const PatternDocument& project) {
        const auto graded = gradedPattern(project, "L", nullptr, GradeEdgeNames::Preserve);
        const auto& baseEdge = project.entities()[namedEdge(project, "bottom")];
        const auto& gradedHead = graded.entities()[namedEdge(graded, "bottom")];
        const auto& gradedTail = graded.entities()[namedEdge(graded, markedTail)];
        check(baseEdge.seamNotches.size() == 1 && near(baseEdge.seamNotches.front(), 0.7 / 0.75)
              && gradedHead.seamNotches.isEmpty() && gradedHead.seamSymbols.isEmpty()
              && gradedTail.seamNotches.size() == 1 && near(gradedTail.seamNotches.front(), 0.1)
              && gradedTail.seamSymbols.size() == 1 && near(gradedTail.seamSymbols.front().fraction, 0.1),
              "Move marks across a join that crosses their position in size L");
    };
    checkGradedMarks(chainBatch);
    QTemporaryDir marksDir;
    const auto marksFile = marksDir.filePath("variable-join.sofit");
    check(marksDir.isValid() && chainBatch.save(marksFile, &error), error);
    PatternDocument reopenedMarks;
    check(reopenedMarks.load(marksFile, &error), error);
    checkGradedMarks(reopenedMarks);
    roundTripAndExport(chainBatch, "L");
    check(chainBatch.updateLibraryConstruction(0, linkedOutline, &error, {}, {},
          {{"right", {"right_a", "right_b"}}, {"bottom", {"bottom_a", "bottom_b"}}}), error);
    check(chainBatch.seamLinks().front() == linkedCorner
          && chainBatch.production().placements.front().repeatEdge == "bottom"
          && near(chainBatch.production().placements.front().repeatParameter, 0.8),
          "Merge adjacent chains and round-trip a size-dependent repeat position");
    const auto mergedGrade = gradedPattern(chainBatch, "L", nullptr, GradeEdgeNames::Preserve);
    const auto& mergedBottom = mergedGrade.entities()[namedEdge(mergedGrade, "bottom")];
    check(mergedBottom.seamNotches.size() == 1 && near(mergedBottom.seamNotches.front(), 0.7)
          && mergedBottom.seamSymbols.size() == 1 && near(mergedBottom.seamSymbols.front().fraction, 0.7),
          "Merge marks from their size-specific segment back to the original position");
    auto curvedDraft = revisionDraft;
    curvedDraft.points.append(DraftPoint{"control", "width + 16", "height / 2"});
    curvedDraft.edges[1].control = "control";
    const auto curvedPanel = [](const ParametricDraft& formulas) {
        auto panel = formulaPanel(formulas, {});
        for (qsizetype i = 0; i < panel.entities().size(); ++i) {
            auto edge = panel.entities()[i];
            if (edge.shape == Shape::Curve) {
                edge.piece = 0;
                panel.replace(i, edge);
            }
        }
        return panel;
    };
    const auto curvedSource = curvedPanel(curvedDraft);
    PatternDocument curvedInstance;
    check(curvedInstance.insertConstruction(curvedSource, &error, {}, "curved.sofit"), error);
    curvedInstance.production().sizes = {{"L", {{"width", 120}, {"height", 125}}}};
    const ParametricDraft accessoryDraft{
        {}, {},
        {{"PocketA", "400", "0"}, {"PocketB", "435", "0"}, {"PocketC", "455", "50"},
         {"PocketD", "400", "60"}, {"PocketControl", "418", "-14"}, {"PocketBottomControl", "430", "75"}},
        {{"pocket_opening", "PocketA", "PocketB", "PocketControl"},
         {"pocket_side", "PocketB", "PocketC", {}}, {"pocket_bottom", "PocketC", "PocketD", "PocketBottomControl"},
         {"pocket_return", "PocketD", "PocketA", {}}}
    };
    auto accessory = curvedPanel(accessoryDraft);
    accessory.pieces()[0].name = "Custom pocket";
    accessory.pieces()[0].allowanceMm = 5;
    check(curvedInstance.insertConstruction(accessory, &error), error);
    SeamLink fitting;
    fitting.first = {"right"};
    fitting.second = {"pocket_opening"};
    fitting.targetEaseMm = 2;
    fitting.notchPairs = 2;
    fitting.toleranceMm = 0.01;
    auto reshaped = curvedInstance;
    reshaped.production().sizes.front().measurements["width"] = 90;
    const auto originalSide = reshaped.entities()[namedEdge(reshaped, "pocket_side")];
    auto secondFit = fitting;
    secondFit.first = {"bottom"};
    secondFit.second = {"pocket_bottom"};
    check(reshaped.fitFormulaPieceToSeam(fitting, &error, true)
          && reshaped.fitFormulaPieceToSeam(secondFit, &error, true), error);
    const auto fixedSide = reshaped.entities()[namedEdge(reshaped, "pocket_side")];
    check(fixedSide.a == originalSide.a && fixedSide.b == originalSide.b,
          "Fit two chains independently without moving the receiving endpoints or scaling the side");
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto result = gradedPattern(reshaped, size).inspectSeamLinks();
        check(result.checks.size() == 2 && std::ranges::all_of(result.checks, &SeamLinkCheck::withinTolerance),
              "Both reshaped sewing chains match in each size");
    }
    roundTripAndExport(reshaped, "L");

    auto multiDraft = accessoryDraft;
    multiDraft.points.append({"PocketSideControl", "460", "25"});
    multiDraft.edges[1].control = "PocketSideControl";
    auto multiAccessory = curvedPanel(multiDraft);
    auto multi = curvedPanel(curvedDraft);
    check(multi.insertConstruction(multiAccessory, &error), error);
    SeamLink multiLink;
    multiLink.first = {"top", "right"};
    multiLink.second = {"pocket_opening", "pocket_side"};
    multiLink.toleranceMm = 0.01;
    multi.production().sizes = {{"L", {{"width", 90}}}};
    const auto junction = multi.entities()[namedEdge(multi, "pocket_side")].a;
    check(multi.fitFormulaPieceToSeam(multiLink, &error, true), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto grade = gradedPattern(multi, size);
        check(grade.inspectSeamLinks().checks.front().withinTolerance
              && grade.entities()[namedEdge(grade, "pocket_side")].a == junction,
              "Fit two receiving curves as one chain with a fixed shared endpoint");
    }
    roundTripAndExport(multi, "L");
    auto mixed = curvedPanel(curvedDraft);
    check(mixed.insertConstruction(accessory, &error), error);
    mixed.production().sizes = multi.production().sizes;
    const auto fixed = mixed.entities()[namedEdge(mixed, "pocket_side")];
    check(mixed.fitFormulaPieceToSeam(multiLink, &error, true), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto grade = gradedPattern(mixed, size);
        const auto& line = grade.entities()[namedEdge(grade, "pocket_side")];
        check(grade.inspectSeamLinks().checks.front().withinTolerance && line.shape == Shape::Line
              && line.a == fixed.a && line.b == fixed.b,
              "Fit the curved member of a mixed sewing chain, leaving its straight member fixed");
    }
    roundTripAndExport(mixed, "L");

    check(curvedInstance.fitFormulaPieceToSeam(fitting, &error), error);
    const auto verifyFit = [&](const PatternDocument& pattern) {
        for (const auto& size : {QString{}, QStringLiteral("L")}) {
            const auto graded = gradedPattern(pattern, size);
            const auto report = graded.inspectSeamLinks();
            const auto geometry = analyzePiece(graded, 1);
            check(report.checks.size() == 1 && report.checks.front().withinTolerance
                  && report.checks.front().error.isEmpty() && geometry.notchAnchors.size() == 2
                  && !geometry.allowanceFailed,
                  "Fit a user-defined curved pocket opening and recalculate its marks and allowance across sizes");
        }
    };
    verifyFit(curvedInstance);
    const auto originalLength = *curvedInstance.evaluateSizeFormula("L", "right.len", &error);
    auto subdivided = curvedDraft;
    subdivided.points.append(DraftPoint{"split", "width + 10", "height / 2"});
    subdivided.points.append(DraftPoint{"control_a", "width + 10", "height / 4"});
    subdivided.points.append(DraftPoint{"control_b", "width + 10", "3 * height / 4"});
    subdivided.edges[1] = {"curve_head", "B", "split", "control_a"};
    subdivided.edges.append(DraftEdge{"curve_tail", "split", "C", "control_b"});
    const auto curvedRevision = curvedPanel(subdivided);
    check(curvedInstance.updateLibraryConstruction(0, curvedRevision, &error, {},
          {{"right", {"curve_head", "curve_tail"}}}), error);
    verifyFit(curvedInstance);
    const auto gradeAfterSplit = gradedPattern(curvedInstance, "L");
    check(gradeAfterSplit.inspectSeamLinks().checks.front().firstMm > originalLength,
          "The dependency follows the changed chain geometry, including its added segment");
    roundTripAndExport(curvedInstance, "L");
    const auto tailName = curvedInstance.libraryInstances().front().edges.value("curve_tail");
    auto partialSeam = curvedInstance;
    partialSeam.pieces()[0].allowanceMm = 3;
    SeamLink partialLink;
    partialLink.first = {tailName};
    partialLink.second = {"pocket_bottom"};
    partialLink.reverseFirst = true;
    partialLink.notchPairs = 1;
    partialLink.toleranceMm = 100;
    auto partialTailIndex = namedEdge(partialSeam, tailName);
    auto partialTail = partialSeam.entities()[partialTailIndex];
    partialTail.seamSymbols = {{PieceSymbol::Cross, 0.8}};
    partialTail.seamNotches = {0.75};
    partialTail.seamAllowanceMm = 5;
    partialSeam.replace(partialTailIndex, partialTail);
    check(partialSeam.addSeamLink(partialLink, &error), error);
    check(partialSeam.updateLibraryConstruction(0, curvedSource, &error, {}, {},
          {{"right", {"curve_head", "curve_tail"}}}), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto grade = gradedPattern(partialSeam, size, nullptr, GradeEdgeNames::Preserve);
        const auto partial = grade.inspectSeamLinks();
        const auto rightIndex = namedEdge(grade, "right");
        const auto& right = grade.entities()[rightIndex];
        const auto profile = right.allowanceProfiles.value(QString{});
        check(profile.size() == 2 && near(profile.back().first, 0.5) && profile.back().second == 5
              && !analyzePiece(grade, 0).allowanceFailed,
              "Preserve different allowance widths on the merged quadratic edge in each size");
        check(partial.checks.size() == 2 && partial.checks.back().error.isEmpty()
              && near(partial.checks.back().firstMm, *seamLength(right) / 2)
              && std::ranges::any_of(partial.notches.value(rightIndex), [](double value) { return near(value, 0.75); })
              && right.seamSymbols.size() == 1 && near(right.seamSymbols.front().fraction, 0.9)
              && right.seamNotches.size() == 1 && near(right.seamNotches.front(), 0.875),
              "Preserve a reversed partial seam, its matched notch and manufacturing marks after deleting split landmarks");
    }
    roundTripAndExport(partialSeam, "L");

    auto withPartial = curvedInstance.parametricDraft();
    withPartial.parameters.append({"tail_share", tailName + ".len"});
    check(curvedInstance.setParametricDraft(std::move(withPartial), &error), error);
    check(curvedInstance.updateLibraryConstruction(0, curvedSource, &error, {}, {},
          {{"right", {"curve_head", "curve_tail"}}}), error);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto partLength = curvedInstance.evaluateSizeFormula(size, "tail_share", &error);
        const auto wholeLength = curvedInstance.evaluateSizeFormula(size, "right.len", &error);
        check(partLength && wholeLength && near(*partLength, *wholeLength / 2),
              "A downstream formula follows one half of a merged curve in every size");
    }
    check(curvedInstance.entities()[namedEdge(curvedInstance, "right")].shape == Shape::Curve
          && analyzePiece(gradedPattern(curvedInstance, "L"), 0).error == ContourError::None,
          "Replay a tangent-continuous quadratic split and merge across sizes");
    verifyFit(curvedInstance);
    auto editedDraft = curvedInstance.parametricDraft();
    const auto rawControl = std::ranges::find(editedDraft.points, QStringLiteral("PocketControl"), &DraftPoint::name);
    check(rawControl != editedDraft.points.end(), "Keep the original design formulas editable");
    rawControl->y = "23";
    check(curvedInstance.setParametricDraft(std::move(editedDraft), &error), error);
    verifyFit(curvedInstance);
    roundTripAndExport(curvedInstance, "L");
    check(splitInstance.updateLibraryConstruction(0, sewingRevision, &error, {}, {},
          {{"right", {"right_head", "right_tail"}}}), error);
    const auto& merged = splitInstance.entities()[namedEdge(splitInstance, "right")];
    check(splitInstance.seamLinks().front() == seam && merged.seamAllowanceMm == 4
          && merged.seamNotches.size() == 2 && near(merged.seamNotches[0], 0.25) && near(merged.seamNotches[1], 0.75)
          && merged.seamSymbols.size() == 1 && near(merged.seamSymbols.front().fraction, 0.75)
          && !splitInstance.libraryInstances().front().edges.values().contains(tailId),
          "Merge the chain without changing the seam, surviving ID or manufacturing positions");
    roundTripAndExport(splitInstance, "M");
    sewingRevision.production().rules.front().offset = {-3, 0};
    check(!sewingInstance.updateLibraryConstruction(0, sewingRevision, &error)
          && sewingInstance.production().rules.front().offset == QPointF(-2, 0),
          "Reject a source revision with changed manual rules");
    auto seamDraft = revisionDraft;
    seamDraft.edges[1].name = "side_seam";
    auto renamedSeam = formulaPanel(seamDraft, {});
    auto seamWithAlias = seam;
    seamWithAlias.first = {"side_seam"};
    check(renamedSeam.addSeamLink(seamWithAlias, &error), error);
    renamedSeam.production() = sewingSource.production();
    check(sewingInstance.updateLibraryConstruction(0, renamedSeam, &error)
          && sewingInstance.seamLinks().front() == seam
          && sewingInstance.libraryInstances().front().edges.value("side_seam") == "right"
          && sewingInstance.production().rules.front().offset == QPointF(-2, 0),
          "Keep the receiving seam reference and manual grade rule on replacing its source edge name");

    auto conflicted = reopened;
    check(conflicted.moveDraftPoint("B", {1, 0}, &error), error);
    const auto local = conflicted.parametricDraft();
    check(!conflicted.updateLibraryConstruction(0, source, &error) && conflicted.parametricDraft() == local,
          "Reject a conflicting local formula edit atomically");

    PatternDocument downstream;
    check(downstream.insertConstruction(project, &error, {}, "instance.sofit"), error);
    const auto downstreamPath = directory.filePath("downstream.sofit");
    const auto panelPath = directory.filePath("panel.sofit");
    check(downstream.save(downstreamPath, &error), error);
    check(downstream.load(downstreamPath, &error), error);
    const auto unchangedDraft = downstream.parametricDraft();
    check(!downstream.refreshLibraryDependencies(downstreamPath, &error)
          && error.contains("panel.sofit") && downstream.parametricDraft() == unchangedDraft,
          "A missing transitive source leaves the downstream project intact");
    check(revision.save(panelPath, &error), error);
    check(downstream.refreshLibraryDependencies(downstreamPath, &error), error);
    check(near(analyzePiece(downstream, 0).bounds.height(), 90)
          && near(analyzePiece(downstream, 1).bounds.height(), 90),
          "Refresh a leaf revision through an intermediate project in dependency order");
    PatternDocument intermediateOnDisk;
    check(intermediateOnDisk.load(path, &error), error);
    check(intermediateOnDisk.libraryInstances().front().revision == oldRevision,
          "Refreshing a downstream project does not rewrite source files");

    QDir libraryRoot(directory.path());
    check(libraryRoot.mkpath("library/leaf") && libraryRoot.mkpath("assembly")
          && libraryRoot.mkpath("deliverables/current") && libraryRoot.mkpath("archive"),
          "Create separate directories for the leaf, assembly and project");
    const auto leafPath = libraryRoot.filePath("library/leaf/source.sofit");
    const auto assemblyPath = libraryRoot.filePath("assembly/assembly.sofit");
    const auto outputPath = libraryRoot.filePath("deliverables/current/pattern.sofit");
    const auto archivedPath = libraryRoot.filePath("archive/pattern.sofit");
    check(source.save(leafPath, &error), error);
    PatternDocument assembly, linkedProject, reloaded;
    check(assembly.insertConstruction(source, &error, {}, "source.sofit", leafPath), error);
    check(assembly.save(assemblyPath, &error), error);
    check(linkedProject.insertConstruction(assembly, &error, {}, "assembly.sofit", assemblyPath), error);
    check(linkedProject.save(outputPath, &error), error);
    check(reloaded.load(outputPath, &error), error);
    check(reloaded.save(archivedPath, &error), error);
    check(reloaded.load(archivedPath, &error), error);
    check(reloaded.libraryInstances().front().sourcePath == assemblyPath,
          "Resolve the same source after saving the project at a new path");
#ifdef Q_OS_UNIX
    const auto linkPath = libraryRoot.filePath("link.sofit");
    check(QFile::link(archivedPath, linkPath) && reloaded.save(linkPath, &error)
          && reloaded.load(archivedPath, &error) && reloaded.libraryInstances().front().sourcePath == assemblyPath,
          "Resolve the relative source from the target of a project symlink");
#endif
    check(revision.save(leafPath, &error), error);
    check(reloaded.refreshLibraryDependencies(archivedPath, &error), error);
    check(near(analyzePiece(reloaded, 0).bounds.height(), 75),
          "Refresh a nested chain spanning three directories");

    auto cycle = source;
    check(cycle.insertConstruction(project, &error, {}, "instance.sofit"), error);
    check(cycle.save(panelPath, &error), error);
    const auto refreshedDraft = downstream.parametricDraft();
    const auto refreshedInstances = downstream.libraryInstances();
    check(!downstream.refreshLibraryDependencies(downstreamPath, &error)
          && error.contains("Cyclic library dependencies") && error.contains("panel.sofit")
          && downstream.parametricDraft() == refreshedDraft && downstream.libraryInstances() == refreshedInstances,
          "Report file cycles before committing any changes to the downstream project");
}

void checkLinkedSleeve() {
    const BodiceMeasurements measurements{920, 740, 420, 210, 68, 75, 22, 116, 38, 60, 40,
                                           115, 300, 50, 220, 285, 87};
    QString error;
    auto document = draftBodiceAndSleeve(measurements, &error);
    check(document.has_value(), error);
    document->production().sizes.append({"L", {{"bust", 970}, {"armhole_depth", 225}}});
    const auto front = namedEdge(*document, "front_armhole");
    const auto back = namedEdge(*document, "back_armhole");
    const auto pieces = document->pieces().size();
    const auto oldLinks = document->seamLinks().size();
    check(!addLinkedSleeve(*document, {front}, {back}, {600, 590, 240, 5, 8, 1}, false, true, &error)
          && document->pieces().size() == pieces && document->seamLinks().size() == oldLinks,
          "Reject an impossible cap height without changing the pattern");
    check(addLinkedSleeve(*document, {front}, {back}, {600, 110, 240, 5, 8, 1}, false, true, &error), error);
    check(document->pieces().size() == pieces + 1 && document->seamLinks().size() == oldLinks + 2,
          "Create a single sleeve and two independent armhole links");
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto grade = gradedPattern(*document, size);
        const auto report = grade.inspectSeamLinks();
        const auto& frontFit = report.checks[oldLinks];
        const auto& backFit = report.checks[oldLinks + 1];
        check(frontFit.withinTolerance && near(frontFit.secondMm - frontFit.firstMm, 5)
              && backFit.withinTolerance && near(backFit.secondMm - backFit.firstMm, 8),
              "Keep independent front and back ease when grading arbitrary source armholes");
        const auto geometry = analyzePiece(grade, pieces);
        check(geometry.error == ContourError::None && !geometry.allowanceFailed && geometry.notchAnchors.size() == 2,
              "Create a valid cutting contour and both cap notches");
    }
    roundTripAndExport(*document, "L");

    auto panels = draftBodiceAndSleeve(measurements, &error);
    check(panels.has_value(), error);
    panels->production().sizes = document->production().sizes;
    check(addLinkedSleeve(*panels, {namedEdge(*panels, "front_armhole")}, {namedEdge(*panels, "back_armhole")},
                          {600, 110, 240, 5, 8, 1, true}, false, true, &error), error);
    check(panels->pieces().size() == pieces + 2 && panels->seamLinks().size() == oldLinks + 4,
          "Build two sleeve panels linked to both armholes and to each other at two seams");
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto graded = gradedPattern(*panels, size, nullptr, GradeEdgeNames::Preserve);
        const auto checks = graded.inspectSeamLinks().checks.sliced(oldLinks);
        check(std::ranges::all_of(checks, &SeamLinkCheck::withinTolerance)
              && near(checks[0].secondMm - checks[0].firstMm, 5) && near(checks[1].secondMm - checks[1].firstMm, 8)
              && near(checks[2].firstMm, checks[2].secondMm) && near(checks[3].firstMm, checks[3].secondMm),
              "Keep both cap ease values and the two panel sewing lengths in every size");
        for (auto piece = pieces; piece < graded.pieces().size(); ++piece) {
            const auto geometry = analyzePiece(graded, piece);
            check(geometry.error == ContourError::None && !geometry.allowanceFailed && geometry.notchAnchors.size() == 3,
                  "Each sleeve panel has a valid cutting outline and three matching marks");
        }
        const auto& frontHem = graded.entities()[namedEdge(graded, "linked_sleeve_1_front_hem_edge")];
        const auto& backHem = graded.entities()[namedEdge(graded, "linked_sleeve_1_back_hem_edge")];
        check(near(*seamLength(frontHem) + *seamLength(backHem), 240), "Keep the requested finished hem circumference");
    }
    roundTripAndExport(*panels, "L");

    PatternDocument imported;
    const auto armhole = [&](double x, double depth) {
        const auto piece = imported.pieces().size();
        imported.pieces().append({"Imported bodice", 5});
        const auto start = imported.entities().size();
        const QPointF a(x, 0), b(x + 35, depth / 2), c(x + 85, depth), d(x, depth);
        imported.insert(start, {Shape::Curve, a, b, {x + 40, 0}, piece});
        imported.insert(start + 1, {Shape::Line, b, c, {}, piece});
        imported.insert(start + 2, {Shape::Line, c, d, {}, piece});
        imported.insert(start + 3, {Shape::Line, d, a, {}, piece});
        return QVector<qsizetype>{start, start + 1};
    };
    const auto importedFront = armhole(0, 160);
    const auto importedBack = armhole(200, 185);
    imported.production().sizes.append({"Manual"});
    imported.production().rules.append({"Manual", 0, {35, 80}, {10, 14}});
    check(addLinkedSleeve(imported, importedFront, importedBack, {500, 85, 170, 4, 6, 1, true},
                          false, false, &error), error);
    const auto importedChecks = imported.inspectSeamLinks().checks;
    check(importedChecks.size() == 4 && std::ranges::all_of(importedChecks, &SeamLinkCheck::withinTolerance),
          "Draft matched sleeve panels from nonparametric quadratic and straight armhole sections");
    const auto manualChecks = gradedPattern(imported, "Manual").inspectSeamLinks().checks;
    check(manualChecks.size() == 4 && std::ranges::all_of(manualChecks, &SeamLinkCheck::withinTolerance)
          && !near(importedChecks.front().firstMm, manualChecks.front().firstMm),
          "Fit the cap after applying actual point grading on a multi-edge armhole");
    roundTripAndExport(imported, "Manual");
}

void checkLinkedNeckStand() {
    const ParametricDraft draft{
        {{"width", 100}}, {},
        {{"A", "0", "0"}, {"B", "width", "0"},
         {"C", "width", "80"}, {"D", "0", "80"}, {"K", "width / 2", "30"}},
        {{"neck", "A", "B", "K"}, {"right", "B", "C", {}},
         {"hem", "C", "D", {}}, {"left", "D", "A", {}}}
    };
    auto pattern = formulaPanel(draft, {"neck"});
    const auto index = namedEdge(pattern, "neck");
    auto edge = pattern.entities()[index];
    edge.piece = 0;
    edge.layer = Layer::Main;
    pattern.replace(index, edge);
    pattern.production().sizes.append({"L", {{"width", 140}}});
    QString error;
    const auto source = pattern;
    for (const auto rise : {0., 10.}) {
        pattern = source;
        check(addLinkedNeckStand(pattern, {index}, 28, 1, &error, rise), error);
        for (const auto& size : {QString{}, QStringLiteral("L")}) {
            const auto graded = gradedPattern(pattern, size, nullptr, GradeEdgeNames::Preserve);
            const auto report = graded.inspectSeamLinks();
            const auto& seam = report.checks.front();
            const auto& stand = graded.entities()[namedEdge(graded, pattern.seamLinks().front().second.front())];
            check(seam.withinTolerance && near(seam.firstMm, seam.secondMm)
                  && report.notches.size() == 2 && graded.pieces().size() == 2
                  && stand.shape == (rise > 0 ? Shape::Curve : Shape::Line),
                  "Match the curved neckline and straight or shaped stand in every size");
        }
        roundTripAndExport(pattern, "L");
    }
    auto assembled = source;
    check(assembled.deriveParametricPiece(0, "Second neckline piece", &error), error);
    const auto second = std::ranges::find_if(assembled.entities(), [](const auto& entity) {
        return entity.piece == 1 && entity.shape == Shape::Curve && entity.layer == Layer::Main;
    });
    check(second != assembled.entities().end(), "Find the formula neckline on the second piece");
    const QVector<qsizetype> neckline{index, second - assembled.entities().begin()};
    auto combinedDraft = assembled.parametricDraft();
    const auto secondDefinition = std::ranges::find(combinedDraft.edges, second->draftName, &DraftEdge::name);
    check(secondDefinition != combinedDraft.edges.end(), "Find the second neckline definition");
    combinedDraft.points.append({"AsymmetricNeckControl", "width / 3", "width - 90"});
    secondDefinition->control = "AsymmetricNeckControl";
    check(assembled.setParametricDraft(std::move(combinedDraft), &error), error);
    for (const auto rise : {0., 16.}) {
        auto withStand = assembled;
        check(addLinkedNeckStand(withStand, neckline, 28, 1, &error, rise), error);
        for (const auto& size : {QString{}, QStringLiteral("L")}) {
            const auto graded = gradedPattern(withStand, size, nullptr, GradeEdgeNames::Preserve);
            const auto report = graded.inspectSeamLinks();
            check(report.checks.size() == 2 && report.notches.size() == 4 && graded.pieces().size() == 3
                  && std::ranges::all_of(report.checks, &SeamLinkCheck::withinTolerance),
                  "Build one stand with separate grade-aware seam sections for unequal neckline lengths");
            const auto& first = graded.entities()[namedEdge(graded, withStand.seamLinks()[0].second.front())];
            const auto& next = graded.entities()[namedEdge(graded, withStand.seamLinks()[1].second.front())];
            check(first.b == next.a, "The sewn sections share the same join");
            if (rise > 0) {
                const auto outgoing = first.b - first.control;
                const auto incoming = next.control - next.a;
                check(first.shape == Shape::Curve && next.shape == Shape::Curve
                      && near(outgoing.x() * incoming.y(), outgoing.y() * incoming.x()),
                      "The shaped stand has a continuous tangent at the grade-aware join");
            }
        }
        roundTripAndExport(withStand, "L");
    }
}

void checkPleatExtensions() {
    const ParametricDraft draft{
        {{"width", 100}, {"slope", 0.2}}, {},
        {{"A", "0", "0"}, {"B", "width", "width * slope"}, {"C", "width", "B.y + 100"},
         {"D", "0", "100"}, {"E", "width / 2", "B.y / 2"}, {"F", "E.x", "E.y + 100"}},
        {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
         {"left", "D", "A", {}}, {"fold", "E", "F", {}}}
    };
    auto pattern = formulaPanel(draft, {"fold"});
    pattern.production().sizes.append({"L", {{"width", 140}}});
    QString error;
    check(pattern.appendContour(0, ContourOperation::PleatWithTabs, {namedEdge(pattern, "fold")}, 0, &error, "width / 5"), error);
    for (const auto& [size, width] : {std::pair{QString{}, 100.}, {QStringLiteral("L"), 140.}}) {
        const auto grade = gradedPattern(pattern, size);
        const auto geometry = analyzePiece(grade, 0);
        check(geometry.error == ContourError::None && !geometry.allowanceFailed && geometry.contour.size() == 10,
              "Insert two fold extensions on the cutting contour");
        QVector<const Entity*> creases;
        for (const auto& edge : grade.entities()) {
            if (edge.piece == 0 && edge.layer == Layer::Construction && edge.shape == Shape::Line)
                creases.append(&edge);
        }
        check(creases.size() == 3 && near(std::abs(creases[2]->a.x() - creases[0]->a.x()), width / 10)
              && near(std::abs(creases[2]->a.y() - creases[0]->a.y()), width / 50)
              && geometry.contour.contains(creases[2]->a) && geometry.contour.contains(creases[2]->b),
              "Reflect the inserted strip profile at the centre fold in each size");
    }
    roundTripAndExport(pattern, "L");

    auto sleeveSource = pattern;
    check(sleeveSource.insertConstruction(pattern, &error), error);
    const auto gradedSource = gradedPattern(sleeveSource, "L", nullptr, GradeEdgeNames::Preserve);
    const auto chooseOutput = [&](qsizetype piece) {
        for (qsizetype i = 0; i < sleeveSource.entities().size(); ++i) {
            const auto& edge = sleeveSource.entities()[i];
            if (edge.piece != piece || edge.layer != Layer::Main || !edge.draftName.startsWith(u'@'))
                continue;
            const auto gradeIndex = namedEdge(gradedSource, edge.draftName);
            const auto baseLength = seamLength(edge);
            const auto gradeLength = seamLength(gradedSource.entities()[gradeIndex]);
            if (baseLength && gradeLength && *baseLength > 40 && std::abs(*baseLength - *gradeLength) > 1)
                return i;
        }
        return qsizetype{-1};
    };
    const auto frontOutput = chooseOutput(0);
    const auto backOutput = chooseOutput(1);
    check(frontOutput >= 0 && backOutput >= 0, "Find graded edges generated by both pleat procedures");
    check(addLinkedSleeve(sleeveSource, {frontOutput}, {backOutput}, {350, 25, 100, 3, 5, 1, true},
                          false, false, &error), error);
    const auto fittedOutput = gradedPattern(sleeveSource, "L").inspectSeamLinks();
    check(fittedOutput.checks.size() == 4 && std::ranges::all_of(fittedOutput.checks, &SeamLinkCheck::withinTolerance),
          "Fit both cap panels to replayed procedural output before grading and export");
    roundTripAndExport(sleeveSource, "L");

    auto bowed = draft;
    bowed.points.append({"Cap", "width / 2", "-20"});
    bowed.points[4].y = "B.y / 4 - 10";
    bowed.points[5].y = "B.y / 2 + 100";
    bowed.edges[0].control = "Cap";
    auto curved = formulaPanel(bowed, {"fold"});
    const auto top = namedEdge(curved, "top");
    auto curvedTop = curved.entities()[top];
    curvedTop.piece = 0;
    curved.replace(top, curvedTop);
    curved.production().sizes.append({"L", {{"width", 140}}});
    check(curved.appendContour(0, ContourOperation::PleatWithTabs, {namedEdge(curved, "fold")}, 0, &error,
                               "width / 5"), error);
    for (const auto& [size, width] : {std::pair{QString{}, 100.}, {QStringLiteral("L"), 140.}}) {
        const auto grade = gradedPattern(curved, size);
        const auto geometry = analyzePiece(grade, 0);
        const auto main = std::ranges::count(grade.entities(), Layer::Main, &Entity::layer);
        const auto curvedEdges = std::ranges::count(grade.entities(), Shape::Curve, &Entity::shape);
        const auto& middleFold = grade.entities().last();
        const auto topFold = middleFold.a.y() < middleFold.b.y() ? middleFold.a : middleFold.b;
        const auto source = QPointF(width / 2, width * 0.05 - 10);
        const auto tangentHeight = source.y() - 0.2 * (topFold.x() - source.x());
        check(near(topFold.y() - tangentHeight, (width * 0.2 + 40) / 100),
              "Reflect the local quadratic curvature into the tab crest");
        check(geometry.error == ContourError::None && !geometry.allowanceFailed && main == 10 && curvedEdges == 4
              && middleFold.layer == Layer::Construction && geometry.contour.contains(middleFold.a)
              && geometry.contour.contains(middleFold.b),
              "Keep the quadratic seam sections and reflected quadratic tab on the exact graded outline");
    }
    roundTripAndExport(curved, "L");
}

void checkTransportedPleatsAndDerivedContour() {
    const ParametricDraft draft{
        {{"width", 100}, {"height", 80}}, {},
        {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "height"}, {"D", "0", "height"},
         {"E", "width / 4", "height"}, {"F", "width / 4", "0"},
         {"G", "3 * width / 4", "0"}, {"H", "3 * width / 4", "height"},
         {"Control", "3 * width / 4 + 5", "height / 2"}},
        {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
         {"left", "D", "A", {}}, {"first", "E", "F", {}}, {"second", "G", "H", "Control"}}
    };
    auto source = formulaPanel(draft, {"first", "second"});
    source.production().sizes.append({"L", {{"width", 120}, {"height", 90}}});
    auto derived = source;
    QString error;
    auto curve = derived.entities()[namedEdge(derived, "second")];
    curve.piece = 0;
    derived.replace(namedEdge(derived, "second"), curve);
    auto point = derived.entities()[namedEdge(derived, "Control")];
    point.piece = 0;
    derived.replace(namedEdge(derived, "Control"), point);
    check(derived.deriveParametricPiece(0, "Cut panel", &error, true), error);
    check(derived.moveDraftPoint("B", {0, -5}, &error), error);
    for (const auto& name : {QString{}, QString("L")}) {
        const auto graded = gradedPattern(derived, name, nullptr, GradeEdgeNames::Preserve);
        check(analyzePiece(graded, 0).contour == analyzePiece(graded, 1).contour,
              "Source and derived contours share formula updates across sizes");
        for (const auto& objectName : {QStringLiteral("second"), QStringLiteral("Control")}) {
            const auto& original = graded.entities()[namedEdge(graded, objectName)];
            check(std::ranges::any_of(graded.entities(), [&](const Entity& alias) {
                return alias.piece == 1 && alias.layer == Layer::Construction
                    && alias.shape == original.shape && alias.a == original.a
                    && alias.b == original.b && alias.control == original.control;
            }), "Derived construction objects share their source geometry across sizes");
        }
    }
    derived.pieces()[1].allowanceMm = 10;
    derived.pieces()[1].bevelAllowanceCorners = true;
    const auto derivedEdge = std::ranges::find_if(derived.entities(), [](const Entity& entity) {
        return entity.piece == 1 && entity.layer == Layer::Main;
    });
    check(derivedEdge != derived.entities().end(), "Find an inherited production edge");
    const auto edgeIndex = derivedEdge - derived.entities().begin();
    auto edge = *derivedEdge;
    edge.seamNotches = {0.5};
    derived.replace(edgeIndex, edge);
    for (const auto& name : {QString{}, QString("L")}) {
        const auto graded = gradedPattern(derived, name);
        const auto geometry = analyzePiece(graded, 1);
        check(!geometry.allowanceFailed && geometry.allowance.size() == 8
              && geometry.notchAnchors.size() == 1
              && buildPieceMarkings(derived.pieces()[1], geometry, true).notches.elementCount() == 2,
              "Bevel four outer corners and project an anchored notch onto the cut outline");
    }
    edge.bevelAtEnd = false;
    edge.seamSymbols = {{PieceSymbol::Cross, 0.45, 4, 8, false}, {PieceSymbol::Circle, 0.65, 2, 4, true}};
    derived.replace(edgeIndex, edge);
    for (const auto& name : {QString{}, QString("L")}) {
        const auto graded = gradedPattern(derived, name);
        const auto geometry = analyzePiece(graded, 1);
        check(!geometry.allowanceFailed && geometry.allowance.size() == 7 && geometry.notchAnchors.size() == 1,
              "Miter one named endpoint while beveling the other corners in every size");
        const auto marks = buildPieceMarkings(derived.pieces()[1], geometry, true);
        const auto fabric = fabricPiece(graded, {1, {}, {}}, true);
        check(!marks.invalidAnchoredSymbols && marks.anchoredSymbols.size() == 2 && fabric.symbols.size() == 2,
              "Resolve symbols on the seam and the cut contour in each size and marker");
    }
    roundTripAndExport(derived, "L");

    // An assigned second guide has to survive the first cut without becoming a
    // hidden duplicate; the older fold marks also have to survive the next cut.
    auto assigned = source.entities()[namedEdge(source, "second")];
    assigned.piece = 0;
    source.replace(namedEdge(source, "second"), assigned);
    auto replay = source;
    check(replay.insertConstruction(source, &error), error);
    check(replay.appendDrapeFormulas(0, {"first", "second"}, {"12", "width/8"},
          {ContourOperation::Pleat, ContourOperation::Gather}, &error), error);
    const auto firstCopy = namedEdge(replay, "first_2");
    const auto secondCopy = namedEdge(replay, "second_2");
    check(firstCopy >= 0 && secondCopy >= 0
          && replay.repeatContourStep(0, 1, {firstCopy, secondCopy}, &error)
          && replay.modelingHistory().last().followingGuides == QVector<QString>{QStringLiteral("second_2")}
          && analyzePiece(gradedPattern(replay, "L"), 1).error == ContourError::None,
          "Repeat a pleat and transport the replacement guide on the destination piece: " + error);
    roundTripAndExport(replay, "L");

    auto distributed = source;
    auto weightedDraft = distributed.parametricDraft();
    weightedDraft.measurements.append(Measurement{"x_global_ratio", 0.2});
    weightedDraft.parameters.append(DraftParameter{"x_front_ratio", "x_global_ratio"});
    weightedDraft.parameters.append(DraftParameter{"z_spread", "width*x_front_ratio"});
    distributed.production().sizes[0].measurements.insert("x_global_ratio", 0.25);
    check(distributed.setParametricDraft(weightedDraft, &error)
          && distributed.appendDistributedDrape(0, {"first", "second"}, "z_spread", {1, 3},
              {ContourOperation::Pleat, ContourOperation::Gather}, &error), error);
    for (const auto& [name, expected] : {std::pair{QString{}, 20.}, {QStringLiteral("L"), 30.}}) {
        const auto total = distributed.evaluateSizeFormula(name, "z_spread", &error);
        const auto& history = distributed.modelingHistory();
        const auto first = distributed.evaluateSizeFormula(name, history[0].spreadFormula, &error);
        const auto second = distributed.evaluateSizeFormula(name, history[1].spreadFormula, &error);
        check(total && first && second && near(*total, expected)
              && near(*first, expected / 4) && near(*second, 3 * expected / 4)
              && analyzePiece(gradedPattern(distributed, name), 0).error == ContourError::None,
              "Grade the measured input, shared alias and dependent width across both slash directions");
    }
    roundTripAndExport(distributed, "L");
    check(!distributed.appendDistributedDrape(0, {"first", "second"}, "z_spread", {0, 3},
              {ContourOperation::Pleat, ContourOperation::Gather}, &error)
          && distributed.modelingHistory().size() == 2, "Reject invalid distribution without altering the result");

    auto pattern = source;
    check(pattern.appendDrapeFormulas(0, {"first", "second"}, {"12", "width * 0.15"},
        {ContourOperation::Pleat, ContourOperation::Pleat}, &error), error);
    for (const auto& [size, width] : {std::pair{QString{}, 127.}, {QString("L"), 150.}}) {
        const auto graded = gradedPattern(pattern, size);
        const auto contour = analyzePiece(graded, 0);
        check(contour.error == ContourError::None && near(contour.bounds.width(), width),
              "Apply both formula widths after transporting the curved guide");
        const auto marks = std::ranges::count_if(graded.entities(), [](const Entity& entity) {
            return entity.piece == 0 && entity.layer == Layer::Construction;
        });
        check(marks == 6, "Retain both sets of pleat marks");
        const auto mark = std::ranges::find_if(graded.entities(), [](const Entity& entity) {
            return entity.piece == 0 && entity.layer == Layer::Construction && entity.shape == Shape::Curve;
        });
        check(mark != graded.entities().end() && near(mark->control.x() - mark->a.x(), 5),
              "Translate the quadratic control with the guide");
    }
    QTemporaryDir directory;
    PatternDocument reopened;
    const auto file = directory.filePath("transported-pleats.sofit");
    check(pattern.save(file, &error) && reopened.load(file, &error)
          && reopened.modelingHistory() == pattern.modelingHistory(), error);
    check(source.applyModelingSequence(reopened, &error), error);
    check(near(analyzePiece(source, 0).bounds.width(), 127), "Replay the transported series from the library");
    roundTripAndExport(reopened, "L");

    PatternDocument destination;
    ParametricDraft inputs;
    inputs.measurements = {{"panel_width", 140}};
    check(destination.setParametricDraft(inputs, &error), error);
    check(!destination.insertConstruction(reopened, &error, {{"width", "unknown"}})
          && destination.pieces().isEmpty(), "Reject an unknown library measurement atomically");
    check(destination.insertConstruction(reopened, &error, {{"width", "panel_width"}}), error);
    check(near(analyzePiece(destination, 0).bounds.width(), 173),
          "Rebind an input used by both the contour and a replayed pleat formula");
}

void checkDrapeSequence() {
    const ParametricDraft draft{
        {{"width", 100}, {"height", 80}}, {},
        {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "height"}, {"D", "0", "height"},
         {"E", "width / 4", "-6"}, {"F", "width / 4", "height"},
         {"G", "3 * width / 4", "-6"}, {"H", "3 * width / 4", "height"},
         {"Control", "width / 2", "-16"}, {"Join", "3 * width / 4", "height / 2"},
         {"Bend", "3 * width / 4 + 9", "height / 4"}},
        {{"top", "A", "B", "Control"}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
         {"left", "D", "A", {}}, {"first", "E", "F", {}},
         {"second", "G", "Join", "Bend"}, {"third", "H", "Join", {}}}
    };
    auto pattern = formulaPanel(draft, {"first", "second", "third"});
    const auto topIndex = namedEdge(pattern, "top");
    auto top = pattern.entities()[topIndex];
    top.piece = 0;
    pattern.replace(topIndex, top);
    pattern.production().sizes.append({"L", {{"width", 120}, {"height", 100}}});
    const auto sourceCount = pattern.entities().size();
    QString error;
    check(!pattern.appendDrape(0, {"first", "first"}, {12, 18}, ContourOperation::Pleat, &error)
          && pattern.entities().size() == sourceCount && pattern.modelingHistory().isEmpty(),
          "Reject a consumed guide atomically after the first slash");
    check(pattern.appendContour(0, ContourOperation::Spread, {namedEdge(pattern, "first")}, 12, &error), error);
    const QVector<qsizetype> chain{namedEdge(pattern, "second"), namedEdge(pattern, "third")};
    check(!pattern.appendContour(0, ContourOperation::Pleat, chain, 0, &error, "110 - width")
          && error.contains("L") && pattern.modelingHistory().size() == 1,
          "Reject a width formula that becomes negative in another size");
    check(pattern.appendContour(0, ContourOperation::Pleat, chain, 0, &error, "width * 0.15"), error);
    check(near(analyzePiece(pattern, 0).bounds.width(), 127), "Evaluate the base measurement for the pleat");
    const auto graded = gradedPattern(pattern, "L");
    const auto geometry = analyzePiece(graded, 0);
    check(pattern.modelingHistory().size() == 2 && geometry.error == ContourError::None
          && near(geometry.bounds.width(), 150), "Replay both slash widths for a graded piece");
    check(std::ranges::count_if(graded.entities(), [](const Entity& entity) {
        return entity.shape == Shape::Curve && entity.piece == 0 && entity.layer == Layer::Construction;
    }) == 3, "Keep the final quadratic pleat marks in the graded piece");
    check(std::ranges::count_if(graded.entities(), [](const Entity& entity) {
        return entity.shape == Shape::Line && entity.piece == 0 && entity.layer == Layer::Construction;
    }) == 3, "Keep each straight segment of the compound pleat marks");
    check(std::ranges::count_if(graded.entities(), [](const Entity& entity) {
        return entity.shape == Shape::Curve && entity.layer == Layer::Main;
    }) == 3,
          "Keep the three exact quadratic segments after two slashes");
    const auto fold = std::ranges::find_if(graded.entities(), [](const Entity& entity) {
        return entity.shape == Shape::Curve && entity.layer == Layer::Construction;
    });
    check(fold != graded.entities().end() && near(fold->control.x() - fold->a.x(), 9),
          "Keep the exact quadratic control offset in the pleat");
    check(!pattern.moveDraftPoint("Bend", {500, 0}, &error),
          "Reject a curved guide that crosses the piece boundary");
    Entity drill{Shape::Point, {50, 40}, {50, 40}, {}, 0, Layer::Construction};
    drill.dxfLayer = drillLayer;
    pattern.insert(pattern.entities().size(), drill);
    check(!fabricPiece(gradedPattern(pattern, "L"), {0, "L", {}}, true).drillPoints.isEmpty(),
          "Keep the drill when replaying curved modeling history");
    roundTripAndExport(pattern, "L");
    QTemporaryDir saved;
    const auto path = saved.filePath("formula-drape.sofit");
    PatternDocument reopened;
    check(pattern.save(path, &error) && reopened.load(path, &error)
          && reopened.modelingHistory() == pattern.modelingHistory()
          && near(analyzePiece(gradedPattern(reopened, "L"), 0).bounds.width(), 150),
          "Keep the formula and its graded result on reopen: " + error);
}

void checkCurvedReliefAndHandles() {
    ParametricDraft draft;
    draft.measurements = {{"width", 100}, {"height", 80}, {"cut_y", 30}, {"bend", 16}};
    draft.points = {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width", "height"},
                    {"D", "0", "height"}, {"E", "0", "cut_y"}, {"F", "width", "cut_y"},
                    {"Control", "width / 2", "cut_y + bend"}};
    draft.edges = {{"top", "A", "B", {}}, {"right", "B", "C", {}}, {"bottom", "C", "D", {}},
                   {"left", "D", "A", {}}, {"cut", "E", "F", "Control"}};
    auto pattern = formulaPanel(draft, {"cut"});
    pattern.pieces()[0].allowanceMm = 2;
    pattern.production().sizes.append({"L", {{"width", 140}, {"height", 100}, {"cut_y", 40}}});
    QString error;
    check(pattern.appendContour(0, ContourOperation::Relief, {namedEdge(pattern, "cut")}, 0, &error), error);
    check(pattern.addSeamLink({{"@1:seam-A"}, {"@1:seam-B"}, false, true, 0, 0.1, 2}, &error), error);
    for (int i = 0; i < 100; ++i)
        check(pattern.moveDraftPoint("Control", {0.1, -0.05}, &error), error);
    const auto moved = pattern.parametricDraft();
    check(!pattern.moveDraftPoint("Control", {0, -300}, &error) && pattern.parametricDraft() == moved,
          "Reject a curve that would leave the panel and keep the active formulas");
    for (const auto& size : {QString{}, QString("L")}) {
        auto grade = gradedPattern(pattern, size);
        const auto& a = grade.entities()[namedEdge(grade, "@1:seam-A")];
        const auto& b = grade.entities()[namedEdge(grade, "@1:seam-B")];
        check(a.shape == Shape::Curve && b.shape == Shape::Curve && a.a == b.b && a.b == b.a
              && a.control == b.control && near(a.control.x(), size.isEmpty() ? 60 : 80)
              && near(a.control.y(), size.isEmpty() ? 41 : 51)
              && grade.inspectSeamLinks().checks.first().withinTolerance,
              "Replay moved quadratic sewing edges and paired seam marks for each size");
    }
    roundTripAndExport(pattern, "L");
}

void checkCurvedSourceAndLibraryInsertion() {
    ParametricDraft draft;
    draft.measurements = {{"width", 100}};
    draft.parameters = {{"reach", "positive(width + 1e-2) - 0.01"}};
    draft.points = {{"A", "0", "0"}, {"B", "reach", "0"}, {"C", "B.x", "80"},
                    {"D", "0", "80"}, {"Side", "B.x + 20", "40"},
                    {"Start", "0", "40"}, {"End", "B.x + 10", "40"},
                    {"Handle", "B.x / 2", "50"}};
    draft.edges = {{"top", "A", "B", {}}, {"right", "B", "C", "Side"},
                   {"bottom", "C", "D", {}}, {"left", "D", "A", {}},
                   {"cut", "Start", "End", "Handle"}};
    auto source = formulaPanel(draft, {"cut"});
    const auto sideIndex = namedEdge(source, "right");
    auto side = source.entities()[sideIndex];
    side.piece = 0;
    source.replace(sideIndex, side);
    source.production().sizes.append({"L", {{"width", 130}}});
    QString error;
    check(source.appendContour(0, ContourOperation::Yoke, {namedEdge(source, "cut")}, 0, &error), error);
    check(source.addSeamLink({{"@1:seam-A"}, {"@1:seam-B"}, false, true, 0, 0.1, 2}, &error), error);
    for (const auto& size : {QString{}, QString("L")}) {
        const auto pattern = gradedPattern(source, size);
        const double width = size.isEmpty() ? 100 : 130;
        const auto& edges = pattern.entities();
        check(std::ranges::count_if(edges, [width](const Entity& edge) {
            return edge.shape == Shape::Curve && edge.control.x() == width + 10;
        }) == 2, "Keep the two exact subdivisions of the original contour");
        const auto& seam = edges[namedEdge(pattern, "@1:seam-A")];
        check(seam.shape == Shape::Curve && near(std::max(seam.a.x(), seam.b.x()), width + 10),
              "Attach the yoke seam at the interior of the graded curved edge");
    }
    roundTripAndExport(source, "L");

    auto destination = source;
    destination.production().sizes[0].measurements["width"] = 150;
    check(destination.insertConstruction(source, &error), error);
    check(destination.pieces().size() == 4 && destination.modelingHistory().size() == 2
          && destination.parametricDraft().measurements.size() == 1
          && namedEdge(destination, "End_2") >= 0 && namedEdge(destination, "@2:seam-A") >= 0
          && destination.seamLinks().last().first == QVector<QString>{"@2:seam-A"},
          "Keep destination measurements and remap imported formulas, piece indices and seam references");
    auto graded = gradedPattern(destination, "L");
    for (const auto* name : {"@1:seam-A", "@2:seam-A"}) {
        const auto& seam = graded.entities()[namedEdge(graded, QString::fromLatin1(name))];
        check(near(std::max(seam.a.x(), seam.b.x()), 160),
              "Both constructions use the destination grading values");
    }
    const auto before = destination.parametricDraft();
    check(!destination.insertConstruction({}, &error) && destination.parametricDraft() == before
          && destination.pieces().size() == 4, "Reject a source with no construction atomically");
    const FinishedMeasurement width{"Panel width", "A_2", "B_2", 100.0, 0.1};
    destination.productInformation().finishedMeasurements = {width};
    check(finishedMeasurementMm(destination, width).value_or(-1) == 100
          && finishedMeasurementMm(graded, width).value_or(-1) == 150,
          "Measure the placed pattern points in base and graded sizes");
    check(describeFinishedMeasurement(destination, width).contains("Within tolerance")
          && describeFinishedMeasurement(graded, width).contains("Outside tolerance")
          && describeFinishedMeasurement({}, width) == "Unavailable",
          "Report finished measurement limits for evaluated and unavailable sizes");
    auto marker = destination.production();
    marker.fabricWidth = 400;
    marker.fabricRepeatMm = {37, 29};
    marker.placements = {{0, "L", {}, false, CutHand::Left}, {1, "L", {}, false, CutHand::Right}};
    marker.placements[0].repeatEdge = "@1:seam-A";
    marker.placements[1].repeatEdge = "@1:seam-B";
    marker.placements[0].repeatParameter = 0.25;
    marker.placements[1].repeatParameter = 0.75;
    auto arranged = arrangeFabric(destination, marker);
    check(arranged.error == FabricLayoutError::None && arranged.placements.size() == 2,
          "Arrange graded seam matching points on left and mirrored right copies");
    marker.placements = arranged.placements;
    for (const auto& copy : marker.placements) {
        const auto layout = fabricPiece(graded, copy);
        check(layout.repeatPoint.has_value() && matchesFabricRepeat(marker, copy, layout.repeatPoint),
              "Align the transformed seam point to the repeat grid");
    }
    QTemporaryDir directory;
    check(directory.isValid(), "Create a directory for marker outputs");
    check(exportProductInformationPdf(directory.filePath("finished-measurements.pdf"), destination, error), error);
    const auto dxf = directory.filePath("motif.dxf");
    const auto pdf = directory.filePath("motif.pdf");
    check(exportFabricDxf(dxf, destination, marker, error)
          && exportFabricPdf(pdf, destination, marker, {}, error), error);
    destination.production() = marker;
    const auto project = directory.filePath("motif.sofit");
    PatternDocument restored;
    check(destination.save(project, &error) && restored.load(project, &error)
          && saveProduction(restored.production()) == saveProduction(marker)
          && restored.productInformation().finishedMeasurements == QVector<FinishedMeasurement>{width}, error);
    marker.placements[0].position.ry() += 0.5;
    check(cuttingReport(restored, marker).repeatViolations == 1
          && !exportFabricDxf(dxf, restored, marker, error)
          && !exportFabricPdf(pdf, restored, marker, {}, error),
          "Block both marker exports if a seam point is off repeat");
    marker.placements[0].repeatEdge = "missing";
    check(arrangeFabric(restored, marker).error == FabricLayoutError::InvalidRepeat,
          "Report a missing named seam instead of falling back to the bounding box");
    roundTripAndExport(destination, "L");
}

void checkTemplates() {
    const BodiceMeasurements m{920, 740, 420, 210, 68, 75, 22, 116, 38, 60, 40,
                               115, 300, 50, 220, 285, 87};
    const auto normal = draftBodiceAndSleeve(m);
    check(normal.has_value(), "Draft the original set-in sleeve");
    const auto originalSeams = measureBodiceSeams(*normal);
    check(originalSeams.has_value(), "Measure original cap");

    for (const auto finish : {NeckFinish::FlatCollar, NeckFinish::Stand, NeckFinish::Facing}) {
        BodiceOptions options{finish};
        options.sleeveStyle = finish == NeckFinish::Facing ? SleeveStyle::Wide : SleeveStyle::Puff;
        QString error;
        auto draft = draftBodiceAndSleeve(m, options, &error);
        check(draft.has_value(), error);
        draft->production().sizes.append({"L", {{"neck_width", 78}, {"back_neck_depth", 25},
                                                {"front_neck_depth", 83}, {"sleeve_extra_width", 120},
                                                {"cuff", 240}, {"sleeve_cap_gather", 45}}});
        for (const auto& size : {QString{}, QString("L")}) {
            const auto checkResult = checkFittingBlock(*draft, size);
            check(checkResult.invalidPieces.isEmpty() && checkResult.missingSeams.isEmpty(),
                  size + ": invalid pieces " + checkResult.invalidPieces.join(", ")
                  + "; missing seams " + checkResult.missingSeams.join(", "));
            int finishMatches = 0;
            int bandMatches = 0;
            for (const auto& seam : checkResult.seams) {
                if (seam.label.contains("neckline")) {
                    ++finishMatches;
                    check(near(seam.first, seam.second), "Match each neckline section after grading");
                }
                if (seam.label.contains("gathered hem")) {
                    ++bandMatches;
                    check(near(seam.second - seam.first, size.isEmpty() ? 100 : 120)
                          && near(seam.second - seam.first, seam.targetDifference),
                          "Measure the exact gathering excess over the sleeve band");
                }
                if (seam.label.contains("sleeve cap") && options.sleeveStyle == SleeveStyle::Puff)
                    check(near(seam.targetDifference, size.isEmpty() ? 39 : 49),
                          "Size report uses the intended gathering rather than the achieved intake");
            }
            check(finishMatches == 2 && bandMatches == (options.sleeveStyle == SleeveStyle::Puff ? 1 : 0),
                  "Report front and back neckline matching and puff hem matching");
        }
        const auto sleeve = measureBodiceSeams(*draft);
        check(sleeve.has_value(), "Measure the modeled sleeve cap");
        if (options.sleeveStyle == SleeveStyle::Wide) {
            check(near(sleeve->frontCap, originalSeams->frontCap)
                  && near(sleeve->backCap, originalSeams->backCap), "Wide hem preserves the existing cap");
        } else {
            const auto geometry = analyzePiece(*draft, 2);
            check(sleeve->frontCap > originalSeams->frontCap && sleeve->backCap > originalSeams->backCap
                  && near(geometry.bounds.height(), m.sleeveLength) && geometry.notchAnchors.size() == 5,
                  "Puff adds cap length, preserves finished length and adds matching marks");
        }
        draft->pieces()[2].allowanceMm = 5;
        if (options.sleeveStyle == SleeveStyle::Puff)
            draft->pieces()[3].allowanceMm = 5;
        roundTripAndExport(*draft, "L");
        const auto firstNeck = std::ranges::find(draft->entities(), QString("front_neck"), &Entity::draftName);
        draft->production().rules.append({"L", 0, firstNeck->control, {20, 15}});
        const auto changed = checkFittingBlock(*draft, "L");
        check(std::ranges::any_of(changed.seams, [](const auto& seam) {
            return seam.label.startsWith("Front neckline") && std::abs(seam.second - seam.first) > 1;
        }), "Report neckline mismatch introduced by manual grading");
    }
    BodiceOptions tailored{NeckFinish::PointedCollar};
    tailored.sleeveStyle = SleeveStyle::TwoPiece;
    tailored.dartIntakeShare = 70;
    tailored.dartPosition = 60;
    QString error;
    auto twoPiece = draftBodiceAndSleeve(m, tailored, &error);
    check(twoPiece && twoPiece->pieces().size() == 5 && twoPiece->seamLinks().size() == 1, error);
    twoPiece->production().sizes.append({"L", {{"sleeve_elbow_shape", 40}, {"sleeve_length", 300}, {"sleeve_elbow_level", 60},
                                               {"collar_point_extension", 42}, {"dart_position", 65}}});
    for (const auto& size : {QString{}, QString("L")}) {
        const auto grade = gradedPattern(*twoPiece, size);
        const auto seam = grade.inspectSeamLinks();
        check(seam.checks.size() == 1 && seam.checks.first().withinTolerance && seam.notches.size() == 2,
              "Sewing curves and paired elbow notches agree after grading");
        const auto& frontJoin = grade.entities()[namedEdge(grade, "sleeve_front_join")];
        check(near(frontJoin.a.x() - frontJoin.control.x(), size.isEmpty() ? 25 : 40)
              && near(frontJoin.control.y(), size.isEmpty() ? 186 : 214.8),
              "Elbow shaping follows the size input");
        const auto& collar = grade.entities()[namedEdge(grade, "finish_collar_front_end")];
        check(near(collar.b.x() - collar.a.x(), size.isEmpty() ? 30 : 42),
              "Collar point extension follows the size input");
        const auto& dart = grade.entities()[namedEdge(grade, "front_dart_left")];
        const auto& otherLeg = grade.entities()[namedEdge(grade, "front_dart_right")];
        const double suppression = (m.bust + m.bustEase - m.waist - m.waistEase) / 4;
        check(near(otherLeg.b.x() - dart.a.x(), suppression * 0.7) && dart.b.x() > 120,
              "Dart intake redistributes waist suppression and remains editable by size");
    }
    auto& pack = twoPiece->productInformation();
    pack.reportTitle = "Jacket construction pack";
    pack.billOfMaterials = "Shell fabric and thread";
    pack.assemblyInstructions = "Match elbow notches before sewing";
    pack.includeSizeMeasurements = true;
    const QTemporaryDir reports;
    const auto pdf = reports.filePath("tech-pack.pdf");
    check(exportProductInformationPdf(pdf, *twoPiece, error) && readFile(pdf).startsWith("%PDF-"), error);
    roundTripAndExport(*twoPiece, "L");
    auto marker = twoPiece->production();
    marker.fabricRepeatMm = {40, 55};
    marker.placements = {{2, "L", {80, 55}}};
    const auto markerPdf = reports.filePath("marker.pdf");
    check(exportFabricPdf(markerPdf, *twoPiece, marker, {}, error)
          && readFile(markerPdf).startsWith("%PDF-"), "Export a graded registered marker as tiled PDF: " + error);
    marker.placements.first().position.rx() += 1;
    check(!exportFabricPdf(markerPdf, *twoPiece, marker, {}, error) && error.contains("repeat"),
          "Prevent PDF export of an unregistered placement");

    auto skirt = draftFittedSkirt(740, 40, {1000, 60, 195, 620, 160, 100}, &error);
    check(skirt.has_value(), error);
    skirt->production().sizes.append({"48/176", {{"waist", 780}, {"hip", 1060}, {"skirt_length", 650}}});
    check(skirt->validateParametricSizes(skirt->production(), &error), error);
    const auto sideSeams = skirt->inspectSeamLinks();
    const auto gradedSkirt = gradedPattern(*skirt, "48/176");
    check(skirt->pieces().size() == 2 && sideSeams.checks.size() == 1 && sideSeams.checks.first().withinTolerance
          && near(analyzePiece(gradedSkirt, 0).bounds.height(), 650),
          "Draft independent fitted skirt panels with linked side seams and a graded length");
    roundTripAndExport(*skirt, "48/176");

    const auto dress = draftDress(m, {1000, 60, 195, 620, 160, 100}, BodiceOptions{NeckFinish::Facing});
    check(dress && dress->pieces().size() == 6 && checkFittingBlock(*dress).missingSeams.isEmpty(),
          "Add facings to the sleeveless dress without losing the skirt seam checks");
}

void checkApparelExchange(const QString& name, const PatternDocument& pattern, const QString& size, bool astm) {
    QTemporaryDir directory;
    const auto path = directory.filePath("exchange.dxf");
    QString error;
    check(exportApparelDxf(path, pattern, size, error, astm), name + " / " + size + ": write apparel DXF: " + error);
    const auto drawing = readDxf(path, error);
    check(drawing && drawing->profile == (astm ? DxfDrawing::Profile::Astm : DxfDrawing::Profile::Apparel)
          && drawing->insertionUnits == 4 && drawing->sizes() == QStringList{size},
          name + ": detect apparel DXF, millimetres and size: " + error);
    const QSet<QString> layers{"1", "4", "5", "7", "8", "11", "13", "14"};
    check(drawing->appendTo({}, layers, 1, "unlisted").pieces().isEmpty(),
          name + ": filter by requested size");
    const auto imported = drawing->appendTo({}, layers, 1, size);
    check(imported.pieces().size() == pattern.pieces().size(), name + ": recover every piece");
    for (qsizetype i = 0; i < imported.pieces().size(); ++i) {
        const auto& originalPiece = pattern.pieces()[i];
        const auto& copy = imported.pieces()[i];
        const auto original = analyzePiece(pattern, i);
        const auto outline = original.allowance.isEmpty() ? original.contour : original.allowance;
        const auto actual = analyzePiece(imported, i);
        check(originalPiece.name == copy.name && originalPiece.cutCount == copy.cutCount && copy.size == size,
              name + ": preserve piece name, count and size");
        check(actual.error == ContourError::None
              && std::abs(actual.bounds.width() - outline.boundingRect().width()) < 0.02
              && std::abs(actual.bounds.height() - outline.boundingRect().height()) < 0.02,
              name + ": preserve closed cutting contour and 1:1 dimensions");
        const auto count = [&](const QString& layer) {
            return std::ranges::count_if(imported.entities(), [&](const auto& item) {
                return item.piece == i && item.dxfLayer == layer && item.layer == Layer::Construction;
            });
        };
        if (!original.allowance.isEmpty())
            check(count("14") > 0, name + ": preserve separate sewing outline");
        const auto marks = buildPieceMarkings(originalPiece, original, !original.allowance.isEmpty());
        if (!marks.notches.isEmpty())
            check(count("4") > 0, name + ": preserve notch strokes");
        if (!marks.grainline.isEmpty())
            check(count("7") > 0 && std::abs(std::remainder(copy.grainAngle.value_or(-1000.) - originalPiece.grainAngle.value_or(0.), 180.)) < 0.01,
                  name + ": preserve grain direction");
    }
    PatternDocument restored;
    const auto nativePath = directory.filePath("reimport.sofit");
    check(imported.save(nativePath, &error) && restored.load(nativePath, &error)
          && restored.pieces() == imported.pieces() && restored.entities().size() == imported.entities().size(),
          name + ": reopen imported geometry: " + error);
}

void checkRulExchange(const QString& name, const PatternDocument& pattern) {
    QTemporaryDir directory;
    const auto path = directory.filePath("range.dxf");
    QString error;
    const bool written = exportGradedApparelDxf(path, pattern, error);
    check(written, name + ": export DXF + RUL: " + error);
    const auto dxf = readDxf(path, error);
    const auto rul = readExchangeGradeTable(directory.filePath("range.rul"), error);
    check(dxf && rul && rul->sizes.size() == pattern.production().sizes.size() + 1,
          name + ": reopen DXF and RUL from disk: " + error);
    qsizetype fixed = 0;
    auto model = dxf->appendGradedTo({}, *rul, fixed, error);
    check(model && fixed == 0 && !model->production().rules.isEmpty(), name + ": reconstruct the complete grade: " + error);
    for (qsizetype j = 0; j < rul->sizes.size(); ++j) {
        const auto original = gradedPattern(pattern, j == 0 ? QString{} : rul->sizes[j]);
        const auto imported = gradedPattern(*model, rul->sizes[j]);
        for (qsizetype i = 0; i < original.pieces().size(); ++i) {
            const auto before = analyzePiece(original, i);
            const auto expected = before.allowance.isEmpty() ? before.bounds : before.allowance.boundingRect();
            const auto after = analyzePiece(imported, i);
            const auto count = [&](const QString& layer) {
                return std::ranges::count_if(imported.entities(), [&](const auto& edge) {
                    return edge.piece == i && edge.dxfLayer == layer;
                });
            };
            check(after.error == ContourError::None && QLineF(after.bounds.topLeft(), expected.topLeft()).length() < 0.02
                  && QLineF(after.bounds.bottomRight(), expected.bottomRight()).length() < 0.02,
                  name + ": preserve full size geometry " + rul->sizes[j]);
            if (!before.allowance.isEmpty())
                check(count("14") > 0, name + ": preserve the graded sewing contour separately");
            if (!buildPieceMarkings(original.pieces()[i], before, !before.allowance.isEmpty()).notches.isEmpty())
                check(count("4") > 0, name + ": retain graded notch anchors");
        }
    }
    const bool exportedAgain = exportGradedApparelDxf(directory.filePath("re-export.dxf"), *model, error);
    check(exportedAgain, name + ": re-export the imported size range: " + error);
    const auto secondTable = readExchangeGradeTable(directory.filePath("re-export.rul"), error);
    check(secondTable && secondTable->sizes == rul->sizes && secondTable->sampleSize == rul->sampleSize,
          name + ": retain all labels and order without adding a sample size");
    auto& editable = model->production().rules.front();
    const auto size = editable.size;
    editable.offset.rx() += 0.2;
    const auto changed = gradedPattern(*model, size);
    check(std::ranges::any_of(changed.entities(), [&](const auto& entity) {
        return entity.piece == editable.piece && entity.a == editable.point + editable.offset;
    }), name + ": edit a DXF/RUL rule through the native grading model");
    const auto native = directory.filePath("range.sofit");
    PatternDocument restored;
    check(model->save(native, &error) && restored.load(native, &error)
          && restored.production().rules.front().offset == editable.offset
          && restored.production().sizes.size() == rul->sizes.size(),
          name + ": save and reopen the edited grade");
}

void checkGarmentProduction(const QString& name, std::optional<PatternDocument> draft,
                            PatternSize larger, PatternSize taller) {
    check(draft.has_value(), name + ": construct base");
    auto& data = draft->production();
    data.sizes = {larger, taller};
    data.pieceClearanceMm = 2;
    data.directionalFabric = true;
    QString error;
    check(draft->validateParametricSizes(data, &error), name + ": validate size and height changes: " + error);
    auto marked = *draft;
    auto definitions = marked.parametricDraft();
    const auto anchor = definitions.points.front().name;
    definitions.measurements.append(Measurement{"local__validation__X1", 10});
    definitions.parameters.append(DraftParameter{"local__validation__span", "2*X1"});
    definitions.points += QVector<DraftPoint>{
        {"ValidationMarkA", anchor + ".x", anchor + ".y"},
        {"local__validation__MarkB", "ValidationMarkA.x+span", "ValidationMarkA.y"},
    };
    definitions.edges.append({"validation_mark", "ValidationMarkA", "local__validation__MarkB", {}});
    marked.production().sizes[1].measurements.insert("local__validation__X1", 15);
    check(marked.setParametricDraft(definitions, &error), name + ": install size-dependent construction mark: " + error);
    const auto markIndex = namedEdge(marked, "validation_mark");
    auto mark = marked.entities()[markIndex];
    mark.layer = Layer::Construction;
    mark.piece = 0;
    marked.replace(markIndex, mark);
    check(setDraftEdgeRise(marked, markIndex, 2, error)
          && marked.appendRotation({markIndex}, namedEdge(marked, "ValidationMarkA"), 30, &error)
          && marked.changeModelingHistory(0, HistoryChange::Duplicate, &error),
          name + ": convert, rotate and repeat the named mark: " + error);
    for (const auto& [size, length] : {std::pair{larger.name, 20.}, {taller.name, 30.}}) {
        const auto graded = gradedPattern(marked, size, nullptr, GradeEdgeNames::Preserve);
        const auto index = namedEdge(graded, "validation_mark");
        check(index >= 0 && graded.entities()[index].shape == Shape::Curve
              && near(QLineF(graded.entities()[index].a, graded.entities()[index].b).length(), length)
              && analyzePiece(graded, 0).error == ContourError::None,
              name + "/" + size + ": grade the edited mark without damaging the garment contour");
    }
    marked.pieces()[0].allowanceMm = 2;
    marked.pieces()[0].roundAllowanceCorners = true;
    for (const auto& size : {QString{}, larger.name, taller.name}) {
        const auto projection = gradedPattern(marked, size);
        const auto cut = analyzePiece(projection, 0);
        check(cut.error == ContourError::None && !cut.allowanceFailed && !cut.allowance.isEmpty(),
              name + "/" + size + ": validate rounding of the garment cutting outline");
    }
    roundTripAndExport(marked, taller.name);
    checkApparelExchange(name, gradedPattern(*draft, larger.name), larger.name, true);
    checkApparelExchange(name, gradedPattern(*draft, taller.name), taller.name, false);
    checkRulExchange(name, *draft);
    for (const auto& size : {QString{}, larger.name, taller.name}) {
        const auto fitting = checkFittingBlock(*draft, size);
        check(fitting.invalidPieces.isEmpty() && fitting.missingSeams.isEmpty(),
              name + "/" + size + ": verify closed contours and available seam measurements");
        int capSections = 0;
        int collarSections = 0;
        for (const auto& seam : fitting.seams) {
            const bool cap = seam.label.contains("armhole and sleeve cap");
            const bool collar = seam.label.contains("neckline and collar");
            capSections += cap;
            collarSections += collar;
            const double deviation = std::abs((seam.second - seam.first) - seam.targetDifference);
            if (cap)
                check(near(seam.targetDifference, size == "48/176" ? 5 : 4), "Use the expected cap ease for the size");
            if (cap || collar)
                std::cout << qPrintable(QStringLiteral("%1 / %2 / %3: target %4 mm, measured %5 mm, deviation %6 mm")
                    .arg(name, size.isEmpty() ? QStringLiteral("Base") : size, seam.label)
                    .arg(seam.targetDifference, 0, 'f', 3)
                    .arg(seam.second - seam.first, 0, 'f', 3)
                    .arg(deviation, 0, 'f', 3)) << '\n';
            check(deviation <= (cap || collar ? 0.01 : 2), name + "/" + size + ": " + seam.label
                  + " deviates by " + QString::number(deviation) + " mm");
        }
        if (name == "Shirt construction" || name == "Jacket construction")
            check(capSections == 2 && collarSections == 2, name + "/" + size + ": measure each cap and collar section");
        const auto graded = gradedPattern(*draft, size);
        for (qsizetype piece = 0; piece < graded.pieces().size(); ++piece) {
            const auto geometry = analyzePiece(graded, piece);
            check(geometry.error == ContourError::None && !geometry.allowanceFailed,
                  name + "/" + size + ": verify cutting allowance for " + graded.pieces()[piece].name);
            if (size == taller.name) {
                for (int copy = 0; copy < graded.pieces()[piece].cutCount; ++copy)
                    data.placements.append({piece, size, {}});
            }
        }
    }
    if (name == "A-line skirt") {
        data.fabricRepeatMm = {20, 30};
        for (auto& copy : data.placements)
            copy.repeatEdge = "hem";
    }
    const auto arranged = arrangeFabric(*draft, data);
    check(arranged.error == FabricLayoutError::None, name + ": nest the taller size");
    check(arranged.baselineLengthMm && arranged.optimizedLengthMm
          && *arranged.optimizedLengthMm <= *arranged.baselineLengthMm,
          name + ": retain or improve the verified layout length");
    std::cout << qPrintable(name) << " / marker / " << data.placements.size() << " copies: "
              << *arranged.baselineLengthMm << " -> " << *arranged.optimizedLengthMm << " mm\n";
    data.placements = arranged.placements;
    const auto report = cuttingReport(*draft, data);
    const auto rows = cuttingKitRows(*draft, report);
    check(report.canExport(data.fabricWidth) && rows.size() == draft->pieces().size()
          && std::ranges::all_of(rows, [&](const auto& row) {
              return row.copies() == draft->pieces()[row.piece].cutCount;
          }), name + ": verify marker and cut quantities");

    draft->productInformation().reportTitle = name;
    draft->productInformation().includeSizeMeasurements = true;
    roundTripAndExport(*draft, taller.name);
    QTemporaryDir outputs;
    check(outputs.isValid(), name + ": create export directory");
    const auto pack = outputs.filePath("tech-pack.pdf");
    const auto pdf = outputs.filePath("marker.pdf");
    const auto dxf = outputs.filePath("marker.dxf");
    draft->production() = data;
    const auto acceptanceDirectory = qEnvironmentVariable("SOFIT_ACCEPTANCE_PROJECTS");
    if (!acceptanceDirectory.isEmpty()) {
        const QDir directory(acceptanceDirectory);
        const auto outputName = name.toLower().replace(u' ', u'-') + QStringLiteral(".sofit");
        const auto projectPath = directory.filePath(outputName);
        PatternDocument reopened;
        check(draft->save(projectPath, &error) && reopened.load(projectPath, &error)
              && cuttingReport(reopened, reopened.production()).canExport(reopened.production().fabricWidth),
              name + ": save and reopen acceptance project: " + error);
    }
    check(exportProductInformationPdf(pack, *draft, error), name + ": export tech pack with verified marker: " + error);
    check(exportFabricPdf(pdf, *draft, data, {}, error), name + ": export marker PDF: " + error);
    check(exportFabricDxf(dxf, *draft, data, error), name + ": export marker DXF: " + error);
    for (const auto& file : {pack, pdf}) {
        const auto bytes = readFile(file);
        check(bytes.startsWith("%PDF-") && bytes.contains("/Type /Page")
              && bytes.trimmed().endsWith("%%EOF"), name + ": verify PDF output");
    }
    check(readFile(dxf).contains("ENTITIES"), name + ": verify DXF output");

    if (name == "Trousers" || name == "Jacket construction" || name == "A-line skirt") {
        auto batch = data;
        batch.fabricWidth = name == "Jacket construction" ? 1450 : 1500;
        batch.pieceClearanceMm = 5;
        batch.fabricFlaws = {{100, 100, 75, 120}, {batch.fabricWidth - 170, 500, 60, 80}};
        batch.placements.clear();
        for (const auto& size : {QString{}, larger.name, taller.name}) {
            for (auto copy : data.placements) {
                copy.size = size;
                copy.position = {};
                batch.placements.append(copy);
            }
        }
        QElapsedTimer timer;
        timer.start();
        const auto candidate = arrangeFabric(*draft, batch);
        const auto elapsed = timer.elapsed();
        check(candidate.error == FabricLayoutError::None && candidate.baselineLengthMm
              && candidate.optimizedLengthMm && *candidate.optimizedLengthMm <= *candidate.baselineLengthMm,
              name + ": retain or improve the three-size batch");
        batch.placements = candidate.placements;
        const auto batchReport = cuttingReport(*draft, batch);
        check(batchReport.canExport(batch.fabricWidth)
              && near(batchReport.usage.length, *candidate.optimizedLengthMm)
              && batchReport.rows.size() == 3 * draft->pieces().size()
              && std::ranges::all_of(batchReport.rows, [&](const auto& row) {
                  return row.copies() == draft->pieces()[row.piece].cutCount;
              }), name + ": independently verify mixed-size placement constraints and cut quantities");
        check(exportFabricDxf(dxf, *draft, batch, error) && readFile(dxf).contains("ENTITIES"),
              name + ": export mixed-size marker DXF: " + error);
        check(exportFabricPdf(pdf, *draft, batch, {}, error) && readFile(pdf).trimmed().endsWith("%%EOF"),
              name + ": export mixed-size marker PDF: " + error);
        std::cout << qPrintable(name) << " / mixed-size marker / " << batch.placements.size() << " copies: "
                  << *candidate.baselineLengthMm << " -> " << *candidate.optimizedLengthMm
                  << " mm, " << elapsed << " ms\n";
    }
}

void checkGarmentProductionScenarios() {
    const BodiceMeasurements bodice{920, 740, 420, 210, 68, 75, 22, 116, 38, 60, 40,
                                    115, 300, 50, 220, 285, 87};
    checkGarmentProduction("A-line skirt", draftPullOnSkirt(SkirtStyle::ALine, {1000, 600, 60, 200, 35}),
                           {"48/164", {{"hip", 1040}, {"hip_ease", 70}}},
                           {"48/176", {{"hip", 1040}, {"length", 660}, {"casing", 40}, {"hem_flare", 220}}});
    checkGarmentProduction("Trousers",
                           draftTrousersWithSeamLinks({740, 1000, 40, 60, 195, 270, 600, 1030, 460, 380, 100}),
                           {"48/164", {{"waist", 780}, {"hip", 1040}}},
                           {"48/176", {{"waist", 780}, {"hip", 1040}, {"length", 1090}, {"knee_depth", 630}}});
    checkGarmentProduction("Dress with facings",
                           draftDress(bodice, {1000, 60, 195, 620, 160, 100}, BodiceOptions{NeckFinish::Facing}),
                           {"48/164", {{"bust", 960}, {"waist", 780}, {"hip", 1040}}},
                           {"48/176", {{"bust", 960}, {"waist", 780}, {"hip", 1040},
                                       {"bodice_length", 445}, {"skirt_length", 680}}});
    const PatternSize larger{"48/164", {{"bust", 960}, {"waist", 780}}};
    const PatternSize taller{"48/176", {{"bust", 960}, {"waist", 780}, {"bodice_length", 445},
                                       {"sleeve_length", 320}, {"cap_height", 90}, {"sleeve_cap_ease", 5},
                                       {"neck_width", 70}, {"front_neck_depth", 79}, {"back_neck_depth", 24}}};
    checkGarmentProduction("Shirt construction",
                           draftBodiceAndSleeve(bodice, BodiceOptions{NeckFinish::PointedCollar}), larger, taller);
    BodiceOptions jacket{NeckFinish::PointedCollar};
    jacket.sleeveStyle = SleeveStyle::TwoPiece;
    checkGarmentProduction("Jacket construction", draftBodiceAndSleeve(bodice, jacket), larger, taller);
}

void checkApronKit() {
    const ApronMeasurements measurements{700, 780, 260, 250, 600, 420, 25};
    QString error;
    auto invalid = measurements;
    invalid.bibWidthMm = invalid.widthMm;
    check(!draftBibApron(invalid, &error) && !error.isEmpty(), "Reject an oversized apron bib");

    auto draft = draftBibApron(measurements, &error);
    check(draft.has_value(), error);
    draft->production().sizes.append({"Long", {{"length", 850}, {"waist_tie_length", 660}, {"tie_width", 30}}});
    auto invalidGrade = draft->production();
    invalidGrade.sizes[0].measurements["bib_width"] = 750;
    check(!draft->validateParametricSizes(invalidGrade, &error) && error.contains("Size 'Long'")
          && error.contains("arm_slope_width"), "Reject a size that violates the same bib constraint");
    const auto graded = gradedPattern(*draft, "Long");
    check(graded.pieces().size() == 3, "Grade all three apron pieces");
    const auto body = analyzePiece(graded, 0);
    const auto waist = analyzePiece(graded, 1);
    const auto neck = analyzePiece(graded, 2);
    check(near(body.bounds.width(), 700) && near(body.bounds.height(), 850)
          && near(waist.bounds.width(), 60) && near(waist.bounds.height(), 660)
          && near(neck.bounds.width(), 60) && near(neck.bounds.height(), 420)
          && near(waist.allowance.boundingRect().width(), 80),
          "Preserve formula dimensions and cut allowance after grading");
    for (const auto& [i, count] : {std::pair{0, 1}, std::pair{1, 2}, std::pair{2, 2}}) {
        check(graded.pieces()[i].cutCount == count, "Keep apron kit quantities");
        for (int copy = 0; copy < count; ++copy)
            draft->production().placements.append({i, "Long", {}});
    }
    const auto arranged = arrangeFabric(*draft, draft->production());
    check(arranged.error == FabricLayoutError::None, "Arrange the graded apron kit");
    draft->production().placements = arranged.placements;
    const auto marker = cuttingReport(*draft, draft->production());
    check(marker.canExport(draft->production().fabricWidth), "Check apron layout geometry");
    const auto rows = cuttingKitRows(*draft, marker);
    check(rows.size() == 3 && std::ranges::all_of(rows, [&](const auto& row) {
        return row.copies() == draft->pieces()[row.piece].cutCount;
    }), "Verify every piece in the graded kit");
    roundTripAndExport(*draft, "Long");

    QTemporaryDir directory;
    check(directory.isValid(), "Create apron export directory");
    const auto pdf = directory.filePath("apron-marker.pdf");
    const auto dxf = directory.filePath("apron-marker.dxf");
    check(exportFabricPdf(pdf, *draft, draft->production(), {}, error), error);
    check(exportFabricDxf(dxf, *draft, draft->production(), error), error);
    check(readFile(pdf).startsWith("%PDF-") && readFile(pdf).trimmed().endsWith("%%EOF")
          && readFile(dxf).contains("ENTITIES"), "Read back both apron marker exports");
}

void checkShirtCuff() {
    QString error;
    check(!draftShirtCuff({170, 20, 0, 55}, &error), "Reject a cuff without closure overlap");
    auto cuff = draftShirtCuff({170, 20, 25, 55}, &error);
    check(cuff.has_value(), error);
    check(cuff->pieces().front().cutCount == 2, "A shirt requires two cuffs");
    cuff->production().sizes.append({"L", {{"cuff_wrist", 190}, {"cuff_depth", 60}}});
    check(cuff->validateParametricSizes(cuff->production(), &error), error);
    const auto graded = gradedPattern(*cuff, "L", nullptr, GradeEdgeNames::Preserve);
    const auto fold = std::ranges::find(graded.entities(), QStringLiteral("cuff_fold"), &Entity::draftName);
    check(fold != graded.entities().end() && fold->layer == Layer::Construction
          && fold->a == QPointF(0, 60) && fold->b == QPointF(235, 60), "Replay the cuff fold and overlap");
    const auto cut = fabricPiece(graded, {0, "L", {}}).cut.boundingRect();
    check(near(cut.width() * cut.height(), 255 * 140), "Recalculate the cuff and retain the allowance");
    roundTripAndExport(*cuff, "L");
}

void checkDrillMarks() {
    PatternDocument panel;
    panel.pieces().append({"Drill panel"});
    panel.insert(0, {Shape::Rectangle, {0, 0}, {100, 80}, {}, 0});
    Entity mark{Shape::Point, {20, 30}, {20, 30}, {}, 0, Layer::Construction};
    mark.dxfLayer = drillLayer;
    panel.insert(1, mark);

    QTemporaryDir temporary;
    check(temporary.isValid(), "Create drill test output directory");
    const auto project = temporary.filePath("drill.sofit");
    check(panel.save(project), "Save the drill point");
    check(panel.load(project) && panel.entities()[1].dxfLayer == drillLayer,
          "Reopen the piece with its drill point");
    FabricPlacement copy{0, {}, {10, 15}};
    copy.reversed = true;
    copy.hand = CutHand::Right;
    panel.production().placements = {copy};
    check(fabricPiece(panel, copy, true).drillPoints == QVector<QPointF>{{20, 50}},
          "Rotate and mirror the drill with its cutting contour");

    QString error;
    const auto dxf = temporary.filePath("drill.dxf");
    check(exportFabricDxf(dxf, panel, panel.production(), error), error);
    QFile output(dxf);
    check(output.open(QIODevice::ReadOnly) && output.readAll().contains(
              "0\nPOINT\n100\nAcDbEntity\n8\nSOFIT_DRILL\n100\nAcDbPoint\n10\n30\n20\n-65"),
          "Export the drill to its own DXF layer at the placed coordinate");
    const auto pdf = temporary.filePath("drill.pdf");
    check(exportFabricPdf(pdf, panel, panel.production(), {}, error), error);
    for (const auto type : {PieceSymbol::Cross, PieceSymbol::Circle, PieceSymbol::Buttonhole,
                            PieceSymbol::WarpRepeat, PieceSymbol::WeftRepeat, PieceSymbol::NotchStroke,
                            PieceSymbol::VNotch, PieceSymbol::UNotch, PieceSymbol::Arrow,
                            PieceSymbol::ReverseArrow, PieceSymbol::GrainArrow, PieceSymbol::Tip,
                            PieceSymbol::CenterFront, PieceSymbol::CenterBack, PieceSymbol::Scissors}) {
        const auto glyph = buildPieceSymbol(type, 0, {50, 40}, 8, 25);
        check(!glyph.isEmpty(), "Build an oriented glyph for every supported symbol");
        for (const auto& stroke : glyph)
            panel.insert(panel.entities().size(), stroke);
    }
    check(panel.save(project) && panel.load(project), "Reopen the production symbols");
    const auto symbolsDxf = temporary.filePath("symbols.dxf");
    check(exportFabricDxf(symbolsDxf, panel, panel.production(), error)
          && readFile(symbolsDxf).contains("8\nSOFIT_SYMBOL\n100\nAcDbPolyline")
          && exportFabricPdf(pdf, panel, panel.production(), {}, error),
          "Export the oriented production symbols in the marker: " + error);
    mark.a = mark.b = {120, 30};
    panel.replace(1, mark);
    check(!exportFabricDxf(dxf, panel, panel.production(), error) && error.contains("drill point")
          && !exportFabricPdf(pdf, panel, panel.production(), {}, error) && error.contains("drill point"),
          "Reject an out-of-contour drill when exporting either marker format");
}

void checkPatchPocket() {
    QString error;
    check(!draftPatchPocket({150, 170, 75, 25}, &error) && !error.isEmpty(),
          "Reject a corner setting that consumes the bottom edge");
    auto pocket = draftPatchPocket({150, 170, 22, 25}, &error);
    check(pocket.has_value(), "Draft a rounded patch pocket: " + error);
    const auto& entities = pocket->entities();
    const auto fold = std::ranges::find(entities, QStringLiteral("pocket_fold"), &Entity::draftName);
    check(fold != entities.end() && fold->layer == Layer::Construction
          && fold->a == QPointF(-75, 0) && fold->b == QPointF(75, 0), "Mark the top turnback fold");
    check(std::ranges::count(entities, Shape::Curve, &Entity::shape) == 2, "Build two rounded corners");
    pocket->production().sizes.append({"L", {{"pocket_width", 180}, {"pocket_height", 190}}});
    check(pocket->validateParametricSizes(pocket->production(), &error), error);
    const auto graded = gradedPattern(*pocket, "L");
    const auto cut = fabricPiece(graded, {0, "L", {}}).cut.boundingRect();
    check(near(cut.width(), 196) && near(cut.height(), 231), "Recalculate finished size and retain 8 mm allowance");
    roundTripAndExport(*pocket, "L");
}

} // namespace

void checkRoundedAllowances() {
    ParametricDraft draft;
    draft.measurements = {{"width", 180}};
    draft.points = {{"A", "0", "0"}, {"B", "width", "0"}, {"C", "width+30", "65"},
        {"D", "width*0.7", "63"}, {"E", "width*0.7", "115"}, {"F", "30", "115"}};
    draft.edges = {{"ab", "A", "B", {}}, {"bc", "B", "C", {}}, {"cd", "C", "D", {}},
        {"de", "D", "E", {}}, {"ef", "E", "F", {}}, {"fa", "F", "A", {}}};
    auto document = formulaPanel(draft, {});
    document.pieces()[0].allowanceMm = 8;
    document.pieces()[0].roundAllowanceCorners = true;
    document.production().sizes.append({"L", {{"width", 220}}});
    const auto index = namedEdge(document, "ab");
    auto edge = document.entities()[index];
    edge.seamAllowanceMm = 14;
    edge.seamNotches = {0.4};
    edge.seamSymbols = {{PieceSymbol::Cross, 0.6, 4, 8, true}};
    document.replace(index, edge);
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        auto graded = gradedPattern(document, size, nullptr, GradeEdgeNames::Preserve);
        const auto corner = document.evaluateSizeFormula(size,
            QStringLiteral("angledeg(B.x-A.x,B.y-A.y,C.x-B.x,C.y-B.y)"));
        check(corner && near(*corner, 65.224859), "Calculate the signed angle of named seam directions in every size");
        const auto rounded = analyzePiece(graded, 0);
        check(rounded.error == ContourError::None && !rounded.allowanceFailed
              && rounded.allowance.size() > 20 && rounded.notchAnchors.size() == 1,
              "Round acute and obtuse outer corners with unequal widths and retain the inward intersection");
        const auto marks = buildPieceMarkings(graded.pieces()[0], rounded, true);
        check(marks.notches.elementCount() == 2 && near(marks.notches.elementAt(0).y, -12.5)
              && marks.anchoredSymbols.size() == 1,
              QStringLiteral("Retain cutting-edge notch and symbol anchors: glyphs %1, elements %2, y %3")
                  .arg(marks.anchoredSymbols.size()).arg(marks.notches.elementCount())
                  .arg(marks.notches.isEmpty() ? 0 : marks.notches.elementAt(0).y));
        auto override = graded.entities()[namedEdge(graded, "ab")];
        override.bevelAtEnd = true;
        graded.replace(namedEdge(graded, "ab"), override);
        const auto beveled = analyzePiece(graded, 0);
        check(!beveled.allowanceFailed && beveled.allowance.size() < rounded.allowance.size(),
              "A named endpoint can override the piece rounding mode");
    }
    const auto reversed = document.evaluateSizeFormula("L", "angledeg(0,1,1,0)");
    check(reversed && near(*reversed, -90) && !document.evaluateSizeFormula("L", "angledeg(0,0,1,0)"),
          "Report the signed direction and reject a zero-length input");
    roundTripAndExport(document, "L");
}

void checkDesignerTools() {
    QString error;
    QTemporaryDir directory;
    for (const auto style : {PatchPocketStyle::Square, PatchPocketStyle::Pointed}) {
        auto pocket = draftPatchPocket({150, 170, 22, 25}, &error, style);
        check(pocket.has_value(), error);
        pocket->production().sizes.append(PatternSize{"L", {{"pocket_width", 180}, {"pocket_height", 205}}});
        const auto cutting = analyzePiece(gradedPattern(*pocket, "L"), 0);
        check(cutting.error == ContourError::None && !cutting.allowance.isEmpty()
              && near(cutting.bounds.width(), 180) && near(cutting.bounds.height(), 230),
              "Draft square and pointed patch pockets with grade and allowance");
    }

    auto angledPocket = draftPatchPocket({150, 170, 22, 25}, &error, PatchPocketStyle::SlantedEntry);
    check(angledPocket.has_value(), error);
    angledPocket->production().sizes.append(PatternSize{"L", {{"pocket_width", 185}, {"pocket_radius", 35}}});
    for (const auto& [size, drop] : {std::pair{QString{}, 22.}, {QStringLiteral("L"), 35.}}) {
        const auto graded = gradedPattern(*angledPocket, size, nullptr, GradeEdgeNames::Preserve);
        const auto fold = graded.entities()[namedEdge(graded, "pocket_fold")];
        const auto top = graded.entities()[namedEdge(graded, "pocket_top")];
        const auto distance = std::abs((fold.b.x() - fold.a.x()) * (top.a.y() - fold.a.y()))
            / QLineF(fold.a, fold.b).length();
        check(fold.layer == Layer::Construction && near(fold.b.y() - fold.a.y(), drop)
              && near(distance, 25) && !analyzePiece(graded, 0).allowanceFailed,
              "Grade the slanted opening while holding perpendicular turnback depth");
    }
    roundTripAndExport(*angledPocket, "L");

    auto flapped = draftPatchPocket({150, 170, 22, 25, 45}, &error, PatchPocketStyle::Rounded);
    check(flapped.has_value() && flapped->pieces().size() == 2, "Draft a separate two-cut flap: " + error);
    flapped->production().sizes.append(PatternSize{"L", {{"pocket_width", 180}, {"pocket_flap_depth", 50}}});
    const auto flapProject = directory.filePath("flap.sofit");
    PatternDocument savedFlap;
    check(flapped->save(flapProject, &error) && savedFlap.load(flapProject, &error), error);
    const auto largeFlap = gradedPattern(savedFlap, "L");
    const auto pocket = analyzePiece(largeFlap, 0);
    const auto flap = analyzePiece(largeFlap, 1);
    check(pocket.error == ContourError::None && flap.error == ContourError::None
          && near(pocket.bounds.width(), flap.bounds.width()) && near(flap.bounds.height(), 62.5)
          && !flap.allowance.isEmpty(), "Reopened flap follows graded pocket width and independent depth");

    const BodiceMeasurements collarMeasurements{920, 740, 420, 210, 68, 75, 22, 116, 38, 60, 40,
        115, 300, 50, 220, 570, 87};
    for (const auto finish : {NeckFinish::Shawl, NeckFinish::Notched}) {
        auto tailoring = draftBodiceAndSleeve(collarMeasurements, BodiceOptions{finish}, &error);
        check(tailoring.has_value(), error);
        tailoring->production().sizes.append(PatternSize{"L", {{"front_neck_depth", 80}, {"neck_width", 74}}});
        for (const auto& size : {QString{}, QStringLiteral("L")}) {
            const auto pattern = gradedPattern(*tailoring, size, nullptr, GradeEdgeNames::Preserve);
            if (finish == NeckFinish::Shawl) {
                const auto production = analyzePiece(pattern, 0);
                const auto back = seamLength(pattern.entities()[namedEdge(pattern, "back_neck")]);
                const auto attached = seamLength(pattern.entities()[namedEdge(pattern, "front_shawl_neck")]);
                check(back && attached && near(*back, *attached) && pattern.pieces().size() == 3
                      && production.error == ContourError::None && !production.allowanceFailed
                      && !production.allowance.isEmpty() && production.notchAnchors.size() == 1
                      && pattern.pieces().front().cutCount == 2,
                      "Grade the cut-on shawl collar, cut allowance and matched back-neck notch");
                continue;
            }
            const auto collar = analyzePiece(pattern, pattern.pieces().size() - 1);
            const auto front = seamLength(pattern.entities()[namedEdge(pattern, "front_neck")]);
            const auto attached = seamLength(pattern.entities()[namedEdge(pattern, "finish_collar_front_neck")]);
            const auto& roll = pattern.entities()[namedEdge(pattern, "front_guide_lapel_roll")];
            const auto& neck = pattern.entities()[namedEdge(pattern, "front_neck")];
            check(roll.layer == Layer::Construction && roll.piece == 0
                  && near(roll.b.x(), (neck.a.x() + neck.b.x()) / 2)
                  && near(roll.b.y(), (neck.a.y() + neck.b.y()) / 2),
                  "Keep the lapel roll guide bound to the graded front neckline");
            check(front && attached && near(*front, *attached) && !collar.allowanceFailed
                  && !collar.allowance.isEmpty(), "Grade the collar outline and fit the front neckline");
            if (finish == NeckFinish::Notched) {
                const auto production = analyzePiece(pattern, 0);
                const auto& lapel = pattern.entities()[namedEdge(pattern, "front_lapel_edge")];
                check(lapel.layer == Layer::Main && lapel.shape == Shape::Curve
                      && production.error == ContourError::None && !production.allowanceFailed
                      && !production.allowance.isEmpty() && production.bounds.left() < neck.a.x()
                      && pattern.pieces().front().cutCount == 2,
                      "Grade the notched lapel as part of the production front and cut outline");
            }
        }
        const auto resized = gradedPattern(*tailoring, "L", nullptr, GradeEdgeNames::Preserve);
        const auto sewing = resized.inspectSeamLinks();
        const int expectedSeams = finish == NeckFinish::Shawl ? 1 : 2;
        check(sewing.checks.size() == expectedSeams && std::ranges::all_of(sewing.checks, [](const auto& seam) {
                  return seam.error.isEmpty() && seam.withinTolerance;
              }) && sewing.notches.size() == 2 * expectedSeams, "Persist and grade paired neckline sections with matched notches");
        roundTripAndExport(*tailoring, "L");
    }

    BodiceOptions coat{NeckFinish::Hood};
    coat.sleeveStyle = SleeveStyle::TwoPiece;
    auto hooded = draftBodiceAndSleeve(collarMeasurements, coat, &error);
    check(hooded && hooded->pieces().size() == 5, error);
    hooded->production().sizes.append(PatternSize{"L", {{"front_neck_depth", 80}, {"neck_width", 74}}});
    const auto hoodedL = gradedPattern(*hooded, "L", nullptr, GradeEdgeNames::Preserve);
    for (const auto& links : {std::pair{"front_neck", "finish_hood_front_neck"},
                              std::pair{"back_neck", "finish_hood_back_neck"}}) {
        const auto original = seamLength(hoodedL.entities()[namedEdge(hoodedL, links.first)]);
        const auto hoodSeam = seamLength(hoodedL.entities()[namedEdge(hoodedL, links.second)]);
        check(original && hoodSeam && near(*original, *hoodSeam), "Fit both hood sections to the graded jacket");
    }
    roundTripAndExport(*hooded, "L");

    BodiceOptions shirt{NeckFinish::CurvedStand};
    shirt.dartless = true;
    auto straightShirt = draftBodiceAndSleeve(collarMeasurements, shirt, &error);
    check(straightShirt.has_value(), error);
    straightShirt->production().sizes.append(PatternSize{"L", {{"waist", 980}, {"neck_width", 74}, {"finish_depth", 40}}});
    for (const auto& size : {QString{}, QStringLiteral("L")}) {
        const auto projection = gradedPattern(*straightShirt, size, nullptr, GradeEdgeNames::Preserve);
        const auto& attach = projection.entities()[namedEdge(projection, "finish_collar_front_neck")];
        const auto neckline = seamLength(projection.entities()[namedEdge(projection, "front_neck")]);
        const auto collarLength = seamLength(attach);
        check(attach.shape == Shape::Curve && neckline && collarLength && near(*neckline, *collarLength)
              && std::ranges::find(projection.entities(), QStringLiteral("front_dart_left"), &Entity::draftName) == projection.entities().end() && analyzePiece(projection, 0).error == ContourError::None,
              "Grade the dartless foundation and retain the curved stand sewing length");
    }
    roundTripAndExport(*straightShirt, "L");

    BodiceOptions vest{NeckFinish::Facing};
    vest.waistcoat = true;
    auto waistcoat = draftBodiceAndSleeve(collarMeasurements, vest, &error);
    check(waistcoat && waistcoat->pieces().size() == 4 && waistcoat->pieces()[0].cutCount == 2, error);
    waistcoat->production().sizes.append(PatternSize{"L", {{"front_neck_depth", 95}, {"neck_width", 74}}});
    const auto fittedVest = gradedPattern(*waistcoat, "L", nullptr, GradeEdgeNames::Preserve);
    const auto frontNeck = seamLength(fittedVest.entities()[namedEdge(fittedVest, "front_neck")]);
    const auto facingNeck = seamLength(fittedVest.entities()[namedEdge(fittedVest, "finish_front_neck")]);
    check(frontNeck && facingNeck && near(*frontNeck, *facingNeck) && fittedVest.pieces()[2].cutCount == 2,
          "Grade the V-neck front and paired facing with the same sewing length");
    roundTripAndExport(*waistcoat, "L");

    BodiceOptions sleeveless{NeckFinish::FoldedNeckBand};
    sleeveless.sleeveStyle = SleeveStyle::Sleeveless;
    auto banded = draftBodiceAndSleeve(collarMeasurements, sleeveless, &error);
    check(banded && banded->pieces().size() == 3, error);
    banded->production().sizes.append(PatternSize{"L", {{"neck_width", 74}, {"finish_depth", 40}}});
    const auto band = gradedPattern(*banded, "L", nullptr, GradeEdgeNames::Preserve);
    check(near(analyzePiece(band, 2).bounds.height(), 80)
          && band.entities()[namedEdge(band, "finish_collar_guide_fold")].layer == Layer::Construction,
          "Grade the sleeveless foundation and the double-depth band with its fold guide");
    roundTripAndExport(*banded, "L");

    auto collar = draftBodiceAndSleeve(collarMeasurements, BodiceOptions{NeckFinish::RoundedCollar}, &error);
    check(collar.has_value(), error);
    collar->production().sizes.append(PatternSize{"L", {{"neck_width", 74}, {"back_neck_depth", 24}}});
    const auto gradedCollar = gradedPattern(*collar, "L", nullptr, GradeEdgeNames::Preserve);
    check(analyzePiece(gradedCollar, gradedCollar.pieces().size() - 1).error == ContourError::None
          && std::ranges::any_of(gradedCollar.entities(), [](const auto& item) {
              return item.draftName == QStringLiteral("finish_collar_front_end") && item.shape == Shape::Curve;
          }), "Preserve the rounded collar tip and closed graded contour");

    auto hood = draftTwoPieceHood(460, 350, 295, &error);
    check(hood.has_value(), error);
    hood->production().sizes.append(PatternSize{"L", {{"hood_neckline", 520}, {"hood_height", 370}}});
    const auto gradedHood = gradedPattern(*hood, "L", nullptr, GradeEdgeNames::Preserve);
    const auto hoodCut = analyzePiece(gradedHood, 0);
    const auto hoodNeck = std::ranges::find(gradedHood.entities(), QStringLiteral("hood_neck"), &Entity::draftName);
    check(hoodCut.error == ContourError::None && !hoodCut.allowance.isEmpty()
          && hoodNeck != gradedHood.entities().end() && near(QLineF(hoodNeck->a, hoodNeck->b).length(), 260),
          "Draft a two-panel hood to half the graded neckline sewing length");

    BodiceOptions bellOptions;
    bellOptions.sleeveStyle = SleeveStyle::Bell;
    bellOptions.sleeveHemDrop = 12;
    auto bell = draftBodiceAndSleeve(collarMeasurements, bellOptions, &error);
    check(bell.has_value(), error);
    bell->production().sizes.append(PatternSize{"L", {{"upper_arm", 320}, {"sleeve_extra_width", 120}}});
    const auto gradedBell = gradedPattern(*bell, "L", nullptr, GradeEdgeNames::Preserve);
    const auto bellHem = std::ranges::find(gradedBell.entities(), QStringLiteral("sleeve_hem"), &Entity::draftName);
    const auto bellSide = std::ranges::find(gradedBell.entities(), QStringLiteral("sleeve_front_seam"), &Entity::draftName);
    check(bellHem != gradedBell.entities().end() && bellHem->shape == Shape::Curve
          && near(bellHem->control.y() - (bellHem->a.y() + bellHem->b.y()) / 2, 24),
          "Keep the specified curved hem drop in the graded sleeve");
    check(analyzePiece(gradedBell, 2).error == ContourError::None && bellHem != gradedBell.entities().end()
          && near(QLineF(bellHem->a, bellHem->b).length(), 490)
          && bellSide != gradedBell.entities().end() && bellSide->shape == Shape::Curve,
          "Grade the bell sleeve hem and curved side seams");

    auto source = draftPatchPocket({150, 170, 22, 25}, &error, PatchPocketStyle::Square);
    check(source.has_value(), error);
    const auto indexOf = [](const PatternDocument& doc, const QString& name) -> qsizetype {
        const auto it = std::ranges::find(doc.entities(), name, &Entity::draftName);
        return it == doc.entities().end() ? -1 : it - doc.entities().begin();
    };
    source->production().sizes.append(PatternSize{"L", {{"pocket_width", 180}}});
    const auto selected = indexOf(*source, QStringLiteral("pocket_top"));
    check(selected >= 0, "Find the pocket formula edge");
    check(setDraftEdgeRise(*source, selected, -10, error, 0.3), error);
    const auto large = gradedPattern(*source, "L", nullptr, GradeEdgeNames::Preserve);
    const auto edge = large.entities()[indexOf(large, QStringLiteral("pocket_top"))];
    check(edge.shape == Shape::Curve && near(edge.a.x(), -90) && near(edge.b.x(), 90)
          && near(edge.control.y(), edge.a.y() - 20), "Recalculate named curve rise on the larger size");
    const auto native = directory.filePath("curve.sofit");
    PatternDocument restored;
    check(source->save(native, &error) && restored.load(native, &error), error);
    const auto& reopenedEdge = restored.entities()[indexOf(restored, QStringLiteral("pocket_top"))];
    const auto chord = reopenedEdge.b - reopenedEdge.a;
    check(near(QPointF::dotProduct(reopenedEdge.control - reopenedEdge.a, chord)
               / QPointF::dotProduct(chord, chord), 0.3), "Restore the asymmetrical tangent control");
    check(setDraftEdgeRise(restored, indexOf(restored, QStringLiteral("pocket_top")), 0, error) &&
          restored.entities()[indexOf(restored, QStringLiteral("pocket_top"))].shape == Shape::Line,
          "Restore a straight edge through the same formula name after reopening");

    PatternDocument manual;
    Entity manualLine{Shape::Line, {0, 0}, {100, 0}};
    manualLine.seamNotches = {0.2, 0.8};
    manualLine.seamAllowanceMm = 12;
    manual.insert(0, manualLine);
    check(setDraftEdgeRise(manual, 0, 10, error, 0.4)
          && manual.entities()[0].shape == Shape::Curve
          && manual.entities()[0].control == QPointF(40, 20)
          && manual.entities()[0].seamNotches == manualLine.seamNotches
          && manual.entities()[0].seamAllowanceMm == manualLine.seamAllowanceMm
          && setDraftEdgeRise(manual, 0, 0, error)
          && manual.entities()[0].shape == Shape::Line, "Convert manual edge in place without losing technological data");

    PatternDocument closure;
    closure.pieces() = {{"Left"}, {"Right"}};
    ParametricDraft draft{{{"measure", 160}}, {}, {{"A", "0", "0"}, {"B", "measure", "0"},
        {"C", "0", "100"}, {"D", "measure", "100"}}, {{"first", "A", "B", {}}, {"second", "C", "D", {}}}};
    check(closure.setParametricDraft(draft, &error), error);
    const auto first = indexOf(closure, QStringLiteral("first"));
    const auto second = indexOf(closure, QStringLiteral("second"));
    auto other = closure.entities()[second];
    other.piece = 1;
    closure.replace(second, other);
    auto one = closure.entities()[first];
    one.piece = 0;
    closure.replace(first, one);
    closure.production().sizes.append(PatternSize{"M", {{"measure", 190}}});
    check(addCoordinatedFasteners(closure, first, second, 2, 45, 12, true, error), error);
    check(!addCoordinatedFasteners(closure, indexOf(closure, QStringLiteral("first")),
          indexOf(closure, QStringLiteral("second")), 4, 50, 12, false, error),
          "Reject strip groups that cannot fit all sizes");
    auto& information = closure.productInformation();
    QImage photo(20, 10, QImage::Format_RGB32);
    photo.fill(Qt::red);
    QBuffer png;
    check(png.open(QIODevice::WriteOnly) && photo.save(&png, "PNG"), "Encode sample photo");
    information.photoPng = png.data();
    information.sketchPng = png.data();
    information.landscapeReport = true;
    information.mediaAfterNotes = true;
    const auto path = directory.filePath("fasteners.sofit");
    check(closure.save(path, &error) && restored.load(path, &error)
          && restored.productInformation() == information, "Save and reopen embedded photo, sketch and report settings: " + error);
    const auto grade = gradedPattern(restored, "M");
    int counts[2]{};
    for (const auto& line : grade.entities()) {
        if (line.dxfLayer != QStringLiteral("SOFIT_SYMBOL"))
            continue;
        check(line.piece >= 0 && line.piece <= 1 && (near(QLineF(line.a, line.b).length(), 45)
              || near(QLineF(line.a, line.b).length(), 12)), "Paired fasteners use shared lengths in the graded size");
        ++counts[line.piece];
    }
    check(counts[0] == 8 && counts[1] == 8, "Each panel receives two closed strips after reopening");
    const auto pdf = directory.filePath("product.pdf");
    check(exportProductInformationPdf(pdf, restored, error) && readFile(pdf).contains("/Subtype /Image"),
          "Export the embedded artwork in the tech pack");

    const QVector<Entity> lines{{Shape::Line, {0, 0}, {100, 0}}, {Shape::Line, {130, 0}, {60, 0}},
                               {Shape::Line, {100, 0}, {100, 10}}, {Shape::Line, {40, 2}, {70, 2}}};
    const auto overlaps = overlappingLineSpans(lines, {true, true, true, true});
    check(overlaps.size() == 1 && overlaps.front() == QLineF(60, 0, 100, 0),
          "Report the overlap only, skipping point contacts and parallel lines");
    check(overlappingLineSpans(lines, {true, false, true, true}).isEmpty(), "Ignore a hidden overlapping edge");
    const QVector<Entity> rectangleAndLine{{Shape::Rectangle, {100, 60}, {0, 0}},
                                           {Shape::Line, {80, 60}, {120, 60}}};
    const auto rectangleOverlap = overlappingLineSpans(rectangleAndLine, {true, true});
    check(rectangleOverlap.size() == 1 && near(rectangleOverlap.front().length(), 20),
          "Detect a line overlapping the side of a rectangle drawn in reverse order");
    const QVector<Entity> mixed{{Shape::Line, {60, 0}, {100, 0}},
        {Shape::Curve, {0, 0}, {50, 0}, {120, 0}}, {Shape::Curve, {0, 0}, {50, 0}, {120, 5}}};
    const auto common = overlappingLineSpans(mixed, {true, true, true});
    check(common.size() == 1 && near(common.front().p1().x(), 60)
          && near(common.front().p2().x(), 120.*120./190.), "Detect the common span of a straight edge and a reversing quadratic");

    // Two independently trimmed versions of a sleeve-like curve, with the second reversed.
    const auto trim = [](double a, double b, double offset = 0.) -> Entity {
        const auto point = [offset](double t) { return QPointF(100 * t, 80 * t * (1 - t) + offset); };
        const auto start = point(a);
        return {Shape::Curve, start, point(b),
                start + ((b - a) / 2) * QPointF(100, 80 * (1 - 2 * a))};
    };
    const QVector<Entity> curves{trim(0, .7), trim(1, .3), trim(0, .6, 2), trim(0, .3)};
    const auto overlap = overlappingCurveSpans(curves, {true, true, true, false});
    check(overlap.elementCount() == 4 && near(overlap.elementAt(0).x, 30)
          && near(overlap.currentPosition().x(), 70) && near(overlap.boundingRect().bottom(), 20),
          "Highlight the shared quadratic arc with reversed traversal, ignoring crossing and hidden curves");
    check(overlappingCurveSpans({curves[1], curves[3]}, {true, true}).isEmpty(),
          "A shared endpoint alone is not a shared curve span");

    QVector<Entity> largeLayout;
    constexpr int groups = 4000;
    for (int i = 0; i < groups; ++i) {
        const QPointF origin((i % 80) * 120., (i / 80) * 100.);
        for (auto edge : {curves[0], curves[1], mixed[0], mixed[1]}) {
            edge.a += origin;
            edge.b += origin;
            if (edge.shape == Shape::Curve)
                edge.control += origin;
            largeLayout.append(edge);
        }
    }
    const QVector<bool> visibleLayout(largeLayout.size(), true);
    QElapsedTimer timer;
    timer.start();
    const auto lineSpans = overlappingLineSpans(largeLayout, visibleLayout);
    const auto curveSpans = overlappingCurveSpans(largeLayout, visibleLayout);
    check(lineSpans.size() == groups && curveSpans.elementCount() == groups * 4,
          "Detect both kinds of overlaps without joining nearby pieces in a 16000-edge layout");
    check(timer.elapsed() < 5000, "Scan the 16000-edge layout within the regression budget");

}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    checkRoundedAllowances();
    checkDesignerTools();
    checkModeling();
    checkContourHistory();
    checkCurvedReliefAndHandles();
    checkCurvedSpread();
    checkDrapeSequence();
    checkTransportedPleatsAndDerivedContour();
    checkLinkedNeckStand();
    checkLinkedPocket();
    checkVariableSizeCutEvaluation();
    checkSmoothCurveChain();
    checkClosedCurveChain();
    checkTrackedConstruction();
    checkLinkedSleeve();
    checkPleatExtensions();
    checkDrillMarks();
    checkCurvedSourceAndLibraryInsertion();
    checkRotationHistory();
    checkSeamLinks();
    checkLinkedTrouserBlock();
    checkTemplates();
    checkGarmentProductionScenarios();
    checkApronKit();
    checkPatchPocket();
    checkShirtCuff();
}
