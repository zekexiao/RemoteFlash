#pragma once

#include <QQuickRhiItem>
#include <QString>
#include <QTimer>
#include <QtQml/qqmlregistration.h>

#include <memory>
#include <set>

#include "keyboard_hook.h"
#include "network_monitor.h"

namespace remoteflash {
class StreamClient;
class DesktopDecoder;
}  // namespace remoteflash

// Displays the remote desktop. Owns the stream; the decoded pictures are drawn
// by a QRhi renderer on the scene graph render thread.
class VideoItem : public QQuickRhiItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString host READ host WRITE setHost NOTIFY hostChanged)
    Q_PROPERTY(int port READ port WRITE setPort NOTIFY portChanged)
    Q_PROPERTY(QString password READ password WRITE setPassword NOTIFY passwordChanged)
    Q_PROPERTY(QString relay READ relay WRITE setRelay NOTIFY relayChanged)
    Q_PROPERTY(QString relayKey READ relayKey WRITE setRelayKey NOTIFY relayKeyChanged)
    Q_PROPERTY(
        QString accountTicketPath READ accountTicketPath WRITE setAccountTicketPath NOTIFY accountTicketPathChanged)
    Q_PROPERTY(QString remoteId READ remoteId WRITE setRemoteId NOTIFY remoteIdChanged)
    Q_PROPERTY(bool forceRelay READ forceRelay WRITE setForceRelay NOTIFY forceRelayChanged)
    Q_PROPERTY(QString statsText READ statsText NOTIFY statsTextChanged)
    Q_PROPERTY(bool connected READ connected NOTIFY streamStatsChanged)
    Q_PROPERTY(int failReason READ failReason NOTIFY streamStatsChanged)
    Q_PROPERTY(int decodedFps READ decodedFps NOTIFY streamStatsChanged)
    Q_PROPERTY(double bitrateMbps READ bitrateMbps NOTIFY streamStatsChanged)
    Q_PROPERTY(double rttMs READ rttMs NOTIFY streamStatsChanged)
    Q_PROPERTY(double cursorX READ cursorX NOTIFY cursorChanged)
    Q_PROPERTY(double cursorY READ cursorY NOTIFY cursorChanged)
    Q_PROPERTY(bool cursorVisible READ cursorVisible NOTIFY cursorChanged)
    Q_PROPERTY(int cursorShape READ cursorShape NOTIFY cursorChanged)
    Q_PROPERTY(int videoWidth READ videoWidth NOTIFY videoSizeChanged)
    Q_PROPERTY(int videoHeight READ videoHeight NOTIFY videoSizeChanged)
    Q_PROPERTY(int cfgBitrateMbps READ cfgBitrateMbps WRITE setCfgBitrateMbps NOTIFY sessionConfigChanged)
    Q_PROPERTY(int cfgFps READ cfgFps WRITE setCfgFps NOTIFY sessionConfigChanged)
    Q_PROPERTY(bool cfgClipboardSync READ cfgClipboardSync WRITE setCfgClipboardSync NOTIFY sessionConfigChanged)
    Q_PROPERTY(bool fileTransferActive READ fileTransferActive NOTIFY fileTransferChanged)
    Q_PROPERTY(QString fileTransferName READ fileTransferName NOTIFY fileTransferChanged)
    Q_PROPERTY(double fileTransferProgress READ fileTransferProgress NOTIFY fileTransferChanged)
    Q_PROPERTY(int fileQueueCount READ fileQueueCount NOTIFY fileTransferChanged)
    // First direct connection: the session is holding before SessionOpen until
    // the user compares and accepts the fingerprint.
    Q_PROPERTY(bool hostKeyPending READ hostKeyPending NOTIFY hostKeyPromptChanged)
    Q_PROPERTY(QString hostKeyFingerprint READ hostKeyFingerprint NOTIFY hostKeyPromptChanged)
    Q_PROPERTY(QString hostKeyTarget READ hostKeyTarget NOTIFY hostKeyPromptChanged)

