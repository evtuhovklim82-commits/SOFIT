#include "InterfacePalette.h"

#include <QApplication>
#include <QPalette>
#include <QSettings>
#include <algorithm>
#include <array>

int interfaceBrightness() {
    return std::clamp(QSettings().value(QStringLiteral("interface/brightness"), 3).toInt(), 0, 4);
}

void applyInterfaceBrightness(int level) {
    struct Colors { const char* window; const char* base; const char* button; const char* ink; };
    static constexpr std::array<Colors, 5> choices{{
        {"#f7f8fa", "#ffffff", "#e7ebf0", "#142030"},
        {"#e0e5eb", "#edf0f3", "#d0d8e2", "#182331"},
        {"#505a66", "#424b56", "#5a6775", "#ffffff"},
        {"#202833", "#141a22", "#293544", "#ebf1f7"},
        {"#101114", "#07080a", "#1a1d22", "#f0f3f6"}
    }};
    const auto& c = choices.at(std::clamp(level, 0, 4));
    QPalette p;
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText, QPalette::ToolTipText})
        p.setColor(role, QColor(c.ink));
    p.setColor(QPalette::Window, QColor(c.window));
    p.setColor(QPalette::Base, QColor(c.base));
    p.setColor(QPalette::AlternateBase, QColor(c.window));
    p.setColor(QPalette::Button, QColor(c.button));
    p.setColor(QPalette::ToolTipBase, QColor(c.button));
    p.setColor(QPalette::Highlight, QColor(level < 2 ? "#17627b" : "#77d0e6"));
    p.setColor(QPalette::HighlightedText, QColor(level < 2 ? "#ffffff" : "#101923"));
    p.setColor(QPalette::PlaceholderText, QColor(level < 2 ? "#526273" : "#afb8c2"));
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, QColor(level < 2 ? "#596777" : "#abb4bf"));
    QApplication::setPalette(p);
}
