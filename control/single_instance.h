#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

class QQuickWindow;

// Single-instance plumbing for the control center: the per-user lock and local
// server names, forwarding a later launch's connection arguments to the
// primary process, and turning that payload back into a connect request.
namespace remoteflash::control {

QString instanceLockPath();
QString instanceServerName(const QString& lockPath);

// Brings the existing window forward and hands it the arguments of the second
// launch. Returns false when the primary process did not answer.
bool notifyExistingInstance(const QString& serverName, const QStringList& arguments, qint64 ownerPid);

// Parses the newline-free activation payload, raises the window and invokes
// its connectFromCli() slot when the payload carries a usable connection.
void processActivationPayload(const QByteArray& payload, QQuickWindow* window);

}  // namespace remoteflash::control
