#pragma once

#include <QPainterPath>
#include <QString>
#include <QVector>

namespace opc {
// Absolute plotter units, 40 units/mm. The common HP-GL/HP-GL/2 pen subset.
bool exportPlotFile(const QString& path, const QVector<QPainterPath>& strokes, QString& error);
}
