#include "Language.h"

#include <QCoreApplication>
#include <QLibraryInfo>
#include <QLocale>
#include <QSettings>
#include <QTranslator>
#include <memory>

namespace {
QString active;
std::unique_ptr<QTranslator> applicationCatalog;
std::unique_ptr<QTranslator> toolkitCatalog;
}

QString language::initial() {
    const auto saved = QSettings().value(QStringLiteral("interface/language")).toString();
    if (saved == QStringLiteral("ru") || saved == QStringLiteral("en"))
        return saved;
    return QLocale::system().language() == QLocale::Russian
        ? QStringLiteral("ru") : QStringLiteral("en");
}

bool language::installed() {
    return !active.isEmpty();
}

QString language::current() {
    return active.isEmpty() ? initial() : active;
}

bool language::select(const QString& code, bool remember) {
    if (code != QStringLiteral("ru") && code != QStringLiteral("en"))
        return false;
    if (code != active) {
        auto app = std::make_unique<QTranslator>();
        if (!app->load(QStringLiteral(":/i18n/sofit_") + code + QStringLiteral(".qm")))
            return false;
        auto toolkit = std::make_unique<QTranslator>();
        const auto toolkitName = QStringLiteral("qtbase_") + code;
        const bool hasToolkit = code == QStringLiteral("ru")
            && (toolkit->load(toolkitName, QStringLiteral(":/i18n"))
                || toolkit->load(toolkitName, QLibraryInfo::path(QLibraryInfo::TranslationsPath)));
        if (applicationCatalog)
            QCoreApplication::removeTranslator(applicationCatalog.get());
        if (toolkitCatalog)
            QCoreApplication::removeTranslator(toolkitCatalog.get());
        active = code;
        if (hasToolkit)
            QCoreApplication::installTranslator(toolkit.get());
        QCoreApplication::installTranslator(app.get());
        applicationCatalog = std::move(app);
        toolkitCatalog = std::move(toolkit);
    }
    if (remember)
        QSettings().setValue(QStringLiteral("interface/language"), code);
    return true;
}
