#include "PatternPlot.h"

#include <QCoreApplication>
#include <QSaveFile>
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
}
