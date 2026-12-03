#pragma once

#include "PieceGeometry.h"

namespace opc {
bool exportPatternDxf(const QString& path, const PatternDocument& document,
                      const QVector<bool>& visibility, const QVector<PieceGeometry>& geometry,
                      QString& error);
bool exportApparelDxf(const QString& path, const PatternDocument& document,
                      const QString& size, QString& error, bool astm = true);
bool exportGradedApparelDxf(const QString& path, const PatternDocument& document, QString& error);
bool exportFabricDxf(const QString& path, const PatternDocument& document,
                     const ProductionData& data, QString& error,
                     const QMap<QString, QString>& layerNames = {});
}
