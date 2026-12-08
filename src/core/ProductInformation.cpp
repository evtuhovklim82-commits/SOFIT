#include "ProductInformation.h"
#include "PatternDocument.h"
#include "Production.h"

#include <QCoreApplication>
#include <QBuffer>
#include <QFile>
#include <QImageReader>
#include <QTextImageFormat>
#include <QPageSize>
#include <QPdfWriter>
#include <QSaveFile>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextTable>
#include <algorithm>
#include <cmath>

namespace opc {

namespace {
constexpr int maximumImageSide = 1200;
constexpr int maximumImageBytes = 6 * 1024 * 1024;
}

bool validProductImage(const QByteArray& png) {
    if (png.isEmpty())
        return true;
    if (png.size() > maximumImageBytes || !png.startsWith(QByteArray::fromHex("89504e470d0a1a0a")))
        return false;
    QBuffer buffer;
    buffer.setData(png);
    if (!buffer.open(QIODevice::ReadOnly))
        return false;
    QImageReader reader(&buffer, "png");
    const auto size = reader.size();
    return !size.isEmpty() && size.width() <= maximumImageSide && size.height() <= maximumImageSide
        && !reader.read().isNull();
}

QString describeFinishedMeasurement(const PatternDocument& graded, const FinishedMeasurement& measurement) {
    const auto value = finishedMeasurementMm(graded, measurement);
    if (!value)
        return QCoreApplication::translate("ProductInformation", "Unavailable");
    if (!measurement.targetMm)
        return QString::number(*value, 'f', 2);
    const double deviation = *value - *measurement.targetMm;
    const auto status = std::abs(deviation) <= measurement.toleranceMm + 1e-9
        ? QCoreApplication::translate("ProductInformation", "Within tolerance")
        : QCoreApplication::translate("ProductInformation", "Outside tolerance");
    return QCoreApplication::translate("ProductInformation", "%1 (target %2 ± %3, deviation %4) · %5")
        .arg(*value, 0, 'f', 2).arg(*measurement.targetMm, 0, 'f', 2)
        .arg(measurement.toleranceMm, 0, 'f', 2).arg(deviation, 0, 'f', 2).arg(status);
}

QByteArray loadProductImage(const QString& path, QString& error) {
    const auto fail = [&]() -> QByteArray {
        error = QCoreApplication::translate("ProductInformation", "Choose a PNG or JPEG image up to 24 MiB and 25 megapixels.");
        return {};
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 24 * 1024 * 1024)
        return fail();
    QImageReader reader(&file);
    if (reader.format() != "png" && reader.format() != "jpeg")
        return fail();
    const auto size = reader.size();
    if (size.isEmpty() || qint64(size.width()) * size.height() > 25'000'000)
        return fail();
    if (size.width() > maximumImageSide || size.height() > maximumImageSide)
        reader.setScaledSize(size.scaled(maximumImageSide, maximumImageSide, Qt::KeepAspectRatio));
    reader.setAutoTransform(true);
    const auto image = reader.read();
    QByteArray png;
    QBuffer buffer(&png);
    if (image.isNull() || !buffer.open(QIODevice::WriteOnly)
        || !image.convertToFormat(QImage::Format_ARGB32).save(&buffer, "PNG") || png.size() > maximumImageBytes)
        return fail();
    error.clear();
    return png;
}

std::optional<double> finishedMeasurementMm(const PatternDocument& graded, const FinishedMeasurement& measurement) {
    const auto& entities = graded.entities();
    const auto a = std::ranges::find(entities, measurement.first, &Entity::draftName);
    const auto b = std::ranges::find(entities, measurement.second, &Entity::draftName);
    if (a == entities.end() || b == entities.end() || a->shape != Shape::Point || b->shape != Shape::Point)
        return {};
    return QLineF(a->a, b->a).length();
}

bool exportProductInformationPdf(const QString& path, const PatternDocument& document, QString& error) {
    const auto& info = document.productInformation();
    QTextDocument report;
    QTextCursor cursor(&report);
    QTextCharFormat heading;
    heading.setFontPointSize(18);
    heading.setFontWeight(QFont::Bold);
    const auto reportTitle = info.reportTitle.trimmed().isEmpty() ? QCoreApplication::translate("ProductInformation", "Product Information") : info.reportTitle;
    const auto section = [&](const QString& label) {
        cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
        cursor.insertText(label, heading);
    };
    cursor.insertText(reportTitle, heading);
    const auto field = [&](const QString& label, const QString& value) {
        if (!value.isEmpty()) {
            cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
            cursor.insertText(label + QStringLiteral(" — ") + value);
        }
    };
    const auto media = [&] {
        const auto addImage = [&](const QByteArray& bytes, const QString& label, const QString& id) {
            if (bytes.isEmpty())
                return;
            const auto image = QImage::fromData(bytes, "PNG");
            if (image.isNull())
                return;
            section(label);
            cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
            report.addResource(QTextDocument::ImageResource, QUrl(id), image);
            const auto size = image.size().scaled(480, 350, Qt::KeepAspectRatio);
            QTextImageFormat format;
            format.setName(id);
            format.setWidth(size.width());
            format.setHeight(size.height());
            cursor.insertImage(format);
        };
        addImage(info.photoPng, QCoreApplication::translate("ProductInformation", "Product photo"), QStringLiteral("photo.png"));
        addImage(info.sketchPng, QCoreApplication::translate("ProductInformation", "Technical sketch"), QStringLiteral("sketch.png"));
    };
    if (!info.mediaAfterNotes)
        media();
    field(QCoreApplication::translate("ProductInformation", "Style code"), info.styleCode);
    field(QCoreApplication::translate("ProductInformation", "Title"), info.title);
    field(QCoreApplication::translate("ProductInformation", "Revision"), info.revision);
    field(QCoreApplication::translate("ProductInformation", "Material"), info.material);
    field(QCoreApplication::translate("ProductInformation", "Notes"), info.notes);
    if (info.mediaAfterNotes)
        media();

    const auto textSection = [&](const QString& label, const QString& text) {
        if (text.trimmed().isEmpty())
            return;
        section(label);
        cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
        cursor.insertText(text);
    };
    textSection(QCoreApplication::translate("ProductInformation", "Bill of materials"), info.billOfMaterials);
    textSection(QCoreApplication::translate("ProductInformation", "Assembly instructions"), info.assemblyInstructions);

    if (info.includeSizeMeasurements) {
        QMap<QString, double> base;
        for (const auto& measurement : document.parametricDraft().measurements)
            base.insert(measurement.name, measurement.mm);
        const auto& production = document.production();
        qsizetype rowCount = base.size();
        for (const auto& size : production.sizes) {
            for (auto it = size.measurements.cbegin(); it != size.measurements.cend(); ++it)
                rowCount += !base.contains(it.key());
            rowCount += base.size();
        }
        if (rowCount > 0) {
            section(QCoreApplication::translate("ProductInformation", "Draft input measurements (mm)"));
            cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
            QTextTableFormat format;
            format.setHeaderRowCount(1);
            format.setCellPadding(3);
            auto* table = cursor.insertTable(rowCount + 1, 3, format);
            const auto cell = [table](int row, int column, const QString& value) {
                table->cellAt(row, column).firstCursorPosition().insertText(value);
            };
            cell(0, 0, QCoreApplication::translate("ProductInformation", "Size"));
            cell(0, 1, QCoreApplication::translate("ProductInformation", "Measurement"));
            cell(0, 2, QCoreApplication::translate("ProductInformation", "Millimetres"));
            int row = 1;
            const auto measurements = [&](const QString& size, const QMap<QString, double>& values) {
                for (auto it = values.cbegin(); it != values.cend(); ++it) {
                    cell(row, 0, size);
                    cell(row, 1, it.key());
                    cell(row++, 2, QString::number(it.value(), 'g', 12));
                }
            };
            measurements(QCoreApplication::translate("ProductInformation", "Base"), base);
            for (const auto& size : production.sizes) {
                auto values = base;
                for (auto it = size.measurements.cbegin(); it != size.measurements.cend(); ++it)
                    values.insert(it.key(), it.value());
                measurements(size.name, values);
            }
            cursor.setPosition(table->lastPosition() + 1);
        }
    }

    if (!info.finishedMeasurements.isEmpty()) {
        section(QCoreApplication::translate("ProductInformation", "Finished pattern measurements (mm)"));
        cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
        QTextTableFormat format;
        format.setHeaderRowCount(1);
        format.setCellPadding(3);
        QVector<QString> sizes{QString{}};
        for (const auto& size : document.production().sizes)
            sizes.append(size.name);
        auto* table = cursor.insertTable(1 + sizes.size() * info.finishedMeasurements.size(), 3, format);
        const auto cell = [table](int row, int column, const QString& value) {
            table->cellAt(row, column).firstCursorPosition().insertText(value);
        };
        cell(0, 0, QCoreApplication::translate("ProductInformation", "Size"));
        cell(0, 1, QCoreApplication::translate("ProductInformation", "Measurement"));
        cell(0, 2, QCoreApplication::translate("ProductInformation", "Millimetres"));
        int row = 1;
        for (const auto& size : sizes) {
            const auto graded = gradedPattern(document, size);
            for (const auto& measurement : info.finishedMeasurements) {
                cell(row, 0, size.isEmpty() ? QCoreApplication::translate("ProductInformation", "Base") : size);
                cell(row, 1, measurement.label);
                cell(row++, 2, describeFinishedMeasurement(graded, measurement));
            }
        }
        cursor.setPosition(table->lastPosition() + 1);
    }

    if (info.includeCuttingQuantities && !document.pieces().isEmpty()) {
        const auto& production = document.production();
        const auto cutting = cuttingReport(document, production);
        const auto rows = cuttingKitRows(document, cutting);
        section(QCoreApplication::translate("ProductInformation", "Parts and marker quantities"));
        if (!production.placements.isEmpty()) {
            if (cutting.canExport(production.fabricWidth)) {
                field(QCoreApplication::translate("ProductInformation", "Marker length"), QCoreApplication::translate("ProductInformation", "%L1 mm").arg(cutting.usage.length, 0, 'f', 2));
                field(QCoreApplication::translate("ProductInformation", "Fabric width"), QCoreApplication::translate("ProductInformation", "%L1 mm").arg(production.fabricWidth, 0, 'f', 2));
                if (const auto utilization = cutting.usage.utilization(production.fabricWidth))
                    field(QCoreApplication::translate("ProductInformation", "Fabric utilization"), QCoreApplication::translate("ProductInformation", "%L1%").arg(*utilization * 100, 0, 'f', 2));
            } else {
                field(QCoreApplication::translate("ProductInformation", "Marker status"), QCoreApplication::translate("ProductInformation", "The saved marker did not pass cutting checks."));
            }
        }
        cursor.insertBlock(QTextBlockFormat(), QTextCharFormat());
        QTextTableFormat format;
        format.setHeaderRowCount(1);
        format.setCellPadding(3);
        auto* table = cursor.insertTable(rows.size() + 1, 8, format);
        const QStringList labels{QCoreApplication::translate("ProductInformation", "Part"), QCoreApplication::translate("ProductInformation", "Size"), QCoreApplication::translate("ProductInformation", "Per kit"), QCoreApplication::translate("ProductInformation", "Single"), QCoreApplication::translate("ProductInformation", "Left"), QCoreApplication::translate("ProductInformation", "Right"),
                                 QCoreApplication::translate("ProductInformation", "On fold"), QCoreApplication::translate("ProductInformation", "In marker")};
        for (int column = 0; column < labels.size(); ++column)
            table->cellAt(0, column).firstCursorPosition().insertText(labels[column]);
        for (int i = 0; i < rows.size(); ++i) {
            const auto& row = rows[i];
            const auto& piece = document.pieces()[row.piece];
            const QStringList cells{piece.name, row.size.isEmpty() ? QCoreApplication::translate("ProductInformation", "Base") : row.size, QString::number(piece.cutCount),
                QString::number(row.single), QString::number(row.left), QString::number(row.right),
                QString::number(row.onFold), QString::number(row.copies())};
            for (int column = 0; column < cells.size(); ++column)
                table->cellAt(i + 1, column).firstCursorPosition().insertText(cells[column]);
        }
    }

    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) {
        error = output.errorString();
        return false;
    }
    {
        QPdfWriter writer(&output);
        writer.setPageSize(QPageSize(QPageSize::A4));
        if (info.landscapeReport)
            writer.setPageOrientation(QPageLayout::Landscape);
        writer.setResolution(96);
        writer.setTitle(info.reportTitle.isEmpty() && !info.title.isEmpty() ? info.title : reportTitle);
        report.print(&writer);
    }
    if (output.error() != QFileDevice::NoError || output.size() == 0 || !output.commit()) {
        error = output.error() == QFileDevice::NoError ? QCoreApplication::translate("ProductInformation", "Could not write the product information PDF") : output.errorString();
        return false;
    }
    error.clear();
    return true;
}

}
