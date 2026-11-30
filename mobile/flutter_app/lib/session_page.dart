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
import 'dart:math' as math;

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'geist.dart';
import 'native_session.dart';
import 'text_sync.dart';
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

  static const double _minZoom = 1.0;
  static const double _maxZoom = 4.0;
  double _zoom = 1.0;
  Offset _pan = Offset.zero;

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
  bool _pinching = false;
  bool _multiTouchActive = false;
  bool _touchContactValid = false;
  bool _longPressFired = false;
  bool _dragging = false;
  bool _twoFingerTapCandidate = false;
  double _scrollAccum = 0;
  double _pinchStartSpan = 0;
  Offset _pinchStartCenter = Offset.zero;
  Offset? _lastTwoFingerCenter;
  double _pinchStartZoom = 1.0;
  Offset _pinchStartPan = Offset.zero;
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

  Size get _videoSourceSize {
    final width = widget.controller.stats.width;
    final height = widget.controller.stats.height;
    if (width > 0 && height > 0) {
      return Size(width.toDouble(), height.toDouble());
    }
    return const Size(16, 9);
  }

  Size _fittedVideoSize(Size viewport) {
    if (viewport.width <= 0 || viewport.height <= 0) return Size.zero;
    return applyBoxFit(BoxFit.contain, _videoSourceSize, viewport).destination;
  }

  Offset _clampedPan(Offset pan, double zoom, Size viewport) {
    final fitted = _fittedVideoSize(viewport);
    final maxX = math.max(0.0, (fitted.width * zoom - viewport.width) / 2);
    final maxY = math.max(0.0, (fitted.height * zoom - viewport.height) / 2);
    return Offset(
      pan.dx.clamp(-maxX, maxX).toDouble(),
      pan.dy.clamp(-maxY, maxY).toDouble(),
    );
  }

  Rect _videoRect(Size viewport) {
    final fitted = _fittedVideoSize(viewport);
    final pan = _clampedPan(_pan, _zoom, viewport);
    return Rect.fromCenter(
      center: viewport.center(Offset.zero) + pan,
      width: fitted.width * _zoom,
      height: fitted.height * _zoom,
    );
  }

  // Un-zoomed, un-panned rect the texture widget permanently occupies.
  Rect _fittedRect(Size viewport) {
    final fitted = _fittedVideoSize(viewport);
    return Rect.fromCenter(
      center: viewport.center(Offset.zero),
      width: fitted.width,
      height: fitted.height,
    );
  }

  // Zoom/pan ride on this compositor transform over the constant-size
  // texture widget: resizing the Texture itself on every pinch frame makes
  // the Android surface flicker, scaling the layer does not. The matrix is
  // in the widget-local space (origin at the fitted rect top-left): a child
  // point p ends up at viewportCenter + pan + zoom * (p - center) in
  // viewport coordinates, exactly matching what _videoRect computes for the
  // input overlay and cursor.
  Matrix4 _zoomMatrix(Size viewport) {
    final fitted = _fittedVideoSize(viewport);
    final pan = _clampedPan(_pan, _zoom, viewport);
    final cx = fitted.width / 2;
    final cy = fitted.height / 2;
    final tx = pan.dx + cx * (1 - _zoom);
    final ty = pan.dy + cy * (1 - _zoom);
    return Matrix4.translationValues(
      tx,
      ty,
      0,
    ).multiplied(Matrix4.diagonal3Values(_zoom, _zoom, 1));
  }

  Offset _normalizedVideoPosition(Offset position, Rect rect) {
    if (rect.width <= 0 || rect.height <= 0) return const Offset(0.5, 0.5);
    return Offset(
      ((position.dx - rect.left) / rect.width).clamp(0.0, 1.0).toDouble(),
      ((position.dy - rect.top) / rect.height).clamp(0.0, 1.0).toDouble(),
    );
  }

  Offset _twoFingerCenter() {
    final points = _pointers.values.take(2).toList();
    return Offset(
      (points[0].dx + points[1].dx) / 2,
      (points[0].dy + points[1].dy) / 2,
    );
  }

  double _twoFingerSpan() {
    final points = _pointers.values.take(2).toList();
    return (points[0] - points[1]).distance;
  }

  void _zoomAround(double targetZoom, Offset focal, Size viewport) {
    final zoom = targetZoom.clamp(_minZoom, _maxZoom).toDouble();
    final center = viewport.center(Offset.zero);
    final currentPan = _clampedPan(_pan, _zoom, viewport);
    final anchor = focal - center - currentPan;
    final pan = focal - center - anchor * (zoom / _zoom);
    setState(() {
      _zoom = zoom;
      _pan = _clampedPan(pan, zoom, viewport);
    });
  }

  void _zoomBy(double factor, Size viewport) {
    _zoomAround(_zoom * factor, viewport.center(Offset.zero), viewport);
  }

  void _resetZoom() {
    setState(() {
      _zoom = 1.0;
      _pan = Offset.zero;
    });
  }

  void _applyPinchTransform(
    Offset currentCenter,
    double currentSpan,
    Size viewport,
  ) {
    if (_pinchStartSpan <= 0 || _pinchStartZoom <= 0) return;
    final zoom = (_pinchStartZoom * currentSpan / _pinchStartSpan)
        .clamp(_minZoom, _maxZoom)
        .toDouble();
    final viewportCenter = viewport.center(Offset.zero);
    final anchor = _pinchStartCenter - viewportCenter - _pinchStartPan;
    final pan =
        currentCenter - viewportCenter - anchor * (zoom / _pinchStartZoom);
    setState(() {
      _zoom = zoom;
      _pan = _clampedPan(pan, zoom, viewport);
    });
  }

  void _onPointerDown(PointerDownEvent e, Size size) {
    _pointers[e.pointer] = e.localPosition;
    if (_pointers.length == 1) {
      _downPos = e.localPosition;
      _downTime = DateTime.now();
      _moved = false;
      _scrolling = false;
      _pinching = false;
      _multiTouchActive = false;
      _longPressFired = false;
      _dragging = false;
      _twoFingerTapCandidate = false;
      _scrollAccum = 0;
      _lastPos = e.localPosition;
      final rect = _videoRect(size);
      _touchContactValid = rect.contains(e.localPosition);
      final normalized = _normalizedVideoPosition(e.localPosition, rect);
      _nx = normalized.dx;
      _ny = normalized.dy;
      if (_mode == InputMode.touch && _touchContactValid) {
        c.mouseMove(_nx, _ny);
      }
      _longPressTimer?.cancel();
      _longPressTimer = Timer(const Duration(milliseconds: 550), () {
        if (_moved || _multiTouchActive) return;
        _longPressFired = true;
        if (_mode == InputMode.touch && _touchContactValid) {
          c.mouseButton(1, true, _nx, _ny);
          c.mouseButton(1, false, _nx, _ny);
        }
      });
    } else if (_pointers.length == 2) {
      _multiTouchActive = true;
      _scrolling = false;
      _pinching = false;
      _longPressTimer?.cancel();
      _pinchStartSpan = math.max(1.0, _twoFingerSpan());
      _pinchStartCenter = _twoFingerCenter();
      _lastTwoFingerCenter = _pinchStartCenter;
      _pinchStartZoom = _zoom;
      _pinchStartPan = _clampedPan(_pan, _zoom, size);
      _scrollAccum = 0;
      if (!_moved &&
          !_longPressFired &&
          DateTime.now().difference(_downTime).inMilliseconds < 300 &&
          _mode == InputMode.mouse) {
        // two fingers coming down together on a quiet touchpad: right click
        _twoFingerTapCandidate = true;
      }
    }
  }

  void _onTwoFingerMove(Size size) {
    if (_pointers.length < 2) return;
    final center = _twoFingerCenter();
    final span = _twoFingerSpan();
    final startSpan = math.max(1.0, _pinchStartSpan);
    final spanDelta = (span - startSpan).abs();
    final centerDelta = center - _pinchStartCenter;
    if (centerDelta.distance > 12) {
      _moved = true;
      _longPressTimer?.cancel();
    }

    if (!_pinching && !_scrolling) {
      final spanRatio = spanDelta / startSpan;
      if (spanRatio > 0.10 &&
          spanDelta > 14 &&
          spanDelta > centerDelta.dy.abs() * 0.35) {
        _pinching = true;
        _moved = true;
        _twoFingerTapCandidate = false;
      } else if (centerDelta.dy.abs() > 16 &&
          centerDelta.dy.abs() > spanDelta * 1.5) {
        _scrolling = true;
        _moved = true;
        _twoFingerTapCandidate = false;
        _lastTwoFingerCenter = center;
      }
    }

    if (_pinching) {
      _applyPinchTransform(center, span, size);
    } else if (_scrolling) {
      final last = _lastTwoFingerCenter;
      if (last != null) {
        _scrollAccum += center.dy - last.dy;
        if (_scrollAccum.abs() >= 40) {
          c.wheel(_scrollAccum < 0 ? -120 : 120);
          _scrollAccum = 0;
        }
      }
    }
    _lastTwoFingerCenter = center;
  }

  void _onPointerMove(PointerMoveEvent e, Size size) {
    _pointers[e.pointer] = e.localPosition;
    if (_multiTouchActive) {
      _onTwoFingerMove(size);
      return;
    }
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

    final rect = _videoRect(size);
    if (_mode == InputMode.touch) {
      if (_touchContactValid) {
        final normalized = _normalizedVideoPosition(pos, rect);
        _nx = normalized.dx;
        _ny = normalized.dy;
        c.mouseMove(_nx, _ny);
      }
    } else if (dx != 0 || dy != 0) {
      // touchpad: relative movement with mild acceleration
      const sensitivity = 1.6;
      final scaleWidth = math.max(1.0, rect.width);
      final scaleHeight = math.max(1.0, rect.height);
      setState(() {
        _cursorX = (_cursorX + dx / scaleWidth * sensitivity).clamp(0.0, 1.0);
        _cursorY = (_cursorY + dy / scaleHeight * sensitivity).clamp(0.0, 1.0);
      });
      c.mouseMove(_cursorX, _cursorY);
    }
  }

  void _onPointerUp(PointerUpEvent e) {
    _pointers.remove(e.pointer);
    if (_pointers.isNotEmpty) return;
    _longPressTimer?.cancel();
    final elapsed = DateTime.now().difference(_downTime).inMilliseconds;
    final twoFingerTap =
        _twoFingerTapCandidate &&
        !_moved &&
        !_pinching &&
        !_scrolling &&
        elapsed < 400;
    if (twoFingerTap) {
      c.mouseButton(1, true, _cursorX, _cursorY);
      c.mouseButton(1, false, _cursorX, _cursorY);
    } else if (!_moved &&
        !_multiTouchActive &&
        !_longPressFired &&
        elapsed < 400) {
      if (_mode == InputMode.touch) {
        if (_touchContactValid) {
          c.mouseButton(0, true, _nx, _ny);
          c.mouseButton(0, false, _nx, _ny);
        }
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
    _pinching = false;
    _multiTouchActive = false;
    _twoFingerTapCandidate = false;
    _touchContactValid = false;
    _lastTwoFingerCenter = null;
    _lastPos = null;
    _downPos = null;
  }

  // Diff-based keyboard sync: the host mirrors the same type/backspace
  // sequence, so transient composition text converges to exactly what the
  // IME finally commits. Skipping composition updates instead poisons the
  // diff baseline and nothing is ever sent. Everything - text, backspaces,
  // Enter, Tab - travels as one ordered reliable text stream; the host maps
  // the control characters to real keys.
  void _syncTypedText(String newText) {
    final edit = buildTextSync(_typedSoFar, newText);
    for (final part in chunkText(edit)) {
      c.postText(part);
    }
    _typedSoFar = newText;
  }

  void _dismissKeyboard() {
    setState(() {
      _keyboardOn = false;
      _keysFocus.unfocus();
      _keysController.clear();
      _typedSoFar = '';
    });
  }

  void _selectKeyboardMode(KeyboardMode mode) {
    if (_keyboardOn && _kbMode == mode) {
      _dismissKeyboard();
      return;
    }
    setState(() {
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

  bool _disconnectDialogOpen = false;

  Future<void> _confirmDisconnect() async {
    if (_disconnectDialogOpen) return;
    _disconnectDialogOpen = true;
    final disconnect = await showDialog<bool>(
      context: context,
      builder: (dialogContext) => AlertDialog(
        backgroundColor: Colors.white,
        surfaceTintColor: Colors.transparent,
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(10),
          side: const BorderSide(color: GeistColors.line),
        ),
        title: const Text(
          '断开连接？',
          style: TextStyle(
            color: GeistColors.ink,
            fontSize: 16,
            fontWeight: FontWeight.w600,
          ),
        ),
        content: const Text(
          '当前远程会话仍在运行，断开后将返回主页。',
          style: TextStyle(color: GeistColors.inkSecondary, fontSize: 13),
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.of(dialogContext).pop(false),
            child: const Text(
              '取消',
              style: TextStyle(color: GeistColors.inkSecondary),
            ),
          ),
          TextButton(
            onPressed: () => Navigator.of(dialogContext).pop(true),
            child: const Text(
              '断开连接',
              style: TextStyle(
                color: GeistColors.danger,
                fontWeight: FontWeight.w600,
              ),
            ),
          ),
        ],
      ),
    );
    _disconnectDialogOpen = false;
    if (disconnect == true && mounted) {
      widget.onDisconnect();
    }
  }

  @override
  Widget build(BuildContext context) {
    // The video viewport shrinks when a keyboard occupies the bottom: the
    // device IME through resizeToAvoidBottomInset, the on-screen panels by
    // living in this Column. The fit/clamp math only ever sees the leftover
    // constraints, so the picture is pushed up instead of being covered.
    return PopScope(
      canPop: false,
      onPopInvokedWithResult: (didPop, result) {
        if (!didPop) _confirmDisconnect();
      },
      child: Scaffold(
        backgroundColor: Colors.black,
        resizeToAvoidBottomInset: true,
        body: Column(
          children: [
            Expanded(
              child: AnimatedBuilder(
                animation: widget.controller,
                builder: (context, _) {
                  return LayoutBuilder(
                    builder: (context, constraints) {
                      final size = Size(
                        constraints.maxWidth,
                        constraints.maxHeight,
                      );
                      final topInset = MediaQuery.of(context).padding.top;
                      final bottomInset = MediaQuery.of(context).padding.bottom;
                      final videoRect = _videoRect(size);
                      return Stack(
                        fit: StackFit.expand,
                        children: [
                          // ----- video texture -----
                          if (widget.controller.textureId >= 0)
                            Positioned.fromRect(
                              rect: _fittedRect(size),
                              child: Transform(
                                transform: _zoomMatrix(size),
                                child: Texture(
                                  textureId: widget.controller.textureId,
                                  filterQuality: FilterQuality.medium,
                                ),
                              ),
                            ),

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
                                painter: _CursorPainter(
                                  _cursorX,
                                  _cursorY,
                                  videoRect,
                                ),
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
                                    style: const TextStyle(
                                      color: Colors.transparent,
                                    ),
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
                                      : (widget.controller.stats.failReason != 0
                                            ? sessionFailMessage(
                                                widget
                                                    .controller
                                                    .stats
                                                    .failReason,
                                              )
                                            : '连接中断，正在重连…'),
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
                                  _zoomMenu(size),
                                  _qualityMenu(),
                                  _clipboardMenu(),
                                  _barButton(
                                    '断开',
                                    widget.onDisconnect,
                                    primary: true,
                                  ),
                                ],
                              ),
                            ),
                          ),

                          // ----- IME keyboard dismiss pill -----
                          if (_keyboardOn && _kbMode == KeyboardMode.ime)
                            Positioned(
                              right: 8,
                              bottom: bottomInset + 8,
                              child: GestureDetector(
                                onTap: _dismissKeyboard,
                                child: Container(
                                  padding: const EdgeInsets.symmetric(
                                    horizontal: 10,
                                    vertical: 6,
                                  ),
                                  decoration: BoxDecoration(
                                    color: Colors.white.withAlpha(224),
                                    borderRadius: BorderRadius.circular(8),
                                    border: Border.all(color: GeistColors.line),
                                  ),
                                  child: const Row(
                                    mainAxisSize: MainAxisSize.min,
                                    children: [
                                      Icon(
                                        Icons.keyboard_hide,
                                        size: 16,
                                        color: GeistColors.ink,
                                      ),
                                      SizedBox(width: 4),
                                      Text(
                                        '收起键盘',
                                        style: TextStyle(
                                          color: GeistColors.ink,
                                          fontSize: 12,
                                        ),
                                      ),
                                    ],
                                  ),
                                ),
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
                                        c.mouseButton(
                                          0,
                                          true,
                                          _cursorX,
                                          _cursorY,
                                        );
                                        c.mouseButton(
                                          0,
                                          false,
                                          _cursorX,
                                          _cursorY,
                                        );
                                      }),
                                      _stripButton('中键', () {
                                        c.mouseButton(
                                          2,
                                          true,
                                          _cursorX,
                                          _cursorY,
                                        );
                                        c.mouseButton(
                                          2,
                                          false,
                                          _cursorX,
                                          _cursorY,
                                        );
                                      }),
                                      _stripButton('右键', () {
                                        c.mouseButton(
                                          1,
                                          true,
                                          _cursorX,
                                          _cursorY,
                                        );
                                        c.mouseButton(
                                          1,
                                          false,
                                          _cursorX,
                                          _cursorY,
                                        );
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
            ),
            // ----- virtual keyboard / shortcuts panel -----
            // In the layout (not an overlay) so the video viewport above
            // shrinks instead of being covered. The hide bar doubles as the
            // collapse button.
            if (_keyboardOn && _kbMode != KeyboardMode.ime)
              SafeArea(
                top: false,
                child: Center(
                  child: ConstrainedBox(
                    constraints: const BoxConstraints(maxWidth: 920),
                    child: Column(
                      mainAxisSize: MainAxisSize.min,
                      children: [
                        GestureDetector(
                          behavior: HitTestBehavior.opaque,
                          onTap: _dismissKeyboard,
                          child: Container(
                            height: 26,
                            width: double.infinity,
                            color: GeistColors.pageBg.withAlpha(245),
                            child: const Align(
                              alignment: Alignment.centerRight,
                              child: Padding(
                                padding: EdgeInsets.only(right: 10),
                                child: Icon(
                                  Icons.keyboard_hide,
                                  size: 18,
                                  color: GeistColors.inkSecondary,
                                ),
                              ),
                            ),
                          ),
                        ),
                        _kbMode == KeyboardMode.full
                            ? VirtualKeyboard(sender: _keySender)
                            : ShortcutPanel(sender: _keySender),
                      ],
                    ),
                  ),
                ),
              ),
          ],
        ),
      ),
    );
  }

  Widget _zoomMenu(Size viewport) {
    return PopupMenuButton<String>(
      tooltip: '缩放',
      onSelected: (action) {
        if (action == 'in') {
          _zoomBy(1.25, viewport);
        } else if (action == 'out') {
          _zoomBy(0.8, viewport);
        } else if (action == 'reset') {
          _resetZoom();
        }
      },
      itemBuilder: (context) => [
        const PopupMenuItem(
          value: 'in',
          child: Text('放大', style: TextStyle(fontSize: 14)),
        ),
        const PopupMenuItem(
          value: 'out',
          child: Text('缩小', style: TextStyle(fontSize: 14)),
        ),
        PopupMenuItem(
          value: 'reset',
          enabled: _zoom != 1.0,
          child: const Text('还原', style: TextStyle(fontSize: 14)),
        ),
      ],
      child: Padding(
        padding: const EdgeInsets.symmetric(horizontal: 8, vertical: 6),
        child: Text(
          '${(_zoom * 100).round()}%',
          style: const TextStyle(color: GeistColors.ink, fontSize: 13),
        ),
      ),
    );
  }

  Widget _clipboardMenu() {
    return PopupMenuButton<VoidCallback>(
      tooltip: '剪贴板',
      onSelected: (action) => action(),
      itemBuilder: (context) => [
        PopupMenuItem(
          value: () => _showClipboardResult(c.copyRemoteClipboard()),
          child: const Text('复制最近收到的远端文本到手机'),
        ),
        PopupMenuItem(
          value: () => _showClipboardResult(c.sendPhoneClipboard()),
          child: const Text('发送手机剪贴板文本到远端'),
        ),
      ],
      child: const Padding(
        padding: EdgeInsets.symmetric(horizontal: 8, vertical: 6),
        child: Icon(Icons.content_paste, size: 16),
      ),
    );
  }

  Future<void> _showClipboardResult(Future<String> result) async {
    final message = await result;
    if (!mounted) return;
    ScaffoldMessenger.of(context)
        .showSnackBar(SnackBar(content: Text(message)));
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
  final Rect videoRect;
  _CursorPainter(this.x, this.y, this.videoRect);

  @override
  void paint(Canvas canvas, Size size) {
    final px = videoRect.left + x * videoRect.width;
    final py = videoRect.top + y * videoRect.height;
    final center = Offset(px, py);
    final black = Paint()..color = Colors.black;
    final white = Paint()..color = Colors.white;
    canvas.drawCircle(center, 11, black);
    canvas.drawCircle(center, 9, white);
    canvas.drawCircle(center, 2.5, black);
  }

  @override
  bool shouldRepaint(_CursorPainter old) =>
      old.x != x || old.y != y || old.videoRect != videoRect;
}
