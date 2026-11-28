#pragma once

#include <QCommandLineParser>
#include <QString>

#include "mslink/protocol.h"

// Shared command-line shape for mslink and mslink_client. Both executables accept
// the same connection arguments: mslink_client uses them to open its one session,
// mslink uses them only for the optional auto-connect right after startup
// (it forwards them verbatim to the spawned mslink_client process).
namespace mslinkcli {

struct ConnectArgs {
    QString host;
    int port = mslink::kDefaultPort;
    QString pin;
    QString relay;
    QString id;
    bool forceRelay = false;
    bool pinProvided = false;
    bool hostProvided = false;
};

inline void addConnectOptions(QCommandLineParser& parser) {
    parser.addOptions({
        {QStringLiteral("host"), QStringLiteral("Host to connect to."), QStringLiteral("address"),
         QStringLiteral("127.0.0.1")},
        {QStringLiteral("port"), QStringLiteral("Host UDP port."), QStringLiteral("port"),
         QString::number(mslink::kDefaultPort)},
        {QStringLiteral("pin"), QStringLiteral("6-digit pairing PIN printed by the host."), QStringLiteral("pin")},
        {QStringLiteral("relay"),
         QStringLiteral("Relay rendezvous server, host[:port]; direct connections fall back to it."),
         QStringLiteral("relay")},
        {QStringLiteral("id"), QStringLiteral("9-digit device id registered at the relay."), QStringLiteral("id")},
        {QStringLiteral("force-relay"),
         QStringLiteral("Never use the direct path; all traffic goes through the relay.")},
    });
}

inline ConnectArgs connectArgsFrom(const QCommandLineParser& parser) {
    ConnectArgs args;
    args.host = parser.value(QStringLiteral("host"));
    args.port = parser.value(QStringLiteral("port")).toInt();
    args.pin = parser.value(QStringLiteral("pin"));
    args.relay = parser.value(QStringLiteral("relay"));
    args.id = parser.value(QStringLiteral("id"));
    args.forceRelay = parser.isSet(QStringLiteral("force-relay"));
    args.pinProvided = parser.isSet(QStringLiteral("pin"));
    args.hostProvided = parser.isSet(QStringLiteral("host"));
    return args;
}

}  // namespace mslinkcli
