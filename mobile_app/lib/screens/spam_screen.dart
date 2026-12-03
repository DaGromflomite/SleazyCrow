import 'dart:async';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:provider/provider.dart';
import '../providers/ble_provider.dart';
import '../providers/firmware_protocol.dart';
import '../models/spoof_list.dart';
import '../services/spam_list_store.dart';
import '../theme/app_colors.dart';

/// Spoof / Spam section. A top TabBar (matching the app's other sections) switches
/// between "Spoof List" (custom 32-entry lists → BLE names or WiFi SSIDs) and
/// "BLE Spam" (Sour Apple & the pairing-popup floods — ported in later).
class SpamScreen extends StatelessWidget {
  const SpamScreen({super.key});

  @override
  Widget build(BuildContext context) {
    return DefaultTabController(
      length: 2,
      child: Column(
        children: [
          Container(
            decoration: const BoxDecoration(gradient: AppColors.cyberGradient),
            child: const TabBar(
              labelColor: Colors.white,
              unselectedLabelColor: Colors.white70,
              indicatorColor: Colors.white,
              tabs: [
                Tab(icon: Icon(Icons.format_list_bulleted, size: 20), text: 'Spoof List'),
                Tab(icon: Icon(Icons.bluetooth_searching, size: 20), text: 'BLE Spam'),
              ],
            ),
          ),
          const Expanded(
            child: TabBarView(
              children: [
                _SpoofListTab(),
                _BleSpamTab(),
              ],
            ),
          ),
        ],
      ),
    );
  }
}

// ── Tab 1: Spoof List ────────────────────────────────────────────────────────
class _SpoofListTab extends StatefulWidget {
  const _SpoofListTab();
  @override
  State<_SpoofListTab> createState() => _SpoofListTabState();
}

class _SpoofListTabState extends State<_SpoofListTab> {
  static const _wifiDurations = {
    '1 min': 60, '5 min': 300, '10 min': 600, '30 min': 1800, '1 hour': 3600,
  };

  List<SpoofList> _lists = [];
  int? _selected;
  bool _loading = true;
  bool _wifi = false; // false = BLE names, true = WiFi SSIDs
  int _durationSec = 300;
  Timer? _statusTimer;

  @override
  void initState() {
    super.initState();
    _reload();
  }

  @override
  void dispose() {
    _statusTimer?.cancel();
    super.dispose();
  }

  Future<void> _reload() async {
    final ble = context.read<BleProvider>();
    final lists = await SpamListStore.load(ble);
    if (!mounted) return;
    setState(() {
      _lists = lists;
      if (_lists.isNotEmpty && (_selected == null || _selected! >= _lists.length)) {
        _selected = 0;
      }
      _loading = false;
    });
  }

  Future<void> _persist() async {
    final ble = context.read<BleProvider>();
    final onSd = await SpamListStore.save(ble, _lists);
    if (!mounted) return;
    final msg = onSd ? 'Saved to SD card' : 'Saved locally (connect the Crow to sync to SD)';
    ScaffoldMessenger.of(context).showSnackBar(
      SnackBar(content: Text(msg), backgroundColor: onSd ? AppColors.success : AppColors.warning, duration: const Duration(seconds: 2)),
    );
  }

  Future<void> _openEditor({SpoofList? existing}) async {
    final result = await Navigator.of(context).push<SpoofList>(
      MaterialPageRoute(builder: (_) => _ListEditorScreen(existing: existing)),
    );
    if (result == null) return;
    setState(() {
      if (existing != null) {
        final i = _lists.indexOf(existing);
        if (i >= 0) _lists[i] = result; else _lists.add(result);
      } else {
        _lists.add(result);
      }
      _selected = _lists.indexOf(result);
    });
    await _persist();
  }

  Future<void> _transmit() async {
    final ble = context.read<BleProvider>();
    if (!ble.isConnected) {
      _snack('Connect the Crow first', AppColors.warning);
      return;
    }
    if (_selected == null) {
      _snack('Pick a list first', AppColors.warning);
      return;
    }
    final list = _lists[_selected!];
    final entries = list.cleanEntries;
    if (entries.isEmpty) {
      _snack('That list is empty', AppColors.warning);
      return;
    }
    if (!FirmwareBinaryProtocol.spamStartFitsOnePacket(
        _wifi ? FirmwareBinaryProtocol.SPAM_MODE_WIFI : FirmwareBinaryProtocol.SPAM_MODE_BLE,
        1, _wifi ? _durationSec : 0, entries)) {
      _snack('List too long for one transmission — shorten the names or entries', AppColors.error);
      return;
    }
    final ok = await ble.startSpam(entries: entries, wifi: _wifi, durationSec: _wifi ? _durationSec : 0);
    if (!mounted) return;
    if (!ok) {
      _snack('Could not start broadcast', AppColors.error);
      return;
    }
    if (_wifi) {
      // WiFi drops BLE and reboots when done — no live link to poll.
      _snack('WiFi broadcast started — the Crow drops BLE and reboots when it finishes, then reconnects', AppColors.primaryAccent);
    } else {
      // BLE keeps the link — poll status for the live counter.
      _statusTimer?.cancel();
      _statusTimer = Timer.periodic(const Duration(seconds: 2), (_) {
        final b = context.read<BleProvider>();
        if (b.isConnected && b.spamRunning) {
          b.requestSpamStatus();
        } else {
          _statusTimer?.cancel();
        }
      });
    }
  }

