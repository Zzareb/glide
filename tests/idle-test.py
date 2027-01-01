#!/usr/bin/env python3
"""Left alone, Glide must do next to nothing.  Takes about 80 seconds.  usage: idle-test.py BINARY WORKDIR BOOKDIR FONTDIR"""
import os,re,shutil,struct,subprocess,sys,time
binp,wd,books,fonts=sys.argv[1:5]
shutil.rmtree(wd,ignore_errors=True); r=wd+'/root'; app=wd+'/app'
def w(p,s=''): os.makedirs(os.path.dirname(r+p),exist_ok=True); open(r+p,'w').write(s)
w('/mnt/onboard/.kobo/version','N418XXXXXXXXX,4.1.15,4.38.23171,4.1.15,4.1.15,00000000-0000-0000-0000-000000000388')
w('/dev/ntx_io'); open(r+'/dev/fb0','wb').truncate(1696*4*3584); os.makedirs(r+'/dev/input')
for i in range(3): os.mkfifo(f'{r}/dev/input/event{i}')
w('/sys/class/power_supply/battery/capacity','64\n'); w('/sys/class/power_supply/battery/status','Discharging\n')
for p in ('/sys/class/leds/aw99703-bl_FL1/color','/sys/power/state','/sys/power/state-extended','/sys/class/rtc/rtc0/wakealarm','/sys/class/graphics/fb0/power_state'): w(p)
w('/sys/class/rtc/rtc0/since_epoch','1800000000\n'); os.makedirs(app+'/data'); os.symlink(fonts,app+'/fonts')
open(app+'/data/settings.txt','w').write('footer=1\nfoot_left=9\n')
log=open(wd+'/log','w')
cmd=(['qemu-arm-static'] if b'ARM' in subprocess.check_output(['file',binp]) else [])+[binp,app]
p=subprocess.Popen(cmd,stderr=log,stdout=log,env=dict(os.environ,FAKE_ROOT=r,GLIDE_BOOKS=books))
ev=[os.open(f'{r}/dev/input/event{i}',os.O_RDWR) for i in range(3)]
def send(d,*es): os.write(ev[d],b''.join(struct.pack('<IIHHi',0,0,*e) for e in es))
text=lambda: open(wd+'/log').read()
def use():   # processor seconds, times woken
    f=open(f'/proc/{p.pid}/stat').read().rsplit(')',1)[1].split(); return (int(f[11])+int(f[12]))/os.sysconf('SC_CLK_TCK'), int(re.search(r'^voluntary_ctxt_switches:\s*(\d+)',open(f'/proc/{p.pid}/status').read(),re.M)[1])
time.sleep(5); send(1,(3,0x39,5),(3,0x35,400),(3,0x36,180),(3,0x3a,80),(0,0,0)); time.sleep(.05); send(1,(3,0x39,-1),(0,0,0)); time.sleep(12)
a=use(); n=len(text()); time.sleep(61); b=use(); new=[l for l in text()[n:].splitlines() if 'HW refresh' in l]
cpu=b[0]-a[0]; wakes=b[1]-a[1]; print(f'     one idle minute: {cpu:.2f} s of processor time, woken {wakes} times, refreshes: {new}')
ok=True
def check(c,what):
    global ok; ok&=bool(c); print('ok  ' if c else 'FAIL',what)
check(p.poll() is None and 'pos' not in text()[n:],'still running')
check(cpu<1.5,'uses almost no processor time when left alone'); check(wakes<60,'is rarely woken when left alone')
check(1<=len(new)<=2 and not any('FULL' in l for l in new),'the clock in the footer moves once a minute, without a flash')
p.terminate(); p.wait(20); print('ALL PASSED' if ok else text()[-1500:])
