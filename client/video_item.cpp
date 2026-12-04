#include <cmath>
#include "video_item.h"

#include <QClipboard>
#include <QFile>
#include <QFocusEvent>
#include <QGuiApplication>
#include <QMatrix4x4>
#include <QQuickWindow>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>

#include <d3d11.h>
#include <d3d10.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
}

#include "desktop_decoder.h"
#include "stream_client.h"
#include "remoteflash/log.h"
#include "remoteflash/clock.h"

using Microsoft::WRL::ComPtr;

namespace {

QShader loadShader(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        qFatal("missing shader %s", qPrintable(path));
    return QShader::fromSerialized(f.readAll());
}

struct UniformBlock {
    float mvp[16];
    float uvScale[4];  // xy: luma texture, zw: chroma texture
    float misc[4];     // x: array layer
};

class VideoRenderer : public QQuickRhiItemRenderer {
public:
    explicit VideoRenderer(std::shared_ptr<remoteflash::StreamClient> client,
                           std::shared_ptr<remoteflash::DesktopDecoder> decoder)
        : client_(std::move(client)), decoder_(std::move(decoder)) {}

protected:
    void initialize(QRhiCommandBuffer*) override {
        if (rhi_ != rhi()) {
            rhi_ = rhi();
            srb_ = nullptr;
            slices_.clear();
            nativeTex_.Reset();
            vbuf_.reset();
            ubuf_.reset();
            sampler_.reset();
            frame_.reset();
            swY_.reset();
            swU_.reset();
            swV_.reset();
            swSrb_.reset();
            swLuma_ = swChroma_ = QSize();
            swPipeline_.reset();
            pipeline_ = nullptr;
            if (rhi_->backend() != QRhi::D3D11)
                qFatal("only the Direct3D 11 backend is supported for now");
            const auto* h = static_cast<const QRhiD3D11NativeHandles*>(rhi_->nativeHandles());
            // The decoder thread shares this device with the scene graph.
            ComPtr<ID3D10Multithread> mt;
            if (SUCCEEDED(static_cast<IUnknown*>(h->context)->QueryInterface(IID_PPV_ARGS(&mt))))
                mt->SetMultithreadProtected(TRUE);
            decoder_->setDevice(h->dev);
        }
        // The render target (and possibly its render pass) changed.
        hwPipeline_.reset();
        swPipeline_.reset();
        pipeline_ = nullptr;
    }

    void synchronize(QQuickRhiItem*) override {
        if (auto f = decoder_->frames.take()) {
            frame_ = std::move(*f);
            ++client_->stats.framesRendered;
            const int64_t latency = static_cast<int64_t>(remoteflash::nowUs()) -
                                    static_cast<int64_t>(client_->toLocalUs(frame_->captureTsUs));
            client_->stats.renderLatencyUs += static_cast<uint64_t>(std::max<int64_t>(latency, 0));
        }
    }

