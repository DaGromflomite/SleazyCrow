#!/usr/bin/env python3
"""Self-exclusion proof: does blocking the GMS "Devices within reach" notification
channel stop the Fast Pair half-sheet while the flood still runs?

One phase: clean reputation, fire the flood over serial, sample for WINDOW sec what
actually POSTS to the notification shade from com.google.android.gms (fastpair). That
posted-notification count is the ground truth for "did the operator see a popup".

Usage: python -I exclusion_test.py <label>   (label only tags the output)
"""
import time, subprocess, serial, os, sys

PORT="COM22"
ADB=r"C:\Users\Timot\AppData\Local\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.exe"
ATTACK,BURST,QUIET,CAST,DWELL,IV=0x0B,50,30,3,4,20
WINDOW=35
LABEL=sys.argv[1] if len(sys.argv)>1 else "run"

def sh(*a): subprocess.run([ADB,*a],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
def out(*a):
    return subprocess.run([ADB,*a],stdout=subprocess.PIPE,text=True,errors="replace").stdout
def fr(p):
    b=bytes([0xAA,1,0,0,1,len(p)&0xFF,len(p)>>8])+p
    x=0
    for z in b: x^=z
    return b+bytes([x])

print(f"\n=== [{LABEL}] clean reputation + revive scanner ===",flush=True)
sh("shell","am","force-stop","com.google.android.gms")
sh("shell","svc","power","stayon","true")
sh("shell","input","keyevent","KEYCODE_WAKEUP"); sh("shell","wm","dismiss-keyguard")
sh("shell","svc","bluetooth","disable"); time.sleep(3); sh("shell","svc","bluetooth","enable"); time.sleep(12)
sh("logcat","-c")

print(f"=== [{LABEL}] start flood (0x{ATTACK:02X} watch fixed, {BURST}/{QUIET} cast{CAST}) ===",flush=True)
s=serial.Serial(PORT,115200,timeout=0.2); time.sleep(3.5); s.reset_input_buffer()
s.write(fr(bytes([0x7A,IV,CAST,0,DWELL,45,BURST,QUIET]))); s.flush(); time.sleep(0.3)
s.write(fr(bytes([0x77,ATTACK]))); s.flush(); time.sleep(0.4); s.close()

# Sample the notification shade + logcat "should trigger a half sheet" decisions.
posted=set(); decisions=0
t0=time.time()
logp=subprocess.Popen([ADB,"logcat","-v","brief","-s","FastPair:*","NearbyDiscovery:*","*:S"],
                      stdout=subprocess.PIPE,text=True,errors="replace")
while time.time()-t0<WINDOW:
    # posted notifications from GMS that look like fast pair / devices-within-reach
    d=out("shell","dumpsys","notification","--noredact")
    for blk in d.split("NotificationRecord(")[1:]:
        head=blk[:400]
        if "pkg=com.google.android.gms" in head and ("fastpair" in blk.lower() or "within reach" in blk.lower() or "tap to pair" in blk.lower() or "devices_within_reach" in blk.lower()):
            key=head.split("key=")[-1].split(" ")[0] if "key=" in head else head[:40]
            posted.add(key)
    time.sleep(2)
logp.terminate()
# count half-sheet decisions in captured logcat
lc=out("logcat","-d","-v","brief")
decisions=lc.lower().count("should trigger a half sheet")

print(f"=== [{LABEL}] RESULT: posted Fast-Pair notifications seen = {len(posted)} ; "
      f"half-sheet decisions in log = {decisions} ===",flush=True)
for k in list(posted)[:6]: print("   posted:",k,flush=True)
# stop flood
s=serial.Serial(PORT,115200,timeout=0.2); time.sleep(1); s.write(fr(bytes([0x78]))); s.flush(); time.sleep(0.3); s.close()
print(f"=== [{LABEL}] flood stopped ===",flush=True)
