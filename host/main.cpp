#include <windows.h>
#include <shlobj.h>
#include <timeapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

extern "C" {
#include <libavutil/frame.h>
}

#include "dxgi_capture.h"
#include "ffmpeg_encoder.h"
#include "nv12_converter.h"
#include "remoteflash/adaptive.h"
#include "remoteflash/clock.h"
#include "remoteflash/crypto.h"
#include "remoteflash/packetizer.h"
#include "remoteflash/protocol.h"
#include "remoteflash/relay_protocol.h"
#include "remoteflash/reliable.h"
#include "remoteflash/replay_window.h"
#include "remoteflash/uv_socket.h"

using namespace remoteflash;
using Microsoft::WRL::ComPtr;

namespace {

std::atomic<bool> g_run{true};

// Client-driven session configuration (SessionConfig reliable message). Zero
// means "no client preference"; the host's own configured limits always stay
// the upper bound. Clipboard sync can be disabled per session.
std::atomic<uint32_t> g_clientCapBitrateMbps{0};
std::atomic<int> g_clientCapFps{0};
std::atomic<bool> g_clipEnabled{false};  // until client config arrives

BOOL WINAPI onConsoleCtrl(DWORD) {
    g_run = false;
    return TRUE;
}

struct Options {
    uint16_t port = kDefaultPort;
    int fps = 144;
    int bitrateMbps = 30;
    Codec codec = Codec::Hevc;
    int monitor = 0;
    bool adaptive = true;
    std::string pin;
    std::string relay;
    std::string id;
    bool forceRelay = false;
};

bool parseArgs(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const char* v = i + 1 < argc ? argv[i + 1] : nullptr;
        if (a == "--port" && v)
            o.port = static_cast<uint16_t>(std::atoi(argv[++i]));
        else if (a == "--fps" && v)
            o.fps = std::atoi(argv[++i]);
        else if (a == "--bitrate" && v)
            o.bitrateMbps = std::atoi(argv[++i]);
        else if (a == "--monitor" && v)
            o.monitor = std::atoi(argv[++i]);
        else if (a == "--codec" && v) {
            const std::string c = argv[++i];
            if (c == "h264")
                o.codec = Codec::H264;
            else if (c == "hevc")
                o.codec = Codec::Hevc;
            else
                return false;
        } else if (a == "--pin" && v)
            o.pin = argv[++i];
        else if (a == "--relay" && v)
            o.relay = argv[++i];
        else if (a == "--id" && v)
            o.id = argv[++i];
        else if (a == "--no-adaptive")
            o.adaptive = false;
        else if (a == "--force-relay")
            o.forceRelay = true;
        else
            return false;
    }
    if (!o.pin.empty()) {
        if (o.pin.size() != 6)
            return false;
        for (char c : o.pin)
            if (c < '0' || c > '9')
                return false;
    }
    if (!o.id.empty()) {
        if (o.id.size() != remoteflash::relay::kIdSize || !remoteflash::relay::validId(o.id.c_str()))
            return false;
    }
    if (o.forceRelay && o.relay.empty())
        return false;
    return o.fps > 0 && o.fps <= 1000 && o.bitrateMbps > 0 && o.port != 0;
}

// The last few encoded frames, kept so NACKed fragments can be retransmitted.
struct SendStore {
    std::atomic<uint64_t> retransmits{0};
    std::atomic<uint64_t> nacksUnknownFrame{0};
    struct Frame {
        FrameInfo info;
        uint32_t frameSize = 0;
        uint16_t fragCount = 0;
        std::vector<uint8_t> data;
        std::vector<uint64_t> nackedAtUs;
    };

    std::mutex m;
    std::deque<Frame> frames;

    void push(const FrameInfo& info, std::span<const uint8_t> data) {
        std::lock_guard lk(m);
        auto& f = frames.emplace_back();
        f.info = info;
        f.frameSize = static_cast<uint32_t>(data.size());
        f.fragCount = static_cast<uint16_t>((data.size() + kMaxVideoPayload - 1) / kMaxVideoPayload);
        f.data.assign(data.begin(), data.end());
        f.nackedAtUs.assign(f.fragCount, 0);
        while (frames.size() > 64)
            frames.pop_front();
    }