    void render(QRhiCommandBuffer* cb) override {
        QRhiResourceUpdateBatch* updates = rhi_->nextResourceUpdateBatch();
        const QSize outSize = renderTarget()->pixelSize();
        const bool draw = frame_ && prepare(updates, outSize);

        cb->beginPass(renderTarget(), Qt::black, {1.0f, 0}, updates);
        if (draw) {
            cb->setGraphicsPipeline(pipeline_);
            cb->setViewport(QRhiViewport(0, 0, float(outSize.width()), float(outSize.height())));
            cb->setShaderResources(srb_);
            const QRhiCommandBuffer::VertexInput vin(vbuf_.get(), 0);
            cb->setVertexInput(0, 1, &vin);
            cb->draw(4);
        }
        cb->endPass();
    }

private:
    // Fullscreen quad, uniform buffer and sampler, shared by both paths.
    void ensureCommon(QRhiResourceUpdateBatch* updates) {
        if (vbuf_)
            return;
        // Triangle strip; position (y up) + texcoord (v down).
        static const float quad[] = {-1, -1, 0, 1, 1, -1, 1, 1, -1, 1, 0, 0, 1, 1, 1, 0};
        vbuf_.reset(rhi_->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer, sizeof(quad)));
        vbuf_->create();
        updates->uploadStaticBuffer(vbuf_.get(), quad);
        ubuf_.reset(rhi_->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer, sizeof(UniformBlock)));
        ubuf_->create();
        sampler_.reset(rhi_->newSampler(QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
                                        QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge));
        sampler_->create();
    }

    bool prepare(QRhiResourceUpdateBatch* updates, const QSize& outSize) {
        const AVFrame* av = frame_->frame;
        ensureCommon(updates);
        if (!vbuf_ || !ubuf_ || !sampler_)
            return false;
        const bool hardware = av->format == AV_PIX_FMT_D3D11;
        if (!(hardware ? prepareHardware(av, updates) : preparePlanar(av, updates)))
            return false;

        // Letterbox: keep the picture's aspect ratio inside the item.
        const double pictureAspect = double(av->width) / double(av->height);
        const double targetAspect = double(outSize.width()) / double(std::max(outSize.height(), 1));
        QMatrix4x4 mvp = rhi_->clipSpaceCorrMatrix();
        if (targetAspect > pictureAspect)
            mvp.scale(float(pictureAspect / targetAspect), 1.0f);
        else
            mvp.scale(1.0f, float(targetAspect / pictureAspect));

        UniformBlock ub{};
        std::copy_n(mvp.constData(), 16, ub.mvp);
        std::copy_n(uvScale_, 4, ub.uvScale);
        ub.misc[0] = 0.0f;  // each view covers exactly one slice
        updates->updateDynamicBuffer(ubuf_.get(), 0, sizeof(ub), &ub);
        return true;
    }

    // D3D11 decoder output: wrap the NV12 texture array slice as two planes.
    bool prepareHardware(const AVFrame* av, QRhiResourceUpdateBatch* updates) {
        (void)updates;
        auto* tex = reinterpret_cast<ID3D11Texture2D*>(av->data[0]);
        const int slice = static_cast<int>(reinterpret_cast<intptr_t>(av->data[1]));
        D3D11_TEXTURE2D_DESC desc{};
        tex->GetDesc(&desc);

        if (nativeTex_.Get() != tex) {
            // A new decoder pool. Holding a reference keeps the pointer
            // comparison above meaningful.
            nativeTex_ = tex;
            slices_.clear();
            slices_.resize(desc.ArraySize);
        }
        if (slice < 0 || slice >= int(slices_.size()))
            return false;
        Slice& s = slices_[size_t(slice)];
        if (!s.srb) {
            // Wrap this slice of the decoder's NV12 texture array as two plane
            // views (R8 luma, RG8 chroma). A view spanning the whole array is
            // rejected by the driver, so each slice gets its own.
            const QSize size(int(desc.Width), int(desc.Height));
            s.y.reset(rhi_->newTextureArray(QRhiTexture::R8, int(desc.ArraySize), size));
            s.uv.reset(rhi_->newTextureArray(QRhiTexture::RG8, int(desc.ArraySize), size / 2));
            s.y->setArrayRange(slice, 1);
            s.uv->setArrayRange(slice, 1);
            const QRhiTexture::NativeTexture native{quint64(quintptr(tex)), 0};
            if (!s.y->createFrom(native) || !s.uv->createFrom(native)) {
                if (!warned_)
                    qWarning("failed to wrap the decoder texture (%ux%u, %u slices, bind flags 0x%x)", desc.Width,
                             desc.Height, desc.ArraySize, desc.BindFlags);
                warned_ = true;
                s = {};
                return false;
            }
            s.srb.reset(rhi_->newShaderResourceBindings());
            s.srb->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(
                    0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, ubuf_.get()),
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, s.y.get(),
                                                          sampler_.get()),
                QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, s.uv.get(),
                                                          sampler_.get()),
            });
            s.srb->create();
        }
        srb_ = s.srb.get();

        if (!hwPipeline_) {
            hwPipeline_.reset(createPipeline(QStringLiteral(":/shaders/nv12.frag.qsb"), srb_));
            if (!hwPipeline_)
                return false;
        }
        pipeline_ = hwPipeline_.get();

        // The texture is padded up to the coded size; sample only the visible part.
        uvScale_[0] = float(av->width) / float(desc.Width);
        uvScale_[1] = float(av->height) / float(desc.Height);
        uvScale_[2] = uvScale_[0];
        uvScale_[3] = uvScale_[1];
        return true;
    }

    // Software decoder output: upload each plane into its own R8 texture. YUV
    // 4:2:0 and 4:4:4 share one shader; only the chroma texture size differs.
    bool preparePlanar(const AVFrame* av, QRhiResourceUpdateBatch* updates) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(av->format));
        if (!desc)
            return false;
        const int chromaWidth = (av->width + (1 << desc->log2_chroma_w) - 1) >> desc->log2_chroma_w;
        const int chromaHeight = (av->height + (1 << desc->log2_chroma_h) - 1) >> desc->log2_chroma_h;
        // The texture is as wide as the row pitch, so the upload is one copy
        // per plane; uvScale discards the padding when sampling.
        const QSize lumaSize(av->linesize[0], av->height);
        const QSize chromaSize(av->linesize[1], chromaHeight);
        if (lumaSize != swLuma_ || chromaSize != swChroma_) {
            swLuma_ = lumaSize;
            swChroma_ = chromaSize;
            auto create = [this](std::unique_ptr<QRhiTexture>& tex, const QSize& size) {
                tex.reset(rhi_->newTexture(QRhiTexture::R8, size));
                return tex->create();
            };
            if (!create(swY_, lumaSize) || !create(swU_, chromaSize) || !create(swV_, chromaSize))
                return false;
            swSrb_.reset();
            swPipeline_.reset();
            pipeline_ = nullptr;
        }
        if (!swY_ || !swU_ || !swV_)
            return false;
        auto upload = [updates](QRhiTexture* tex, const uint8_t* data, int pitch, int rows) {
            if (!data)
                return false;
            const auto size = static_cast<quint32>(pitch) * static_cast<quint32>(rows);
            updates->uploadTexture(tex, QRhiTextureUploadDescription(QRhiTextureUploadEntry(
                                            0, 0, QRhiTextureSubresourceUploadDescription(data, size))));
            return true;
        };
        if (!upload(swY_.get(), av->data[0], av->linesize[0], av->height) ||
            !upload(swU_.get(), av->data[1], av->linesize[1], chromaHeight) ||
            !upload(swV_.get(), av->data[2], av->linesize[2], chromaHeight))
            return false;

        if (!swSrb_) {
            swSrb_.reset(rhi_->newShaderResourceBindings());
            swSrb_->setBindings({
                QRhiShaderResourceBinding::uniformBuffer(
                    0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage, ubuf_.get()),
                QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage, swY_.get(),
                                                          sampler_.get()),
                QRhiShaderResourceBinding::sampledTexture(2, QRhiShaderResourceBinding::FragmentStage, swU_.get(),
                                                          sampler_.get()),
                QRhiShaderResourceBinding::sampledTexture(3, QRhiShaderResourceBinding::FragmentStage, swV_.get(),
                                                          sampler_.get()),
            });
            swSrb_->create();
        }
        srb_ = swSrb_.get();
        if (!swPipeline_) {
            swPipeline_.reset(createPipeline(QStringLiteral(":/shaders/planar.frag.qsb"), srb_));
            if (!swPipeline_)
                return false;
        }
        pipeline_ = swPipeline_.get();

        uvScale_[0] = float(av->width) / float(lumaSize.width());
        uvScale_[1] = float(av->height) / float(lumaSize.height());
        uvScale_[2] = float(chromaWidth) / float(chromaSize.width());
        uvScale_[3] = float(chromaHeight) / float(chromaSize.height());
        return true;
    }

    QRhiGraphicsPipeline* createPipeline(const QString& fragmentShader, QRhiShaderResourceBindings* srb) {
        std::unique_ptr<QRhiGraphicsPipeline> pipeline(rhi_->newGraphicsPipeline());
        pipeline->setTopology(QRhiGraphicsPipeline::TriangleStrip);
        pipeline->setShaderStages({
            {QRhiShaderStage::Vertex, loadShader(QStringLiteral(":/shaders/nv12.vert.qsb"))},
            {QRhiShaderStage::Fragment, loadShader(fragmentShader)},
        });
        QRhiVertexInputLayout layout;
        layout.setBindings({{4 * sizeof(float)}});
        layout.setAttributes({
            {0, 0, QRhiVertexInputAttribute::Float2, 0},
            {0, 1, QRhiVertexInputAttribute::Float2, 2 * sizeof(float)},
        });
        pipeline->setVertexInputLayout(layout);
        pipeline->setShaderResourceBindings(srb);
        pipeline->setRenderPassDescriptor(renderTarget()->renderPassDescriptor());
        pipeline->setSampleCount(renderTarget()->sampleCount());
        if (!pipeline->create()) {
            qWarning("failed to create the video pipeline");
            return nullptr;
        }
        return pipeline.release();
    }

    std::shared_ptr<remoteflash::StreamClient> client_;
    std::shared_ptr<remoteflash::DesktopDecoder> decoder_;
    std::shared_ptr<remoteflash::DecodedFrame> frame_;
    QRhi* rhi_ = nullptr;
    ComPtr<ID3D11Texture2D> nativeTex_;
    std::unique_ptr<QRhiBuffer> vbuf_, ubuf_;
    std::unique_ptr<QRhiSampler> sampler_;
    struct Slice {
        std::unique_ptr<QRhiTexture> y, uv;
        std::unique_ptr<QRhiShaderResourceBindings> srb;
    };
    std::vector<Slice> slices_;  // indexed by array slice of nativeTex_
    // Software (planar) path.
    std::unique_ptr<QRhiTexture> swY_, swU_, swV_;
    std::unique_ptr<QRhiShaderResourceBindings> swSrb_;
    QSize swLuma_, swChroma_;
    float uvScale_[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    QRhiShaderResourceBindings* srb_ = nullptr;
    QRhiGraphicsPipeline* pipeline_ = nullptr;
    bool warned_ = false;
    std::unique_ptr<QRhiGraphicsPipeline> hwPipeline_;
    std::unique_ptr<QRhiGraphicsPipeline> swPipeline_;
};

}  // namespace

