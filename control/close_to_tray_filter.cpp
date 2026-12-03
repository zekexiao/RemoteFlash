#include "close_to_tray_filter.h"

#include <QEvent>
#include <QQuickWindow>

CloseToTrayFilter::CloseToTrayFilter(QQuickWindow* window) : window_(window) {}

bool CloseToTrayFilter::eventFilter(QObject* obj, QEvent* ev) {
    if (obj == window_ && ev->type() == QEvent::Close) {
        window_->setVisible(false);
        return true;
    }
    return QObject::eventFilter(obj, ev);
}