  Future<void> _stop() async {
    _statusTimer?.cancel();
    await context.read<BleProvider>().stopSpam();
  }

  void _snack(String m, Color c) {
    ScaffoldMessenger.of(context).showSnackBar(
      SnackBar(content: Text(m), backgroundColor: c, duration: const Duration(seconds: 3)),
    );
  }

  @override
  Widget build(BuildContext context) {
    if (_loading) {
      return const Center(child: CircularProgressIndicator(color: AppColors.primaryAccent));
    }
    return Consumer<BleProvider>(
      builder: (context, ble, _) {
        final running = ble.spamRunning;
        return ListView(
          padding: const EdgeInsets.all(12),
          children: [
            if (running) _liveCard(ble) else ...[
              _listsCard(),
              const SizedBox(height: 10),
              _broadcastCard(ble),
            ],
          ],
        );
      },
    );
  }

  Widget _card({required String title, required IconData icon, required Widget child}) {
    return Container(
      decoration: BoxDecoration(
        color: AppColors.surfaceElevated,
        border: Border.all(color: AppColors.borderDefault),
        borderRadius: BorderRadius.circular(10),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Padding(
            padding: const EdgeInsets.fromLTRB(14, 12, 14, 6),
            child: Row(children: [
              Icon(icon, color: AppColors.primaryAccent, size: 18),
              const SizedBox(width: 8),
              Text(title, style: const TextStyle(color: AppColors.primaryAccent, fontWeight: FontWeight.bold, fontSize: 14)),
            ]),
          ),
          const Divider(color: AppColors.borderDefault, height: 1),
          Padding(padding: const EdgeInsets.all(12), child: child),
        ],
      ),
    );
  }

  Widget _listsCard() {
    return _card(
      title: 'Your lists',
      icon: Icons.sd_storage,
      child: Column(
        children: [
          if (_lists.isEmpty)
            const Padding(
              padding: EdgeInsets.symmetric(vertical: 10),
              child: Text('No lists yet — make one below.', style: TextStyle(color: AppColors.secondaryText, fontSize: 13)),
            ),
          for (int i = 0; i < _lists.length; i++)
            Padding(
              padding: const EdgeInsets.only(bottom: 8),
              child: InkWell(
                onTap: () => setState(() => _selected = i),
                onLongPress: () => _openEditor(existing: _lists[i]),
                borderRadius: BorderRadius.circular(8),
                child: Container(
                  padding: const EdgeInsets.all(9),
                  decoration: BoxDecoration(
                    color: AppColors.secondaryBackground,
                    border: Border.all(color: _selected == i ? AppColors.primaryAccent : AppColors.borderDefault),
                    borderRadius: BorderRadius.circular(8),
                  ),
                  child: Row(children: [
                    Icon(_selected == i ? Icons.radio_button_checked : Icons.radio_button_off,
                        color: _selected == i ? AppColors.primaryAccent : AppColors.disabledText, size: 18),
                    const SizedBox(width: 10),
                    Expanded(child: Text(_lists[i].name, style: const TextStyle(color: AppColors.primaryText, fontWeight: FontWeight.w600, fontSize: 13))),
                    Text('${_lists[i].cleanEntries.length} entries', style: const TextStyle(color: AppColors.secondaryText, fontSize: 11)),
                    IconButton(
                      icon: const Icon(Icons.edit, size: 16, color: AppColors.secondaryText),
                      onPressed: () => _openEditor(existing: _lists[i]),
                      visualDensity: VisualDensity.compact,
                    ),
                  ]),
                ),
              ),
            ),
          OutlinedButton.icon(
            onPressed: () => _openEditor(),
            icon: const Icon(Icons.add, size: 18),
            label: const Text('Make spoof list'),
            style: OutlinedButton.styleFrom(
              foregroundColor: AppColors.cyanAccent,
              side: const BorderSide(color: AppColors.cyanAccent),
              minimumSize: const Size.fromHeight(42),
            ),
          ),
        ],
      ),
    );
  }

  Widget _broadcastCard(BleProvider ble) {
    final sel = (_selected != null && _selected! < _lists.length) ? _lists[_selected!] : null;
    return _card(
      title: 'Broadcast',
      icon: Icons.settings_input_antenna,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          // mode toggle
          SegmentedButton<bool>(
            segments: const [
              ButtonSegment(value: false, icon: Icon(Icons.bluetooth, size: 16), label: Text('BLE names')),
              ButtonSegment(value: true, icon: Icon(Icons.wifi, size: 16), label: Text('WiFi SSIDs')),
            ],
            selected: {_wifi},
            onSelectionChanged: (s) => setState(() => _wifi = s.first),
            style: ButtonStyle(
              visualDensity: VisualDensity.compact,
              textStyle: WidgetStatePropertyAll(const TextStyle(fontSize: 12)),
            ),
          ),
          if (_wifi) ...[
            const SizedBox(height: 10),
            Row(children: [
              const Text('For ', style: TextStyle(color: AppColors.secondaryText, fontSize: 12)),
              DropdownButton<int>(
                value: _durationSec,
                dropdownColor: AppColors.surfaceElevated,
                style: const TextStyle(color: AppColors.primaryText, fontSize: 13),
                underline: Container(height: 1, color: AppColors.borderDefault),
                items: _wifiDurations.entries
                    .map((e) => DropdownMenuItem(value: e.value, child: Text(e.key)))
                    .toList(),
                onChanged: (v) => setState(() => _durationSec = v ?? 300),
              ),
              const SizedBox(width: 6),
              const Expanded(child: Text('WiFi drops BLE & reboots when done', style: TextStyle(color: AppColors.warning, fontSize: 10))),
            ]),
          ] else
            const Padding(
              padding: EdgeInsets.only(top: 8),
              child: Text('BLE names broadcast until you stop. The app link stays connected.',
                  style: TextStyle(color: AppColors.secondaryText, fontSize: 11)),
            ),
          const SizedBox(height: 12),
          FilledButton.icon(
            onPressed: (sel == null || !ble.isConnected) ? null : _transmit,
            icon: const Icon(Icons.play_arrow),
            label: Text(sel == null ? 'Pick a list' : 'Transmit "${sel.name}"'),
            style: FilledButton.styleFrom(
              backgroundColor: AppColors.primaryAccent,
              foregroundColor: AppColors.primaryBackground,
              minimumSize: const Size.fromHeight(46),
            ),
          ),
          if (!ble.isConnected)
            const Padding(
              padding: EdgeInsets.only(top: 8),
              child: Text('Connect the Crow to transmit.', style: TextStyle(color: AppColors.warning, fontSize: 11)),
            ),
        ],
      ),
    );
  }

  Widget _liveCard(BleProvider ble) {
    final isWifi = ble.spamMode == FirmwareBinaryProtocol.SPAM_MODE_WIFI;
    final counter = isWifi ? ble.spamWifiBeacons : ble.spamBleCycles;
    return _card(
      title: isWifi ? 'Broadcasting — WiFi SSIDs' : 'Broadcasting — BLE names',
      icon: Icons.settings_input_antenna,
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Center(
            child: Column(children: [
              Text('$counter', style: const TextStyle(color: AppColors.cyanAccent, fontSize: 30, fontWeight: FontWeight.bold)),
              Text(isWifi ? 'beacons sent' : 'advertise cycles', style: const TextStyle(color: AppColors.secondaryText, fontSize: 12)),
            ]),
          ),
          const SizedBox(height: 10),
          _kv('Entries', '${ble.spamCount}'),
          if (isWifi) _kv('On finish', 'clean reboot → reconnect'),
          const SizedBox(height: 12),
          FilledButton.icon(
            onPressed: _stop,
            icon: const Icon(Icons.stop),
            label: const Text('Stop now'),
            style: FilledButton.styleFrom(backgroundColor: AppColors.error, foregroundColor: Colors.white, minimumSize: const Size.fromHeight(46)),
          ),
        ],
      ),
    );
  }

  Widget _kv(String k, String v) => Padding(
        padding: const EdgeInsets.symmetric(vertical: 3),
        child: Row(mainAxisAlignment: MainAxisAlignment.spaceBetween, children: [
          Text(k, style: const TextStyle(color: AppColors.secondaryText, fontSize: 12)),
          Text(v, style: const TextStyle(color: AppColors.primaryText, fontSize: 12, fontWeight: FontWeight.w600)),
        ]),
      );
}