VideoItem::VideoItem(QQuickItem* parent)
    : QQuickRhiItem(parent),
      client_(std::make_shared<remoteflash::StreamClient>()),
      decoder_(std::make_shared<remoteflash::DesktopDecoder>(*client_)) {
    client_->setCodecCaps(static_cast<uint8_t>(remoteflash::kCodecCapH264 | remoteflash::kCodecCapHevc |
                                               remoteflash::kCodecCapChroma444));
    client_->setSessionConfig(static_cast<uint32_t>(cfgBitrateMbps_), cfgFps_);
    client_->setClipboardSyncEnabled(cfgClipboardSync_);
    statsTimer_.setInterval(1000);
    connect(&statsTimer_, &QTimer::timeout, this, &VideoItem::updateStats);
    cursorTimer_.setInterval(33);
    connect(&cursorTimer_, &QTimer::timeout, this, &VideoItem::updateCursor);
    clipTimer_.setInterval(250);
    connect(&clipTimer_, &QTimer::timeout, this, &VideoItem::pollClipboard);
    connect(&clipTimer_, &QTimer::timeout, this, &VideoItem::pollFileTransfer);
    clipTimer_.start();

    // Outgoing direction: local copies travel to the host. Suppression is
    // content-based - an echo of a text we applied or already sent is not
    // worth a retransmission, and identical content never needs one anyway.
    connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, this, [this] {
        if (!cfgClipboardSync_)
            return;
        const QString text = QGuiApplication::clipboard()->text();
        if (text.isEmpty() || text == lastClipSet_ || text == lastClipSent_)
            return;
        lastClipSet_.clear();
        lastClipSent_ = text;
        if (client_)
            client_->postClipboardText(text.toUtf8().toStdString());
    });
}

