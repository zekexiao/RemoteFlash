#pragma once

#include <QObject>

class QQuickWindow;

// Intercepts the window close button and redirects it to hide-to-tray: the
// control center owns the host backend process and is meant to keep running.
// The quit path is the tray menu.
class CloseToTrayFilter : public QObject {
public:
    explicit CloseToTrayFilter(QQuickWindow* window);

    bool eventFilter(QObject* obj, QEvent* ev) override;

private:
    QQuickWindow* window_;
};
