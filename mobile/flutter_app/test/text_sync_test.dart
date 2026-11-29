import 'package:flutter_test/flutter_test.dart';
import 'package:remoteflash_flutter/text_sync.dart';

void main() {
  test('append sends only the added text', () {
    expect(buildTextSync('ab', 'abc'), 'c');
  });

  test('replace tail backspaces once then types', () {
    expect(buildTextSync('abc', 'abd'), '\bd');
  });

  test('delete all is one backspace per rune', () {
    expect(buildTextSync('abc', ''), '\b\b\b');
  });

  test('emoji deletion is exactly one backspace', () {
    expect(buildTextSync('a😀', 'a'), '\b');
  });

  test('unchanged text produces no edit', () {
    expect(buildTextSync('abc', 'abc'), '');
  });

  test('newline and tab pass through unchanged', () {
    expect(buildTextSync('', 'a\nb\t'), 'a\nb\t');
  });

  test('chunkText never splits a surrogate pair', () {
    final s = '😀' * 200; // 400 UTF-16 units
    final chunks = chunkText(s, maxUnits: 100);
    expect(chunks.length, greaterThan(1));
    for (final c in chunks) {
      expect(c.isEmpty, isFalse);
      expect(c.length, lessThanOrEqualTo(100));
      // No chunk may end with a lone high surrogate or start with a lone
      // low surrogate.
      final last = c.codeUnitAt(c.length - 1);
      expect(last >= 0xD800 && last <= 0xDBFF, isFalse);
      final first = c.codeUnitAt(0);
      expect(first >= 0xDC00 && first <= 0xDFFF, isFalse);
    }
  });

  test('chunkText concatenation equals the input', () {
    for (final s in ['', 'abc', 'a😀b' * 80]) {
      expect(chunkText(s).join(), s);
    }
  });
}
