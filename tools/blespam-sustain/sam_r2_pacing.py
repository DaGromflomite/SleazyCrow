#!/usr/bin/env python3
"""ROUND 2 — pacing/taper curves on the Galaxy Tab Fast Pair filter (slow accumulator, R1).
For watch cards 0x0B (cast 3), run each cadence 10 min and bin popup DECISIONS per minute to
see the taper shape. The cadence whose TAIL (min 7-10) stays highest = best sustain toward
indefinite. Clean reputation per config. Robust serial + ntfy. Unattended.
"""
import time, subprocess, serial, re
import serial.tools.list_ports as lp

TAB="R5GL556W7ZW"
ADB=r"C:\Users\Timot\AppData\Local\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.exe"
NTFY="ntfy.sh/gfhb-drones-48c5978f93e6d148"
LOG=r"C:\Users\Timot\SleazyCrow\tools\blespam-sustain\sam_research.log"
ATTACK=0x0B; CAST=3; MIN=10   # minutes per config

# (label, burst, quiet)  0,0 = continuous
CONFIGS=[("continuous",0,0),("50/30",50,30),("50/60",50,60),("30/60",30,60),("40/80",40,80)]

def ntfy(m,t="Samsung R2",p=None):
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

_ser=None
def crow_ports(): return [p.device for p in lp.comports() if 'CH340' in (p.description or '') or 'VID_1A86' in (p.hwid or '')]
def open_crow():
    global _ser
    for P in crow_ports():
        try:
            s=serial.Serial(P,115200,timeout=0.3); time.sleep(2.8); s.reset_input_buffer()
            s.write(fr(bytes([0x79]))); s.flush(); time.sleep(0.6); d=s.read(200)
            if any(d[i]==0xDB for i in range(max(0,len(d)-2))): _ser=s; logln(f"[serial] Crow {P}"); return True
            s.close()
        except Exception: pass
    return False
def send(frame):
    global _ser
    for attempt in range(8):
        try:
            if _ser is None and not open_crow(): raise IOError("no crow")
            _ser.write(frame); _ser.flush(); time.sleep(0.3); return True
        except Exception as e:
            logln(f"[serial] fail {e}; reconnect {attempt+1}")
            try: _ser.close()
            except Exception: pass
            _ser=None
            if attempt==2: ntfy("SERIAL DOWN — unplug/replug the Crow; harness retrying.",p="high")
            time.sleep(20 if attempt>=2 else 3)
    return False
def fire(b,q): send(fr(bytes([0x7A,20,CAST,0,4,45,b,q,0]))); send(fr(bytes([0x77,ATTACK])))
def stop(): send(fr(bytes([0x78])))
def clean_rep():
    sh("shell","am","force-stop","com.google.android.gms"); sh("shell","svc","power","stayon","true")
    sh("shell","input","keyevent","KEYCODE_WAKEUP"); sh("shell","wm","dismiss-keyguard")
    sh("shell","svc","bluetooth","disable"); time.sleep(3); sh("shell","svc","bluetooth","enable"); time.sleep(12)

logln(f"\n===== ROUND 2 pacing/taper {time.strftime('%H:%M:%S')} =====")
ntfy(f"ROUND 2 START: {MIN}-min taper curves, {len(CONFIGS)} cadences (~{len(CONFIGS)*(MIN+1)}min).")
if not open_crow(): ntfy("R2 abort: no Crow on serial.",p="high"); raise SystemExit(1)
results=[]
for (label,b,q) in CONFIGS:
    logln(f"\n[{label}] burst{b}/quiet{q} {MIN}min")
    clean_rep(); sh("logcat","-c")
    fire(b,q); t0=time.time()
    while time.time()-t0<MIN*60: time.sleep(10)
    stop()
    lc=out("logcat","-d","-v","time")
    mins=[0]*(MIN+1)
    for ln in lc.splitlines():
        if "should trigger a half sheet" in ln.lower():
            m=re.match(r"\d\d-\d\d (\d\d):(\d\d):(\d\d)",ln)
            if m:
                sec=int(m.group(1))*3600+int(m.group(2))*60+int(m.group(3))
                bminute=int((sec-(int(time.strftime('%H',time.localtime(t0)))*3600+int(time.strftime('%M',time.localtime(t0)))*60+int(time.strftime('%S',time.localtime(t0)))))//60)
                if 0<=bminute<len(mins): mins[bminute]+=1
    total=sum(mins); tail=sum(mins[7:10]); flat = tail>=6 and min(mins[1:10])>0
    msg=f"[{label}] total={total} per-min={mins[:10]} tail(min7-9)={tail} {'FLAT/sustains' if flat else 'tapers'}"
    logln(msg); ntfy(msg)
    results.append((label,total,tail,mins[:10],flat))
    stop(); time.sleep(5)

stop()
best=max(results,key=lambda r:r[2]) if results else None
if best:
    summary=("ROUND 2 DONE. Best sustain: %s (tail=%d, total=%d). "%(best[0],best[2],best[1]) +
             " | ".join(f"{r[0]}:tail{r[2]}" for r in results))
else: summary="ROUND 2 produced no results."
logln(summary); ntfy(summary,p="high")
