#pragma once

#include "PatternDocument.h"
#include <QPainterPath>

namespace opc {
QVector<qsizetype> coincidentObjects(const QVector<Entity>& entities, const QVector<bool>& visible);
QPainterPath entityPath(const Entity& entity);
}
