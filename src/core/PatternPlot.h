#pragma once

#include <QPainterPath>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace opc {
// Absolute plotter units, 40 units/mm. The common HP-GL/HP-GL/2 pen subset.
bool exportPlotFile(const QString& path, const QVector<QPainterPath>& strokes, QString& error);
// A local file spool. Sending does not remove a job from the queue.
bool enqueuePlot(const QString& directory, const QVector<QPainterPath>& strokes, QString& error);
QStringList queuedPlots(const QString& directory);
bool copyQueuedPlot(const QString& directory, const QString& job, const QString& destination, QString& error);
enum class PlotTransfer { Sent, Cancelled, Failed };
// Raw TCP passes bytes to the socket without a device acknowledgement.
PlotTransfer sendQueuedPlot(const QString& directory, const QString& job, const QString& host,
                            quint16 port, const std::function<bool()>& cancelled, QString& error);
bool removeQueuedPlot(const QString& directory, const QString& job, QString& error);
}
