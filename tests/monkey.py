#!/usr/bin/env python3
"""Random but reproducible user input for the simulator.  usage: monkey.py SEED STEPS"""
import random,sys
r=random.Random(int(sys.argv[1])); print("wait 2500")
hot=[(1000,560),(1000,785),(1000,1000),(900,1275),(180,400),(480,400),(780,400),(180,850),(600,800),(160,1560),(470,1560),(790,1560),(1100,1560),(80,75),(1064,75),(1184,75),(1150,842),(890,842),(1150,746),(1150,940),(630,1630),(800,1630),(470,1630),(620,1400),(1150,1230),(1100,1600),(700,1100),(930,920),(1210,1600),(1230,40)]
for _ in range(int(sys.argv[2])):
    k=r.random(); x,y=r.randrange(1264),r.randrange(1680)
    if k<.38: a=r.choice(hot); print("tap",*a)
    elif k<.55: print("tap",x,y)
    elif k<.70: print("next")
    elif k<.76: print("back")
    elif k<.77: print("next\n"+"repeat\n"*r.randrange(1,12)+"wait 30")
    elif k<.79: a=r.choice(hot); print("down",*a); print("wait",r.choice([5,100,600,900])); print("up",*a)
    elif k<.80: print("down",x,y); print("move",x,(y+300)%1680); print(r.choice(["cover close\ncover open","gyro 1","wait 800","next"])); print("up",x,y)
    elif k<.84: print("drag",x,y,r.randrange(1264),r.randrange(1680))
    elif k<.87: print("hold",x,y)
    elif k<.89: print("power\npower")
    elif k<.91: print("gyro",r.randrange(4))
    elif k<.915: print("usb",r.randrange(2))
    elif k<.925: print("cover close\ncover open")
    else: print("wait",r.choice([1,50,400,900,61000] if int(sys.argv[1])%2 else [1,30,80,150,250,61000]))
print("quit")
