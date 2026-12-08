#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xfixes.h>
// X.h defines CursorShape as a plain macro, which collides with the protocol enum.
#undef CursorShape
#include <poll.h>

#include <optional>
#include <string>

#include "clipboard_worker.h"
#include "remoteflash/clock.h"
#include "remoteflash/log.h"
#include "shared_state.h"
#include "x11_display.h"

namespace {

// X11 CLIPBOARD selection: the owner serves every paste itself, so this
// thread owns a hidden window, answers SelectionRequest while it holds the
// selection, and watches ownership changes through XFixes to detect local
// copies. Only text (UTF8_STRING) is synchronised, like on Windows.
class X11Clipboard {
public:
    bool open() {
        if (!dpy_)
            return false;
        Display* d = dpy_.get();
        int error = 0;
        if (!XFixesQueryExtension(d, &fixesEvent_, &error)) {
            remoteflash::log::warn("clipboard: XFixes missing, clipboard sync disabled\n");
            return false;
        }
        window_ = XCreateSimpleWindow(d, DefaultRootWindow(d), -10, -10, 1, 1, 0, 0, 0);
        clipboard_ = XInternAtom(d, "CLIPBOARD", False);
        utf8_ = XInternAtom(d, "UTF8_STRING", False);
        targets_ = XInternAtom(d, "TARGETS", False);
        text_ = XInternAtom(d, "TEXT", False);
        incr_ = XInternAtom(d, "INCR", False);
        property_ = XInternAtom(d, "REMOTEFLASH_CLIP", False);
        XFixesSelectSelectionInput(d, window_, clipboard_,
                                   XFixesSetSelectionOwnerNotifyMask | XFixesSelectionWindowDestroyNotifyMask |
                                       XFixesSelectionClientCloseNotifyMask);
        XFlush(d);
        return true;
    }

    ~X11Clipboard() {
        if (dpy_ && window_)
            XDestroyWindow(dpy_.get(), window_);
    }

    bool write(const std::string& utf8) {
        owned_ = utf8;
        XSetSelectionOwner(dpy_.get(), clipboard_, window_, CurrentTime);
        XFlush(dpy_.get());
        return XGetSelectionOwner(dpy_.get(), clipboard_) == window_;
    }

    bool clear() {
        owned_.clear();
        XSetSelectionOwner(dpy_.get(), clipboard_, None, CurrentTime);
        XFlush(dpy_.get());
        return true;
    }

    void remoteHandled() {}
    std::optional<std::string> pollLocalChange() {
        if (pump(100))
            return read();
        return std::nullopt;
    }
    void finishPoll() {}

private:
    // Serves pending requests; returns true once another client took (or
    // dropped) the selection, which counts as a local clipboard change.
    bool pump(int timeoutMs) {
        Display* d = dpy_.get();
        if (XPending(d) == 0) {
            pollfd pfd{ConnectionNumber(d), POLLIN, 0};
            poll(&pfd, 1, timeoutMs);
        }
        bool changed = false;
        while (XPending(d) > 0) {
            XEvent ev;
            XNextEvent(d, &ev);
            if (ev.type == SelectionRequest) {
                serve(ev.xselectionrequest);
            } else if (ev.type == fixesEvent_ + XFixesSelectionNotify) {
                const auto& n = reinterpret_cast<const XFixesSelectionNotifyEvent&>(ev);
                if (n.selection == clipboard_ && n.owner != window_)
                    changed = true;
            }
        }
        return changed;
    }

    // Current CLIPBOARD text; empty when nobody owns it or it holds no text.
    // nullopt means the owner did not answer in time.
    std::optional<std::string> read() {
        Display* d = dpy_.get();
        const Window owner = XGetSelectionOwner(d, clipboard_);
        if (owner == None)
            return std::string();
        if (owner == window_)
            return owned_;
        XDeleteProperty(d, window_, property_);
        XConvertSelection(d, clipboard_, utf8_, property_, window_, CurrentTime);
        XFlush(d);
        const uint64_t deadline = remoteflash::nowUs() + 500'000;
        while (remoteflash::nowUs() < deadline) {
            XEvent ev;
            if (XCheckTypedWindowEvent(d, window_, SelectionNotify, &ev)) {
                if (ev.xselection.property == None)
                    return std::string();  // no UTF-8 text on the clipboard
                return readProperty();
            }
            if (XCheckTypedEvent(d, SelectionRequest, &ev)) {
                serve(ev.xselectionrequest);
                continue;
            }
            pollfd pfd{ConnectionNumber(d), POLLIN, 0};
            poll(&pfd, 1, 20);
        }
        return std::nullopt;
    }

    std::optional<std::string> readProperty() {
        Display* d = dpy_.get();
        Atom type = None;
        int format = 0;
        unsigned long items = 0, remaining = 0;
        unsigned char* data = nullptr;
        if (XGetWindowProperty(d, window_, property_, 0, 16 * 1024 * 1024 / 4, True, AnyPropertyType, &type, &format,
                               &items, &remaining, &data) != Success)
            return std::nullopt;
        std::string out;
        // INCR transfers (very large selections) are not supported; treat
        // them like a clipboard without text rather than half-reading them.
        if (data && type != incr_ && format == 8)
            out.assign(reinterpret_cast<const char*>(data), items);
        if (data)
            XFree(data);
        return out;
    }

    void serve(const XSelectionRequestEvent& req) {
        Display* d = dpy_.get();
        XSelectionEvent reply{};
        reply.type = SelectionNotify;
        reply.display = d;
        reply.requestor = req.requestor;
        reply.selection = req.selection;
        reply.target = req.target;
        reply.time = req.time;
        reply.property = None;
        const Atom property = req.property != None ? req.property : req.target;
        if (req.selection == clipboard_) {
            if (req.target == targets_) {
                const Atom supported[] = {targets_, utf8_, XA_STRING, text_};
                XChangeProperty(d, req.requestor, property, XA_ATOM, 32, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(supported), 4);
                reply.property = property;
            } else if (req.target == utf8_ || req.target == XA_STRING || req.target == text_) {
                XChangeProperty(d, req.requestor, property, req.target == XA_STRING ? XA_STRING : utf8_, 8,
                                PropModeReplace, reinterpret_cast<const unsigned char*>(owned_.data()),
                                static_cast<int>(owned_.size()));
                reply.property = property;
            }
        }
        XSendEvent(d, req.requestor, False, NoEventMask, reinterpret_cast<XEvent*>(&reply));
        XFlush(d);
    }

    remoteflash::x11::DisplayConnection dpy_;
    Window window_ = 0;
    int fixesEvent_ = 0;
    Atom clipboard_ = None, utf8_ = None, targets_ = None, text_ = None, incr_ = None, property_ = None;
    std::string owned_;
};

}  // namespace

void clipboardThread(ClipboardState& clip) {
    X11Clipboard board;
    if (!board.open()) {
        remoteflash::log::warn("clipboard: X11 clipboard unavailable\n");
        return;
    }
    runClipboardWorker(clip, board, g_shared.run, 32);
}
