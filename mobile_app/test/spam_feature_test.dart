import 'dart:convert';
import 'dart:typed_data';
import 'package:flutter_test/flutter_test.dart';
import 'package:sleazycrow/services/binary_message_parser.dart';
import 'package:sleazycrow/providers/firmware_protocol.dart';
import 'package:sleazycrow/models/spoof_list.dart';

/// Verifies the Spoof/Spam feature's wire protocol byte-for-byte against the
/// firmware (SpamCommands.h / BinaryMessages.h), the 0xD8→0xDA collision fix,
/// the list payload rules, and the SpoofList model.

int _xor(List<int> bytes, int count) {
  int c = 0;
  for (int i = 0; i < count; i++) {
    c ^= bytes[i];
  }
  return c;
}

/// Assert a 0xAA single packet: [0xAA][0x01][0x00][0x01][0x01][lenLo][lenHi][msgType][payload...][xor]
void _expectPacket(Uint8List pkt, int msgType, List<int> payload) {
  expect(pkt[0], 0xAA, reason: 'magic');
  expect(pkt[1], 0x01, reason: 'packet type DATA');
  expect(pkt[2], 0x00, reason: 'chunkId');
  expect(pkt[3], 0x01, reason: 'chunkNum');
  expect(pkt[4], 0x01, reason: 'totalChunks');
  final dataLen = pkt[5] | (pkt[6] << 8);
  expect(dataLen, 1 + payload.length, reason: 'dataLen = msgType + payload');
  expect(pkt[7], msgType, reason: 'messageType');
  for (int i = 0; i < payload.length; i++) {
    expect(pkt[8 + i], payload[i], reason: 'payload byte $i');
  }
  final total = 7 + dataLen; // header + data
  expect(pkt.length, total + 1, reason: 'packet length incl checksum');
  expect(pkt[total], _xor(pkt, total), reason: 'XOR checksum');
}

