#pragma once

#include <QComboBox>
#include <QString>
#include <QWidget>

// Shows a view through the top bar's view select (user, 2026-12-05): "Mind map", "Outliner" or
// "Gantt". False when the select or the view is missing.
inline bool chooseView(QWidget *window, const QString &view) {
    auto *select = window->findChild<QComboBox *>(QStringLiteral("viewSelect"));
    const int index = select ? select->findText(view) : -1;
    if (index < 0) return false;
    select->setCurrentIndex(index);
    return true;
}
