// Full-screen remote session. The video is an external texture the native
// decoder renders into zero-copy; the overlay turns touch into mouse input
// in one of two modes:
//
//   触控 (touch): the finger is a stylus - absolute positioning, tap = click,
//     long press = right click, two-finger drag = wheel.
//   鼠标 (mouse): the screen is a touchpad - drags move a virtual cursor
//     relatively, tap = click at the cursor, long-press-drag = left drag,
//     two-finger tap = right click, two-finger drag = wheel. On-screen
//     buttons cover middle/right clicks and wheel steps.
//
// The keyboard toggle focuses an invisible text field: committed IME text is
// typed as unicode keystrokes (layout-independent), structural keys go as
// scan codes. Wire button numbering follows the host injector: 0 left,
// 1 right, 2 middle.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'geist.dart';
import 'native_session.dart';
import 'virtual_keyboard.dart';

// Windows scan codes for the structural keys a soft keyboard cannot express
// as text.
const scanEsc = 0x01;
const scanBackspace = 0x0E;
const scanTab = 0x0F;
const scanEnter = 0x1C;

enum InputMode { touch, mouse }

enum KeyboardMode { ime, full, shortcuts }

class QualityPreset {
  final String label;
  final int bitrateMbps;
  final int fps;
  const QualityPreset(this.label, this.bitrateMbps, this.fps);
}

const qualityPresets = [
  QualityPreset('省流', 2, 30),
  QualityPreset('均衡', 8, 60),
  QualityPreset('原画', 0, 0),
];

class SessionPage extends StatefulWidget {
  final SessionController controller;
  final VoidCallback onDisconnect;
  final int initialQuality;
  const SessionPage({
    super.key,
    required this.controller,
    required this.onDisconnect,
    this.initialQuality = 1,
  });

  @override
  State<SessionPage> createState() => _SessionPageState();
}

class _SessionPageState extends State<SessionPage> {
  InputMode _mode = InputMode.touch;
  bool _keyboardOn = false;
  KeyboardMode _kbMode = KeyboardMode.ime;
  late final KeySender _keySender = KeySender(
    (scan, down) => c.key(scan, down),
  );
  late QualityPreset _quality =
      qualityPresets[widget.initialQuality.clamp(0, qualityPresets.length - 1)];

  // Virtual cursor for mouse mode, normalized over the video area. Seeded at
  // the center and steered by relative drags; local tracking is what makes
  // the cursor feel instantaneous - small divergence from the host-reported
  // position is invisible in practice.
  double _cursorX = 0.5;
  double _cursorY = 0.5;

  @override
  void initState() {
    super.initState();
    SystemChrome.setSystemUIOverlayStyle(
      const SystemUiOverlayStyle(
        statusBarColor: Colors.transparent,
        statusBarIconBrightness: Brightness.light,
        systemNavigationBarColor: Colors.black,
        systemNavigationBarIconBrightness: Brightness.light,
      ),
    );
    // Apply the configured default quality once the session is up. start()
    // is awaited before navigation, so the control channel is already live.
    WidgetsBinding.instance.addPostFrameCallback((_) {
      c.setQuality(_quality.bitrateMbps, _quality.fps);
    });
  }

  final _keysFocus = FocusNode();
  final _keysController = TextEditingController();
  String _typedSoFar = '';

  // ----- gesture state machine -----
  final Map<int, Offset> _pointers = {};
  Offset? _downPos;
  DateTime _downTime = DateTime.now();
  Timer? _longPressTimer;
  bool _moved = false;
  bool _scrolling = false;
  bool _longPressFired = false;
  bool _dragging = false;
  bool _twoFingerTapped = false;
  double _scrollAccum = 0;
  double _nx = 0, _ny = 0; // normalized position of the current contact
  Offset? _lastPos;

