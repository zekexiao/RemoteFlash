#pragma once

#include <QByteArray>
#include <QMessageLogContext>
#include <QString>
#include <QtGlobal>

#include "remoteflash/log.h"

namespace remoteflash {

// Routes Qt's own logging (qDebug/qWarning/qCritical, including everything the
// Qt libraries emit internally) into the remoteflash log, so GUI-side problems
// land in the same files as the media-path messages. Install once per process,
// right after log::init.
inline void installQtLogHandler() {
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext&, const QString& msg) {
        const QByteArray utf8 = msg.toUtf8();
        switch (type) {
        case QtDebugMsg:
            log::debug("%s", utf8.constData());
            break;
        case QtInfoMsg:
            log::info("%s", utf8.constData());
            break;
        case QtWarningMsg:
            log::warn("%s", utf8.constData());
            break;
        case QtCriticalMsg:
        case QtFatalMsg:
            log::error("%s", utf8.constData());
            break;
        }
    });
}

}  // namespace remoteflash
