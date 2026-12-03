#pragma once

#include <QMap>
#include <QPointF>
#include <QStringList>
#include <QVector>
#include <optional>

namespace opc {
inline const QString exchangeSampleSource = QStringLiteral("DXF/RUL sample");
struct ExchangeGradeTable {
    QString name;
    QString sampleSize;
    QStringList sizes;
    // ASTM coordinates, in millimetres. The Y axis points up.
    QMap<int, QVector<QPointF>> deltas;
    bool operator==(const ExchangeGradeTable&) const = default;
};

std::optional<ExchangeGradeTable> readExchangeGradeTable(const QString& path, QString& error);
bool writeExchangeGradeTable(const QString& path, const ExchangeGradeTable& table, QString& error, int decimals = 2);
}