  @override
  void dispose() {
    SystemChrome.setSystemUIOverlayStyle(
      const SystemUiOverlayStyle(
        statusBarColor: Colors.transparent,
        statusBarIconBrightness: Brightness.dark,
        systemNavigationBarColor: Colors.white,
        systemNavigationBarIconBrightness: Brightness.dark,
      ),
    );
    _longPressTimer?.cancel();
    _keysFocus.dispose();
    _keysController.dispose();
    super.dispose();
  }

  SessionController get c => widget.controller;

  void _onPointerDown(PointerDownEvent e, Size size) {
    _pointers[e.pointer] = e.localPosition;
    if (_pointers.length == 1) {
      _downPos = e.localPosition;
      _downTime = DateTime.now();
      _moved = false;
      _scrolling = false;
      _longPressFired = false;
      _dragging = false;
      _twoFingerTapped = false;
      _scrollAccum = 0;
      _lastPos = e.localPosition;
      _nx = e.localPosition.dx / size.width;
      _ny = e.localPosition.dy / size.height;
      if (_mode == InputMode.touch) c.mouseMove(_nx, _ny);
      _longPressTimer?.cancel();
      _longPressTimer = Timer(const Duration(milliseconds: 550), () {
        if (_moved || _scrolling) return;
        _longPressFired = true;
        if (_mode == InputMode.touch) {
          c.mouseButton(1, true, _nx, _ny);
          c.mouseButton(1, false, _nx, _ny);
        }
      });
    } else if (_pointers.length == 2) {
      _scrolling = true;
      if (!_moved &&
          !_longPressFired &&
          DateTime.now().difference(_downTime).inMilliseconds < 300 &&
          _mode == InputMode.mouse) {
        // two fingers coming down together on a quiet touchpad: right click
        _twoFingerTapped = true;
        c.mouseButton(1, true, _cursorX, _cursorY);
        c.mouseButton(1, false, _cursorX, _cursorY);
      }
    }
  }

  void _onPointerMove(PointerMoveEvent e, Size size) {
    _pointers[e.pointer] = e.localPosition;
    final last = _lastPos;
    if (last == null) return;
    final pos = e.localPosition;
    final dx = pos.dx - last.dx;
    final dy = pos.dy - last.dy;
    _lastPos = pos;
    final down = _downPos;
    if (down != null) {
      final dist = (pos.dx - down.dx).abs() + (pos.dy - down.dy).abs();
      if (dist > 12) {
        _moved = true;
        _longPressTimer?.cancel();
      }
    }

    if (_mode == InputMode.mouse && !_dragging && _longPressFired && _moved) {
      // long press then move: left button held for the drag
      _dragging = true;
      c.mouseButton(0, true, _cursorX, _cursorY);
    }

    if (_scrolling) {
      _scrollAccum += dy;
      if (_scrollAccum.abs() >= 40) {
        c.wheel(_scrollAccum < 0 ? -120 : 120);
        _scrollAccum = 0;
      }
    } else if (_mode == InputMode.touch) {
      _nx = pos.dx / size.width;
      _ny = pos.dy / size.height;
      c.mouseMove(_nx, _ny);
    } else if (dx != 0 || dy != 0) {
      // touchpad: relative movement with mild acceleration
      const sensitivity = 1.6;
      setState(() {
        _cursorX = (_cursorX + dx / size.width * sensitivity).clamp(0.0, 1.0);
        _cursorY = (_cursorY + dy / size.height * sensitivity).clamp(0.0, 1.0);
      });
      c.mouseMove(_cursorX, _cursorY);
    }
  }

  void _onPointerUp(PointerUpEvent e) {
    _pointers.remove(e.pointer);
    if (_pointers.isEmpty) {
      _longPressTimer?.cancel();
      final elapsed = DateTime.now().difference(_downTime).inMilliseconds;
      if (!_moved &&
          !_scrolling &&
          !_longPressFired &&
          !_twoFingerTapped &&
          elapsed < 400) {
        if (_mode == InputMode.touch) {
          c.mouseButton(0, true, _nx, _ny);
          c.mouseButton(0, false, _nx, _ny);
        } else {
          c.mouseButton(0, true, _cursorX, _cursorY);
          c.mouseButton(0, false, _cursorX, _cursorY);
        }
      }
      if (_dragging) {
        c.mouseButton(0, false, _cursorX, _cursorY);
      }
      _dragging = false;
      _scrolling = false;
      _lastPos = null;
      _downPos = null;
    }
  }

