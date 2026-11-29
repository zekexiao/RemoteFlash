// Virtual keyboard panels for the session page. Three modes:
//   1. 手机键盘 - the device IME drives a hidden text field (handled by the
//      session page itself, not this file)
//   2. 全键盘 - an on-screen PC layout sending scan codes, with sticky
//      Ctrl/Alt/Shift/Win modifiers that arm the next key tap
//   3. 快捷键 - a grid of preset Windows shortcut combos
// Scan codes are Set-1; extended keys carry the 0xE0xx encoding the host
// injector expects (high byte set -> KEYEVENTF_EXTENDEDKEY).
import 'package:flutter/material.dart';

import 'geist.dart';

const scanCtrl = 0x1D;
const scanShift = 0x2A;
const scanAlt = 0x38;
const scanWin = 0xE05B;

const _letters = {
  'q': 0x10,
  'w': 0x11,
  'e': 0x12,
  'r': 0x13,
  't': 0x14,
  'y': 0x15,
  'u': 0x16,
  'i': 0x17,
  'o': 0x18,
  'p': 0x19,
  'a': 0x1E,
  's': 0x1F,
  'd': 0x20,
  'f': 0x21,
  'g': 0x22,
  'h': 0x23,
  'j': 0x24,
  'k': 0x25,
  'l': 0x26,
  'z': 0x2C,
  'x': 0x2D,
  'c': 0x2E,
  'v': 0x2F,
  'b': 0x30,
  'n': 0x31,
  'm': 0x32,
};

int letterScan(String ch) => _letters[ch]!;

// Digit row scan codes: 1..9 are 0x02..0x0A, 0 is 0x0B.
int digitScan(String ch) => ch == '0' ? 0x0B : ch.codeUnitAt(0) - 0x30 + 1;

int charScan(String ch) => _letters[ch] ?? digitScan(ch);

class KeySender {
  final void Function(int scan, bool down) send;
  const KeySender(this.send);

  void tap(int scan) {
    send(scan, true);
    send(scan, false);
  }

  /// Modifier-down, key tap, modifier-up, in the order Windows expects.
  void combo(List<int> mods, int key) {
    for (final m in mods) {
      send(m, true);
    }
    tap(key);
    for (final m in mods.reversed) {
      send(m, false);
    }
  }
}

class VirtualKeyboard extends StatefulWidget {
  final KeySender sender;
  const VirtualKeyboard({super.key, required this.sender});

  @override
  State<VirtualKeyboard> createState() => _VirtualKeyboardState();
}

class _VirtualKeyboardState extends State<VirtualKeyboard> {
  // Sticky modifiers: armed keys apply to the next tap, then disarm (except
  // shift, which behaves the same - one-shot, like a phone keyboard).
  final Set<int> _armed = {};

  static const _modLabels = {
    scanCtrl: 'Ctrl',
    scanShift: 'Shift',
    scanAlt: 'Alt',
    scanWin: 'Win',
  };

  void _keyTap(int scan) {
    if (_armed.isEmpty) {
      widget.sender.tap(scan);
    } else {
      widget.sender.combo(_armed.toList(), scan);
      setState(() => _armed.clear());
    }
  }

