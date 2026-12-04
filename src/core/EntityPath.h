#pragma once

#include "PatternDocument.h"
#include <QPainterPath>
#include <QLineF>

namespace opc {
QVector<qsizetype> coincidentObjects(const QVector<Entity>& entities, const QVector<bool>& visible);
QPainterPath overlappingCurveSpans(const QVector<Entity>& entities, const QVector<bool>& visible);
QVector<QLineF> overlappingLineSpans(const QVector<Entity>& entities, const QVector<bool>& visible);
QPainterPath entityPath(const Entity& entity);
}
