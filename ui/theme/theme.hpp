#pragma once
#include <QApplication>
#include <QPalette>
#include <QStyleFactory>
namespace ui {
inline void applyTheme(bool dark) {
    qApp->setStyle(QStyleFactory::create("Fusion"));
    QPalette p = qApp->style()->standardPalette();
    auto color = [&](QPalette::ColorRole role, const char* night, const char* day) {
        p.setColor(role, QColor(dark ? night : day));
    };
    color(QPalette::Window, "#1F2937", "#F4F6F8");
    color(QPalette::WindowText, "#E5E7EB", "#172333");
    color(QPalette::Base, "#111827", "#FFFFFF");
    color(QPalette::AlternateBase, "#1C2635", "#F1F5F7");
    color(QPalette::Text, "#E5E7EB", "#172333");
    color(QPalette::Button, "#273443", "#EFF3F5");
    color(QPalette::ButtonText, "#E5E7EB", "#172333");
    color(QPalette::Highlight, "#115E59", "#B2E9E3");
    color(QPalette::HighlightedText, "#FFFFFF", "#113C38");
    color(QPalette::Link, "#60A5FA", "#145AA1");
    color(QPalette::Mid, "#374151", "#CBD5DF");
    p.setColor(QPalette::Disabled, QPalette::Text, dark ? QColor("#94A3B8") : QColor("#617284"));
    p.setColor(QPalette::Disabled, QPalette::ButtonText,
               p.color(QPalette::Disabled, QPalette::Text));
    qApp->setPalette(p);
    qApp->setStyleSheet(
        "QMainWindow::separator{width:4px;height:4px;} QToolBar{spacing:4px;padding:3px;}"
        " QToolButton{padding:4px;} QTabBar::tab{padding:7px 12px;} "
        "QTabBar::tab:selected{border-bottom:2px solid #14B8A6;}"
        " QDockWidget::title{padding:6px;font-weight:600;} "
        "QLabel[heading=true]{font-size:17px;font-weight:600;}"
        " QTreeView,QTableView{outline:0;} QLineEdit,QComboBox{min-height:23px;}");
}
} // namespace ui
