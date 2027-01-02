#!/usr/bin/env python3
"""Runs the real device code against a fake Libra 2.  usage: device-test.py BINARY WORKDIR BOOKDIR FONTDIR"""
import re,os,struct,subprocess,sys,time,shutil
binp,wd,books,fonts=sys.argv[1:5]
shutil.rmtree(wd,ignore_errors=True); r=wd+'/root'; app=wd+'/app'
def w(p,s=''): os.makedirs(os.path.dirname(r+p),exist_ok=True); open(r+p,'w').write(s)
w('/mnt/onboard/.kobo/version','N418XXXXXXXXX,4.1.15,4.38.23171,4.1.15,4.1.15,00000000-0000-0000-0000-000000000388')
w('/dev/ntx_io'); open(r+'/dev/fb0','wb').truncate(1696*4*3584)
for i in range(3): os.makedirs(r+'/dev/input',exist_ok=True); os.mkfifo(f'{r}/dev/input/event{i}')
bat='/sys/class/power_supply/battery/'; w(bat+'capacity','64\n'); w(bat+'status','Discharging\n')
mix='/sys/class/leds/aw99703-bl_FL1/color'
for p in (mix,'/sys/power/state','/sys/power/state-extended','/sys/class/rtc/rtc0/wakealarm','/sys/class/graphics/fb0/power_state'): w(p)
w('/sys/class/rtc/rtc0/since_epoch','1800000000\n'); os.makedirs(app); os.symlink(fonts,app+'/fonts')
log=open(wd+'/log','w'); env=dict(os.environ,FAKE_ROOT=r,GLIDE_BOOKS=books)
cmd=(['qemu-arm-static'] if b'ARM' in subprocess.check_output(['file',binp]) else [])+[binp,app]
p=subprocess.Popen(cmd,stderr=log,stdout=log,env=env)
ev=[os.open(f'{r}/dev/input/event{i}',os.O_RDWR) for i in range(3)]
def send(d,*es): os.write(ev[d],b''.join(struct.pack('<IIHHi',0,0,*e) for e in es))
def text(): return open(wd+'/log').read()
def rd(q): return open(r+q).read()
def until(cond,what,t=25):
    e=time.time()+t
    while time.time()<e:
        if p.poll() is not None and what!='exit': sys.exit(f'FAIL app ended ({p.returncode}) waiting for {what}\n'+text()[-1500:])
        if cond(): print('ok  ',what); return
        time.sleep(.05)
    sys.exit('FAIL '+what+'\n'+text()[-1500:])
def tap(x,y):   # the panel reports swapped axes: raw X is the screen's Y
    send(1,(3,0x39,5),(3,0x35,y),(3,0x36,x),(3,0x3a,80),(0,0,0)); time.sleep(.03); send(1,(3,0x39,-1),(0,0,0))
def key(c): send(0,(1,c,1),(0,0,0)); time.sleep(.03); send(0,(1,c,0),(0,0,0))
n=lambda s: text().count(s)
drawn=lambda: sum('HW refresh' in l and 'top 1632' not in l for l in text().splitlines())   # without the footer clock, which changes every minute
until(lambda:'Libra 2 1264x1680 @8bpp' in text(),'recognises a Libra 2 and sets 8-bit portrait')
until(lambda:'input /dev/input/event2: touch=0 keys=0' in text(),'ignores the raw accelerometer')
until(lambda:'HW ntx_io 241 20' in text() and rd(mix).endswith('7'),'sets brightness and warmth')
until(lambda:n('HW refresh')>=3,'draws the library'); time.sleep(2)
k=n('top 0 left 0 w 1264 h 1680'); tap(180,400); until(lambda:n('top 0 left 0 w 1264 h 1680')>k,'touch opens the book'); time.sleep(3)
k=n('wfm 6 partial')+n('FULL'); key(194); until(lambda:n('wfm 6 partial')+n('FULL')>k or n('wfm')>0 and False,'page button turns the page'); time.sleep(1)
k=n('HW refresh'); key(193); until(lambda:n('HW refresh')>k,'back button'); time.sleep(1)
import mmap
fb=open(r+'/dev/fb0','rb').read(1280*1680); dark=sum(1 for b in fb[::7] if b<100); print('ok   dark pixels in framebuffer:',dark) if dark>2000 else sys.exit('FAIL framebuffer is empty')
open(wd+'/fb.pgm','wb').write(b'P5\n1280 1680\n255\n'+fb)
key(116); until(lambda:rd('/sys/power/state').endswith('mem'),'power button suspends'); 
until(lambda:rd('/sys/power/state-extended').startswith('1') and 'ntx_io 241 0' in text(),'light off, subsystems flagged')
until(lambda:any(1800000000<int(l)<=1800086410 for l in re.findall(r'18000\d{5}',rd('/sys/class/rtc/rtc0/wakealarm'))),'alarm set for midnight')
key(116); until(lambda:'awake' in text() and rd('/sys/power/state-extended').endswith('0'),'power button wakes it'); time.sleep(1)
k=n('sleep (cover)'); send(0,(1,59,1),(0,0,0)); until(lambda:n('sleep (cover)')>k,'cover sleeps'); a=n('awake'); time.sleep(4); send(0,(1,59,0),(0,0,0)); until(lambda:n('awake')>a,'cover wakes')
time.sleep(1)
# a closed cover whose switch keeps repeating must still sleep
mem=lambda: rd('/sys/power/state').count('mem')
import threading
rpt=True
def chatter():
    while rpt: send(0,(1,59,2),(0,0,0)); time.sleep(.08)
