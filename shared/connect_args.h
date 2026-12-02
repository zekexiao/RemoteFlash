#pragma once

#include <QCommandLineParser>
#include <QString>

#include "remoteflash/protocol.h"

// Shared command-line shape for remoteflash and remoteflash_client. Both executables accept
// the same connection arguments: remoteflash_client uses them to open its one session,
// remoteflash uses them only for the optional auto-connect right after startup
// (it forwards them verbatim to the spawned remoteflash_client process).
namespace remoteflashcli {

struct ConnectArgs {
    QString host;
    int port = remoteflash::kDefaultPort;
    QString password;
    QString relay;
    QString relayKey;
    QString accountTicket;
    QString id;
    bool forceRelay = false;
    bool passwordProvided = false;
    bool hostProvided = false;
};

inline void addConnectOptions(QCommandLineParser& parser) {
    parser.addOptions({
        {QStringLiteral("host"), QStringLiteral("Host to connect to."), QStringLiteral("address"),
         QStringLiteral("127.0.0.1")},
        {QStringLiteral("port"), QStringLiteral("Host UDP port."), QStringLiteral("port"),
         QString::number(remoteflash::kDefaultPort)},
        {QStringLiteral("password"), QStringLiteral("Access password of the host (temporary or permanent)."),
         QStringLiteral("password")},
        {QStringLiteral("password-stdin"), QStringLiteral("Read the access password from one stdin line.")},
        {QStringLiteral("relay"),
         QStringLiteral("Relay rendezvous server, host[:port]; direct connections fall back to it."),
         QStringLiteral("relay")},
        {QStringLiteral("relay-key"), QStringLiteral("Deployment access key required by the relay."),
         QStringLiteral("key")},
        {QStringLiteral("account-ticket"),
         QStringLiteral("File containing a control-plane session ticket for device-id connections."),
         QStringLiteral("file")},
        {QStringLiteral("id"), QStringLiteral("9-digit device id registered at the relay."), QStringLiteral("id")},
        {QStringLiteral("force-relay"),
         QStringLiteral("Never use the direct path; all traffic goes through the relay.")},
    });
}

inline ConnectArgs connectArgsFrom(const QCommandLineParser& parser) {
    ConnectArgs args;
    args.host = parser.value(QStringLiteral("host"));
    args.port = parser.value(QStringLiteral("port")).toInt();
    args.password = parser.value(QStringLiteral("password"));
    args.relay = parser.value(QStringLiteral("relay"));
    args.relayKey = parser.value(QStringLiteral("relay-key"));
    args.accountTicket = parser.value(QStringLiteral("account-ticket"));
    args.id = parser.value(QStringLiteral("id"));
    args.forceRelay = parser.isSet(QStringLiteral("force-relay"));
    args.passwordProvided = parser.isSet(QStringLiteral("password")) || parser.isSet(QStringLiteral("password-stdin"));
    args.hostProvided = parser.isSet(QStringLiteral("host"));
    return args;
}

}  // namespace remoteflashcli
