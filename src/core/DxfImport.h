#pragma once

#include "PatternDocument.h"
#include "GradeRuleExchange.h"
#include <QMap>

namespace opc {
struct DxfPath {
    QString layer;
    QVector<Entity> entities;
    bool closed = false;
    qsizetype contour = -1; // Shared by source paths that form the same editable piece.
    std::optional<QPointF> notchAnchor;
};

struct DxfGradeBinding {
    QString layer;
    QPointF point;
    int rule;
    QString reference;
};

struct DxfDrawing {
    enum class Profile { Planar, Apparel, Astm };
    Profile profile = Profile::Planar;
    QMap<qsizetype, Piece> pieceMetadata;
    QString sampleSize;
    QString gradeTableName;
    QMap<qsizetype, QVector<DxfGradeBinding>> gradeBindings;
    QMap<qsizetype, QMap<QString, QPointF>> gradeDirections;
    qsizetype invalidGradeBindings = 0;
    QStringList sizes() const;
    QVector<DxfPath> paths;
    QMap<QString, qsizetype> skipped;
    int insertionUnits = 0;
    qsizetype approximated = 0;
    qsizetype inferredNotches = 0;
    qsizetype graphicNotches = 0;

    std::optional<PatternDocument> appendGradedTo(PatternDocument document, const ExchangeGradeTable& table,
                                                   qsizetype& stationary, QString& error) const;
    PatternDocument appendTo(PatternDocument document, const QSet<QString>& layers,
                             double millimetersPerUnit, const QString& size = {},
                             bool restoreAllowances = false) const;
};

std::optional<DxfDrawing> readDxf(const QString& path, QString& error);
std::optional<double> dxfUnitMillimeters(int insertionUnits);
}