  // Diff-based keyboard sync: the host mirrors the same type/backspace
  // sequence, so transient composition text converges to exactly what the
  // IME finally commits. Skipping composition updates instead poisons the
  // diff baseline and nothing is ever sent.
  void _syncTypedText(String newText) {
    var common = 0;
    while (common < _typedSoFar.length &&
        common < newText.length &&
        _typedSoFar[common] == newText[common]) {
      common++;
    }
    final deleted = _typedSoFar.length - common;
    for (var i = 0; i < deleted; i++) {
      c.key(scanBackspace, true);
      c.key(scanBackspace, false);
    }
    final added = newText.substring(common);
    final run = StringBuffer();
    void flush() {
      if (run.isNotEmpty) {
        c.postText(run.toString());
        run.clear();
      }
    }

    for (final ch in added.split('')) {
      if (ch == '\n') {
        flush();
        c.key(scanEnter, true);
        c.key(scanEnter, false);
      } else if (ch == '\t') {
        flush();
        c.key(scanTab, true);
        c.key(scanTab, false);
      } else {
        run.write(ch);
      }
    }
    flush();
    _typedSoFar = newText;
  }

  void _selectKeyboardMode(KeyboardMode mode) {
    setState(() {
      if (_keyboardOn && _kbMode == mode) {
        _keyboardOn = false;
        _keysFocus.unfocus();
        _keysController.clear();
        _typedSoFar = '';
        return;
      }
      _keyboardOn = true;
      _kbMode = mode;
      if (mode != KeyboardMode.ime) {
        _keysFocus.unfocus();
      }
    });
    if (mode == KeyboardMode.ime) {
      // Focus first, then the keyboard settles itself: requesting focus
      // inside a post-frame callback is what actually raises the IME.
      WidgetsBinding.instance.addPostFrameCallback((_) {
        Future.delayed(const Duration(milliseconds: 150), () {
          if (mounted) _keysFocus.requestFocus();
        });
      });
    }
  }

