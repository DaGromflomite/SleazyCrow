#!/usr/bin/env python3
"""Warm-cache long-run sustain test (real-world condition: NO GMS force-stop). Ensures the Nearby
scanner is alive (BT toggle if needed), then runs a paced attack and counts popups/blocks per 30s.

Usage: python -I duration_test2.py [attack=7] [cast=3] [dwell=4] [iv=20] [burst=50] [quiet=30] [window=480]
"""
import sys, time, subprocess, serial

PORT = "COM22"
ADB = r"C:\Users\Timot\AppData\Local\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.exe"

attack = int(sys.argv[1]) if len(sys.argv) > 1 else 7
cast   = int(sys.argv[2]) if len(sys.argv) > 2 else 3
dwell  = int(sys.argv[3]) if len(sys.argv) > 3 else 4
iv     = int(sys.argv[4]) if len(sys.argv) > 4 else 20
burst  = int(sys.argv[5]) if len(sys.argv) > 5 else 50
quiet  = int(sys.argv[6]) if len(sys.argv) > 6 else 30
window = int(sys.argv[7]) if len(sys.argv) > 7 else 480

def sh(*a):
    subprocess.run([ADB, *a], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

def frame(p):
    b = bytes([0xAA, 0x01, 0, 0, 1, len(p) & 0xFF, (len(p) >> 8) & 0xFF]) + p
    x = 0
    for z in b:
        x ^= z
    return b + bytes([x])

def nearby_alive():
    out = subprocess.run([ADB, "logcat", "-d", "-t", "1500"], capture_output=True, text=True,
                         errors="replace").stdout
    return out.count("NearbyDiscovery") > 3

def ensure_scanner():
    sh("shell", "input", "keyevent", "KEYCODE_WAKEUP")
    sh("shell", "wm", "dismiss-keyguard")
    sh("shell", "svc", "power", "stayon", "usb")
    sh("logcat", "-c")
    time.sleep(4)
    if nearby_alive():
        return True
    # revive via Bluetooth toggle (no GMS force-stop — keep the warm cache)
    sh("shell", "svc", "bluetooth", "disable"); time.sleep(3)
    sh("shell", "svc", "bluetooth", "enable");  time.sleep(10)
    sh("logcat", "-c"); time.sleep(12)
    return nearby_alive()

print(f"=== WARM-CACHE sustain: attack=0x{attack:02X} cast={cast} dwell={dwell}s iv={iv}ms "
      f"burst={burst}s quiet={quiet}s window={window}s ({window/60:.1f}min) ===", flush=True)
print(f"  nearby scanner alive = {ensure_scanner()}", flush=True)

s = serial.Serial(PORT, 115200, timeout=0.2); time.sleep(3.5); s.reset_input_buffer()
s.write(frame(bytes([0x7A, iv & 0xFF, cast & 0xFF, 0, dwell & 0xFF, 45, burst & 0xFF, quiet & 0xFF]))); s.flush(); time.sleep(0.3)
s.write(frame(bytes([0x77, attack & 0xFF]))); s.flush(); time.sleep(0.4)
s.reset_input_buffer(); s.write(frame(bytes([0x79]))); s.flush(); time.sleep(0.35)
r = s.read(256); i = r.find(0xDB)
print(f"  firmware status (run,attack,pkts)={(r[i+1],r[i+2],int.from_bytes(r[i+3:i+7],'little')) if i>=0 and len(r)-i>=7 else r[:30]}", flush=True)
s.close()

sh("logcat", "-c")
nb = window // 30 + 1
bpop = [0]*nb; bblk = [0]*nb
pops = blks = 0; first_pop = None
p = subprocess.Popen([ADB, "logcat", "-v", "brief"], stdout=subprocess.PIPE, text=True, errors="replace")
t0 = time.time()
try:
    while time.time() - t0 < window:
        line = p.stdout.readline()
        if not line:
            continue
        low = line.lower()
        if "fastpair" not in low and "nearby" not in low and "halfsheet" not in low:
            continue
        el = time.time() - t0
        b = int(el // 30)
        if "should trigger a half sheet" in low:
            pops += 1; bpop[b] += 1
            if first_pop is None:
                first_pop = el
                print(f"  [t={el:.0f}s] FIRST POPUP", flush=True)
        elif "spoofing" in low or "blocking" in low:
            blks += 1; bblk[b] += 1
finally:
    p.terminate()

s = serial.Serial(PORT, 115200, timeout=0.2); time.sleep(3.5)
s.write(frame(bytes([0x78]))); s.flush(); time.sleep(0.3); s.close()

nbk = window // 30
print(f"\n=== RESULT over {window}s ({window/60:.1f} min) ===", flush=True)
print(f"  popups total : {pops}  ({pops*60.0/window:.1f}/min)", flush=True)
print(f"  blocks total : {blks}", flush=True)
print(f"  first popup  : {('%.0fs' % first_pop) if first_pop is not None else 'none'}", flush=True)
print(f"  per-30s popups: {bpop[:nbk]}", flush=True)
print(f"  per-30s blocks: {bblk[:nbk]}", flush=True)
final_third = bpop[nbk*2//3:nbk]
print(f"  popups in final third ({nbk*2//3*30}-{nbk*30}s): {sum(final_third)} "
      f"-> {'SUSTAINED' if sum(final_third) > 0 else 'DIED OFF'}", flush=True)