// ── Tab 2: BLE Spam (placeholder — ported in later) ──────────────────────────
class _SpamPreset {
  final String name, subtitle;
  final IconData icon;
  final int attack;
  const _SpamPreset(this.name, this.subtitle, this.icon, this.attack);
}

class _BleSpamTab extends StatefulWidget {
  const _BleSpamTab();
  @override
  State<_BleSpamTab> createState() => _BleSpamTabState();
}

class _BleSpamTabState extends State<_BleSpamTab> {
  Timer? _poll;
  // Long-run sustained mode: universal watch cards (higher rate) or earbuds, fixed cast + pacing.
  int _longRunAttack = FirmwareBinaryProtocol.BLE_SPAM_WATCH_FIXED;

  static const _presets = [
    _SpamPreset('Sour Apple', 'iOS / macOS · AirPods + setup popups', Icons.apple, FirmwareBinaryProtocol.BLE_SPAM_APPLE),
    _SpamPreset('Fast Pair', 'Android · Google pairing cards', Icons.android, FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR),
    _SpamPreset('Swift Pair', 'Windows · "new device" popups', Icons.window, FirmwareBinaryProtocol.BLE_SPAM_SWIFTPAIR),
    _SpamPreset('Samsung', 'Galaxy · Buds + Watch EasySetup', Icons.watch, FirmwareBinaryProtocol.BLE_SPAM_SAMSUNG),
    _SpamPreset('Bad Apple', 'iOS 17 · crash advertisement', Icons.warning_amber, FirmwareBinaryProtocol.BLE_SPAM_APPLE_CRASH),
    _SpamPreset('Kitchen Sink', 'Every platform, interleaved', Icons.blur_on, FirmwareBinaryProtocol.BLE_SPAM_KITCHEN_SINK),
    _SpamPreset('Kitchen Sink+', 'Stealth · sustains past the anti-spoof clamp (pair with Long-run pacing)', Icons.auto_awesome, FirmwareBinaryProtocol.BLE_SPAM_KITCHEN_STEALTH),
    _SpamPreset('Sour Apple+', 'iOS · sustained fixed-cast Continuity', Icons.apple, FirmwareBinaryProtocol.BLE_SPAM_APPLE_FIXED),
    _SpamPreset('Tracker Alert', 'Apple Find My · triggers "unknown tracker" warning (slow)', Icons.location_searching, FirmwareBinaryProtocol.BLE_SPAM_TRACKER),
  ];

