#include "theme.h"

#include <QApplication>
#include <QFile>
#include <QPalette>

void applyTheme(const QString &name, const QString &themesDir) {
    QApplication::setStyle("Fusion");
    const bool dark = name == "dark";
    const QString background = dark ? "#16161e" : "#f0f2f5", surface = dark ? "#1f2030" : "#ffffff",
                  text = dark ? "#e2e4f0" : "#1a1a1a", accent = dark ? "#2d6fcc" : "#0066cc";
    QPalette palette;
    const QVector<std::pair<QPalette::ColorRole, QString>> roles = {
        {QPalette::Window, background}, {QPalette::WindowText, text},
        {QPalette::Base, surface}, {QPalette::AlternateBase, dark ? "#1a1b2a" : "#f7f8fa"},
        {QPalette::Text, text}, {QPalette::Button, surface}, {QPalette::ButtonText, text},
        {QPalette::Highlight, accent}, {QPalette::HighlightedText, "#ffffff"},
        {QPalette::ToolTipBase, surface}, {QPalette::ToolTipText, text},
        {QPalette::PlaceholderText, dark ? "#8890b0" : "#777777"}};
    for (const auto &role : roles)
        palette.setColor(role.first, QColor(role.second));
    QApplication::setPalette(palette);
    QFile file(themesDir + (dark ? "/dark.qss" : "/light.qss"));
    if (file.open(QIODevice::ReadOnly))
        qApp->setStyleSheet(QString::fromUtf8(file.readAll()));
    else
        qWarning("Theme load failed: %s", qPrintable(file.errorString()));
}
