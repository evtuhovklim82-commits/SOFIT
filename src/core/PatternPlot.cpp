#include "PatternPlot.h"

#include <QCoreApplication>
#include <QSaveFile>
#include <QDir>
#include <QRegularExpression>
#include <QUuid>
#include <QTextStream>
#include <cmath>

namespace opc {
bool exportPlotFile(const QString& path, const QVector<QPainterPath>& strokes, QString& error) {
    QRectF bounds;
    QVector<QPolygonF> paths;
    const auto zoom = QTransform::fromScale(40, 40);
    for (const auto& stroke : strokes) {
        for (const auto& chain : stroke.toSubpathPolygons(zoom)) {
            if (chain.size() < 2)
                continue;
            const auto frame = chain.boundingRect();
            if (paths.isEmpty()) {
                bounds = frame;
            } else {
                bounds.setCoords(qMin(bounds.left(), frame.left()), qMin(bounds.top(), frame.top()),
                                 qMax(bounds.right(), frame.right()), qMax(bounds.bottom(), frame.bottom()));
            }
            paths.append(chain);
        }
    }
    if (paths.isEmpty() || !std::isfinite(bounds.left()) || !std::isfinite(bounds.bottom())
        || !(bounds.width() <= 2147483647. && bounds.height() <= 2147483647.)) {
        error = QCoreApplication::translate("PatternPlot", "No plottable paths or plot coordinates out of range.");
        return false;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    QTextStream stream(&file);
    stream << "IN;PA;SP1;\n";
    for (const auto& chain : paths) {
        QPoint previous;
        bool first = true;
        for (auto point : chain) {
            const auto x = point.x() - bounds.left();
            const auto y = bounds.bottom() - point.y();
            if (!(x >= 0 && x <= 2147483647. && y >= 0 && y <= 2147483647.)) {
                error = QCoreApplication::translate("PatternPlot", "No plottable paths or plot coordinates out of range.");
                return false;
            }
            const QPoint position(qRound(x), qRound(y));
            if (!first && position == previous)
                continue;
            stream << (first ? "PU" : "PD") << position.x() << ',' << position.y() << ';';
            previous = position;
            first = false;
        }
        stream << "PU;\n";
    }
    stream << "SP0;\n";
    stream.flush();
    if (stream.status() != QTextStream::Ok || !file.commit()) {
        error = file.errorString();
        return false;
    }
    error.clear();
    return true;
}

namespace {
const QRegularExpression jobName(QStringLiteral("^plot-[0-9a-f]{32}\\.plt$"));

QString jobPath(const QString& directory, const QString& job, QString& error) {
    if (jobName.match(job).hasMatch()) {
        const auto path = QDir(directory).filePath(job);
        const QFileInfo file(path);
        if (file.isFile() && !file.isSymLink())
            return path;
    }
    error = QCoreApplication::translate("PatternPlot", "The queued plot is unavailable.");
    return {};
}
}

bool enqueuePlot(const QString& directory, const QVector<QPainterPath>& strokes, QString& error) {
    if (directory.isEmpty() || !QDir().mkpath(directory)) {
        error = QCoreApplication::translate("PatternPlot", "Cannot create the plot queue directory.");
        return false;
    }
    const auto id = QUuid::createUuid().toString(QUuid::Id128);
    return exportPlotFile(QDir(directory).filePath(QStringLiteral("plot-%1.plt").arg(id)), strokes, error);
}

QStringList queuedPlots(const QString& directory) {
    auto entries = QDir(directory).entryList({QStringLiteral("plot-*.plt")}, QDir::Files | QDir::NoSymLinks, QDir::Time);
    entries.removeIf([](const auto& job) { return !jobName.match(job).hasMatch(); });
    return entries;
}

bool copyQueuedPlot(const QString& directory, const QString& job, const QString& destination, QString& error) {
    const auto source = jobPath(directory, job, error);
    if (source.isEmpty())
        return false;
    const QFileInfo target(destination);
    if (target.dir().canonicalPath() == QDir(directory).canonicalPath()) {
        error = QCoreApplication::translate("PatternPlot", "Choose a destination outside the plot queue.");
        return false;
    }
    QFile input(source);
    QSaveFile output(destination);
    if (!input.open(QIODevice::ReadOnly)) {
        error = input.errorString();
        return false;
    }
    if (!output.open(QIODevice::WriteOnly)) {
        error = output.errorString();
        return false;
    }
    QByteArray buffer(65536, Qt::Uninitialized);
    while (!input.atEnd()) {
        const auto count = input.read(buffer.data(), buffer.size());
        if (count < 0) {
            error = input.errorString();
            return false;
        }
        if (output.write(buffer.constData(), count) != count) {
            error = output.errorString();
            return false;
        }
    }
    if (!output.commit()) {
        error = output.errorString();
        return false;
    }
    error.clear();
    return true;
}

bool removeQueuedPlot(const QString& directory, const QString& job, QString& error) {
    const auto source = jobPath(directory, job, error);
    if (source.isEmpty())
        return false;
    QFile file(source);
    if (!file.remove()) {
        error = file.errorString();
        return false;
    }
    error.clear();
    return true;
}
}