VideoItem::~VideoItem() {
    networkMonitor_.reset();  // stop the interface callbacks before the client goes
    keyboardHook_.stop();
    decoder_->stop();
    client_->stop();
}

void VideoItem::setHost(const QString& host) {
    if (host_ == host)
        return;
    host_ = host;
    emit hostChanged();
    restart();
}

void VideoItem::setPort(int port) {
    if (port_ == port)
        return;
    port_ = port;
    emit portChanged();
    restart();
}

void VideoItem::setPassword(const QString& password) {
    if (password_ == password)
        return;
    password_ = password;
    emit passwordChanged();
    restart();
}

void VideoItem::setRelay(const QString& relay) {
    if (relay_ == relay)
        return;
    relay_ = relay;
    emit relayChanged();
    restart();
}

void VideoItem::setRelayKey(const QString& key) {
    if (relayKey_ == key)
        return;
    relayKey_ = key;
    emit relayKeyChanged();
    restart();
}

void VideoItem::setAccountTicketPath(const QString& path) {
    if (accountTicketPath_ == path)
        return;
    accountTicketPath_ = path;
    emit accountTicketPathChanged();
    restart();
}

void VideoItem::setRemoteId(const QString& id) {
    if (remoteId_ == id)
        return;
    remoteId_ = id;
    emit remoteIdChanged();
    restart();
}