  Widget _key(String label, int scan, {double flex = 1, bool small = false}) {
    return Expanded(
      flex: (flex * 10).round(),
      child: Padding(
        padding: const EdgeInsets.all(1.5),
        child: Material(
          color: Colors.white,
          shape: RoundedRectangleBorder(
            borderRadius: BorderRadius.circular(5),
            side: const BorderSide(color: GeistColors.line),
          ),
          child: InkWell(
            borderRadius: BorderRadius.circular(5),
            onTap: () => _keyTap(scan),
            child: Center(
              child: FittedBox(
                fit: BoxFit.scaleDown,
                child: Text(
                  label,
                  style: TextStyle(
                    color: GeistColors.ink,
                    fontSize: small ? 11 : 14,
                  ),
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }

  Widget _mod(int scan) {
    final on = _armed.contains(scan);
    return Expanded(
      flex: 10,
      child: Padding(
        padding: const EdgeInsets.all(1.5),
        child: Material(
          color: on ? GeistColors.ink : const Color(0xFFF5F5F5),
          shape: RoundedRectangleBorder(
            borderRadius: BorderRadius.circular(5),
            side: BorderSide(color: on ? GeistColors.ink : GeistColors.line),
          ),
          child: InkWell(
            borderRadius: BorderRadius.circular(5),
            onTap: () =>
                setState(() => on ? _armed.remove(scan) : _armed.add(scan)),
            child: Center(
              child: Text(
                _modLabels[scan]!,
                style: TextStyle(
                  color: on ? Colors.white : GeistColors.inkSecondary,
                  fontSize: 12,
                ),
              ),
            ),
          ),
        ),
      ),
    );
  }

  Widget _row(List<Widget> keys, {double height = 40}) {
    return SizedBox(
      height: height,
      child: Row(children: keys),
    );
  }

  @override
  Widget build(BuildContext context) {
    const rows = ['1234567890', 'qwertyuiop', 'asdfghjkl', 'zxcvbnm'];
    final shifted = _armed.contains(scanShift);
    final compact = MediaQuery.sizeOf(context).height < 500;
    final keyHeight = compact ? 32.0 : 40.0;
    final utilityHeight = compact ? 28.0 : 34.0;
    return Container(
      color: GeistColors.pageBg.withAlpha(245),
      padding: const EdgeInsets.all(4),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          _row([
            _key('Esc', scanEscKey, small: true),
            _key('Tab', 0x0F, small: true),
            for (final f in [0x3B, 0x3C, 0x3D, 0x3E])
              _key('F${f - 0x3A}', f, small: true),
            _key('Del', 0xE053, small: true),
            _key('⌫', 0x0E),
          ], height: utilityHeight),
          for (var r = 0; r < rows.length; r++)
            _row([
              if (r == 3) _key('↑', 0xE048, small: true),
              for (final ch in rows[r].split(''))
                _key(shifted ? ch.toUpperCase() : ch, charScan(ch)),
              if (r == 3) _key('↓', 0xE050, small: true),
              if (r == 1) _key('⏎', 0x1C, small: true),
            ], height: keyHeight),
          _row([
            _mod(scanCtrl),
            _mod(scanShift),
            _mod(scanAlt),
            _mod(scanWin),
            _key(' ', 0x39, flex: 3),
            _key('←', 0xE04B, small: true),
            _key('→', 0xE04D, small: true),
          ], height: keyHeight),
        ],
      ),
    );
  }
}

const scanEscKey = 0x01;

class ShortcutPanel extends StatelessWidget {
  final KeySender sender;
  const ShortcutPanel({super.key, required this.sender});

  static const _shortcuts = <String, (List<int>, int)>{
    'Ctrl+C': ([scanCtrl], 0x2E),
    'Ctrl+V': ([scanCtrl], 0x2F),
    'Ctrl+X': ([scanCtrl], 0x2D),
    'Ctrl+Z': ([scanCtrl], 0x2C),
    'Ctrl+Y': ([scanCtrl], 0x15),
    'Ctrl+A': ([scanCtrl], 0x1E),
    'Ctrl+S': ([scanCtrl], 0x1F),
    'Ctrl+F': ([scanCtrl], 0x21),
    'Alt+Tab': ([scanAlt], 0x0F),
    'Alt+F4': ([scanAlt], 0x3E),
    'Ctrl+Shift+Esc': ([scanCtrl, scanShift], 0x01),
    'Win+D': ([scanWin], 0x20),
    'Win+E': ([scanWin], 0x12),
    'Win+R': ([scanWin], 0x13),
    'Win+L': ([scanWin], 0x26),
    'Win+Shift+S': ([scanWin, scanShift], 0x1F),
  };

  @override
  Widget build(BuildContext context) {
    final entries = _shortcuts.entries.toList();
    return Container(
      color: GeistColors.pageBg.withAlpha(245),
      padding: const EdgeInsets.all(6),
      height: MediaQuery.sizeOf(context).height < 500 ? 150 : 210,
      child: LayoutBuilder(
        builder: (context, constraints) {
          final columns = constraints.maxWidth >= 820
              ? 8
              : constraints.maxWidth >= 560
              ? 6
              : 4;
          return GridView.count(
            crossAxisCount: columns,
            childAspectRatio: 2.4,
            mainAxisSpacing: 5,
            crossAxisSpacing: 5,
            children: [
              for (final e in entries)
                Material(
                  color: Colors.white,
                  shape: RoundedRectangleBorder(
                    borderRadius: BorderRadius.circular(6),
                    side: const BorderSide(color: GeistColors.line),
                  ),
                  child: InkWell(
                    borderRadius: BorderRadius.circular(6),
                    onTap: () => sender.combo(e.value.$1, e.value.$2),
                    child: Center(
                      child: FittedBox(
                        fit: BoxFit.scaleDown,
                        child: Text(
                          e.key,
                          style: const TextStyle(
                            color: GeistColors.ink,
                            fontSize: 12,
                          ),
                        ),
                      ),
                    ),
                  ),
                ),
            ],
          );
        },
      ),
    );
  }
}