    // Retransmits every missing fragment once. Returns how many were sent.
    int retransmit(uint32_t frameId, uint16_t fragCount, std::span<const uint8_t> bitmap, const Endpoint& to,
                   UvSocket& sock, uint16_t session, std::atomic<uint64_t>& seq, const CryptoKey& key) {
        std::lock_guard lk(m);
        for (auto& f : frames) {
            if (f.info.frameId != frameId)
                continue;
            if (fragCount != f.fragCount)
                return 0;
            int sent = 0;
            uint8_t buf[kMaxDatagram];
            const uint64_t now = nowUs();
            for (uint16_t i = 0; i < f.fragCount; ++i) {
                if (i / 8 >= bitmap.size() || !(bitmap[i / 8] & uint8_t(1u << (i % 8))))
                    continue;
                // A retransmit may itself be lost; allow another one once the
                // previous one has had time to arrive.
                if (f.nackedAtUs[i] != 0 && now - f.nackedAtUs[i] < 5'000)
                    continue;
                f.nackedAtUs[i] = now;
                const size_t n = buildFragment(buf, f.info, f.frameSize, i, f.fragCount, session, seq++, f.data);
                uint8_t encrypted[kMaxDatagram];
                const size_t encryptedLen = n ? encryptDatagram(encrypted, {buf, n}, key) : 0;
                if (encryptedLen) {
                    sock.send(to, {encrypted, encryptedLen});
                    ++sent;
                }
            }
            retransmits += static_cast<uint64_t>(sent);
            return sent;
        }
        ++nacksUnknownFrame;
        return 0;
    }
};

// Written by the network thread, read by the pipeline thread.
struct ClientState {
    std::mutex m;
    std::optional<Endpoint> endpoint;
    uint64_t lastHelloUs = 0;
    bool keyRequested = false;
    std::optional<uint32_t> lastFrameId;
    bool encrypted = false;  // an authenticated encrypted control packet has arrived
    CryptoKey txKey{};
    Feedback feedback{};
    uint64_t feedbackSeq = 0;
};

constexpr uint64_t kClientTimeoutUs = 3'000'000;

std::atomic<uint64_t> g_inpMoves{0}, g_inpButtons{0}, g_inpKeys{0};

// Injects one input event. Mouse coordinates are normalized over the captured
// monitor whose position in the virtual desktop is `mon`.
void injectInput(const InputEvent& e, const RECT& mon) {
    INPUT in{};
    switch (e.type) {
    case InputType::MouseMove:
    case InputType::MouseButton: {
        const LONG vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const LONG vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const LONG mw = mon.right - mon.left, mh = mon.bottom - mon.top;
        const LONG px = mon.left + static_cast<LONG>(static_cast<int64_t>(e.x) * mw / 65535);
        const LONG py = mon.top + static_cast<LONG>(static_cast<int64_t>(e.y) * mh / 65535);
        const LONG ax = static_cast<LONG>((static_cast<int64_t>(px) - vx) * 65535 / (vw - 1));
        const LONG ay = static_cast<LONG>((static_cast<int64_t>(py) - vy) * 65535 / (vh - 1));
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        in.mi.dx = ax;
        in.mi.dy = ay;
        if (e.type == InputType::MouseMove) {
            SendInput(1, &in, sizeof(in));
            return;
        }
        if (e.button > 4)
            return;
        static const DWORD down[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN,
                                     MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
        static const DWORD up[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_XUP,
                                   MOUSEEVENTF_XUP};
        INPUT seq[2];
        seq[0] = in;
        INPUT& click = seq[1];
        click = INPUT{};
        click.type = INPUT_MOUSE;
        click.mi.dwFlags = e.down ? down[e.button] : up[e.button];
        click.mi.mouseData = e.button >= 3 ? (e.button == 3 ? XBUTTON1 : XBUTTON2) : 0;
        SendInput(2, seq, sizeof(INPUT));
        return;
    }
    case InputType::Wheel:
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = static_cast<DWORD>(static_cast<long>(e.wheel) * WHEEL_DELTA / 120);
        SendInput(1, &in, sizeof(in));
        return;
    case InputType::Key:
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = static_cast<WORD>(e.scan & 0xff);
        in.ki.dwFlags = KEYEVENTF_SCANCODE;
        if (e.scan & 0xff00)
            in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        if (!e.down)
            in.ki.dwFlags |= KEYEVENTF_KEYUP;
        SendInput(1, &in, sizeof(in));
        return;
    }
}

std::vector<uint32_t> renderCursorPixels(HCURSOR cursor) {
    const int w = std::max(1, GetSystemMetrics(SM_CXCURSOR));
    const int h = std::max(1, GetSystemMetrics(SM_CYCURSOR));
    std::vector<uint32_t> pixels(size_t(w) * size_t(h));
    HDC screen = GetDC(nullptr);
    if (!screen)
        return {};
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    if (!dc || !bmp) {
        if (bmp)
            DeleteObject(bmp);
        if (dc)
            DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return {};
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    PatBlt(dc, 0, 0, w, h, BLACKNESS);
    if (!DrawIconEx(dc, 0, 0, cursor, w, h, 0, nullptr, DI_NORMAL)) {
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return {};
    }

    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    if (GetDIBits(dc, bmp, 0, static_cast<UINT>(h), pixels.data(), &info, DIB_RGB_COLORS) == 0)
        pixels.clear();
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return pixels;
}

uint8_t systemCursorShape(HCURSOR cursor) {
    struct Entry {
        LPCSTR resource;
        CursorShape shape;
        std::vector<uint32_t> pixels;
    };
    static Entry entries[] = {
        {IDC_ARROW, CursorShape::Arrow, {}},
        {IDC_IBEAM, CursorShape::IBeam, {}},
        {IDC_WAIT, CursorShape::Wait, {}},
        {IDC_CROSS, CursorShape::Cross, {}},
        {IDC_HAND, CursorShape::Hand, {}},
        {IDC_NO, CursorShape::No, {}},
        {IDC_SIZEALL, CursorShape::SizeAll, {}},
        {IDC_SIZENS, CursorShape::SizeNS, {}},
        {IDC_SIZEWE, CursorShape::SizeWE, {}},
        {IDC_SIZENWSE, CursorShape::SizeNWSE, {}},
        {IDC_SIZENESW, CursorShape::SizeNESW, {}},
        {IDC_APPSTARTING, CursorShape::AppStarting, {}},
        {IDC_HELP, CursorShape::Help, {}},
        {IDC_UPARROW, CursorShape::UpArrow, {}},
    };
    static HCURSOR cachedCursor = nullptr;
    static uint8_t cachedShape = static_cast<uint8_t>(CursorShape::Arrow);
    if (cursor == cachedCursor)
        return cachedShape;

    const std::vector<uint32_t> current = renderCursorPixels(cursor);
    uint8_t shape = static_cast<uint8_t>(CursorShape::Arrow);
    if (!current.empty()) {
        for (Entry& e : entries) {
            if (e.pixels.empty()) {
                if (HCURSOR system = LoadCursor(nullptr, e.resource))
                    e.pixels = renderCursorPixels(system);
            }
            if (!e.pixels.empty() && e.pixels == current) {
                shape = static_cast<uint8_t>(e.shape);
                break;
            }
        }
    }
    cachedCursor = cursor;
    cachedShape = shape;
    return shape;
}

// The device id is the host's public rendezvous handle at the relay. It is
// generated once and persisted, so it survives restarts; a live collision at
// the relay is the only reason it ever changes.
std::string deviceIdPath() {
    const char* appdata = std::getenv("APPDATA");
    if (!appdata)
        return {};
    return std::string(appdata) + "\\remoteflash\\device.id";
}

std::string generateDeviceId() {
    // 9 digits, never starting with 0, so every value is exactly kIdSize long.
    std::string id(remoteflash::relay::kIdSize, '0');
    id[0] = static_cast<char>('1' + cryptoRandomUniform(9));
    for (size_t i = 1; i < remoteflash::relay::kIdSize; ++i)
        id[i] = static_cast<char>('0' + cryptoRandomUniform(10));
    return id;
}

bool persistDeviceId(const std::string& id) {
    const std::string path = deviceIdPath();
    if (path.empty())
        return false;
    const std::string dir = path.substr(0, path.find_last_of("\\"));
    CreateDirectoryA(dir.c_str(), nullptr);
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
        std::fwrite(id.data(), 1, id.size(), f);
        std::fclose(f);
        return true;
    }
    return false;
}

std::string loadOrCreateDeviceId() {
    const std::string path = deviceIdPath();
    if (!path.empty()) {
        if (FILE* f = std::fopen(path.c_str(), "rb")) {
            char buf[32] = {};
            const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
            std::fclose(f);
            if (n >= remoteflash::relay::kIdSize && remoteflash::relay::validId(buf))
                return std::string(buf, remoteflash::relay::kIdSize);
        }
    }
    std::string id = generateDeviceId();
    persistDeviceId(id);
    return id;
}

// Clipboard sync shared between the clipboard thread (which owns all user32
// clipboard interaction) and the network thread (which owns the reliable
// transport). Texts on the wire are UTF-8; lastKnown echoes are suppressed by
// content comparison, which covers both directions with one mechanism.
struct ClipboardState {
    std::mutex m;
    std::deque<std::string> outgoing;  // local copies awaiting transmission
    std::deque<std::string> incoming;  // remote texts awaiting local application
    std::string lastKnown;             // utf8 of the newest known content, either direction
};

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::optional<std::string> readClipboardUtf8() {
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(50);
            continue;
        }
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (!h) {
            CloseClipboard();
            return std::string();  // no text on the clipboard right now
        }
        const auto* w = static_cast<const wchar_t*>(GlobalLock(h));
        std::string out = w ? wideToUtf8(w) : std::string();
        if (w)
            GlobalUnlock(h);
        CloseClipboard();
        return out;
    }
    return std::nullopt;  // clipboard stayed busy; skip this round
}

void writeClipboardUtf8(const std::string& utf8) {
    const std::wstring w = utf8ToWide(utf8);
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (!OpenClipboard(nullptr)) {
            Sleep(50);
            continue;
        }
        EmptyClipboard();
        const size_t bytes = (w.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (mem) {
            void* p = GlobalLock(mem);
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);  // ownership passes to the clipboard
        }
        CloseClipboard();
        return;
    }
}

// Incoming file transfer state. Files land in a fixed directory under the
// user's Downloads folder; names are sanitized to a bare filename and
// deduplicated. Chunks arrive as independent reliable messages in any order
// and are written by offset, so nothing here cares about sequencing.
struct IncomingFile {
    std::ofstream out;
    uint32_t chunkCount = 0;
    uint64_t fileSize = 0;
    uint32_t received = 0;
    std::vector<uint64_t> bitmap;
    uint64_t lastTouchedUs = 0;
    std::string displayName;
};