void VideoItem::componentComplete() {
    QQuickRhiItem::componentComplete();
    complete_ = true;
    if (!networkMonitor_) {
        const auto client = client_;
        networkMonitor_ = std::make_unique<NetworkMonitor>([client] { client->notifyNetworkChanged(); });
    }
    restart();
    if (!keyboardHook_.start(client_))
        remoteflash::log::warn("client: keyboard capture thread failed\n");
    updateKeyboardHook();
}

void VideoItem::focusInEvent(QFocusEvent* event) {
    QQuickRhiItem::focusInEvent(event);
    updateKeyboardHook();
}

void VideoItem::focusOutEvent(QFocusEvent* event) {
    QQuickRhiItem::focusOutEvent(event);
    updateKeyboardHook();
    // Whatever was held down must not stick on the host once this window stops
    // owning the keyboard.
    releaseAllKeys();
}

void VideoItem::itemChange(ItemChange change, const ItemChangeData& value) {
    QQuickRhiItem::itemChange(change, value);
    if (change == ItemSceneChange) {
        disconnect(windowActiveConnection_);
        disconnect(windowVisibilityConnection_);
        if (value.window) {
            windowActiveConnection_ =
                connect(value.window, &QWindow::activeChanged, this, [this] { updateKeyboardHook(); });
            windowVisibilityConnection_ =
                connect(value.window, &QWindow::visibilityChanged, this, [this] { updateKeyboardHook(); });
        }
        updateKeyboardHook();
    }
}

bool VideoItem::keyboardCaptureWanted() const {
    const QWindow* w = window();
    // A minimized window can stay the active window, so check it explicitly.
    return complete_ && connected_ && client_ && isVisible() && hasActiveFocus() && w != nullptr && w->isActive() &&
           w->isVisible() && !w->windowStates().testFlag(Qt::WindowMinimized);
}

void VideoItem::updateKeyboardHook() {
    const bool want = keyboardCaptureWanted();
    if (want == captureRequested_)
        return;
    captureRequested_ = want;
    if (want) {
        // The Qt path may have forwarded keys before the hook took over; start
        // from a clean state on the host.
        releaseAllKeys();
        keyboardHook_.setEnabled(true);
    } else {
        // The hook thread releases whatever it still holds.
        keyboardHook_.setEnabled(false);
    }
}

void VideoItem::setCfgBitrateMbps(int v) {
    if (v == cfgBitrateMbps_)
        return;
    cfgBitrateMbps_ = v;
    if (client_)
        client_->setSessionConfig(static_cast<uint32_t>(v), cfgFps_);
    emit sessionConfigChanged();
}

void VideoItem::setCfgFps(int v) {
    if (v == cfgFps_)
        return;
    cfgFps_ = v;
    if (client_)
        client_->setSessionConfig(static_cast<uint32_t>(cfgBitrateMbps_), v);
    emit sessionConfigChanged();
}

void VideoItem::setCfgClipboardSync(bool v) {
    if (v == cfgClipboardSync_)
        return;
    cfgClipboardSync_ = v;
    if (client_)
        client_->setClipboardSyncEnabled(v);
    emit sessionConfigChanged();
}