  @override
  void dispose() {
    _poll?.cancel();
    super.dispose();
  }

  void _ensurePoll(BleProvider ble) {
    if (ble.bleSpamRunning && _poll == null) {
      _poll = Timer.periodic(const Duration(milliseconds: 900), (_) {
        final b = context.read<BleProvider>();
        if (b.isConnected && b.bleSpamRunning) {
          b.requestBleSpamStatus();
        } else {
          _poll?.cancel();
          _poll = null;
        }
      });
    } else if (!ble.bleSpamRunning && _poll != null) {
      _poll?.cancel();
      _poll = null;
    }
  }

  Future<void> _start(BleProvider ble, _SpamPreset p) async {
    if (!ble.isConnected) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(content: Text('Connect to the Crow first')));
      return;
    }
    // Android pairing floods also pop on the Crow-linked phone — offer to shield
    // it first (Fast Pair, Samsung/Galaxy, etc.). iOS/Windows floods don't affect
    // this Android phone, so no prompt there.
    if (_isAndroidFlood(p.attack)) {
      final proceed = await _showProtectThisPhoneDialog();
      if (proceed != true) return;
    }
    await ble.startBleSpam(p.attack);
    _ensurePoll(ble);
  }

  /// Stop any flood; if it was an Android flood we shielded this phone for,
  /// remind the operator to turn the "Devices" notification category back on.
  Future<void> _stopSpam(BleProvider ble, int attack) async {
    await ble.stopBleSpam();
    if (!mounted) return;
    if (_isAndroidFlood(attack)) await _showReenableDialog();
  }

  // Platform channel shared with the in-app installer; also deep-links to Google
  // Play services' notification settings so the operator can make the Crow-linked
  // phone immune to its own flood. BENCH-PROVEN: turning the GMS "Devices"
  // notification category OFF (it holds "Devices within reach" = the Fast Pair
  // half-sheet) stops the pop-ups on this phone while the flood keeps running;
  // ON brings them back. Android gives no API to flip it silently, so we one-tap
  // the operator to the page. (The GMS Fast-Pair settings activity itself opens a
  // black window from a third-party app, so we deliberately avoid it.)
  static const MethodChannel _platform = MethodChannel('sleazycrow/installer');

  Future<void> _openFastPairSettings() async {
    try {
      await _platform.invokeMethod('openFastPairSettings');
    } catch (_) {/* best-effort deep link; the dialog text still guides the user */}
  }

  // Deep-link to the GMS App-info page (one tap to Force stop). Force-stopping
  // GMS clears its per-device Fast Pair anti-spam reputation, so the operator's
  // own repeatedly-tested phone starts popping again — bench-proven to restore
  // pop-ups in ~15 s. An app can't force-stop GMS silently (system permission).
  Future<void> _resetThisPhone() async {
    try {
      await _platform.invokeMethod('openGmsAppInfo');
    } catch (_) {/* best-effort deep link; dialog text still guides the user */}
  }

  Future<void> _startLongRun(BleProvider ble) async {
    if (!ble.isConnected) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(content: Text('Connect to the Crow first')));
      return;
    }
    final proceed = await _showProtectThisPhoneDialog();
    if (proceed != true) return;
    await ble.startLongRunSpam(_longRunAttack);
    _ensurePoll(ble);
  }

  Future<void> _stopLongRun(BleProvider ble) async {
    await ble.stopBleSpam();
    if (!mounted) return;
    await _showReenableDialog();
  }

  /// Pre-flight for any Android pairing flood: it also pops on the phone running
  /// the Crow. Guide the operator to turn the GMS "Devices" notification category
  /// off (BT / the Crow link are unaffected — only the pop-ups stop). Returns
  /// true to start. Shown for Fast Pair, Samsung/Galaxy and Long-run alike.
  Future<bool?> _showProtectThisPhoneDialog() {
    return showDialog<bool>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: AppColors.secondaryBackground,
        title: const Text('Protect this phone', style: TextStyle(color: AppColors.primaryAccent, fontWeight: FontWeight.bold)),
        content: Column(mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.start, children: [
          const Text(
            'This flood also triggers pairing pop-ups on THIS phone — the one linked to the Crow.\n\n'
            'On the next screen, tap "Show unused categories" if needed, open "Devices", and turn '
            'it OFF (that\'s "Devices within reach" / the Fast Pair pop-up). Your phone then stays '
            'clean while the flood runs — Bluetooth and the Crow link keep working. Turn it back on '
            'when you\'re done.',
            style: TextStyle(color: AppColors.secondaryText, fontSize: 13)),
          const SizedBox(height: 12),
          SizedBox(width: double.infinity, child: OutlinedButton.icon(
            onPressed: _openFastPairSettings,
            icon: const Icon(Icons.open_in_new, size: 18),
            label: const Text('Open notification settings'),
            style: OutlinedButton.styleFrom(foregroundColor: AppColors.primaryAccent),
          )),
          const SizedBox(height: 4),
          const Text('(Google Play services → Devices → turn it off, then come back.)',
            style: TextStyle(color: AppColors.secondaryText, fontSize: 11, fontStyle: FontStyle.italic)),
        ]),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx, false),
            child: const Text('Cancel', style: TextStyle(color: AppColors.secondaryText))),
          ElevatedButton(
            onPressed: () => Navigator.pop(ctx, true),
            style: ElevatedButton.styleFrom(backgroundColor: AppColors.primaryAccent, foregroundColor: Colors.white),
            child: const Text('Start flood')),
        ],
      ),
    );
  }

  /// After stop: remind the operator to switch the "Devices" category back on.
  Future<void> _showReenableDialog() {
    return showDialog<void>(
      context: context,
      builder: (ctx) => AlertDialog(
        backgroundColor: AppColors.secondaryBackground,
        title: const Text('Flood stopped', style: TextStyle(color: AppColors.primaryAccent, fontWeight: FontWeight.bold)),
        content: Column(mainAxisSize: MainAxisSize.min, crossAxisAlignment: CrossAxisAlignment.start, children: [
          const Text(
            'Turn the GMS "Devices" notification category back ON so your own pairing pop-ups work again.',
            style: TextStyle(color: AppColors.secondaryText, fontSize: 13)),
          const SizedBox(height: 12),
          SizedBox(width: double.infinity, child: OutlinedButton.icon(
            onPressed: _openFastPairSettings,
            icon: const Icon(Icons.open_in_new, size: 18),
            label: const Text('Open notification settings'),
            style: OutlinedButton.styleFrom(foregroundColor: AppColors.primaryAccent),
          )),
          const Divider(height: 24, color: AppColors.divider),
          const Text(
            'Testing on THIS phone and the pop-ups stopped coming even with notifications on? '
            'That\'s not a bug — Android builds a per-phone anti-spam cooldown after you\'ve '
            'flooded the same phone a lot. (Every other phone nearby is unaffected.)\n\n'
            'To make this phone pop again, force-stop Google Play services — that clears the '
            'cooldown and pop-ups come back in a few seconds.',
            style: TextStyle(color: AppColors.secondaryText, fontSize: 12)),
          const SizedBox(height: 10),
          SizedBox(width: double.infinity, child: OutlinedButton.icon(
            onPressed: _resetThisPhone,
            icon: const Icon(Icons.restart_alt, size: 18),
            label: const Text('Reset this phone\'s pop-ups'),
            style: OutlinedButton.styleFrom(foregroundColor: AppColors.cyanAccent),
          )),
          const SizedBox(height: 4),
          const Text('(Opens Google Play services → tap "Force stop" → Confirm.)',
            style: TextStyle(color: AppColors.secondaryText, fontSize: 11, fontStyle: FontStyle.italic)),
        ]),
        actions: [
          TextButton(onPressed: () => Navigator.pop(ctx),
            child: const Text('Done', style: TextStyle(color: AppColors.primaryAccent))),
        ],
      ),
    );
  }

  /// True for the Android pairing floods that pop on the operator's own phone
  /// and therefore warrant the protect/re-enable prompts.
  bool _isAndroidFlood(int attack) =>
      attack == FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR_REAL ||
      attack == FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR_ROLL ||
      attack == FirmwareBinaryProtocol.BLE_SPAM_WATCH_ROLL ||
      attack == FirmwareBinaryProtocol.BLE_SPAM_WATCH_FIXED ||
      attack == FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR ||
      attack == FirmwareBinaryProtocol.BLE_SPAM_SAMSUNG;

  bool _isLongRun(int attack) =>
      attack == FirmwareBinaryProtocol.BLE_SPAM_WATCH_FIXED ||
      attack == FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR_REAL;

  @override
  Widget build(BuildContext context) {
    return Consumer<BleProvider>(
      builder: (context, ble, _) {
        _ensurePoll(ble);
        final running = ble.bleSpamRunning;
        final activeAttack = ble.bleSpamAttack;
        return ListView(
          padding: const EdgeInsets.all(12),
          children: [
            // Live broadcast banner
            if (running)
              Container(
                margin: const EdgeInsets.only(bottom: 12),
                padding: const EdgeInsets.all(14),
                decoration: BoxDecoration(
                  gradient: AppColors.cyberGradient,
                  borderRadius: BorderRadius.circular(10),
                ),
                child: Row(children: [
                  const SizedBox(
                    width: 18, height: 18,
                    child: CircularProgressIndicator(strokeWidth: 2, valueColor: AlwaysStoppedAnimation(Colors.white)),
                  ),
                  const SizedBox(width: 12),
                  Expanded(
                    child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                      Text('Broadcasting · ${_nameFor(activeAttack)}',
                          style: const TextStyle(color: Colors.white, fontWeight: FontWeight.bold, fontSize: 14)),
                      Text('${ble.bleSpamPackets} advertisements sent',
                          style: const TextStyle(color: Colors.white70, fontSize: 12)),
                    ]),
                  ),
                  TextButton.icon(
                    onPressed: () => _stopSpam(ble, activeAttack),
                    icon: const Icon(Icons.stop, color: Colors.white, size: 18),
                    label: const Text('Stop', style: TextStyle(color: Colors.white, fontWeight: FontWeight.bold)),
                  ),
                ]),
              ),
            Container(
              decoration: BoxDecoration(
                color: AppColors.surfaceElevated,
                border: Border.all(color: AppColors.borderDefault),
                borderRadius: BorderRadius.circular(10),
              ),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  const Padding(
                    padding: EdgeInsets.fromLTRB(14, 12, 14, 6),
                    child: Row(children: [
                      Icon(Icons.campaign, color: AppColors.primaryAccent, size: 18),
                      SizedBox(width: 8),
                      Text('Pairing-popup floods', style: TextStyle(color: AppColors.primaryAccent, fontWeight: FontWeight.bold, fontSize: 14)),
                    ]),
                  ),
                  const Divider(color: AppColors.borderDefault, height: 1),
                  Padding(
                    padding: const EdgeInsets.all(12),
                    child: Column(children: [
                      for (final p in _presets)
                        _presetCard(ble, p, running && activeAttack == p.attack, running),
                    ]),
                  ),
                ],
              ),
            ),
            const SizedBox(height: 12),
            // ── Long-run sustained Android flood (push-to-start / push-to-stop) ──
            Container(
              decoration: BoxDecoration(
                color: AppColors.surfaceElevated,
                border: Border.all(color: AppColors.primaryAccent.withValues(alpha: 0.5)),
                borderRadius: BorderRadius.circular(10),
              ),
              child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                const Padding(
                  padding: EdgeInsets.fromLTRB(14, 12, 14, 6),
                  child: Row(children: [
                    Icon(Icons.all_inclusive, color: AppColors.primaryAccent, size: 18),
                    SizedBox(width: 8),
                    Text('Long-run Android (sustained)', style: TextStyle(color: AppColors.primaryAccent, fontWeight: FontWeight.bold, fontSize: 14)),
                  ]),
                ),
                const Padding(
                  padding: EdgeInsets.fromLTRB(14, 0, 14, 8),
                  child: Text('Paced pairing cards (50s on / 30s off) that keep popping without tripping Android’s spoofing filter — proven zero blocks for 15 min+ per phone.',
                      style: TextStyle(color: AppColors.secondaryText, fontSize: 11.5, height: 1.3)),
                ),
                const Divider(color: AppColors.borderDefault, height: 1),
                Padding(
                  padding: const EdgeInsets.all(12),
                  child: Column(children: [
                    Row(children: [
                      Expanded(child: _longRunChoice('Watch cards', '~10 popups/min', Icons.watch, FirmwareBinaryProtocol.BLE_SPAM_WATCH_FIXED, running)),
                      const SizedBox(width: 8),
                      Expanded(child: _longRunChoice('Earbuds', '~6 popups/min', Icons.headphones, FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR_REAL, running)),
                    ]),
                    const SizedBox(height: 10),
                    SizedBox(
                      width: double.infinity,
                      child: (running && _isLongRun(activeAttack))
                          ? ElevatedButton.icon(
                              onPressed: () => _stopLongRun(ble),
                              icon: const Icon(Icons.stop),
                              label: const Text('Stop long-run'),
                              style: ElevatedButton.styleFrom(
                                backgroundColor: AppColors.warning, foregroundColor: Colors.white,
                                padding: const EdgeInsets.symmetric(vertical: 13)),
                            )
                          : ElevatedButton.icon(
                              onPressed: running ? null : () => _startLongRun(ble),
                              icon: const Icon(Icons.play_arrow),
                              label: Text(running ? 'Stop the current flood first' : 'Start long-run'),
                              style: ElevatedButton.styleFrom(
                                backgroundColor: AppColors.primaryAccent, foregroundColor: Colors.white,
                                padding: const EdgeInsets.symmetric(vertical: 13)),
                            ),
                    ),
                  ]),
                ),
              ]),
            ),
            const SizedBox(height: 12),
            Container(
              padding: const EdgeInsets.all(12),
              decoration: BoxDecoration(
                color: AppColors.goldAccent.withValues(alpha: 0.08),
                border: Border.all(color: AppColors.goldAccent.withValues(alpha: 0.35)),
                borderRadius: BorderRadius.circular(8),
              ),
              child: const Row(crossAxisAlignment: CrossAxisAlignment.start, children: [
                Icon(Icons.info_outline, color: AppColors.goldAccent, size: 18),
                SizedBox(width: 10),
                Expanded(child: Text(
                  'Floods nearby devices with pairing/setup popups while broadcasting. Each tap starts a new flood; keeps the Crow app linked so you can stop any time. Use only on devices you own or are authorised to test.',
                  style: TextStyle(color: AppColors.goldAccent, fontSize: 11.5, height: 1.35))),
              ]),
            ),
          ],
        );
      },
    );
  }

  static String _nameFor(int attack) {
    if (attack == FirmwareBinaryProtocol.BLE_SPAM_WATCH_FIXED) return 'Long-run · Watch cards';
    if (attack == FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR_REAL) return 'Long-run · Earbuds';
    if (attack == FirmwareBinaryProtocol.BLE_SPAM_WATCH_ROLL) return 'Watch (rolling)';
    if (attack == FirmwareBinaryProtocol.BLE_SPAM_FASTPAIR_ROLL) return 'Fast Pair (rolling)';
    for (final p in _presets) {
      if (p.attack == attack) return p.name;
    }
    return 'BLE Spam';
  }

  Widget _longRunChoice(String title, String rate, IconData icon, int attack, bool running) {
    final selected = _longRunAttack == attack;
    return Material(
      color: Colors.transparent,
      child: InkWell(
        borderRadius: BorderRadius.circular(8),
        onTap: running ? null : () => setState(() => _longRunAttack = attack),
        child: Container(
          padding: const EdgeInsets.symmetric(vertical: 10, horizontal: 10),
          decoration: BoxDecoration(
            color: selected ? AppColors.primaryAccent.withValues(alpha: 0.14) : AppColors.secondaryBackground,
            border: Border.all(color: selected ? AppColors.primaryAccent : AppColors.borderDefault),
            borderRadius: BorderRadius.circular(8),
          ),
          child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
            Row(children: [
              Icon(icon, size: 18, color: selected ? AppColors.primaryAccent : AppColors.goldAccent),
              const SizedBox(width: 6),
              if (selected) const Icon(Icons.check_circle, size: 14, color: AppColors.primaryAccent),
            ]),
            const SizedBox(height: 6),
            Text(title, style: TextStyle(color: AppColors.primaryText, fontWeight: FontWeight.w600, fontSize: 13)),
            Text(rate, style: const TextStyle(color: AppColors.secondaryText, fontSize: 10.5)),
          ]),
        ),
      ),
    );
  }

  Widget _presetCard(BleProvider ble, _SpamPreset p, bool active, bool anyRunning) {
    return Padding(
      padding: const EdgeInsets.only(bottom: 8),
      child: Material(
        color: Colors.transparent,
        child: InkWell(
          borderRadius: BorderRadius.circular(8),
          onTap: () => _start(ble, p),
          child: Container(
            padding: const EdgeInsets.all(11),
            decoration: BoxDecoration(
              color: active ? AppColors.primaryAccent.withValues(alpha: 0.14) : AppColors.secondaryBackground,
              border: Border.all(color: active ? AppColors.primaryAccent : AppColors.borderDefault),
              borderRadius: BorderRadius.circular(8),
            ),
            child: Row(children: [
              Icon(p.icon, color: active ? AppColors.primaryAccent : AppColors.goldAccent, size: 20),
              const SizedBox(width: 12),
              Expanded(
                child: Column(crossAxisAlignment: CrossAxisAlignment.start, children: [
                  Text(p.name, style: TextStyle(color: AppColors.primaryText, fontWeight: FontWeight.w600, fontSize: 13.5)),
                  Text(p.subtitle, style: const TextStyle(color: AppColors.secondaryText, fontSize: 11)),
                ]),
              ),
              Icon(active ? Icons.graphic_eq : (anyRunning ? Icons.swap_horiz : Icons.play_arrow),
                  color: active ? AppColors.primaryAccent : AppColors.secondaryText, size: 20),
            ]),
          ),
        ),
      ),
    );
  }
}