std::filesystem::path receiveDir() {
    wchar_t* wide = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &wide)) && wide) {
        dir = std::filesystem::path(wide) / L"remoteflash";
        CoTaskMemFree(wide);
    } else {
        dir = std::filesystem::temp_directory_path() / L"remoteflash";
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::string sanitizeFileName(const std::string& raw) {
    // Strip any path components the sender may have included - only the bare
    // name is meaningful, and separators are a traversal hazard.
    std::string name;
    for (const char c : raw) {
        if (c == '/' || c == '\\' || c == ':' || c < 32) {
            name.clear();  // everything before a separator was a directory
            continue;
        }
        name.push_back(c);
    }
    if (name.empty() || name == "." || name == "..")
        name = "remoteflash-file";
    return name;
}

std::filesystem::path dedupePath(const std::filesystem::path& dir, const std::string& name) {
    const std::filesystem::path base = dir / utf8ToWide(name);
    if (!std::filesystem::exists(base))
        return base;
    const std::wstring stem = base.stem().wstring();
    const std::wstring ext = base.extension().wstring();
    for (int i = 1; i < 100; ++i) {
        std::filesystem::path candidate = dir / (stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (!std::filesystem::exists(candidate))
            return candidate;
    }
    return base;  // overwrite is better than silently dropping the file
}

void handleFileMeta(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p) {
    // fileId(4) chunkCount(4) fileSize(8) nameLen(2) name(utf8)
    if (p.size() < 18)
        return;
    auto rd32 = [&](size_t off) {
        uint32_t v;
        std::memcpy(&v, p.data() + off, 4);
        return v;
    };
    const uint32_t fileId = rd32(0);
    const uint32_t chunkCount = rd32(4);
    uint64_t fileSize;
    std::memcpy(&fileSize, p.data() + 8, 8);
    uint16_t nameLen;
    std::memcpy(&nameLen, p.data() + 16, 2);
    if (nameLen == 0 || nameLen > remoteflash::kFileMetaMaxName || p.size() < 18ull + nameLen)
        return;
    if (fileSize > 64ull * 1024 * 1024 * 1024)  // sanity cap, far beyond any realistic transfer
        return;
    const std::string name = sanitizeFileName(std::string(reinterpret_cast<const char*>(p.data() + 18), nameLen));
    const uint64_t expectedChunks = fileSize == 0 ? 0 : (fileSize + remoteflash::kFileChunkSize - 1) / remoteflash::kFileChunkSize;
    if (chunkCount != expectedChunks)
        return;  // inconsistent sender; refuse rather than write garbage

    IncomingFile f;
    f.chunkCount = chunkCount;
    f.fileSize = fileSize;
    f.bitmap.resize((chunkCount + 63) / 64, 0);
    f.displayName = name;
    f.lastTouchedUs = nowUs();
    const std::filesystem::path path = dedupePath(receiveDir(), name);
    f.out.open(path, std::ios::binary | std::ios::trunc);
    if (!f.out)
        return;
    if (fileSize > 0) {
        // Pre-size so out-of-order chunks never extend the file wrongly.
        f.out.seekp(static_cast<std::streamoff>(fileSize) - 1);
        f.out.put('\0');
    }
    std::fprintf(stderr, "file transfer: receiving %s (%llu bytes, %u chunks) -> %ls\n", name.c_str(),
                 static_cast<unsigned long long>(fileSize), chunkCount, path.filename().wstring().c_str());
    files[fileId] = std::move(f);
    if (chunkCount == 0) {
        files[fileId].out.close();
        std::fprintf(stderr, "file transfer: %s complete (empty file)\n", name.c_str());
        files.erase(fileId);
    }
}

void handleFileChunk(std::unordered_map<uint32_t, IncomingFile>& files, std::span<const uint8_t> p) {
    // fileId(4) chunkIndex(4) data(...)
    if (p.size() < 8)
        return;
    uint32_t fileId, chunkIndex;
    std::memcpy(&fileId, p.data(), 4);
    std::memcpy(&chunkIndex, p.data() + 4, 4);
    const auto it = files.find(fileId);
    if (it == files.end())
        return;
    IncomingFile& f = it->second;
    if (chunkIndex >= f.chunkCount)
        return;
    const std::span<const uint8_t> data = p.subspan(8);
    const size_t expected = chunkIndex == f.chunkCount - 1
                                ? static_cast<size_t>(f.fileSize - static_cast<uint64_t>(chunkIndex) * remoteflash::kFileChunkSize)
                                : remoteflash::kFileChunkSize;
    if (data.size() != expected)
        return;
    const uint64_t bit = 1ull << (chunkIndex % 64);
    if (f.bitmap[chunkIndex / 64] & bit)
        return;  // duplicate chunk message
    f.out.seekp(static_cast<std::streamoff>(static_cast<uint64_t>(chunkIndex) * remoteflash::kFileChunkSize));
    f.out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    f.out.flush();
    f.bitmap[chunkIndex / 64] |= bit;
    ++f.received;
    f.lastTouchedUs = nowUs();
    if (f.received == f.chunkCount) {
        f.out.close();
        std::fprintf(stderr, "file transfer: %s complete (%llu bytes)\n", f.displayName.c_str(),
                     static_cast<unsigned long long>(f.fileSize));
        files.erase(it);
    }
}

void clipboardThread(ClipboardState& clip) {
    DWORD lastSeq = 0;
    while (g_run) {
        // Apply incoming remote texts first, so the echo they cause is
        // suppressed by lastKnown when the sequence number moves.
        {
            std::lock_guard lk(clip.m);
            while (!clip.incoming.empty()) {
                const std::string text = std::move(clip.incoming.front());
                clip.incoming.pop_front();
                if (!g_clipEnabled.load())
                    continue;
                clip.lastKnown = text;
                writeClipboardUtf8(text);
            }
        }
        const DWORD seq = GetClipboardSequenceNumber();
        if (seq != lastSeq) {
            lastSeq = seq;
            if (const auto text = readClipboardUtf8()) {
                std::lock_guard lk(clip.m);
                if (!g_clipEnabled.load()) {
                    clip.lastKnown = *text;  // track silently: no sync, but no backlog when re-enabled
                } else if (*text != clip.lastKnown && !text->empty() && text->size() <= remoteflash::kClipboardMaxBytes) {
                    clip.lastKnown = *text;
                    clip.outgoing.push_back(*text);
                    while (clip.outgoing.size() > 4)
                        clip.outgoing.pop_front();
                } else {
                    clip.lastKnown = *text;  // still track it, or every unrelated change re-triggers
                }
            }
        }
        Sleep(400);
    }
}

void networkThread(UvSocket& sock, uint16_t hostPort, ClientState& state, SendStore& store, uint16_t session,
                   std::atomic<uint64_t>& videoSeq, RECT monRect, const KeyPair& hostKeys, const std::string& pin,
                   std::optional<Endpoint> relayEp, std::string deviceId, bool forceRelay, ClipboardState& clip) {
    uint8_t plain[kMaxDatagram + 64];
    uint64_t seq = 0;
    std::deque<uint32_t> seenIds;
    std::unordered_set<uint32_t> seenSet;
    SessionKeys keys;
    CryptoKey clientPublic{};
    bool haveKeys = false;
    ReplayWindow controlReplay;

    auto sendPayload = [&](const Endpoint& to, std::span<const uint8_t> payload, bool encrypt) {
        uint8_t plainOut[1024];
        ByteWriter w(plainOut);
        write(w, PacketHeader{Channel::Control, 0, 0, seq++});
        w.putBytes(payload);
        if (!w.ok())
            return false;
        if (!encrypt) {
            sock.send(to, {plainOut, w.size()});
            return true;
        }
        if (!haveKeys)
            return false;
        uint8_t encryptedOut[1100];
        const size_t n = encryptDatagram(encryptedOut, {plainOut, w.size()}, keys.tx);
        if (n == 0)
            return false;
        sock.send(to, {encryptedOut, n});
        return true;
    };
    auto sendMessage = [&](const Endpoint& to, const auto& msg, bool encrypt) {
        uint8_t payload[256];
        ByteWriter w(payload);
        write(w, msg);
        return w.ok() && sendPayload(to, {payload, w.size()}, encrypt);
    };
    // Token-bound forwarding: the master pushes a PairOffer when a client
    // pairs with us, carrying the pairing token and the forwarder that will
    // carry the traffic. We present the token in Bind datagrams until the
    // session traffic itself keeps the binding alive.
    std::optional<Endpoint> forwarderEp;
    uint8_t pairToken[remoteflash::relay::kTokenSize] = {};
    uint64_t pairOfferUs = 0, lastBindUs = 0;

    auto updateHello = [&](const Hello& h, const Endpoint& from) {
        std::lock_guard lk(state.m);
        if (state.endpoint != from) {
            // Hole punching: during the transition hellos arrive both relayed
            // and direct. The direct path always wins; relayed hellos must not
            // steal the endpoint back.
            const bool fromRelay = forwarderEp && from == *forwarderEp;
            const bool haveDirect = state.endpoint && !(forwarderEp && *state.endpoint == *forwarderEp);
            if (!(fromRelay && haveDirect)) {
                std::printf("client connected: %s\r\n", from.toString().c_str());
                state.endpoint = from;
                state.keyRequested = true;
            }
        }
        state.lastHelloUs = nowUs();
        state.keyRequested |= (h.flags & kHelloRequestKeyFrame) != 0;
        state.lastFrameId = (h.flags & kHelloHasLastFrame) ? std::optional(h.lastFrameId) : std::nullopt;
    };

    uint64_t lastCursorPollUs = 0, lastCursorSendUs = 0;
    uint16_t lastCursorX = 0, lastCursorY = 0;
    uint8_t lastCursorVisible = 0xff, lastCursorShape = 0xff;
    auto pollCursor = [&] {
        const uint64_t now = nowUs();
        if (now - lastCursorPollUs < 33'000)
            return;
        lastCursorPollUs = now;
        Endpoint target;
        bool encrypted = false;
        {
            std::lock_guard lk(state.m);
            if (state.endpoint && state.encrypted) {
                target = *state.endpoint;
                encrypted = true;
            }
        }
        if (!encrypted)
            return;
        CURSORINFO cursorInfo{};
        cursorInfo.cbSize = sizeof(cursorInfo);
        if (!GetCursorInfo(&cursorInfo))
            return;
        const POINT pt = cursorInfo.ptScreenPos;
        const LONG w = std::max<LONG>(1, monRect.right - monRect.left - 1);
        const LONG h = std::max<LONG>(1, monRect.bottom - monRect.top - 1);
        const bool inside = pt.x >= monRect.left && pt.x < monRect.right && pt.y >= monRect.top && pt.y < monRect.bottom;
        const bool showing = (cursorInfo.flags & CURSOR_SHOWING) != 0;
        const LONG lx = std::clamp<LONG>(pt.x - monRect.left, 0, w);
        const LONG ly = std::clamp<LONG>(pt.y - monRect.top, 0, h);
        CursorPos pos;
        pos.x = static_cast<uint16_t>(static_cast<int64_t>(lx) * 65535 / w);
        pos.y = static_cast<uint16_t>(static_cast<int64_t>(ly) * 65535 / h);
        pos.visible = inside && showing ? 1 : 0;
        pos.shape = systemCursorShape(cursorInfo.hCursor);
        const bool changed = pos.x != lastCursorX || pos.y != lastCursorY || pos.visible != lastCursorVisible ||
                             pos.shape != lastCursorShape;
        if (!changed && now - lastCursorSendUs < 500'000)
            return;
        if (sendMessage(target, pos, true)) {
            lastCursorX = pos.x;
            lastCursorY = pos.y;
            lastCursorVisible = pos.visible;
            lastCursorShape = pos.shape;
            lastCursorSendUs = now;
        }
    };

    // Relay registration heartbeats ride the same periodic-task pattern as the
    // cursor poller, and must go out on this socket: a separate socket would
    // create a NAT mapping the relay cannot use to reach back in.
    uint64_t lastRegisterUs = 0;
    int consecutiveCollisions = 0;
    auto sendRegistration = [&] {
        if (!relayEp)
            return;
        const uint64_t now = nowUs();
        if (now - lastRegisterUs < 10'000'000)
            return;
        lastRegisterUs = now;
        uint8_t msg[24];
        const size_t n = remoteflash::relay::writeRegister(msg, deviceId.c_str(), pin.c_str());
        sock.send(*relayEp, {msg, n});
    };

    // Relay control messages are the only non-remoteflash datagrams arriving at
    // this socket. A collision means another live machine owns our id; brief
    // collisions after our own reboot resolve themselves once the stale entry
    // expires, so only a persistent conflict makes us pick a fresh id.
    std::optional<Endpoint> punchEp;
    uint64_t punchUntilUs = 0, lastPunchUs = 0;
    auto handleRelayControl = [&](const uint8_t* data, size_t n) {
        if (n >= remoteflash::relay::kPairOfferSize && static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::PairOffer) {
            Endpoint fwd;
            std::memcpy(&fwd.ip, data + 5 + remoteflash::relay::kTokenSize, 4);
            fwd.port = static_cast<uint16_t>((data[5 + remoteflash::relay::kTokenSize + 4] << 8) |
                                             data[5 + remoteflash::relay::kTokenSize + 5]);
            std::memcpy(pairToken, data + 5, remoteflash::relay::kTokenSize);
            forwarderEp = fwd;
            pairOfferUs = nowUs();
            lastBindUs = 0;  // bind immediately
            std::printf("paired via forwarder %s\n", fwd.toString().c_str());
            return;
        }
        if (!forceRelay && n >= remoteflash::relay::kPeerInfoSize && static_cast<remoteflash::relay::Type>(data[4]) == remoteflash::relay::Type::PeerInfo) {
            // The relay just paired us with a client: punch towards its public
            // endpoint for a while so its direct hellos can pass our NAT.
            Endpoint ep;
            std::memcpy(&ep.ip, data + 5, 4);
            ep.port = static_cast<uint16_t>((data[9] << 8) | data[10]);
            punchEp = ep;
            punchUntilUs = nowUs() + 10'000'000;
            lastPunchUs = 0;
            std::printf("hole punching towards %s\n", ep.toString().c_str());
            return;
        }
        if (n < remoteflash::relay::kRegisterAckSize || static_cast<remoteflash::relay::Type>(data[4]) != remoteflash::relay::Type::RegisterAck)
            return;
        if (static_cast<remoteflash::relay::Status>(data[5]) == remoteflash::relay::Status::IdCollision) {
            if (++consecutiveCollisions >= 5) {
                deviceId = generateDeviceId();
                persistDeviceId(deviceId);
                consecutiveCollisions = 0;
                lastRegisterUs = 0;  // re-register immediately with the new id
                std::printf("device id: %s (regenerated after collision)\n", deviceId.c_str());
            }
        } else {
            consecutiveCollisions = 0;
        }
    };

    auto sendPunch = [&] {
        if (!punchEp)
            return;
        const uint64_t now = nowUs();
        if (now > punchUntilUs) {
            punchEp.reset();
            return;
        }
        if (now - lastPunchUs < 500'000)
            return;
        lastPunchUs = now;
        uint8_t msg[8];
        const size_t n = remoteflash::relay::writePunch(msg);
        sock.send(*punchEp, {msg, n});
    };

    // Bind rides the same periodic-task pattern: fresh for 30 s after each
    // pair offer, then kept up while the session endpoint is the forwarder
    // (cheap insurance against forwarder restarts mid-session).
    auto sendBind = [&] {
        if (!forwarderEp)
            return;
        const uint64_t now = nowUs();
        bool sessionRelayed = false;
        {
            std::lock_guard lk(state.m);
            sessionRelayed = state.endpoint && *state.endpoint == *forwarderEp;
        }
        if (now - pairOfferUs >= 30'000'000 && !sessionRelayed)
            return;
        if (now - lastBindUs < 2'000'000)
            return;
        lastBindUs = now;
        uint8_t msg[24];
        const size_t n = remoteflash::relay::writeBind(msg, pairToken);
        sock.send(*forwarderEp, {msg, n});
    };

    // Reliable control layer: clipboard texts today, file transfer later.
    ReliableTx rtx;
    ReliableRx rrx;
    uint64_t lastReliableSweepUs = 0;
    std::unordered_map<uint32_t, IncomingFile> files;

    bool wasEncrypted = false;
    auto pumpReliable = [&] {
        bool encrypted = false;
        {
            std::lock_guard lk(state.m);
            encrypted = state.encrypted;
        }
        if (!encrypted) {
            wasEncrypted = false;
            return;
        }
        if (!wasEncrypted) {
            // A fresh session must not inherit retransmissions or half-received
            // messages from the previous one.
            wasEncrypted = true;
            rtx.reset();
            rrx.reset();
        }
        const uint64_t now = nowUs();
        {
            std::lock_guard lk(clip.m);
            while (!clip.outgoing.empty()) {
                const std::string& text = clip.outgoing.front();
                std::vector<uint8_t> blob(1 + text.size());
                blob[0] = static_cast<uint8_t>(ReliableApp::ClipboardText);
                std::memcpy(blob.data() + 1, text.data(), text.size());
                if (rtx.queue(blob)) {
                    std::fprintf(stderr, "clipboard: sending %zu bytes to client\n", text.size());
                    clip.outgoing.pop_front();
                }
                else {
                    clip.outgoing.clear();
                }
            }
        }
        Endpoint target;
        {
            std::lock_guard lk(state.m);
            if (state.endpoint)
                target = *state.endpoint;
        }
        if (!target.ip)
            return;
        rtx.poll(now, 0, [&](uint32_t id, uint16_t idx, uint16_t count, std::span<const uint8_t> payload) {
            uint8_t frag[1024];
            const size_t fn = writeReliableChunk(frag, id, idx, count, payload);
            if (fn)
                sendPayload(target, {frag, fn}, true);
        });
        if (now - lastReliableSweepUs > 5'000'000) {
            lastReliableSweepUs = now;
            rrx.sweep(now);
            for (auto it = files.begin(); it != files.end();) {
                if (now - it->second.lastTouchedUs > 60'000'000) {
                    std::fprintf(stderr, "file transfer: %s incomplete, sender vanished - keeping partial file\n",
                                 it->second.displayName.c_str());
                    it->second.out.close();
                    it = files.erase(it);
                } else
                    ++it;
            }
        }
    };

    // Packet processing runs on the socket's loop thread; everything it
    // touches (keys, replay window, forwarder pairing, reliable pump state)
    // is single-threaded there, exactly as it was on the manual poll thread.
    auto handlePacket = [&](const Endpoint& from, const uint8_t* buf, size_t n) {
        if (n >= 5 && relayEp && from == *relayEp && remoteflash::relay::isControl(buf, n)) {
            handleRelayControl(buf, n);
            return;
        }
        // Forced relay mode: never answer direct traffic, so no direct path
        // can ever form even if the peer tries to punch through. Relayed
        // traffic arrives from the forwarder, which pairing teaches us.
        if (forceRelay && relayEp && !(forwarderEp && from == *forwarderEp))
            return;
        if (n < kPacketHeaderSize + 1)
            return;
        ByteReader outer({buf, n});
        const PacketHeader outerHeader = readPacketHeader(outer);
        if (!outer.ok() || outerHeader.channel != Channel::Control)
            return;
        const auto outerPayload = outer.rest();
        if (outerPayload.empty())
            return;

        // The only plaintext message after startup is a key-carrying Hello.
        // It has one exact length, so encrypted traffic cannot be mistaken for it.
        bool plaintextHello = false;
        Hello hello;
        constexpr int kPlaintextHelloSize = static_cast<int>(kPacketHeaderSize) + 1 + 1 + 4 + kHandshakeKeySize;
        if (n == kPlaintextHelloSize && outerPayload[0] == static_cast<uint8_t>(ControlType::Hello)) {
            ByteReader probe(outerPayload);
            probe.get<uint8_t>();
            hello = readHello(probe);
            plaintextHello = probe.ok() && probe.rest().empty() && (hello.flags & kHelloHasKey) != 0;
        }
        if (plaintextHello) {
            bool alreadyEncrypted = false;
            {
                std::lock_guard lk(state.m);
                alreadyEncrypted = state.encrypted;
            }
            // While an encrypted session is live, plaintext key changes are
            // ignored; a returning client retries until the session timeout.
            const bool newSession = !haveKeys || clientPublic != hello.publicKey;
            if (!alreadyEncrypted && deriveServerSessionKeys(keys, hostKeys, hello.publicKey, pin)) {
                clientPublic = hello.publicKey;
                haveKeys = true;
                if (newSession)
                    controlReplay.reset();
                {
                    std::lock_guard lk(state.m);
                    state.encrypted = false;
                    state.txKey = keys.tx;
                }
                const KeyReply reply{hostKeys.publicKey, clientPublic};
                sendMessage(from, reply, false);
                updateHello(hello, from);
            }
            return;
        }

        if (!haveKeys)
            return;
        const size_t plainLen = decryptDatagram(plain, {buf, n}, keys.rx);
        if (!plainLen)
            return;
        {
            std::lock_guard lk(state.m);
            if (!state.encrypted)
                std::printf("encrypted control channel established\r\n");
            state.encrypted = true;
            state.txKey = keys.tx;
        }

        ByteReader r({plain, plainLen});
        const PacketHeader ph = readPacketHeader(r);
        if (!r.ok() || ph.channel != Channel::Control || !controlReplay.accept(ph.seq))
            return;
        switch (static_cast<ControlType>(r.get<uint8_t>())) {
        case ControlType::Hello: {
            const Hello h = readHello(r);
            if (!r.ok())
                break;
            updateHello(h, from);
            break;
        }
        case ControlType::Ping: {
            const Ping p = readPing(r);
            if (!r.ok())
                break;
            sendMessage(from, Pong{p.clientTsUs, nowUs()}, true);
            break;
        }
        case ControlType::Bye: {
            {
                std::lock_guard lk(state.m);
                if (state.endpoint) {
                    std::printf("client disconnected\n");
                    state.endpoint.reset();
                }
                state.encrypted = false;
                state.txKey = {};
            }
            // Kill the session keys so the redundant copies of this very Bye
            // cannot resurrect the encrypted state: without this, copies 2/3
            // still decrypt, the generic pre-switch path re-arms
            // state.encrypted, and the reset above no longer runs because the
            // endpoint is already gone - an orphaned encrypted=true rejects
            // every future plaintext hello while the client timeout (which
            // requires an endpoint) never fires.
            haveKeys = false;
            keys = {};
            clientPublic = {};
            break;
        }
        case ControlType::Nack: {
            const Nack nack = readNack(r);
            if (nack.fragCount != 0)
                store.retransmit(nack.frameId, nack.fragCount, nack.bitmap, from, sock, session, videoSeq, keys.tx);
            break;
        }
        case ControlType::Feedback: {
            const Feedback f = readFeedback(r);
            if (!r.ok())
                break;
            std::lock_guard lk(state.m);
            state.feedback = f;
            ++state.feedbackSeq;
            break;
        }
        case ControlType::ReliableChunk: {
            const ReliableChunk chunk = readReliableChunk(r);
            if (!r.ok())
                break;
            auto complete = rrx.onChunk(chunk.messageId, chunk.fragIndex, chunk.fragCount, chunk.payload, nowUs());
            uint8_t ack[32];
            const size_t an = writeReliableAck(ack, chunk.messageId, rrx.ackMask(chunk.messageId));
            if (an)
                sendPayload(from, {ack, an}, true);
            if (complete && complete->size() >= 8 &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::SessionConfig) {
                // bitrateCapMbps(4) fpsCap(2) flags(1) after the tag
                uint32_t capMbps;
                uint16_t capFps;
                std::memcpy(&capMbps, complete->data() + 1, 4);
                std::memcpy(&capFps, complete->data() + 5, 2);
                const bool clipOn = ((*complete)[7] & 1) != 0;
                if (capMbps >= 1 && capMbps <= 100)
                    g_clientCapBitrateMbps.store(capMbps);
                if (capFps >= 1 && capFps <= 240)
                    g_clientCapFps.store(static_cast<int>(capFps));
                g_clipEnabled.store(clipOn);
                std::fprintf(stderr, "session config: bitrate cap %u Mbps, fps cap %u, clipboard %s\n", capMbps,
                             static_cast<unsigned>(capFps), clipOn ? "on" : "off");
            }
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::FileMeta)
                handleFileMeta(files, std::span<const uint8_t>(complete->data() + 1, complete->size() - 1));
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::FileChunk)
                handleFileChunk(files, std::span<const uint8_t>(complete->data() + 1, complete->size() - 1));
            if (complete && !complete->empty() &&
                static_cast<ReliableApp>((*complete)[0]) == ReliableApp::ClipboardText) {
                std::string text(reinterpret_cast<const char*>(complete->data() + 1), complete->size() - 1);
                if (text.size() <= remoteflash::kClipboardMaxBytes) {
                    std::fprintf(stderr, "clipboard: received %zu bytes from client\n", text.size());
                    std::lock_guard lk(clip.m);
                    clip.incoming.push_back(std::move(text));
                    while (clip.incoming.size() > 4)
                        clip.incoming.pop_front();
                }
            }
            break;
        }
        case ControlType::ReliableAck: {
            const uint32_t messageId = r.get<uint32_t>();
            const uint64_t bitmap = r.get<uint64_t>();
            if (!r.ok())
                break;
            rtx.onAck(messageId, bitmap);
            break;
        }
        case ControlType::Input: {
            const unsigned count = r.get<uint8_t>();
            for (unsigned i = 0; i < count; ++i) {
                const InputEvent e = readEvent(r);
                if (!r.ok())
                    break;
                if (seenSet.count(e.id))
                    return;
                seenSet.insert(e.id);
                seenIds.push_back(e.id);
                if (e.type == InputType::MouseButton)
                    ++g_inpButtons;
                else if (e.type == InputType::Key)
                    ++g_inpKeys;
                else
                    ++g_inpMoves;
                injectInput(e, monRect);
            }
            while (seenIds.size() > 512) {
                seenSet.erase(seenIds.front());
                seenIds.pop_front();
            }
            break;
        }
        default:
            break;
        }
    };

    // The poll loop's housekeeping pass becomes a repeating loop-timer: same
    // functions, same order, finer cadence than the 10 ms receive timeout
    // used to allow.
    sock.setHousekeeping([&] {
        pollCursor();
        sendRegistration();
        sendPunch();
        sendBind();
        pumpReliable();
    }, 2);

    if (!sock.open(hostPort, handlePacket)) {
        std::fprintf(stderr, "cannot bind UDP port %u\n", hostPort);
        g_run = false;
        return;
    }
    std::printf("listening on UDP %u\n", hostPort);
    while (g_run)
        Sleep(50);
    sock.close();
}

struct FrameDeleter {
    void operator()(AVFrame* f) const { av_frame_free(&f); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (!parseArgs(argc, argv, opt)) {
        std::fprintf(stderr,
                     "usage: remoteflash_host [--port N] [--fps N] [--bitrate Mbps] [--codec hevc|h264] [--monitor N] [--pin 6digits] [--id 9digits] [--relay host[:port]] [--force-relay] [--no-adaptive]\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
        SetProcessDPIAware();
    SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
    timeBeginPeriod(1);

    KeyPair hostKeys;
    if (!cryptoInit() || !generateKeyPair(hostKeys)) {
        std::fprintf(stderr, "libsodium initialization failed\n");
        return 1;
    }
    if (opt.pin.empty()) {
        opt.pin = std::to_string(cryptoRandomUniform(1'000'000));
        while (opt.pin.size() < 6)
            opt.pin.insert(opt.pin.begin(), '0');
    }
    std::printf("pairing PIN: %s\n", opt.pin.c_str());

    std::string deviceId = opt.id;
    if (deviceId.empty())
        deviceId = loadOrCreateDeviceId();
    std::printf("device id: %s\n", deviceId.c_str());

    DxgiCapture capture;
    if (!capture.init(opt.monitor))
        return 1;
    std::printf("capturing %s\n", capture.description().c_str());

    UvSocket sock;

    std::optional<Endpoint> relayEp;
    if (!opt.relay.empty()) {
        std::string relayHost = opt.relay;
        uint16_t relayPort = remoteflash::relay::kDefaultPort;
        if (const auto colon = relayHost.rfind(':'); colon != std::string::npos) {
            relayPort = static_cast<uint16_t>(std::atoi(relayHost.c_str() + colon + 1));
            relayHost.resize(colon);
        }
        relayEp = Endpoint::resolve(relayHost, relayPort);
        if (!relayEp) {
            std::fprintf(stderr, "cannot resolve master %s\n", opt.relay.c_str());
            return 1;
        }
        std::printf("registering with master %s every 10s\n", relayEp->toString().c_str());
    }

    ClientState state;
    SendStore store;
    ClipboardState clipState;
    std::thread clipThread(clipboardThread, std::ref(clipState));
    // A fresh session id per run tells the client that frame ids restarted.
    const uint16_t session = static_cast<uint16_t>(nowUs() | 1);
    std::atomic<uint64_t> videoSeq{0};
    SendStore* storePtr = &store;
    std::thread net(networkThread, std::ref(sock), opt.port, std::ref(state), std::ref(store), session, std::ref(videoSeq),
                    capture.monitorRect(), std::cref(hostKeys), std::cref(opt.pin), relayEp, deviceId, opt.forceRelay,
                    std::ref(clipState));

    Nv12Converter converter;
    FfmpegEncoder encoder;
    FramePtr lastFrame;
    bool pipelineReady = false;
    bool pendingKey = false;
    // Key frame production cooldown. A stalled client re-asks constantly; each
    // key frame is tens of times larger than a delta frame, so answering every
    // request floods the exact link whose congestion caused the stall - a
    // self-sustaining collapse. Requests arriving inside the cooldown are
    // dropped; the client re-asks on its own schedule.
    uint64_t lastKeyProducedUs = 0;
    uint64_t lastEncoderReinitUs = 0;
    const auto consumeKeyRequest = [&](uint64_t ts) {
        if (!std::exchange(pendingKey, false))
            return false;
        const uint64_t ref = std::max(lastKeyProducedUs, lastEncoderReinitUs);
        if (ref != 0 && ts - ref < 400'000)
            return false;
        lastKeyProducedUs = ts;
        return true;
    };
    bool hadClient = false;
    uint32_t nextFrameId = 0;
    std::optional<uint32_t> lastSentId;
    uint64_t lastSendUs = 0, lastHealUs = 0, lastCaptureUs = 0, nextSendUs = 0;
    const uint64_t maxBitrate = static_cast<uint64_t>(opt.bitrateMbps) * 1'000'000;
    AdaptiveConfig adaptiveCfg;
    adaptiveCfg.maxBitrate = maxBitrate;
    adaptiveCfg.initialBitrate = std::min<uint64_t>(maxBitrate, 8'000'000);
    adaptiveCfg.maxFps = opt.fps;
    adaptiveCfg.minFps = std::min(30, opt.fps);
    AdaptiveController adaptive(adaptiveCfg);
    uint64_t targetBitrate = opt.adaptive ? adaptive.bitrate() : maxBitrate;
    int targetFps = opt.fps;
    uint64_t frameIntervalUs = 1'000'000 / static_cast<uint64_t>(targetFps);
    EncoderConfig encoderCfg;
    uint64_t encoderBitrate = 0;
    int encoderFps = 0;
    uint64_t seenFeedbackSeq = 0;
    uint64_t hostBytesSinceFeedback = 0;

    uint64_t statFrames = 0, statBytes = 0, statEncodeUs = 0, statSendFailures = 0, statConvertUs = 0,
             statStartUs = nowUs();

    const auto reinitEncoder = [&] {
        // FFmpeg's AMF wrapper ignores live bitrate changes. Reopening only
        // the encoder/converter keeps the DXGI duplication session alive; the
        // first submitted frame is forced to IDR so the decoder resynchronizes.
        lastFrame.reset();
        encoder.close();
        converter.reset();
        EncoderConfig cfg = encoderCfg;
        cfg.bitrate = static_cast<int64_t>(targetBitrate);
        cfg.fps = targetFps;
        if (!converter.init(capture.device(), capture.context(), cfg.width, cfg.height, cfg.fps) ||
            !encoder.init(capture.device(), cfg))
            return false;
        encoderCfg = cfg;
        encoderBitrate = targetBitrate;
        encoderFps = targetFps;
        lastEncoderReinitUs = nowUs();
        pendingKey = true;
        std::printf("encoder adapted: %.1f Mbps @ %d fps\n", static_cast<double>(targetBitrate) / 1e6, targetFps);
        return true;
    };

    while (g_run) {
        Endpoint client;
        CryptoKey clientTxKey{};
        bool clientEncrypted = false;
        Feedback feedback{};
        uint64_t feedbackSeq = 0;
        {
            std::lock_guard lk(state.m);
            const uint64_t now = nowUs();
            if (state.endpoint && now - state.lastHelloUs > kClientTimeoutUs) {
                std::printf("client timed out\n");
                state.endpoint.reset();
                state.encrypted = false;
                state.txKey = {};
            }
            // encrypted without an endpoint is a torn session; never let it
            // block plaintext handshakes.
            if (!state.endpoint && state.encrypted)
                state.encrypted = false;
            if (!state.endpoint) {
                hadClient = false;
            } else {
                client = *state.endpoint;
                clientEncrypted = state.encrypted;
                clientTxKey = state.txKey;
                feedback = state.feedback;
                feedbackSeq = state.feedbackSeq;
                hadClient = true;
                pendingKey |= std::exchange(state.keyRequested, false);
                // Heal a lost tail frame: the screen went static, yet a Hello
                // sent after our last frame says the client never got it.
                if (lastSentId && state.lastFrameId != lastSentId && state.lastHelloUs > lastSendUs + 50'000 &&
                    now - lastHealUs > 500'000) {
                    pendingKey = true;
                    lastHealUs = now;
                }
            }
        }
        if (!hadClient || !clientEncrypted) {
            Sleep(20);
            continue;
        }

        if (opt.adaptive && feedbackSeq != seenFeedbackSeq) {
            seenFeedbackSeq = feedbackSeq;
            Feedback sample = feedback;
            const uint64_t reportedTotal = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
            if (reportedTotal < 10 && hostBytesSinceFeedback > 100'000) {
                // A static screen and a blackholed video path both look like
                // "no packets" on the client. The host knows whether it actually
                // emitted video; if it did, treat the silence as severe loss.
                sample.packetsReceived = static_cast<uint32_t>(reportedTotal);
                sample.packetsLost = static_cast<uint32_t>(reportedTotal + 100);
            }
            hostBytesSinceFeedback = 0;
            adaptive.update(sample, nowUs());
            const uint64_t newBitrate = adaptive.bitrate();
            const int newFps = adaptive.fps();
            if (newBitrate != targetBitrate || newFps != targetFps) {
                const uint64_t total = static_cast<uint64_t>(sample.packetsReceived) + sample.packetsLost;
                const double lossPct = total ? 100.0 * static_cast<double>(sample.packetsLost) / total : 0.0;
                targetBitrate = newBitrate;
                targetFps = newFps;
                frameIntervalUs = 1'000'000 / static_cast<uint64_t>(targetFps);
                std::printf("adapt target: %.1f Mbps @ %d fps (loss %.1f%%, frames lost %u, rtt %.1f ms, latency %.1f ms)\n",
                            static_cast<double>(targetBitrate) / 1e6, targetFps, lossPct, sample.framesLost,
                            sample.rttUs / 1000.0, sample.latencyUs / 1000.0);
            }
        }
        // Client caps clamp whatever the adaptive controller (or the static
        // configuration) demands. The host's own limits were the ceiling when
        // the targets were produced, so the client can only tighten further.
        if (const uint32_t capMbps = g_clientCapBitrateMbps.load()) {
            const uint64_t cap = std::min<uint64_t>(maxBitrate, static_cast<uint64_t>(capMbps) * 1'000'000);
            if (targetBitrate > cap)
                targetBitrate = cap;
        }
        if (const int capFps = g_clientCapFps.load()) {
            const int cap = std::min(opt.fps, capFps);
            if (targetFps > cap) {
                targetFps = cap;
                frameIntervalUs = 1'000'000 / static_cast<uint64_t>(targetFps);
            }
        }
        if (pipelineReady && (targetBitrate != encoderBitrate || targetFps != encoderFps)) {
            const uint64_t now = nowUs();
            if (targetBitrate != encoderBitrate && encoder.setBitrate(static_cast<int64_t>(targetBitrate))) {
                // NVENC reconfigures in place (and emits IDR itself), avoiding
                // the keyframe churn of a full encoder reopen.
                encoderBitrate = targetBitrate;
                lastEncoderReinitUs = now;
                std::printf("encoder bitrate adapted: %.1f Mbps\n", static_cast<double>(targetBitrate) / 1e6);
            }
            const uint64_t diff = targetBitrate > encoderBitrate ? targetBitrate - encoderBitrate : encoderBitrate - targetBitrate;
            const bool significant = targetFps != encoderFps || diff > std::max<uint64_t>(250'000, encoderBitrate / 10);
            const bool downward = targetBitrate < encoderBitrate;
            const uint64_t sinceReinit = now - lastEncoderReinitUs;
            // Reopening an AMF encoder forces a large keyframe and drops the
            // in-flight delta chain. Batch target changes instead of following
            // every 500 ms control update, while still reacting within a
            // couple of seconds when the target is going down.
            const bool due = downward ? sinceReinit > 2'000'000 : sinceReinit > 6'000'000;
            if (significant && due && !reinitEncoder()) {
                std::fprintf(stderr, "encoder adaptation failed, rebuilding the pipeline\n");
                pipelineReady = false;
                continue;
            }
        }

        if (!pipelineReady) {
            lastFrame.reset();
            encoder.close();
            converter.reset();
            if (!capture.duplicate()) {
                Sleep(200);
                continue;
            }
            EncoderConfig cfg;
            cfg.width = capture.width() & ~1;
            cfg.height = capture.height() & ~1;
            cfg.fps = targetFps;
            cfg.bitrate = static_cast<int64_t>(targetBitrate);
            cfg.codec = opt.codec;
            cfg.vendorId = capture.vendorId();
            if (!converter.init(capture.device(), capture.context(), cfg.width, cfg.height, cfg.fps) ||
                !encoder.init(capture.device(), cfg)) {
                std::fprintf(stderr, "failed to set up the encode pipeline, retrying\n");
                Sleep(1000);
                continue;
            }
            encoderCfg = cfg;
            encoderBitrate = targetBitrate;
            encoderFps = targetFps;
            lastEncoderReinitUs = nowUs();
            std::printf("streaming %dx%d @ %d fps, %.1f Mbps (cap %d Mbps), %s\n", cfg.width, cfg.height, cfg.fps,
                        static_cast<double>(targetBitrate) / 1e6, opt.bitrateMbps, encoder.name().c_str());
            pipelineReady = true;
            pendingKey = true;
        }

        const auto onPacket = [&](std::span<const uint8_t> data, bool key, uint64_t captureTsUs) {
            const uint32_t id = nextFrameId++;
            const FrameInfo info{id, key ? FrameType::Key : FrameType::Delta, opt.codec, captureTsUs};
            store.push(info, data);
            // Pace the fragments over the frame interval instead of bursting
            // the whole frame into the socket at once: bursts overflow the
            // queues of anything slower than a LAN switch.
            const uint64_t paceRate = std::max(targetBitrate, encoderBitrate) * 5 / 4;  // 25% headroom
            packetizeFrame(info, data, session, videoSeq, [&](std::span<const uint8_t> d) {
                uint8_t encrypted[kMaxDatagram];
                const size_t encryptedLen = encryptDatagram(encrypted, d, clientTxKey);
                if (!encryptedLen) {
                    ++statSendFailures;
                    return;
                }
                const uint64_t intervalUs = static_cast<uint64_t>(encryptedLen) * 8 * 1'000'000 / paceRate;
                uint64_t now = nowUs();
                if (nextSendUs > now) {
                    if (nextSendUs - now > 2000)
                        Sleep(static_cast<DWORD>((nextSendUs - now - 1000) / 1000));
                    while ((now = nowUs()) < nextSendUs)
                        YieldProcessor();
                }
                sock.send(client, {encrypted, encryptedLen});
                nextSendUs = std::max<uint64_t>(now, nextSendUs) + intervalUs;
            });
            lastSentId = id;
            lastSendUs = nowUs();
            ++statFrames;
            statBytes += data.size();
            hostBytesSinceFeedback += data.size();
            statEncodeUs += lastSendUs - captureTsUs;
        };

        // Never wait for the encoder: submit frames as they are captured and
        // collect finished packets in between, at most 1 ms after they are ready.
        const bool busy = encoder.inFlight() > 0;
        if (nowUs() - lastCaptureUs + 1000 < frameIntervalUs) {
            // Frame rate cap; only hit when the display refreshes faster than the target.
            Sleep(1);
        } else {
            ComPtr<ID3D11Texture2D> desktop;
            // The duplication API coalesces updates, so however long we were
            // busy, the next acquire returns only the newest desktop image.
            switch (capture.acquire(busy ? 1 : 50, desktop)) {
            case DxgiCapture::Status::Frame: {
                const uint64_t ts = nowUs();
                lastCaptureUs = ts;
                FramePtr frame(encoder.acquireFrame());
                const bool ok =
                    frame && converter.convert(desktop.Get(), reinterpret_cast<ID3D11Texture2D*>(frame->data[0]));
                desktop.Reset();
                capture.release();
                statConvertUs += nowUs() - ts;
                if (!ok || !encoder.submit(frame.get(), consumeKeyRequest(ts), ts)) {
                    std::fprintf(stderr, "convert/encode failed, rebuilding the pipeline\n");
                    pipelineReady = false;
                    break;
                }
                lastFrame = std::move(frame);
                break;
            }
            case DxgiCapture::Status::Timeout:
                // Static screen: a key frame request is served from the last image.
                if (pendingKey && lastFrame && !busy) {
                    // Throttled requests produce nothing here: resubmitting the
                    // same image as a delta frame would be a pointless encode.
                    if (consumeKeyRequest(nowUs()) && !encoder.submit(lastFrame.get(), true, nowUs()))
                        pipelineReady = false;
                }
                break;
            case DxgiCapture::Status::Lost:
            case DxgiCapture::Status::Error:
                pipelineReady = false;
                break;
            }
        }
        if (pipelineReady && !encoder.poll(onPacket))
            pipelineReady = false;

        if (const uint64_t now = nowUs(); now - statStartUs >= 1'000'000) {
            if (statFrames) {
                const double secs = static_cast<double>(now - statStartUs) / 1e6;
                std::printf("fps %.1f  %.1f Mbps  adapt %.1f Mbps @ %d fps  convert %.2f ms  capture->sent %.2f ms  send failures %llu  rtx %llu unk %llu  inp mov/btn/key %llu/%llu/%llu\n", static_cast<double>(statFrames) / secs,
                            static_cast<double>(statBytes) * 8 / 1e6 / secs,
                            static_cast<double>(targetBitrate) / 1e6, targetFps,
                            static_cast<double>(statConvertUs) / 1000.0 / static_cast<double>(statFrames),
                            static_cast<double>(statEncodeUs) / 1000.0 / static_cast<double>(statFrames),
                            static_cast<unsigned long long>(statSendFailures),
                            static_cast<unsigned long long>(storePtr->retransmits.exchange(0)),
                            static_cast<unsigned long long>(storePtr->nacksUnknownFrame.exchange(0)),
                            static_cast<unsigned long long>(g_inpMoves.exchange(0)),
                            static_cast<unsigned long long>(g_inpButtons.exchange(0)),
                            static_cast<unsigned long long>(g_inpKeys.exchange(0)));
            }
            statFrames = statBytes = statEncodeUs = statConvertUs = 0;
            statStartUs = now;
        }
    }

    lastFrame.reset();
    g_run = false;
    net.join();
    clipThread.join();
    timeEndPeriod(1);
    return 0;
}
