#pragma once

#include <QPainterPath>
#include <QString>
#include <QStringList>
#include <QVector>

namespace opc {
// Absolute plotter units, 40 units/mm. The common HP-GL/HP-GL/2 pen subset.
bool exportPlotFile(const QString& path, const QVector<QPainterPath>& strokes, QString& error);
// A local file spool. Delivery to physical equipment is external to this queue.
bool enqueuePlot(const QString& directory, const QVector<QPainterPath>& strokes, QString& error);
QStringList queuedPlots(const QString& directory);
bool copyQueuedPlot(const QString& directory, const QString& job, const QString& destination, QString& error);
bool removeQueuedPlot(const QString& directory, const QString& job, QString& error);
}