public:
    explicit VideoItem(QQuickItem* parent = nullptr);
    ~VideoItem() override;

    QString host() const { return host_; }
    void setHost(const QString& host);
    int port() const { return port_; }
    void setPort(int port);
    QString password() const { return password_; }
    void setPassword(const QString& password);
    QString relay() const { return relay_; }
    void setRelay(const QString& relay);
    QString relayKey() const { return relayKey_; }
    void setRelayKey(const QString& key);
    QString accountTicketPath() const { return accountTicketPath_; }
    void setAccountTicketPath(const QString& path);
    QString remoteId() const { return remoteId_; }
    bool forceRelay() const { return forceRelay_; }
    void setForceRelay(bool force);
    void setRemoteId(const QString& id);
    QString statsText() const { return statsText_; }
    bool connected() const { return connected_; }
    // SessionFail (session/stream_client.h): why the session is not up; 0 while
    // it is fine or connecting normally.
    int failReason() const { return failReason_; }
    int decodedFps() const { return decodedFps_; }
    double bitrateMbps() const { return bitrateMbps_; }
    double rttMs() const { return rttMs_; }
    double cursorX() const { return cursorX_; }
    double cursorY() const { return cursorY_; }
    bool cursorVisible() const { return cursorVisible_; }
    int cursorShape() const { return cursorShape_; }
    int videoWidth() const { return videoWidth_; }
    int videoHeight() const { return videoHeight_; }

    QQuickRhiItemRenderer* createRenderer() override;

    Q_INVOKABLE void sendMouseMove(float x, float y);
    Q_INVOKABLE void sendMouseButton(int button, bool down, float x, float y);
    Q_INVOKABLE void sendWheel(int dxUnits, int dyUnits, float x, float y);
    Q_INVOKABLE void sendKey(int nativeScanCode, bool down);
    Q_INVOKABLE void pasteClipboard();
    // Releases every key currently held down; call when the window loses focus,
    // otherwise key-up events swallowed by the focus change stick on the host.
    Q_INVOKABLE void releaseAllKeys();

    // Queues a local file for upload to the host (Downloads/remoteflash there).
    Q_INVOKABLE void sendFile(const QString& path);
    // Answers a pending first-contact host key prompt. Accept pins the
    // fingerprint and lets the session open; reject ends the connection.
    Q_INVOKABLE void respondHostKey(bool accept);
    int cfgBitrateMbps() const { return cfgBitrateMbps_; }
    void setCfgBitrateMbps(int v);
    int cfgFps() const { return cfgFps_; }
    void setCfgFps(int v);
    bool cfgClipboardSync() const { return cfgClipboardSync_; }
    void setCfgClipboardSync(bool v);
    bool fileTransferActive() const { return fileActive_; }
    QString fileTransferName() const { return fileName_; }
    double fileTransferProgress() const { return fileProgress_; }
    int fileQueueCount() const { return fileQueued_; }
    bool hostKeyPending() const { return hostKeyPending_; }
    QString hostKeyFingerprint() const { return hostKeyFingerprint_; }
    QString hostKeyTarget() const { return hostKeyTarget_; }

signals:
    void hostChanged();
    void portChanged();
    void passwordChanged();
    void relayChanged();
    void relayKeyChanged();
    void accountTicketPathChanged();
    void remoteIdChanged();
    void forceRelayChanged();
    void statsTextChanged();
    void streamStatsChanged();
    void cursorChanged();
    void videoSizeChanged();
    void fileTransferChanged();
    void sessionConfigChanged();
    void hostKeyPromptChanged();

protected:
    void componentComplete() override;
    void focusInEvent(QFocusEvent* event) override;
    void focusOutEvent(QFocusEvent* event) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;

private:
    void restart();
    void updateStats();
    void updateCursor();
    void pollClipboard();
    void pollFileTransfer();
    void updateKeyboardHook();
    bool keyboardCaptureWanted() const;
    // Maps one physical key to HID and queues it. Returns false for keys the
    // table does not cover, so the caller can leave them to the local system.
    bool forwardKey(int scan, bool extended, bool down);
    QMetaObject::Connection windowActiveConnection_;
    QMetaObject::Connection windowVisibilityConnection_;

    int cfgBitrateMbps_ = 8;
    int cfgFps_ = 144;
    bool cfgClipboardSync_ = false;
    bool fileActive_ = false;
    QString fileName_;
    double fileProgress_ = 0.0;
    int fileQueued_ = 0;
    bool hostKeyPending_ = false;
    QString hostKeyFingerprint_;
    QString hostKeyTarget_;

    std::shared_ptr<remoteflash::StreamClient> client_;
    // Declared after client_ so it destructs first: the decode thread must be
    // stopped before the session it consumes from goes away.
    std::shared_ptr<remoteflash::DesktopDecoder> decoder_;
    // Interface changes only wake the session; no socket is re-bound here.
    std::unique_ptr<NetworkMonitor> networkMonitor_;
    std::set<uint16_t> pressedKeys_;
    // Declared after client_ so its worker thread is gone before the session.
    KeyboardHook keyboardHook_;
    bool captureRequested_ = false;
    QString host_;
    int port_ = 0;
    QString password_;
    QString relay_;
    QString relayKey_;
    QString accountTicketPath_;
    QString remoteId_;
    bool forceRelay_ = false;
    QString statsText_;
    bool connected_ = false;
    int failReason_ = 0;
    bool connectedEventEmitted_ = false;
    int decodedFps_ = 0;
    double bitrateMbps_ = 0.0;
    double rttMs_ = -1.0;
    QTimer statsTimer_;
    QTimer cursorTimer_;
    QTimer clipTimer_;
    // Content-based echo suppression, both directions: a text is only ever
    // transmitted when it differs from what we last sent or last applied.
    QString lastClipSent_;
    QString lastClipSet_;
    double cursorX_ = 0.0;
    double cursorY_ = 0.0;
    bool cursorVisible_ = false;
    int cursorShape_ = 0;
    int videoWidth_ = 0;
    int videoHeight_ = 0;
    bool complete_ = false;
};