void main() {
  group('Spam protocol — frame building', () {
    test('BLE start packet is byte-exact with correct checksum', () {
      final cmd = FirmwareBinaryProtocol.createSpamStartCommand(
          FirmwareBinaryProtocol.SPAM_MODE_BLE, 1, 0, ['AB', 'CD']);
      expect(cmd, isNotNull);
      // payload: [mode=1][ch=1][durLo=0][durHi=0][count=2][2]'A''B'[2]'C''D'
      final payload = [1, 1, 0, 0, 2, 2, 0x41, 0x42, 2, 0x43, 0x44];
      _expectPacket(cmd!, FirmwareBinaryProtocol.MSG_SPAM_START, payload);
    });

    test('WiFi start encodes mode 0x02 and duration little-endian', () {
      final cmd = FirmwareBinaryProtocol.createSpamStartCommand(
          FirmwareBinaryProtocol.SPAM_MODE_WIFI, 6, 3600, ['x']);
      expect(cmd, isNotNull);
      // 3600 = 0x0E10 -> lo 0x10, hi 0x0E
      final payload = [2, 6, 0x10, 0x0E, 1, 1, 0x78];
      _expectPacket(cmd!, FirmwareBinaryProtocol.MSG_SPAM_START, payload);
    });

    test('stop and status packets carry the right message type and empty payload', () {
      _expectPacket(FirmwareBinaryProtocol.createSpamStopCommand(),
          FirmwareBinaryProtocol.MSG_SPAM_STOP, []);
      _expectPacket(FirmwareBinaryProtocol.createSpamStatusCommand(),
          FirmwareBinaryProtocol.MSG_SPAM_STATUS, []);
    });

    test('command ids match the firmware (0x74/0x75/0x76)', () {
      expect(FirmwareBinaryProtocol.MSG_SPAM_START, 0x74);
      expect(FirmwareBinaryProtocol.MSG_SPAM_STOP, 0x75);
      expect(FirmwareBinaryProtocol.MSG_SPAM_STATUS, 0x76);
      expect(FirmwareBinaryProtocol.MSG_SPAM_STATUS_NOTIFY, 0xDA);
    });
  });

  group('Spam protocol — payload rules', () {
    test('caps the list at 32 entries', () {
      final many = List.generate(50, (i) => 'n$i');
      final p = FirmwareBinaryProtocol.buildSpamStartPayload(1, 1, 0, many);
      expect(p[4], 32, reason: 'count byte capped at 32');
    });

    test('drops empty/whitespace entries', () {
      final p = FirmwareBinaryProtocol.buildSpamStartPayload(1, 1, 0, ['a', '', '   ', 'b']);
      expect(p[4], 2);
    });

    test('truncates an over-long name to 32 bytes', () {
      final long = 'Z' * 50;
      final p = FirmwareBinaryProtocol.buildSpamStartPayload(1, 1, 0, [long]);
      // after [mode,ch,durLo,durHi,count] the entry is [len][bytes]
      expect(p[5], 32, reason: 'length byte clamped to 32');
      expect(p.length, 5 + 1 + 32);
    });

    test('fits-one-packet is true for a normal list, false for 32 max-length names', () {
      final normal = List.generate(32, (i) => 'Device ${i + 1}'); // ~9 chars
      expect(FirmwareBinaryProtocol.spamStartFitsOnePacket(1, 1, 0, normal), isTrue);
      final huge = List.generate(32, (i) => 'Z' * 32);
      expect(FirmwareBinaryProtocol.spamStartFitsOnePacket(1, 1, 0, huge), isFalse);
      // and the command builder refuses the oversized one
      expect(FirmwareBinaryProtocol.createSpamStartCommand(1, 1, 0, huge), isNull);
    });
  });

  group('Spam status parsing — 0xDA (and the collision fix)', () {
    test('decodes running, mode, count, bleCycles, wifiBeacons', () {
      // [0xDA][running=1][mode=1][count=10][bleCycles:4LE=0x00000122=290][wifiBeacons:4LE=0]
      final b = Uint8List.fromList([
        0xDA, 1, 1, 10,
        0x22, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
      ]);
      final r = BinaryMessageParser.parseBinaryMessage(b)!;
      expect(r['type'], 'SpamStatus');
      final d = r['data'] as Map;
      expect(d['running'], true);
      expect(d['mode'], 1);
      expect(d['count'], 10);
      expect(d['bleCycles'], 290);
      expect(d['wifiBeacons'], 0);
    });

    test('a 0xD8 frame is still a TPMS hit, NOT spam status (collision fix holds)', () {
      final b = Uint8List.fromList([
        0xD8, 0x01, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x80, 256 - 50, 0, 0,
      ]);
      final r = BinaryMessageParser.parseBinaryMessage(b)!;
      expect(r['type'], 'TpmsHit');
      expect(r['type'], isNot('SpamStatus'));
    });

    test('a short/truncated spam frame is rejected (null)', () {
      final b = Uint8List.fromList([0xDA, 1, 1, 10]); // missing counters
      expect(BinaryMessageParser.parseBinaryMessage(b), isNull);
    });
  });

  group('SpoofList model', () {
    test('JSON round-trips name and entries', () {
      final l = SpoofList(name: 'Office', entries: ['AirPods', 'Printer_2F']);
      final back = SpoofList.fromJson(jsonDecode(jsonEncode(l.toJson())));
      expect(back.name, 'Office');
      expect(back.entries, ['AirPods', 'Printer_2F']);
    });

    test('cleanEntries trims, drops empties, caps at 32', () {
      final l = SpoofList(name: 'x', entries: [
        '  spaced  ', '', '   ',
        ...List.generate(40, (i) => 'e$i'),
      ]);
      final c = l.cleanEntries;
      expect(c.length, 32);
      expect(c.first, 'spaced');
      expect(c.contains(''), isFalse);
    });
  });
}
