#pragma once

#include <QString>

namespace language {
QString current();
bool installed();
QString initial();
bool select(const QString& code, bool remember = true);
}
