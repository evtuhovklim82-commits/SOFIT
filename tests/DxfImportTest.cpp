#include "PatternPlot.h"
#include "DxfImport.h"
#include "GradeRuleExchange.h"
#include "PatternDxf.h"
#include "Production.h"

#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QFile>
#include <QDir>
#include <QTemporaryDir>
#include <cstdlib>
#include <iostream>

namespace {
void check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    check(argc == 2, "Fixture directory is required");
    const QString fixtures = QString::fromLocal8Bit(argv[1]);
    QTemporaryDir rulesDirectory;
    check(rulesDirectory.isValid(), "Create RUL test directory");
    const auto rulPath = rulesDirectory.filePath("inches.rul");
    QFile input(rulPath);
    check(input.open(QIODevice::WriteOnly), "Create English-units RUL");
    const QByteArray content = "UNITS: ENGLISH\r\nGRADE RULE TABLE: Bodice\r\nSAMPLE SIZE: M\r\n"
        "NUMBER OF SIZES: 3\r\nSIZE LIST: S M L\r\nRULE: DELTA 17\r\n-0.50,0.25 0,0 0.50,-0.25\r\n";
    check(input.write(content) == content.size(), "Write English RUL");
    input.close();
    QString ruleError;
    const auto gradeTable = opc::readExchangeGradeTable(rulPath, ruleError);
    check(gradeTable && gradeTable->sizes == QStringList{"S", "M", "L"}
          && gradeTable->deltas.value(17) == QVector<QPointF>{{-12.7, 6.35}, {}, {12.7, -6.35}},
          "Read ordered grade rules and convert inches to millimetres");
    const auto outputRul = rulesDirectory.filePath("metric.rul");
    check(opc::writeExchangeGradeTable(outputRul, *gradeTable, ruleError)
          && opc::readExchangeGradeTable(outputRul, ruleError) == gradeTable,
          "Write and reopen an equivalent metric RUL");
    check(input.open(QIODevice::WriteOnly | QIODevice::Append), "Open RUL to test duplicate rules");
    check(input.write("RULE: DELTA 17\n0,0 0,0 0,0\n") > 0, "Write duplicate identifier");
    input.close();
    check(!opc::readExchangeGradeTable(rulPath, ruleError) && !ruleError.isEmpty(), "Reject duplicate rule");
    {
        const auto path = rulesDirectory.filePath("bound.dxf");
        QFile fixture(path);
        check(fixture.open(QIODevice::WriteOnly), "Create independent DXF grade fixture");
        fixture.write("0\nSECTION\n2\nBLOCKS\n0\nBLOCK\n2\nP\n"
                      "0\nTEXT\n8\n1\n1\nPiece Name: Panel\n0\nTEXT\n8\n1\n1\nSize Name: M\n"
                      "0\nTEXT\n8\n1\n1\nQuantity: 1,0\n"
                      "0\nLWPOLYLINE\n8\n1\n90\n4\n70\n1\n10\n0\n20\n0\n10\n4\n20\n0\n"
                      "10\n4\n20\n3\n10\n0\n20\n3\n"
                      "0\nTEXT\n8\n1\n10\n4\n20\n3\n1\n# 17, 7\n"
                      "0\nLINE\n8\n5\n10\n10\n20\n10\n11\n10\n21\n11\n"
                      "0\nTEXT\n8\n5\n10\n10\n20\n10\n1\n7\n"
                      "0\nPOINT\n8\n4\n10\n4\n20\n3\n30\n0.1\n39\n0.12\n50\n200\n"
                      "0\nPOINT\n8\n80\n10\n4\n20\n3\n30\n0.1\n39\n0.12\n50\n200\n"
                      "0\nPOINT\n8\n81\n10\n4\n20\n3\n30\n0.1\n39\n0.12\n50\n200\n"
                      "0\nENDBLK\n0\nENDSEC\n0\nSECTION\n2\nENTITIES\n"
                      "0\nTEXT\n8\n1\n1\nUnits: ENGLISH\n0\nTEXT\n8\n1\n1\nSample Size: M\n"
                      "0\nTEXT\n8\n1\n1\nGrade Rule Table: Bodice\n0\nENDSEC\n0\nEOF\n");
        fixture.close();
        const auto drawing = opc::readDxf(path, ruleError);
        qsizetype stationary = 0;
        check(drawing && drawing->gradeBindings.size() == 1 && drawing->graphicNotches == 3,
              "Read an alternate grade axis and V, T and castle notch strokes");
        auto model = drawing->appendGradedTo({}, *gradeTable, stationary, ruleError);
        check(model && stationary == 3 && model->production().sizes.size() == 3
              && model->production().rules.size() > 2, "Apply imported grade rules to the full named size range and translate notches");
        const auto large = opc::gradedPattern(*model, "L");
        check(qAbs(large.entities()[1].b.x() - 107.95) < 1e-8
              && qAbs(large.entities()[1].b.y() + 88.9) < 1e-8,
              "Rotate RUL offsets in the DXF axis and convert units independently");
        const auto reexport = rulesDirectory.filePath("bound-copy.dxf");
        check(opc::exportGradedApparelDxf(reexport, *model, ruleError),
              "Export an imported grade without duplicating its named sample size");
        const auto finalRules = opc::readExchangeGradeTable(rulesDirectory.filePath("bound-copy.rul"), ruleError);
        check(finalRules && finalRules->sizes == gradeTable->sizes && finalRules->sampleSize == "M",
              "Preserve the external size order and named middle sample on repeated exchange");
        auto unbound = *gradeTable;
        unbound.deltas[99] = unbound.deltas.take(17);
        check(!drawing->appendGradedTo({}, unbound, stationary, ruleError),
              "Missing RUL identifier rejects the pair without partial project changes");
    }
    {
        opc::PatternDocument source;
        source.pieces().append({"Rectangle", 10});
        source.insert(0, {opc::Shape::Rectangle, {0, 0}, {100, 80}, {}, 0});
        const auto path = rulesDirectory.filePath("allowance.dxf");
        check(opc::exportApparelDxf(path, source, "M", ruleError), "Export rectangular allowance");
        const auto drawing = opc::readDxf(path, ruleError);
        check(drawing.has_value(), "Read closed cutting and sewing outlines");
        const auto restored = drawing->appendTo({}, {"1", "14"}, 1, "M", true);
        check(qAbs(restored.pieces()[0].allowanceMm - 10) < 1e-8
              && opc::analyzePiece(restored, 0).bounds == QRectF(0, 0, 100, 80),
              "Restore an editable uniform allowance only when the contours match");
    }
    {
        QPainterPath strokes;
        strokes.moveTo(-20, 10);
        strokes.lineTo(80, 10);
        strokes.moveTo(-20, 30);
        strokes.lineTo(80, 30);
        const auto output = rulesDirectory.filePath("plot.plt");
        check(opc::exportPlotFile(output, {strokes}, ruleError), "Export absolute HP-GL strokes");
        QFile plot(output);
        check(plot.open(QIODevice::ReadOnly), "Read HP-GL");
        check(plot.readAll() == "IN;PA;SP1;\nPU0,800;PD4000,800;PU;\nPU0,0;PD4000,0;PU;\nSP0;\n",
              "Draw 100 mm as 4000 plotter units, flip Y and lift between strokes");
        check(!opc::exportPlotFile(output, {}, ruleError), "Reject empty plot without replacing the file");
        const auto queue = rulesDirectory.filePath("spool");
        check(opc::enqueuePlot(queue, {strokes}, ruleError), "Queue a plot on disk");
        const auto jobs = opc::queuedPlots(queue);
        check(jobs.size() == 1 && !opc::enqueuePlot(queue, {}, ruleError)
              && opc::queuedPlots(queue) == jobs, "Failed export does not publish an incomplete job");
        const auto copy = rulesDirectory.filePath("copy.plt");
        check(!opc::copyQueuedPlot(queue, "../plot.plt", copy, ruleError)
              && !opc::copyQueuedPlot(queue, jobs.front(), QDir(queue).filePath(jobs.front()), ruleError)
              && opc::copyQueuedPlot(queue, jobs.front(), copy, ruleError)
              && opc::copyQueuedPlot(queue, jobs.front(), copy, ruleError), "Retrieve and repeat a queued plot");
        QFile copied(copy);
        check(copied.open(QIODevice::ReadOnly) && plot.seek(0) && plot.readAll() == copied.readAll(),
              "A queued plot uses the same scale and paths as direct export");
        QTcpServer device;
        check(device.listen(QHostAddress::LocalHost, 0), "Start a loopback plotter simulator");
        QByteArray received;
        QEventLoop receipt;
        QObject::connect(&device, &QTcpServer::newConnection, &receipt, [&] {
            auto* client = device.nextPendingConnection();
            const auto collect = [&, client] { received += client->readAll(); };
            QObject::connect(client, &QTcpSocket::readyRead, &receipt, collect);
            QObject::connect(client, &QTcpSocket::disconnected, &receipt, [&, collect] {
                collect();
                receipt.quit();
            });
            collect();
        });
        const auto port = device.serverPort();
        const auto send = [&](bool cancel) {
            return opc::sendQueuedPlot(queue, jobs.front(), QStringLiteral("127.0.0.1"), port,
                                       [cancel] { return cancel; }, ruleError);
        };
        check(send(true) == opc::PlotTransfer::Cancelled, "Cancel before any transfer");
        check(send(false) == opc::PlotTransfer::Sent, "Send queued bytes to the simulator");
        QFile original(output);
        check(original.open(QIODevice::ReadOnly), "Read the original plot");
        const auto expected = original.readAll();
        if (received.size() < expected.size()) {
            QTimer::singleShot(1000, &receipt, &QEventLoop::quit);
            receipt.exec();
        }
        check(received == expected && opc::queuedPlots(queue) == jobs,
              "Preserve exact scale, orientation and bytes on the wire and retain the job for retry");
        check(send(false) == opc::PlotTransfer::Sent, "Resend the same retained job");
        if (received.size() < 2 * expected.size()) {
            QTimer::singleShot(1000, &receipt, &QEventLoop::quit);
            receipt.exec();
        }
        check(received == expected + expected, "Retransmission provides the same HP-GL again");
        device.close();
        check(send(false) == opc::PlotTransfer::Failed && !ruleError.isEmpty()
              && opc::queuedPlots(queue) == jobs, "Report refused connection and keep the queued job");
        check(opc::removeQueuedPlot(queue, jobs.front(), ruleError) && opc::queuedPlots(queue).isEmpty(),
              "Delete the queued job without deleting its delivered copy");

    }
    QString error;
    auto drawing = opc::readDxf(fixtures + "/exchange-inches.dxf", error);
    check(drawing && error.isEmpty() && drawing->paths.size() == 7, "Parse supported DXF entities");
    check(drawing->skipped.value("LINE") == 2 && drawing->skipped.value("TEXT") == 1 &&
          drawing->skipped.value("INSERT") == 1 && drawing->approximated == 2,
          "Report invalid, 3D, unsupported and approximated entities");
    const auto& legacy = drawing->paths[1].entities;
    check(legacy.front().a == QPointF(0, 0) && legacy.back().b == QPointF(2, 0) &&
          qAbs(legacy[5].b.y() + 1) < 1e-12, "Positive bulge traces a CCW semicircle");
    const auto& arc = drawing->paths[2].entities;
    check(qAbs(arc.front().a.x() - 1.969615506) < 1e-8 &&
          qAbs(arc.back().b.y() - 0.684040287) < 1e-8, "ARC crosses zero degrees in the CCW direction");
    const auto unit = opc::dxfUnitMillimeters(drawing->insertionUnits);
    check(unit && *unit == 25.4 && !opc::dxfUnitMillimeters(0), "Convert DXF inches and detect unspecified units");
    const QSet<QString> selected{"OUTLINE", "CURVES", "CONSTRUCTION", QStringLiteral("ТEST")};
    auto document = drawing->appendTo({}, selected, *unit);
    check(document.pieces().size() == 1 && document.entities().front().b == QPointF(203.2, 0),
          "Build an editable closed piece in millimeters");
    const auto geometry = opc::analyzePiece(document, 0);
    check(geometry.error == opc::ContourError::None && qAbs(geometry.bounds.height() - 101.6) < 1e-8,
          "Analyze a 203.2 by 101.6 mm pattern piece");
    check(drawing->appendTo({}, {"CONSTRUCTION"}, *unit).entities().size() == 1 &&
          drawing->appendTo({}, selected, 1e9).entities().isEmpty(),
          "Filter selected layers and reject over-limit scales atomically");
    QTemporaryDir temp;
    check(temp.isValid(), "Create a working directory");
    const auto sofitPath = temp.filePath("drawing.sofit");
    check(document.save(sofitPath, &error), "Save imported entities to the native format");
    opc::PatternDocument reopened;
    check(reopened.load(sofitPath, &error) && reopened.entities().size() == document.entities().size() &&
          reopened.entities()[document.entities().size() - 2].dxfLayer == QStringLiteral("ТEST"),
          "Reopen imported entities with their DXF layer names");
    const auto dxfPath = temp.filePath("roundtrip.dxf");
    check(opc::exportPatternDxf(dxfPath, reopened, QVector<bool>(reopened.entities().size(), true),
                                {geometry}, error), "Export imported geometry back to DXF");
    const auto roundtrip = opc::readDxf(dxfPath, error);
    check(roundtrip && roundtrip->skipped.isEmpty() && roundtrip->approximated == 0 &&
          roundtrip->insertionUnits == 4, "Read SOFIT export without geometry losses");
    const auto finalDocument = roundtrip->appendTo({}, selected, 1);
    check(finalDocument.entities().size() == reopened.entities().size() &&
          opc::analyzePiece(finalDocument, 0).error == opc::ContourError::None,
          "Preserve object count and rebuild the closed piece from exported LINEs");
    for (qsizetype i = 0; i < reopened.entities().size(); ++i) {
        const auto& actual = finalDocument.entities()[i];
        const auto& expected = reopened.entities()[i];
        check(actual.shape == expected.shape && actual.dxfLayer == expected.dxfLayer &&
              QLineF(actual.a, expected.a).length() < 1e-8 &&
              QLineF(actual.b, expected.b).length() < 1e-8 &&
              QLineF(actual.control, expected.control).length() < 1e-8,
              "Preserve geometry and layer through export and re-import");
    }

