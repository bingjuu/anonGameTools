#pragma once
#include <QColor>
#include <QPalette>
#include <QString>
#include <QGuiApplication>
#include <QStyleHints>
#include <QAccessibilityHints>

class QWidget;

namespace Theme {
enum class Tone { Success, Warning, Danger };

QPalette palette(bool dark);
QString styleSheet(); // 全局 QSS，仅 palette(...) 与 tone 常量
QColor tone(Tone tone);
void apply(bool dark);
void setTone(QWidget *widget, const char *tone); // tone 传 nullptr 清除
// 系统「减弱动态效果」时所有动效时长归零
inline int motionMs(int ms) { return QGuiApplication::styleHints()->accessibility()->motionPreference() == Qt::MotionPreference::ReducedMotion ? 0 : ms; }
} // namespace Theme
