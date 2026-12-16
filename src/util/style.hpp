#pragma once

#include <QColor>
#include <QFont>
#include <QLabel>
#include <QPushButton>
#include <QString>

/// Shared visual language for page headers and compact controls. Keeping these
/// in one place prevents the Views from slowly drifting apart.
namespace AppStyle
{
inline QString pageHeaderStyle()
{
    return QStringLiteral(
        "QWidget#pageHeader { background: qlineargradient(x1:0, y1:0, x2:1, y2:1,"
        "  stop:0 #222222, stop:1 #181818); border-bottom: 1px solid #2c2c2c; }"
        "QLabel#pageTitle { color: #f5f5f5; }"
        "QLabel#pageSubtitle, QLabel#pageCount { color: #aaaaaa; }");
}

inline QFont pageTitleFont(const QFont &base)
{
    QFont font = base;
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() + 5.0);
    font.setBold(true);
    return font;
}

inline void configurePageTitle(QLabel *label)
{
    if (!label)
        return;
    label->setObjectName(QStringLiteral("pageTitle"));
    label->setFont(pageTitleFont(label->font()));
    label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
}

inline void configurePageSubtitle(QLabel *label)
{
    if (!label)
        return;
    label->setObjectName(QStringLiteral("pageSubtitle"));
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
}

inline void configurePageCount(QLabel *label)
{
    if (!label)
        return;
    label->setObjectName(QStringLiteral("pageCount"));
    label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
}

inline QString controlButtonStyle()
{
    return QStringLiteral(
        "QPushButton { background: #202020; border: 1px solid #333; border-radius: 13px;"
        "  padding: 4px 12px; color: #bbb; font-weight: bold; }"
        "QPushButton:hover { border-color: #FFB232; color: #FFB232; }"
        "QPushButton:focus { border: 1px solid #FFD27A; color: #FFD27A; }"
        "QPushButton:checked { background: #FFB232; color: #101010; border-color: #FFB232; }"
        "QPushButton:checked:focus { border-color: #FFF0C2; }"
        "QPushButton:disabled { color: #666; border-color: #2a2a2a; background: #1a1a1a; }");
}

inline QString headerButtonBase()
{
    return QStringLiteral(
        "QPushButton { padding: 6px 16px; border-radius: 4px; font-weight: bold; }"
        "QPushButton:focus { border-color: #FFD27A; }"
        "QPushButton:disabled { background: #262626; color: #777; border-color: #333; }");
}

inline QString primaryButtonStyle()
{
    return headerButtonBase() + QStringLiteral(
        "QPushButton { background: #FFB232; color: #101010; border: 1px solid #FFB232; }"
        "QPushButton:hover { background: #ffc24d; }"
        "QPushButton:pressed { background: #e09e28; }"
        "QPushButton:focus { border: 1px solid #fff0c2; }");
}

inline QString outlineButtonStyle()
{
    return headerButtonBase() + QStringLiteral(
        "QPushButton { background: #2a2a2a; color: #FFB232; border: 1px solid #FFB232; }"
        "QPushButton:hover { background: #333; }"
        "QPushButton:pressed { background: #3a3a3a; }");
}

inline QString neutralButtonStyle()
{
    return headerButtonBase() + QStringLiteral(
        "QPushButton { background: #2a2a2a; color: #ccc; border: 1px solid #555; }"
        "QPushButton:hover { border-color: #FFB232; color: #FFB232; }"
        "QPushButton:pressed { background: #333; }");
}

inline QString favoriteButtonStyle()
{
    return neutralButtonStyle();
}

inline QString favoriteActiveButtonStyle()
{
    return headerButtonBase() + QStringLiteral(
        "QPushButton { background: #2a2a2a; color: #FFB232; border: 1px solid #FFB232; }"
        "QPushButton:hover { background: #333; }"
        "QPushButton:pressed { background: #3a3a3a; }");
}

inline QString sectionToggleStyle()
{
    return QStringLiteral(
        "QPushButton { text-align: left; font-weight: bold; font-size: 13px;"
        "  padding: 7px 4px; border: none; border-bottom: 1px solid #2f2f2f;"
        "  background: transparent; }"
        "QPushButton:hover { background: #1e1e1e; }"
        "QPushButton:focus { background: #222; color: #FFD27A; }");
}

inline QString linkButtonStyle()
{
    return QStringLiteral(
        "QPushButton { border: none; background: transparent; color: #FFB232;"
        "  font-weight: bold; padding: 2px 4px; text-align: left; border-radius: 3px; }"
        "QPushButton:hover { color: #ffc24d; }"
        "QPushButton:focus { background: #2a2a2a; color: #FFD27A; }"
        "QPushButton:disabled { color: #777; }");
}

inline QString filterButtonStyle()
{
    return QStringLiteral(
        "QPushButton { background: #202020; border: 1px solid #333; border-radius: 13px;"
        "  padding: 4px 12px; color: #bbb; font-weight: bold; }"
        "QPushButton:hover { border-color: #FFB232; color: #FFB232; }"
        "QPushButton:focus { border-color: #FFD27A; }"
        "QPushButton:checked { background: #FFB232; color: #101010; border-color: #FFB232; }"
        "QPushButton:disabled { color: #666; border-color: #2a2a2a; }");
}

inline QString inlineLinkStyle()
{
    return QStringLiteral(
        "QPushButton { border: none; background: none; text-align: left;"
        "  padding: 0; margin: 0; }"
        "QPushButton:enabled:hover { color: #FFB232; }"
        "QPushButton:focus { color: #FFD27A; background: #222; }"
        "QPushButton:!enabled { color: palette(text); }");
}

inline QString statusLabelStyle()
{
    return QStringLiteral("color: #999999; padding: 12px;");
}
} // namespace AppStyle
