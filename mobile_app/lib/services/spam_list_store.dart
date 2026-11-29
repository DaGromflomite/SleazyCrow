import 'dart:convert';
import 'dart:typed_data';
import 'package:shared_preferences/shared_preferences.dart';
import '../models/spoof_list.dart';
import '../providers/ble_provider.dart';

/// Stores the spoof/spam list library as one JSON catalog on the Crow's SD card
/// (/spam_lists.json, pathType 5 = SD root) — the source of truth the user asked for —
/// with a local SharedPreferences cache so the library still shows when the Crow is
/// disconnected. Saves write the cache immediately and mirror to the SD when connected.
class SpamListStore {
  static const String sdPath = '/spam_lists.json';
  static const int sdPathType = 5; // SD root (absolute path)
  static const String _prefsKey = 'spam_lists_cache_v1';

  /// Load the library. Prefers the SD catalog when connected; falls back to the
  /// local cache (and seeds the cache from SD on a successful read).
  static Future<List<SpoofList>> load(BleProvider ble) async {
    if (ble.isConnected) {
      try {
        final raw = await ble.readFileContent(sdPath, pathType: sdPathType);
        if (raw.trim().isNotEmpty) {
          final lists = _decode(raw);
          await _writeCache(raw); // keep local cache in sync
          return lists;
        }
      } catch (_) {
        // No catalog yet or read failed — fall through to the local cache.
      }
    }
    return _readCache();
  }

  /// Persist the whole library: local cache now, and mirror to the SD card when
  /// connected. Returns true if it reached the SD card.
  static Future<bool> save(BleProvider ble, List<SpoofList> lists) async {
    final raw = jsonEncode({'lists': lists.map((l) => l.toJson()).toList()});
    await _writeCache(raw);
    if (!ble.isConnected) return false;
    try {
      final bytes = Uint8List.fromList(utf8.encode(raw));
      final res = await ble.uploadFileFromBytes(bytes, sdPath, pathType: sdPathType);
      return res['success'] == true;
    } catch (_) {
      return false;
    }
  }

  static List<SpoofList> _decode(String raw) {
    try {
      final obj = jsonDecode(raw);
      final arr = (obj is Map ? obj['lists'] : obj) as List? ?? const [];
      return arr
          .whereType<Map>()
          .map((m) => SpoofList.fromJson(Map<String, dynamic>.from(m)))
          .toList();
    } catch (_) {
      return <SpoofList>[];
    }
  }

  static Future<List<SpoofList>> _readCache() async {
    try {
      final prefs = await SharedPreferences.getInstance();
      final raw = prefs.getString(_prefsKey);
      if (raw == null || raw.trim().isEmpty) return <SpoofList>[];
      return _decode(raw);
    } catch (_) {
      return <SpoofList>[];
    }
  }

  static Future<void> _writeCache(String raw) async {
    try {
      final prefs = await SharedPreferences.getInstance();
      await prefs.setString(_prefsKey, raw);
    } catch (_) {
      // best-effort cache
    }
  }
}