// ── List editor (pushed screen): name + up to 32 entries ─────────────────────
class _ListEditorScreen extends StatefulWidget {
  final SpoofList? existing;
  const _ListEditorScreen({this.existing});
  @override
  State<_ListEditorScreen> createState() => _ListEditorScreenState();
}

class _ListEditorScreenState extends State<_ListEditorScreen> {
  late final TextEditingController _name;
  late final List<TextEditingController> _rows;

  @override
  void initState() {
    super.initState();
    _name = TextEditingController(text: widget.existing?.name ?? '');
    final entries = widget.existing?.entries ?? const <String>[];
    _rows = List.generate(SpoofList.maxEntries, (i) => TextEditingController(text: i < entries.length ? entries[i] : ''));
  }

  @override
  void dispose() {
    _name.dispose();
    for (final c in _rows) {
      c.dispose();
    }
    super.dispose();
  }

  SpoofList? _build() {
    final name = _name.text.trim().isEmpty ? 'Untitled list' : _name.text.trim();
    final entries = _rows.map((c) => c.text.trim()).where((e) => e.isNotEmpty).toList();
    if (entries.isEmpty) {
      ScaffoldMessenger.of(context).showSnackBar(
        const SnackBar(content: Text('Add at least one entry'), backgroundColor: AppColors.warning),
      );
      return null;
    }
    return SpoofList(name: name, entries: entries);
  }

