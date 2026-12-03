/// A named spoof/spam broadcast list: up to 32 text entries, broadcast as either
/// BLE device names or WiFi SSIDs (mode is chosen at transmit time — lists are
/// mode-agnostic plain text). The whole library is stored as one JSON catalog on
/// the Crow's SD card (/spam_lists.json) with a local cache for offline viewing.
class SpoofList {
  static const int maxEntries = 32;

  String name;
  List<String> entries;

  SpoofList({required this.name, List<String>? entries})
      : entries = entries ?? <String>[];

  /// Non-empty, trimmed, capped to [maxEntries].
  List<String> get cleanEntries => entries
      .map((e) => e.trim())
      .where((e) => e.isNotEmpty)
      .take(maxEntries)
      .toList();

  Map<String, dynamic> toJson() => {'name': name, 'entries': entries};

  factory SpoofList.fromJson(Map<String, dynamic> j) => SpoofList(
        name: (j['name'] ?? '') as String,
        entries: ((j['entries'] as List?) ?? const [])
            .map((e) => e.toString())
            .toList(),
      );
}