m=mem(); a=n('awake'); z=n('HW repeat 0 0'); send(0,(1,59,1),(0,0,0)); th=threading.Thread(target=chatter); th.start()
until(lambda:mem()>=m+2,'sleeps, and goes back to sleep, while the cover switch repeats'); assert n('awake')==a and n('HW repeat 0 0')>z

k=n('FULL'); w('/sys/class/rtc/rtc0/since_epoch','1800090000\n'); until(lambda:n('FULL')>k and mem()>m+2,'next day: date redrawn, asleep again'); assert n('awake')==a
w('/sys/class/rtc/rtc0/since_epoch','1800093600\n')
rpt=False; th.join(); send(0,(1,59,0),(0,0,0)); until(lambda:n('awake after 1560 min')==1 and n('HW clock set')>=1,'an hour later: clock corrected'); assert text().rstrip().count('HW repeat 400 80')>=1
# power pressed while the cover closes: must not turn the device off afterwards
time.sleep(1); a=n('awake'); send(0,(1,116,1),(0,0,0)); send(0,(1,59,1),(0,0,0)); time.sleep(3.5); send(0,(1,116,0),(0,0,0))
until(lambda:n('awake')>a,'power wakes it with the cover shut'); m=mem(); t=time.time()
until(lambda:mem()>m,'unused with the cover shut: sleeps again',45); assert 25<time.time()-t and 'poweroff' not in text()
a=n('awake'); send(0,(1,59,0),(0,0,0)); until(lambda:n('awake')>a,'cover wakes'); time.sleep(1.5)
# a thumb resting on the glass must not block taps
send(1,(3,0x2f,0),(3,0x39,7),(3,0x35,1600),(3,0x36,20),(1,0x14a,1),(0,0,0)); time.sleep(.3); k=drawn()
send(1,(3,0x2f,1),(3,0x39,8),(3,0x35,800),(3,0x36,1100),(0,0,0)); time.sleep(.05); send(1,(3,0x39,-1),(0,0,0)); until(lambda:drawn()>k,'second finger taps')
time.sleep(1.5); k=drawn(); send(1,(3,0x2f,0),(3,0x39,-1),(1,0x14a,0),(0,0,0)); time.sleep(1.5); assert drawn()==k,'lifting the thumb did something'
# lost records: no false tap, and the next tap works
send(1,(3,0x39,9),(3,0x35,800),(3,0x36,1100),(0,0,0)); time.sleep(.05); send(1,(0,3,0),(3,0x35,810),(0,0,0),(3,0x39,-1),(0,0,0)); time.sleep(1.5); assert drawn()==k,'false tap'
tap(1100,800); until(lambda:n('HW refresh')>k,'tap after lost records')
time.sleep(1); p.terminate(); p.wait(20)
# opening the cover on the sleep screen: the light comes on, a tap opens the book
f=app+'/data/settings.txt'; t=open(f).read(); assert 'cover_open=0' in t; open(f,'w').write(t.replace('cover_open=0','cover_open=1'))
p=subprocess.Popen(cmd,stderr=log,stdout=log,env=env); time.sleep(4); m=mem(); send(0,(1,59,1),(0,0,0)); until(lambda:mem()>m,'sleeps again')
z=len(text()); a=n('awake'); send(0,(1,59,0),(0,0,0)); until(lambda:re.search('ntx_io 241 [1-9]',text()[z:]),'opening the cover: light on'); time.sleep(1); assert n('awake')==a and 'refresh' not in text()[z:]
assert rd('/sys/power/state-extended').endswith('0'); tap(600,800); until(lambda:n('awake')>a,'a tap wakes it')
time.sleep(1); p.terminate(); until(lambda:p.poll() is not None,'exit'); assert p.returncode==0,p.returncode
assert 'BAD' not in text() and 'failed' not in text(),text()
assert any(open(f'{app}/data/books/{f}').read().count('pos=') for f in os.listdir(app+'/data/books')); print('ok   progress saved\nALL PASSED')
