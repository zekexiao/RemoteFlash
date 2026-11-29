import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/virtual_keyboard.dart';

void main() {
  test('letterScan uses Windows Set-1 scan codes', () {
    expect(letterScan('q'), 0x10);
    expect(letterScan('a'), 0x1E);
    expect(letterScan('z'), 0x2C);
    expect(letterScan('m'), 0x32);
  });

  test('digitScan maps the digit row including zero', () {
    expect(digitScan('1'), 0x02);
    expect(digitScan('9'), 0x0A);
    expect(digitScan('0'), 0x0B);
  });

  test('charScan accepts letters and digits', () {
    expect(charScan('c'), 0x2E);
    expect(charScan('7'), 0x08);
  });

  test('KeySender tap sends down followed by up', () {
    final events = <(int, bool)>[];
    final sender = KeySender((scan, down) => events.add((scan, down)));

    sender.tap(0x1C);

    expect(events, [(0x1C, true), (0x1C, false)]);
  });

  test('KeySender combo presses modifiers before key and releases in reverse order', () {
    final events = <(int, bool)>[];
    final sender = KeySender((scan, down) => events.add((scan, down)));

    sender.combo([scanCtrl, scanShift], 0x01);

    expect(events, [
      (scanCtrl, true),
      (scanShift, true),
      (0x01, true),
      (0x01, false),
      (scanShift, false),
      (scanCtrl, false),
    ]);
  });
}