void VideoItem::sendFile(const QString& path) {
    if (client_ && !path.isEmpty())
        client_->sendFile(path.toStdString());
}

void VideoItem::pollFileTransfer() {
    if (!client_)
        return;
    const uint64_t total = client_->fileBytesTotal.load();
    const uint64_t done = client_->fileBytesDone.load();
    const QString name = QString::fromStdString(client_->currentFileName());
    const bool active = !name.isEmpty();
    const double progress = total > 0 ? static_cast<double>(done) / static_cast<double>(total) : 0.0;
    const int queued = static_cast<int>(client_->fileQueueCount.load());
    if (active != fileActive_ || name != fileName_ || std::abs(progress - fileProgress_) > 0.001 ||
        queued != fileQueued_) {
        fileActive_ = active;
        fileName_ = name;
        fileProgress_ = progress;
        fileQueued_ = queued;
        emit fileTransferChanged();
    }
}

void VideoItem::pollClipboard() {
    if (!client_)
        return;
    while (auto update = client_->fetchClipboardUpdate()) {
        if (!cfgClipboardSync_) {
            client_->reportClipboardResult(update->clock, remoteflash::ClipStatus::Denied);
            continue;
        }
        if (update->mode == static_cast<uint8_t>(remoteflash::ClipMode::Clear)) {
            lastClipSet_.clear();
            lastClipSent_.clear();
            QGuiApplication::clipboard()->clear();
        } else {
            lastClipSet_ = QString::fromStdString(update->utf8);
            lastClipSent_.clear();
            QGuiApplication::clipboard()->setText(lastClipSet_);
        }
        client_->reportClipboardResult(update->clock, remoteflash::ClipStatus::Applied);
    }
}

void VideoItem::sendMouseMove(float x, float y) {
    if (client_)
        client_->postMouseMove(x, y);
}
void VideoItem::sendMouseButton(int button, bool down, float x, float y) {
    if (client_)
        client_->postMouseButton(button, down, x, y);
}
void VideoItem::sendWheel(int dxUnits, int dyUnits, float x, float y) {
    if (client_)
        client_->postWheel(dxUnits, dyUnits, x, y);
}

void VideoItem::sendKey(int nativeScanCode, bool down) {
    // While the hook owns the keyboard, anything that still reaches Qt came
    // from SendInput (host paste, same-desktop loopback); never send it back.
    if (keyboardHook_.active())
        return;
    // Qt's native scan code is the physical key, so left/right modifiers stay
    // distinct across layouts. Qt 6 encodes the E0 prefix in the high byte
    // (0xE0xx); older releases used 0x100.
    const uint8_t scan = static_cast<uint8_t>(nativeScanCode & 0xFF);
    const bool extended = (nativeScanCode & 0xE000) == 0xE000 || (nativeScanCode & 0x100) != 0;
    forwardKey(scan, extended, down);
}

bool VideoItem::forwardKey(int scanCode, bool extended, bool down) {
    const uint8_t scan = static_cast<uint8_t>(scanCode & 0xFF);
    const auto usage = remoteflash::hidScanToUsage(scan, extended);
    if (!usage)
        return false;
    // Forward only real state changes. A loopback session (client and host on
    // one desktop) would otherwise receive the host's own injected keys and
    // send them straight back. Repeats are generated by the host.
    if (down) {
        if (!pressedKeys_.insert(*usage).second)
            return true;
    } else if (pressedKeys_.erase(*usage) == 0) {
        return false;
    }
    if (client_)
        client_->postKey(remoteflash::kHidPageKeyboard, *usage, down);
    return true;
}

void VideoItem::releaseAllKeys() {
    pressedKeys_.clear();
    if (client_)
        client_->postReleaseAll();
}

void VideoItem::pasteClipboard() {
    if (client_)
        client_->postPaste();
}

void VideoItem::respondHostKey(bool accept) {
    if (client_)
        client_->respondHostKey(accept);
}

void VideoItem::setForceRelay(bool force) {
    if (forceRelay_ == force)
        return;
    forceRelay_ = force;
    emit forceRelayChanged();
    restart();
}

