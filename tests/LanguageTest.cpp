#include "Language.h"
#include "MainWindow.h"

#include <QApplication>
#include <QLocale>
#include <QDir>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QScreen>
#include <QTimer>
#include <QFile>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <QMenuBar>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QTemporaryDir>

namespace {
bool completeCatalog(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    QXmlStreamReader reader(&file);
    const QRegularExpression placeholder(QStringLiteral("%L?[1-9][0-9]*"));
    const auto placeholders = [&](const QString& text) {
        QStringList result;
        for (const auto& match : placeholder.globalMatch(text))
            result.append(match.captured());
        result.sort();
        return result;
    };
    QString source;
    qsizetype messages = 0;
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement())
            continue;
        if (reader.name() == u"source")
            source = reader.readElementText();
        else if (reader.name() == u"translation") {
            const auto type = reader.attributes().value(QLatin1StringView("type"));
            if (type == u"unfinished")
                return false;
            const auto translated = reader.readElementText();
            if (translated.isEmpty() || placeholders(translated) != placeholders(source))
                return false;
            ++messages;
        }
    }
    return !reader.hasError() && messages > 1000;
}
}

int main(int argc, char** argv) {
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication app(argc, argv);
    app.setApplicationVersion(QStringLiteral(SOFIT_VERSION));
    if (argc != 2)
        return 8;
    const QDir catalogs(QString::fromLocal8Bit(argv[1]));
    if (!completeCatalog(catalogs.filePath(QStringLiteral("sofit_en.ts")))
        || !completeCatalog(catalogs.filePath(QStringLiteral("sofit_ru.ts"))))
        return 9;
    QTemporaryDir config;
    if (!config.isValid())
        return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    app.setOrganizationName(QStringLiteral("SOFIT test"));
    app.setApplicationName(QStringLiteral("Language test"));
    const auto system = QLocale::system().language() == QLocale::Russian
        ? QStringLiteral("ru") : QStringLiteral("en");
    if (language::initial() != system)
        return 2;

    MainWindow window;
    window.show();
    const auto menuText = [&] { return window.menuBar()->actions().front()->text(); };
    const auto toggle = [&](const QString& code) {
        const auto* name = code == QStringLiteral("ru") ? "language-ru" : "language-en";
        auto* action = window.findChild<QAction*>(QString::fromLatin1(name));
        if (!action)
            return false;
        action->trigger();
        app.processEvents();
        QSettings settings;
        settings.sync();
        return action->isChecked() && language::current() == code
            && language::initial() == code
            && settings.value(QStringLiteral("interface/language")).toString() == code;
    };
    QString projectError;
    if (!window.openProject(catalogs.filePath(QStringLiteral("../examples/graded-skirt-v14.sofit")), &projectError))
        return 12;
    const auto checkAbout = [&](const QString& title) {
        auto* action = window.findChild<QAction*>(QStringLiteral("aboutSofit"));
        if (!action)
            return false;
        bool matched = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            matched = dialog->windowTitle() == title
                && dialog->text() == QStringLiteral("SOFIT " SOFIT_VERSION);
            dialog->accept();
        });
        action->trigger();
        return matched;
    };
    const auto cancelCaption = [] {
        const QDialogButtonBox buttons(QDialogButtonBox::Cancel);
        return buttons.button(QDialogButtonBox::Cancel)->text().remove(u'&');
    };
    const auto fittedMarker = [&] {
        const auto title = QCoreApplication::translate("ProductionDialogs", "Fabric Layout");
        const auto name = QCoreApplication::translate("MainWindow", "Fabric Layout…");
        for (auto* action : window.findChildren<QAction*>()) {
            if (action->text() != name)
                continue;
            bool fits = false;
            QTimer::singleShot(0, &window, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog)
                    return;
                const auto room = dialog->screen()->availableGeometry().size();
                fits = dialog->windowTitle() == title
                    && dialog->width() <= room.width() && dialog->height() <= room.height();
                dialog->reject();
            });
            action->trigger();
            return fits;
        }
        return false;
    };
    const auto hasCommand = [&](const QString& name) {
        const auto actions = window.menuBar()->actions().front()->menu()->actions();
        for (const auto* action : actions)
            if (action->text() == name)
                return true;
        return false;
    };
    if (!toggle(QStringLiteral("ru")) || menuText() != QStringLiteral("&Файл") || !fittedMarker() || !checkAbout(QStringLiteral("О программе SOFIT")))
        return 3;
    if (!hasCommand(QStringLiteral("Импорт DXF + RUL…")) || !hasCommand(QStringLiteral("Экспорт DXF + RUL…")))
        return 13;
    if (cancelCaption() != QStringLiteral("Отмена")
        || QCoreApplication::translate("TemplateWizard", "Choose a template") != QStringLiteral("Выбор шаблона"))
        return 4;
    const QRegularExpression cyrillic(QStringLiteral("[А-Яа-яЁё]"));
    for (const auto* action : window.menuBar()->actions()) {
        if (!cyrillic.match(action->text()).hasMatch())
            return 10;
    }
    if (!toggle(QStringLiteral("en")) || menuText() != QStringLiteral("&File") || !fittedMarker() || !checkAbout(QStringLiteral("About SOFIT")))
        return 5;
    for (const auto* action : window.menuBar()->actions()) {
        if (cyrillic.match(action->text()).hasMatch())
            return 11;
    }
    if (!hasCommand(QStringLiteral("Import DXF + RUL…")) || !hasCommand(QStringLiteral("Export DXF + RUL…")))
        return 14;
    if (cancelCaption() != QStringLiteral("Cancel")
        || QCoreApplication::translate("MainWindow", "Разделить вытачку…") != QStringLiteral("Split Dart…"))
        return 6;
    if (!toggle(QStringLiteral("ru")) || menuText() != QStringLiteral("&Файл"))
        return 7;
    return 0;
}
