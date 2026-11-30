#!/usr/bin/env python3
"""ROUND 1 — characterize the Galaxy Tab (SM-X238U, One UI 8.5) Fast Pair anti-spam filter.
Measures, for watch cards (0x0B, cast 3):
  (A) TRIP: from a clean phone, fire continuously and record popups-before-trip + time-to-trip
      (trip = a 20s interval with 0 new "should trigger a half sheet" decisions).
  (B) DECAY: after a trip, hold silent for T seconds, then probe 15s and count popups. Sweep T
      to find the smallest silence that lets the filter forget (-> the quiet time for indefinite).
Robust serial (auto-find CH340 port, reconnect on error, ntfy + wait on hard failure).
All results -> ntfy + local log. Unattended.
"""
import time, subprocess, serial, re
import serial.tools.list_ports as lp

TAB="R5GL556W7ZW"
ADB=r"C:\Users\Timot\AppData\Local\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.exe"
NTFY="ntfy.sh/gfhb-drones-48c5978f93e6d148"
LOG=r"C:\Users\Timot\SleazyCrow\tools\blespam-sustain\sam_research.log"
ATTACK=0x0B; CAST=3

def ntfy(m,t="Samsung R1",p=None):
    try:
        a=["curl","-s","-m","15",NTFY,"-H",f"Title: {t}","-d",m]
        if p: a[5:5]=["-H",f"Priority: {p}"]
        subprocess.run(a,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    except Exception: pass
def logln(s):
    print(s,flush=True)
    try:
        with open(LOG,"a",encoding="utf-8") as f: f.write(s+"\n")
    except Exception: pass
def sh(*a): subprocess.run([ADB,"-s",TAB,*a],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
def out(*a): return subprocess.run([ADB,"-s",TAB,*a],stdout=subprocess.PIPE,text=True,errors="replace").stdout
def fr(p):
    b=bytes([0xAA,1,0,0,1,len(p)&0xFF,len(p)>>8])+p;x=0
    for z in b: x^=z
    return b+bytes([x])

# ---- robust serial ----
_ser=None
def crow_ports():
    return [p.device for p in lp.comports() if 'CH340' in (p.description or '') or 'VID_1A86' in (p.hwid or '')]
def open_crow():
    global _ser
    for P in crow_ports():
        try:
            s=serial.Serial(P,115200,timeout=0.3); time.sleep(2.8); s.reset_input_buffer()
            s.write(fr(bytes([0x79]))); s.flush(); time.sleep(0.6); d=s.read(200)
            if any(d[i]==0xDB for i in range(max(0,len(d)-2))):
                _ser=s; logln(f"[serial] Crow on {P}"); return True
            s.close()
        except Exception: pass
    return False
def send(frame, retries=6):
    global _ser
    for attempt in range(retries):
        try:
            if _ser is None and not open_crow(): raise IOError("no crow")
            _ser.write(frame); _ser.flush(); time.sleep(0.3); return True
        except Exception as e:
            logln(f"[serial] write failed ({e}); reconnecting (try {attempt+1})")
            try: _ser.close()
            except Exception: pass
            _ser=None; time.sleep(3)
            if attempt==retries-1:
                ntfy("SERIAL DOWN — please UNPLUG/REPLUG the Crow. Harness is retrying every 30s.",p="high")
            if attempt>=retries-1:
                # keep trying slowly, wait for a replug
                for _ in range(120):  # up to ~1h
                    time.sleep(30)
                    if open_crow(): logln("[serial] recovered after replug"); break
    return False
def fire(attack,burst,quiet,cast=CAST):
    send(fr(bytes([0x7A,20,cast,0,4,45,burst,quiet,0])))
    send(fr(bytes([0x77,attack])))
def stop(): send(fr(bytes([0x78])))

def clean_rep():
    sh("shell","am","force-stop","com.google.android.gms")
    sh("shell","svc","power","stayon","true")
    sh("shell","input","keyevent","KEYCODE_WAKEUP"); sh("shell","wm","dismiss-keyguard")
    sh("shell","svc","bluetooth","disable"); time.sleep(3); sh("shell","svc","bluetooth","enable"); time.sleep(12)
def decisions():
    return out("logcat","-d").lower().count("should trigger a half sheet")

logln(f"\n===== ROUND 1 characterize {time.strftime('%H:%M:%S')} =====")
ntfy("ROUND 1 START: characterizing the Samsung Fast Pair filter (trip threshold + decay time).")
if not open_crow():
    ntfy("Can't find the Crow on any serial port — replug it. Aborting R1.",p="high")
    raise SystemExit(1)

# ---- (A) TRIP: continuous until it clamps ----
logln("\n[A] TRIP TEST (watch 0x0B continuous, clean phone)")
clean_rep(); sh("logcat","-c")
fire(ATTACK,0,0)
prev=0; t0=time.time(); trip_t=None; last_growth=time.time(); total=0
series=[]
while time.time()-t0<180:
    time.sleep(15)
    cur=decisions(); delta=cur-prev; prev=cur; total=cur
    series.append(delta)
    el=int(time.time()-t0)
    logln(f"  t={el}s  +{delta} decisions (total {cur})")
    if delta>0: last_growth=time.time()
    if time.time()-last_growth>=20 and cur>0:   # 20s with no new pops => tripped
        trip_t=el; break
stop()
trip_msg=f"[A] TRIP: {total} popups before clamp, tripped at ~{trip_t if trip_t else '>180'}s. per-15s {series}"
logln(trip_msg); ntfy(trip_msg)

# ---- (B) DECAY: how long of silence resets it ----
logln("\n[B] DECAY SWEEP (trip, silence T, probe 15s)")
decay_results=[]
for T in [20,30,45,60,90,120]:
    clean_rep(); sh("logcat","-c")
    # trip it
    fire(ATTACK,0,0); prev=0; t0=time.time(); lg=time.time()
    while time.time()-t0<150:
        time.sleep(15); cur=decisions()
        if cur-prev>0: lg=time.time()
        prev=cur
        if time.time()-lg>=20 and cur>0: break
    stop()
    # silence T
    time.sleep(T)
    # probe
    sh("logcat","-c"); fire(ATTACK,0,0); time.sleep(15); probe=decisions(); stop()
    logln(f"  T={T}s silence -> probe popups={probe}")
    decay_results.append((T,probe))
    ntfy(f"[B] decay: {T}s silence -> {probe} probe popups")
# find reset threshold: smallest T whose probe is 'healthy' (>= half of trip total or >=4)
healthy=[T for (T,p) in decay_results if p>=4]
reset=min(healthy) if healthy else None
sumd=f"[B] DECAY curve {decay_results} -> reset silence ~{reset}s" if reset else f"[B] DECAY {decay_results} -> no full reset up to 120s (filter sticky)"
logln(sumd); ntfy(sumd,p="high")

stop()
ntfy(f"ROUND 1 DONE. Trip≈{trip_t}s/{total}pops. Reset silence≈{reset}s. Next: pacing sweep around {reset}s quiet.",p="high")
logln("===== ROUND 1 complete =====")