  @override
  Widget build(BuildContext context) {
    final filled = _rows.where((c) => c.text.trim().isNotEmpty).length;
    return Scaffold(
      backgroundColor: AppColors.primaryBackground,
      appBar: AppBar(
        backgroundColor: AppColors.secondaryBackground,
        title: Text(widget.existing == null ? 'New spoof list' : 'Edit list'),
        actions: [
          IconButton(
            tooltip: 'Save',
            icon: const Icon(Icons.save, color: AppColors.goldAccent),
            onPressed: () {
              final l = _build();
              if (l != null) Navigator.of(context).pop(l);
            },
          ),
        ],
      ),
      body: Column(
        children: [
          Container(
            width: double.infinity,
            color: AppColors.goldAccent.withValues(alpha: 0.08),
            padding: const EdgeInsets.all(10),
            child: Text('Up to ${SpoofList.maxEntries} entries per list — shared by BLE names and WiFi SSIDs.  ($filled / ${SpoofList.maxEntries})',
                style: const TextStyle(color: AppColors.goldAccent, fontSize: 12)),
          ),
          Padding(
            padding: const EdgeInsets.fromLTRB(12, 12, 12, 0),
            child: TextField(
              controller: _name,
              style: const TextStyle(color: AppColors.primaryText),
              decoration: const InputDecoration(
                labelText: 'List name',
                labelStyle: TextStyle(color: AppColors.secondaryText),
                enabledBorder: OutlineInputBorder(borderSide: BorderSide(color: AppColors.borderDefault)),
                focusedBorder: OutlineInputBorder(borderSide: BorderSide(color: AppColors.primaryAccent)),
              ),
            ),
          ),
          Expanded(
            child: ListView.builder(
              padding: const EdgeInsets.all(12),
              itemCount: SpoofList.maxEntries,
              itemBuilder: (context, i) => Padding(
                padding: const EdgeInsets.only(bottom: 8),
                child: Row(children: [
                  SizedBox(width: 24, child: Text('${i + 1}', style: const TextStyle(color: AppColors.disabledText, fontSize: 12))),
                  Expanded(
                    child: TextField(
                      controller: _rows[i],
                      maxLength: SpoofList.maxEntries, // 32-char cap per entry
                      onChanged: (_) => setState(() {}),
                      style: const TextStyle(color: AppColors.primaryText, fontSize: 14),
                      decoration: InputDecoration(
                        isDense: true,
                        counterText: '',
                        hintText: 'tap to add…',
                        hintStyle: const TextStyle(color: AppColors.disabledText),
                        enabledBorder: const OutlineInputBorder(borderSide: BorderSide(color: AppColors.borderDefault)),
                        focusedBorder: const OutlineInputBorder(borderSide: BorderSide(color: AppColors.primaryAccent)),
                      ),
                    ),
                  ),
                ]),
              ),
            ),
          ),
          SafeArea(
            top: false,
            child: Padding(
              padding: const EdgeInsets.fromLTRB(12, 0, 12, 10),
              child: FilledButton.icon(
                onPressed: () {
                  final l = _build();
                  if (l != null) Navigator.of(context).pop(l);
                },
                icon: const Icon(Icons.save),
                label: const Text('Save list'),
                style: FilledButton.styleFrom(
                  backgroundColor: AppColors.primaryAccent,
                  foregroundColor: AppColors.primaryBackground,
                  minimumSize: const Size.fromHeight(48),
                ),
              ),
            ),
          ),
        ],
      ),
    );
  }
}
