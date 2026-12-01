#include "GradeRuleExchange.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QLocale>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <cmath>

namespace opc {
namespace {
constexpr int maximumSizes = 500;
constexpr int maximumRules = 20000;
constexpr qint64 maximumBytes = 16 * 1024 * 1024;

bool validName(const QString& text, bool allowSpaces) {
    if (text.isEmpty() || text.size() > 200)
        return false;
    for (const auto c : text) {
        if (c.unicode() < (allowSpaces ? 32 : 33) || c.unicode() > 126 || c == u',' || c == u':')
            return false;
    }
    return true;
}

bool valid(const ExchangeGradeTable& table) {
    if (!validName(table.name, true) || table.sizes.size() < 2 || table.sizes.size() > maximumSizes
        || table.deltas.isEmpty() || table.deltas.size() > maximumRules)
        return false;
    QSet<QString> seen;
    for (const auto& size : table.sizes) {
        if (!validName(size, false) || seen.contains(size))
            return false;
        seen.insert(size);
    }
    const auto sampleIndex = table.sizes.indexOf(table.sampleSize);
    if (sampleIndex < 0)
        return false;
    for (const auto& rule : table.deltas) {
        if (rule.size() != table.sizes.size() || rule[sampleIndex] != QPointF{})
            return false;
        for (const auto& delta : rule) {
            if (!std::isfinite(delta.x()) || !std::isfinite(delta.y())
                || std::abs(delta.x()) > 1e9 || std::abs(delta.y()) > 1e9)
                return false;
        }
    }
    return true;
}

QStringList tokens(const QString& text) {
    static const QRegularExpression separators(QStringLiteral("[,\\s]+"));
    return text.split(separators, Qt::SkipEmptyParts);
}
}

std::optional<ExchangeGradeTable> readExchangeGradeTable(const QString& path, QString& error) {
    const auto fail = [&](QString message) -> std::optional<ExchangeGradeTable> {
        error = std::move(message);
        return std::nullopt;
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(file.errorString());
    const auto data = file.read(maximumBytes + 1);
    if (data.size() > maximumBytes || file.error() != QFileDevice::NoError)
        return fail(QCoreApplication::translate("GradeRuleExchange", "The grade rule file could not be read within the 16 MiB limit."));
    for (unsigned char c : data) {
        if (c > 126 || (c < 32 && c != '\t' && c != '\n' && c != '\r'))
            return fail(QCoreApplication::translate("GradeRuleExchange", "The grade rule file must be ASCII text."));
    }

    QMap<QString, QString> header;
    QList<QStringList> rules;
    const auto lines = QString::fromLatin1(data).split(u'\n');
    QString key;
    QString value;
    const auto flush = [&] {
        if (key == QStringLiteral("RULE")) {
            rules.append(tokens(value));
            return rules.size() <= maximumRules;
        }
        if (header.contains(key))
            return false;
        header.insert(key, value);
        return true;
    };
    for (const auto& raw : lines) {
        const auto line = raw.trimmed();
        if (line.isEmpty())
            continue;
        const auto colon = line.indexOf(u':');
        // Times and style metadata may themselves contain colons.
        const auto label = colon > 0 ? line.left(colon).trimmed().toUpper() : QString{};
        if (!label.isEmpty() && label.front().isLetter()) {
            if ((!key.isEmpty() && !flush()) || (!rules.isEmpty() && label != QStringLiteral("RULE")))
                return fail(QCoreApplication::translate("GradeRuleExchange", "Duplicate header or misplaced grade rule record."));
            key = label;
            value = line.sliced(colon + 1).trimmed();
        } else if (key == QStringLiteral("SIZE LIST") || key == QStringLiteral("RULE")) {
            value.append(u' ');
            value.append(line);
        } else {
            return fail(QCoreApplication::translate("GradeRuleExchange", "Unexpected line in the grade rule file."));
        }
    }
    if (key.isEmpty() || !flush())
        return fail(QCoreApplication::translate("GradeRuleExchange", "The grade rule file is empty or has too many rules."));
    const auto units = header.value(QStringLiteral("UNITS")).toUpper();
    if (units != QStringLiteral("METRIC") && units != QStringLiteral("ENGLISH"))
        return fail(QCoreApplication::translate("GradeRuleExchange", "Grade rule units must be METRIC or ENGLISH."));
    const auto scale = units == QStringLiteral("ENGLISH") ? 25.4 : 1.;
    ExchangeGradeTable table;
    table.name = header.value(QStringLiteral("GRADE RULE TABLE")).trimmed();
    table.sampleSize = header.value(QStringLiteral("SAMPLE SIZE")).trimmed();
    table.sizes = tokens(header.value(QStringLiteral("SIZE LIST")));
    bool countOk;
    const auto sizeCount = header.value(QStringLiteral("NUMBER OF SIZES")).toInt(&countOk);
    if (!countOk || sizeCount != table.sizes.size() || sizeCount < 2 || sizeCount > maximumSizes)
        return fail(QCoreApplication::translate("GradeRuleExchange", "The grade rule size count does not match the size list."));
    for (const auto& rule : rules) {
        if (rule.size() != 2 + sizeCount * 2 || rule.front().compare(QStringLiteral("DELTA"), Qt::CaseInsensitive) != 0)
            return fail(QCoreApplication::translate("GradeRuleExchange", "Each DELTA rule must provide one X and Y offset per size."));
        bool idOk;
        const auto id = rule[1].toInt(&idOk);
        if (!idOk || table.deltas.contains(id))
            return fail(QCoreApplication::translate("GradeRuleExchange", "Invalid or duplicate grade rule identifier."));
        QVector<QPointF> offsets;
        offsets.reserve(sizeCount);
        for (int i = 0; i < sizeCount; ++i) {
            bool xOk, yOk;
            const auto x = rule[2 + 2 * i].toDouble(&xOk);
            const auto y = rule[3 + 2 * i].toDouble(&yOk);
            if (!xOk || !yOk || !std::isfinite(x) || !std::isfinite(y))
                return fail(QCoreApplication::translate("GradeRuleExchange", "A grade rule contains an invalid offset."));
            offsets.append(QPointF(x, y) * scale);
        }
        table.deltas.insert(id, std::move(offsets));
    }
    if (!valid(table))
        return fail(QCoreApplication::translate("GradeRuleExchange", "Invalid grade table, size names, or nonzero offsets for the sample size."));
    error.clear();
    return table;
}

bool writeExchangeGradeTable(const QString& path, const ExchangeGradeTable& table, QString& error, int decimals) {
    if (!valid(table)) {
        error = QCoreApplication::translate("GradeRuleExchange", "Invalid grade table, size names, or nonzero offsets for the sample size.");
        return false;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        error = file.errorString();
        return false;
    }
    QTextStream out(&file);
    out.setLocale(QLocale::c());
    out.setRealNumberNotation(QTextStream::FixedNotation);
    out.setRealNumberPrecision(decimals);
    const auto now = QDateTime::currentDateTimeUtc();
    out << "ASTM/D13 Proposal 1 VERSION: 04\nAUTHOR: SOFIT\nCREATION DATE: " << now.date().toString("dd-MM-yyyy")
        << "\nCREATION TIME: " << now.time().toString("hh:mm")
        << "\nUNITS: METRIC\nGRADE RULE TABLE: " << table.name
        << "\nSAMPLE SIZE: " << table.sampleSize << "\nNUMBER OF SIZES: " << table.sizes.size()
        << "\nSIZE LIST: " << table.sizes.join(u' ') << '\n';
    for (auto rule = table.deltas.cbegin(); rule != table.deltas.cend(); ++rule) {
        out << "RULE: DELTA " << rule.key() << '\n';
        for (const auto& offset : rule.value())
            out << offset.x() << ',' << offset.y() << '\n';
    }
    out.flush();
    if (out.status() != QTextStream::Ok || !file.commit()) {
        error = file.errorString();
        return false;
    }
    error.clear();
    return true;
}
}
