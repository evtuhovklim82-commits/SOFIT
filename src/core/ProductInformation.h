#pragma once

#include <QString>
#include <QByteArray>
#include <QVector>
#include <optional>

namespace opc {

class PatternDocument;

struct FinishedMeasurement {
    QString label, first, second;
    std::optional<double> targetMm;
    double toleranceMm = 0;
    bool operator==(const FinishedMeasurement&) const = default;
};

struct ProductInformation {
    QString styleCode;
    QString title;
    QString revision;
    QString material;
    QString notes;
    QString reportTitle;
    QString billOfMaterials;
    QString assemblyInstructions;
    bool includeCuttingQuantities = true;
    bool includeSizeMeasurements = false;
    QVector<FinishedMeasurement> finishedMeasurements;
    QByteArray photoPng, sketchPng;
    bool landscapeReport = false;
    bool mediaAfterNotes = false;

    bool usesProductMediaOptions() const {
        return !photoPng.isEmpty() || !sketchPng.isEmpty() || landscapeReport || mediaAfterNotes;
    }

    bool usesTechPackOptions() const {
        return !reportTitle.isEmpty() || !billOfMaterials.isEmpty() || !assemblyInstructions.isEmpty()
            || !includeCuttingQuantities || includeSizeMeasurements;
    }

    bool operator==(const ProductInformation&) const = default;
};

std::optional<double> finishedMeasurementMm(const PatternDocument& graded, const FinishedMeasurement& measurement);
QString describeFinishedMeasurement(const PatternDocument& graded, const FinishedMeasurement& measurement);
QByteArray loadProductImage(const QString& path, QString& error);
bool validProductImage(const QByteArray& png);
bool exportProductInformationPdf(const QString& path, const PatternDocument& document, QString& error);

}
