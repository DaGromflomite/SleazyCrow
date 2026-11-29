#!/usr/bin/env python3
"""Confirm whether the FIXED WATCH cast (0x0B) also reaches equilibrium at 50/30 (clean reputation),
to compare against the proven earbud equilibrium. Single config, 15 min, ntfy result.
"""
import time, subprocess, serial, os

PORT="COM22"
ADB=r"C:\Users\Timot\AppData\Local\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.exe"
NTFY="ntfy.sh/gfhb-drones-48c5978f93e6d148"
LOG=os.path.join(os.path.dirname(os.path.abspath(__file__)),"fixed_sweep_results.log")
ATTACK,BURST,QUIET,CAST,DWELL,IV,WINDOW=0x0B,50,30,3,4,20,900

def ntfy(m,t="SleazyCrow watch-confirm",p=None):
    try:
        a=["curl","-s","-m","15",NTFY,"-H",f"Title: {t}","-d",m]
        if p: a[5:5]=["-H",f"Priority: {p}"]
        subprocess.run(a,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    except Exception: pass
def logline(s):
    print(s,flush=True)
    try:
        with open(LOG,"a",encoding="utf-8") as f: f.write(s+"\n")
    except Exception: pass
def sh(*a): subprocess.run([ADB,*a],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
def fr(p):
    b=bytes([0xAA,1,0,0,1,len(p)&0xFF,len(p)>>8])+p
    x=0
    for z in b: x^=z
    return b+bytes([x])

logline(f"\n[watch-confirm] 0x0B burst{BURST}/quiet{QUIET}/cast{CAST} {WINDOW//60}min {time.strftime('%H:%M:%S')}")
ntfy(f"Watch-confirm START: fixed watch 0x0B 50/30 cast3, {WINDOW//60}min clean.")
# clean reputation + revive scanner
sh("shell","am","force-stop","com.google.android.gms")
sh("shell","svc","power","stayon","true")
sh("shell","input","keyevent","KEYCODE_WAKEUP"); sh("shell","wm","dismiss-keyguard")
sh("shell","svc","bluetooth","disable"); time.sleep(3); sh("shell","svc","bluetooth","enable"); time.sleep(12)
sh("logcat","-c"); time.sleep(10)
s=serial.Serial(PORT,115200,timeout=0.2); time.sleep(3.5); s.reset_input_buffer()
s.write(fr(bytes([0x7A,IV,CAST,0,DWELL,45,BURST,QUIET]))); s.flush(); time.sleep(0.3)
s.write(fr(bytes([0x77,ATTACK]))); s.flush(); time.sleep(0.4); s.close()
sh("logcat","-c")
nb=WINDOW//30+1; bpop=[0]*nb; bblk=[0]*nb; pops=blks=0; fp=fb=None
p=subprocess.Popen([ADB,"logcat","-v","brief"],stdout=subprocess.PIPE,text=True,errors="replace")
t0=time.time()
try:
    while time.time()-t0<WINDOW:
        line=p.stdout.readline()
        if not line:
            if time.time()-t0>=WINDOW: break
            continue
        low=line.lower()
        if "fastpair" not in low and "nearby" not in low and "halfsheet" not in low: continue
        el=time.time()-t0; b=int(el//30)
        if b>=nb: continue
        if "should trigger a half sheet" in low:
            pops+=1; bpop[b]+=1
            if fp is None: fp=el
        elif "spoofing" in low or "blocking" in low:
            blks+=1; bblk[b]+=1
            if fb is None: fb=el
finally:
    p.terminate()
s=serial.Serial(PORT,115200,timeout=0.2); time.sleep(3.5); s.write(fr(bytes([0x78]))); s.flush(); time.sleep(0.3); s.close()
verd="INDEFINITE (0 blocks)" if blks==0 else f"trips {fb:.0f}s"
logline(f"  WATCH 0x0B 50/30 cast3: pops={pops} ({pops*60.0/WINDOW:.1f}/min) blocks={blks} first_pop={fp} -> {verd}")
logline(f"    pop/30s {bpop[:WINDOW//30]}")
logline(f"    blk/30s {bblk[:WINDOW//30]}")
ntfy(f"WATCH 0x0B 50/30: {pops} pops ({pops*60.0/WINDOW:.1f}/min), {blks} blocks over {WINDOW//60}min -> {verd}",
     p="high")