  String get _keyboardLabel {
    if (!_keyboardOn) return '键盘';
    switch (_kbMode) {
      case KeyboardMode.ime:
        return '手机键盘';
      case KeyboardMode.full:
        return '全键盘';
      case KeyboardMode.shortcuts:
        return '快捷键';
    }
  }

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      backgroundColor: Colors.black,
      body: AnimatedBuilder(
        animation: widget.controller,
        builder: (context, _) {
          return LayoutBuilder(
            builder: (context, constraints) {
              final size = Size(constraints.maxWidth, constraints.maxHeight);
              final topInset = MediaQuery.of(context).padding.top;
              final bottomInset = MediaQuery.of(context).padding.bottom;
              return Stack(
                fit: StackFit.expand,
                children: [
                  // ----- video texture -----
                  if (widget.controller.textureId >= 0)
                    Texture(textureId: widget.controller.textureId),

                  // ----- input overlay -----
                  Listener(
                    behavior: HitTestBehavior.opaque,
                    onPointerDown: (e) => _onPointerDown(e, size),
                    onPointerMove: (e) => _onPointerMove(e, size),
                    onPointerUp: _onPointerUp,
                    onPointerCancel: (e) => _onPointerUp(
                      PointerUpEvent(
                        pointer: e.pointer,
                        position: e.localPosition,
                      ),
                    ),
                    child: const SizedBox.expand(),
                  ),

                  // ----- virtual cursor (mouse mode) -----
                  if (_mode == InputMode.mouse)
                    IgnorePointer(
                      child: CustomPaint(
                        painter: _CursorPainter(_cursorX, _cursorY),
                      ),
                    ),

                  // ----- hidden text field feeding the keyboard -----
                  if (_keyboardOn)
                    Center(
                      child: SizedBox(
                        width: 1,
                        height: 1,
                        child: Opacity(
                          opacity: 0.01,
                          child: TextField(
                            controller: _keysController,
                            focusNode: _keysFocus,
                            autofocus: false,
                            onChanged: _syncTypedText,
                            showCursor: false,
                            style: const TextStyle(color: Colors.transparent),
                            decoration: const InputDecoration(
                              border: InputBorder.none,
                            ),
                          ),
                        ),
                      ),
                    ),

                  // ----- stats line -----
                  Positioned(
                    top: topInset + 44,
                    left: 8,
                    child: IgnorePointer(
                      child: Container(
                        padding: const EdgeInsets.symmetric(
                          horizontal: 7,
                          vertical: 4,
                        ),
                        decoration: BoxDecoration(
                          color: Colors.black.withAlpha(150),
                          borderRadius: BorderRadius.circular(6),
                        ),
                        child: Text(
                          widget.controller.stats.connected
                              ? '${widget.controller.stats.decodedFps} fps | '
                                    '${widget.controller.stats.width}x${widget.controller.stats.height} | '
                                    'rtt ${widget.controller.stats.rttMs.toStringAsFixed(1)} ms | '
                                    'dec ${widget.controller.stats.decodeMs.toStringAsFixed(1)} ms'
                              : '连接中…',
                          style: const TextStyle(
                            color: Color(0xFF40FF40),
                            fontSize: 11,
                            fontFamily: 'monospace',
                          ),
                        ),
                      ),
                    ),
                  ),

                  // ----- control bar -----
                  Positioned(
                    top: topInset + 6,
                    right: 6,
                    child: Container(
                      decoration: BoxDecoration(
                        color: Colors.white.withAlpha(224),
                        borderRadius: BorderRadius.circular(8),
                        border: Border.all(color: GeistColors.line),
                      ),
                      padding: const EdgeInsets.symmetric(
                        horizontal: 5,
                        vertical: 3,
                      ),
                      child: Row(
                        mainAxisSize: MainAxisSize.min,
                        children: [
                          PopupMenuButton<KeyboardMode>(
                            tooltip: '键盘',
                            onSelected: _selectKeyboardMode,
                            itemBuilder: (context) => const [
                              PopupMenuItem(
                                value: KeyboardMode.ime,
                                child: Text(
                                  '手机键盘',
                                  style: TextStyle(fontSize: 14),
                                ),
                              ),
                              PopupMenuItem(
                                value: KeyboardMode.full,
                                child: Text(
                                  '全键盘',
                                  style: TextStyle(fontSize: 14),
                                ),
                              ),
                              PopupMenuItem(
                                value: KeyboardMode.shortcuts,
                                child: Text(
                                  '快捷键',
                                  style: TextStyle(fontSize: 14),
                                ),
                              ),
                            ],
                            child: Padding(
                              padding: const EdgeInsets.symmetric(
                                horizontal: 8,
                                vertical: 6,
                              ),
                              child: Text(
                                _keyboardLabel,
                                style: const TextStyle(
                                  color: GeistColors.ink,
                                  fontSize: 13,
                                ),
                              ),
                            ),
                          ),
                          _barButton(
                            _mode == InputMode.touch ? '触控' : '鼠标',
                            () {
                              setState(() {
                                _mode = _mode == InputMode.touch
                                    ? InputMode.mouse
                                    : InputMode.touch;
                              });
                            },
                          ),
                          _qualityMenu(),
                          _barButton('断开', widget.onDisconnect, primary: true),
                        ],
                      ),
                    ),
                  ),

                  // ----- virtual keyboard / shortcuts panel -----
                  if (_keyboardOn && _kbMode != KeyboardMode.ime)
                    Positioned(
                      bottom: 0,
                      left: 0,
                      right: 0,
                      child: SafeArea(
                        top: false,
                        child: _kbMode == KeyboardMode.full
                            ? VirtualKeyboard(sender: _keySender)
                            : ShortcutPanel(sender: _keySender),
                      ),
                    ),

                  // ----- mouse-mode button strip -----
                  if (_mode == InputMode.mouse)
                    Positioned(
                      bottom: bottomInset + 18,
                      left: 0,
                      right: 0,
                      child: Center(
                        child: Container(
                          decoration: BoxDecoration(
                            color: Colors.white.withAlpha(224),
                            borderRadius: BorderRadius.circular(8),
                            border: Border.all(color: GeistColors.line),
                          ),
                          padding: const EdgeInsets.symmetric(
                            horizontal: 10,
                            vertical: 6,
                          ),
                          child: Row(
                            mainAxisSize: MainAxisSize.min,
                            children: [
                              _stripButton('左键', () {
                                c.mouseButton(0, true, _cursorX, _cursorY);
                                c.mouseButton(0, false, _cursorX, _cursorY);
                              }),
                              _stripButton('中键', () {
                                c.mouseButton(2, true, _cursorX, _cursorY);
                                c.mouseButton(2, false, _cursorX, _cursorY);
                              }),
                              _stripButton('右键', () {
                                c.mouseButton(1, true, _cursorX, _cursorY);
                                c.mouseButton(1, false, _cursorX, _cursorY);
                              }),
                              _stripButton('滚轮▲', () => c.wheel(120)),
                              _stripButton('滚轮▼', () => c.wheel(-120)),
                            ],
                          ),
                        ),
                      ),
                    ),
                ],
              );
            },
          );
        },
      ),
    );
  }

  Widget _qualityMenu() {
    return PopupMenuButton<QualityPreset>(
      tooltip: '画质',
      onSelected: (p) {
        setState(() => _quality = p);
        c.setQuality(p.bitrateMbps, p.fps);
      },
      itemBuilder: (context) => qualityPresets
          .map(
            (p) => PopupMenuItem(
              value: p,
              child: Text(
                '${p.label}  ${p.bitrateMbps > 0 ? "${p.bitrateMbps}M/${p.fps}fps" : "不限"}',
                style: const TextStyle(fontSize: 14),
              ),
            ),
          )
          .toList(),
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
        child: Text(
          _quality.label,
          style: const TextStyle(color: GeistColors.ink, fontSize: 13),
        ),
      ),
    );
  }

  Widget _barButton(
    String label,
    VoidCallback onPressed, {
    bool primary = false,
  }) {
    return TextButton(
      onPressed: onPressed,
      style: TextButton.styleFrom(
        foregroundColor: primary ? Colors.white : GeistColors.ink,
        backgroundColor: primary ? GeistColors.ink : Colors.transparent,
        overlayColor: primary ? Colors.white : Colors.black,
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 4),
        minimumSize: Size.zero,
        tapTargetSize: MaterialTapTargetSize.shrinkWrap,
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(5)),
      ),
      child: Text(label, style: const TextStyle(fontSize: 13)),
    );
  }

  Widget _stripButton(String label, VoidCallback onPressed) =>
      _barButton(label, onPressed);
}

// Crosshair virtual cursor, visible on both dark and light content.
class _CursorPainter extends CustomPainter {
  final double x, y;
  _CursorPainter(this.x, this.y);

  @override
  void paint(Canvas canvas, Size size) {
    final px = x * size.width;
    final py = y * size.height;
    final center = Offset(px, py);
    final black = Paint()..color = Colors.black;
    final white = Paint()..color = Colors.white;
    canvas.drawCircle(center, 11, black);
    canvas.drawCircle(center, 9, white);
    canvas.drawCircle(center, 2.5, black);
  }

  @override
  bool shouldRepaint(_CursorPainter old) => old.x != x || old.y != y;
}