    reopened.production().sizes.append(opc::PatternSize{"L", {}});
    for (const auto corner : {QPointF(203.2, 0), QPointF(203.2, -101.6)})
        reopened.production().rules.append({"L", 0, corner, {20, 0}});
    const auto graded = opc::gradedPattern(reopened, "L");
    const auto gradedGeometry = opc::analyzePiece(graded, 0);
    check(gradedGeometry.error == opc::ContourError::None &&
          qAbs(gradedGeometry.bounds.width() - 223.2) < 1e-8,
          "Apply native point grading to both edges sharing an imported corner");
    check(opc::exportPatternDxf(dxfPath, graded, QVector<bool>(graded.entities().size(), true),
                                {gradedGeometry}, error), "Export the selected graded size");
    const auto gradedDxf = opc::readDxf(dxfPath, error);
    check(gradedDxf && qAbs(opc::analyzePiece(gradedDxf->appendTo({}, selected, 1), 0).bounds.width() -
                           223.2) < 1e-8, "Re-import the graded size and verify its reference dimension");

    check(!opc::readDxf(fixtures + "/broken-sequence.dxf", error) && error.contains("SEQEND"),
          "Reject incomplete legacy polylines");
    QFile damaged(temp.filePath("truncated.dxf"));
    check(damaged.open(QIODevice::WriteOnly), "Create truncated fixture");
    damaged.write("0\nSECTION\n2\nENTITIES\n0\nLINE\n10");
    damaged.close();
    check(!opc::readDxf(damaged.fileName(), error) && error.contains("line"), "Reject truncated group pairs");
}