void VideoItem::restart() {
    if (!complete_)
        return;
    // Stop forwarding before the session this thread feeds is torn down.
    if (captureRequested_) {
        captureRequested_ = false;
        keyboardHook_.setEnabled(false);
    }
    decoder_->stop();
    client_->stop();
    statsTimer_.stop();
    cursorTimer_.stop();
    client_->stats.rttUs = -1;
    client_->stats.cursorVisible = false;
    client_->stats.videoWidth = 0;
    client_->stats.videoHeight = 0;
    const bool hadStreamStats =
        connected_ || failReason_ != 0 || decodedFps_ != 0 || bitrateMbps_ != 0.0 || rttMs_ != -1.0;
    connected_ = false;
    failReason_ = 0;
    if (hostKeyPending_) {
        hostKeyPending_ = false;
        hostKeyFingerprint_.clear();
        hostKeyTarget_.clear();
        emit hostKeyPromptChanged();
    }
    updateKeyboardHook();
    decodedFps_ = 0;
    bitrateMbps_ = 0.0;
    rttMs_ = -1.0;
    if (hadStreamStats)
        emit streamStatsChanged();
    if (videoWidth_ != 0 || videoHeight_ != 0) {
        videoWidth_ = 0;
        videoHeight_ = 0;
        emit videoSizeChanged();
    }
    if (cursorVisible_) {
        cursorVisible_ = false;
        emit cursorChanged();
    }
    if ((host_.isEmpty() && remoteId_.isEmpty()) || port_ <= 0 || port_ > 65535 || password_.isEmpty())
        return;
    // The ticket file is owned by the control center, which rewrites it before
    // the ticket expires. The session reloads it at start and periodically, so
    // a long session can reconnect without an expired credential.
    client_->setRelayCredential(relayKey_.toStdString(), {});
    client_->setAccountTicketFile(accountTicketPath_.toStdString());
    // Runs on the decode thread; update() must be called on the GUI thread.
    const auto onFrame = [this] { QMetaObject::invokeMethod(this, &QQuickItem::update, Qt::QueuedConnection); };
    if (client_->start(host_.toStdString(), static_cast<uint16_t>(port_), password_.toStdString(), relay_.toStdString(),
                       remoteId_.toStdString(), forceRelay_)) {
        decoder_->start(onFrame);
        statsTimer_.start();
        cursorTimer_.start();
    }
}

