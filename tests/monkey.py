#!/usr/bin/env python3
"""Random but reproducible user input for the simulator.  usage: monkey.py SEED STEPS"""
import random,sys
r=random.Random(int(sys.argv[1])); print("wait 2500")
hot=[(180,400),(480,400),(780,400),(180,900),(850,985),(850,1309),(632,1167),(600,760),(215,1576),(493,1576),(771,1576),(1049,1576),(1148,162),(1012,162),(1150,50),(116,78),(300,400),(300,730),(600,1135),(300,718),(430,718),(1060,718),(1154,718),(1113,432),(455,844),(900,790),(632,1133),(632,1237),(632,1341),(234,1514),(498,1514),(766,1514),(1034,1514),(1044,76),(1152,76),(600,1336),(900,838),(1149,958),(300,1128),(1090,1128),(1100,1290),(600,1590),(195,356),(430,356),(195,640),(740,600),(1040,600),(300,1170),(900,1170),(774,1380),(600,290),(600,390),(600,560),(600,760),(600,960),(600,1060),(600,1160),(600,1330),(600,1420),(1100,1600)]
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
