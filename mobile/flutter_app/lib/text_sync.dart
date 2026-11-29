/// Returns the edit that turns [oldText] into [newText] as one string: '\b' per deleted rune, then the added text.
String buildTextSync(String oldText, String newText) {
  final oldRunes = oldText.runes.toList();
  final newRunes = newText.runes.toList();
  var common = 0;
  while (common < oldRunes.length &&
      common < newRunes.length &&
      oldRunes[common] == newRunes[common]) {
    common++;
  }
  final deleted = oldRunes.length - common;
  return '\b' * deleted + String.fromCharCodes(newRunes.sublist(common));
}

bool _isHighSurrogate(int unit) => unit >= 0xD800 && unit <= 0xDBFF;

/// Splits [s] into chunks of at most [maxUnits] UTF-16 units without ever
/// cutting a surrogate pair.
List<String> chunkText(String s, {int maxUnits = 256}) {
  final chunks = <String>[];
  var start = 0;
  while (start < s.length) {
    var end = start + maxUnits;
    if (end >= s.length) {
      chunks.add(s.substring(start));
      break;
    }
    if (_isHighSurrogate(s.codeUnitAt(end - 1))) {
      end--;
      if (end == start) end = start + maxUnits; // maxUnits < 2: nothing better exists
    }
    chunks.add(s.substring(start, end));
    start = end;
  }
  return chunks;
}