void VideoItem::updateStats() {
    auto& s = client_->stats;
    // First-contact direct connection: mirror the session's prompt so the
    // overlay can show the fingerprint before anything is opened.
    const auto prompt = client_->hostKeyPrompt();
    const QString fingerprint = prompt ? QString::fromStdString(prompt->fingerprint) : QString();
    const QString target = prompt ? QString::fromStdString(prompt->target) : QString();
    if (prompt.has_value() != hostKeyPending_ || fingerprint != hostKeyFingerprint_ || target != hostKeyTarget_) {
        hostKeyPending_ = prompt.has_value();
        hostKeyFingerprint_ = fingerprint;
        hostKeyTarget_ = target;
        emit hostKeyPromptChanged();
    }
    const uint64_t decoded = s.framesDecoded.exchange(0);
    const uint64_t rendered = s.framesRendered.exchange(0);
    const double mbps = double(s.bytes.exchange(0)) * 8 / 1e6;
    const double decodeMs = decoded ? double(s.decodeTimeUs.exchange(0)) / 1000.0 / double(decoded) : 0;
    const double decodedLatMs = decoded ? double(s.decodedLatencyUs.exchange(0)) / 1000.0 / double(decoded) : 0;
    const double renderLatMs = rendered ? double(s.renderLatencyUs.exchange(0)) / 1000.0 / double(rendered) : 0;
    const qint64 rtt = s.rttUs.load();
    const bool connected = s.activated.load();
    const int failReason = s.failReason.load();
    const int decodedFps = static_cast<int>(std::min<uint64_t>(decoded, 100000));
    const double rttMs = rtt < 0 ? -1.0 : double(rtt) / 1000.0;
    if (!connectedEventEmitted_ && connected && !connected_) {
        connectedEventEmitted_ = true;
        remoteflash::log::event("connected");
    }
    if (connected != connected_ || failReason != failReason_ || decodedFps != decodedFps_ || mbps != bitrateMbps_ ||
        rttMs != rttMs_) {
        const bool connectionChanged = connected != connected_;
        connected_ = connected;
        failReason_ = failReason;
        decodedFps_ = decodedFps;
        bitrateMbps_ = mbps;
        rttMs_ = rttMs;
        if (connectionChanged)
            updateKeyboardHook();
        emit streamStatsChanged();
    }

    const QString pathName = [&s] {
        switch (s.pathKind.load()) {
        case 0: return QStringLiteral("relay udp");
        case 1: return QStringLiteral("direct udp");
        case 2: return QStringLiteral("tcp");
        default: return QStringLiteral("-");
        }
    }();
    const QString stall = s.udpMediaStalled.load() ? QStringLiteral(" (udp stalled)") : QString();
    statsText_ = QStringLiteral(
                     "decoded %1 fps | rendered %2 fps | %3 Mbps | decode %4 ms\n"
                     "capture->decoded %5 ms | capture->render %6 ms | rtt %7 ms | lost packets %8 | lost frames %9 | "
                     "nacks %10 | backlog drops %11\n"
                     "path %12 | quality %13/1000 | loss %14 | jitter %15 ms%16")
                     .arg(decoded)
                     .arg(rendered)
                     .arg(mbps, 0, 'f', 1)
                     .arg(decodeMs, 0, 'f', 2)
                     .arg(decodedLatMs, 0, 'f', 2)
                     .arg(renderLatMs, 0, 'f', 2)
                     .arg(rtt < 0 ? QStringLiteral("-") : QString::number(double(rtt) / 1000.0, 'f', 2))
                     .arg(s.packetsLost.load())
                     .arg(s.lossEvents.load())
                     .arg(s.nacksSent.load())
                     .arg(s.backlogDrops.load())
                     .arg(pathName)
                     .arg(s.qualityScore.load())
                     .arg(QStringLiteral("%1%%").arg(double(s.pathLossPermille.load()) / 10.0, 0, 'f', 1))
                     .arg(double(s.jitterUs.load()) / 1000.0, 0, 'f', 1)
                     .arg(stall);
    emit statsTextChanged();
    while (auto paste = client_->fetchPasteResult()) {
        if (paste->status != remoteflash::PasteStatus::Committed)
            remoteflash::log::warn("clipboard: paste op %llu failed (status %u)\n",
                                   static_cast<unsigned long long>(paste->seq), static_cast<unsigned>(paste->status));
    }
    while (auto result = client_->fetchClipResult()) {
        if (result->status != static_cast<uint8_t>(remoteflash::ClipStatus::Applied))
            remoteflash::log::warn("clipboard: host could not apply clock %llu (status %u)\n",
                                   static_cast<unsigned long long>(result->clock), result->status);
    }
    remoteflash::log::info("%s\n", qPrintable(QString(statsText_).replace(QLatin1Char('\n'), QStringLiteral(" | "))));
    std::fflush(stdout);
}

void VideoItem::updateCursor() {
    auto& s = client_->stats;
    const double x = static_cast<double>(s.cursorX.load()) / 65535.0;
    const double y = static_cast<double>(s.cursorY.load()) / 65535.0;
    const bool visible = s.cursorVisible.load();
    const int shape = static_cast<int>(s.cursorShape.load());
    if (x != cursorX_ || y != cursorY_ || visible != cursorVisible_ || shape != cursorShape_) {
        cursorX_ = x;
        cursorY_ = y;
        cursorVisible_ = visible;
        cursorShape_ = shape;
        emit cursorChanged();
    }
    const int w = s.videoWidth.load();
    const int h = s.videoHeight.load();
    if (w != videoWidth_ || h != videoHeight_) {
        videoWidth_ = w;
        videoHeight_ = h;
        emit videoSizeChanged();
    }
}

QQuickRhiItemRenderer* VideoItem::createRenderer() {
    return new VideoRenderer(client_, decoder_);
}
