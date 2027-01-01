from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont as I
import os
os.makedirs('out',exist_ok=True)
def go(src,fam,out,ws,ital,ren=None):
    for w,st in ws:
        f=TTFont(src); ax={a.axisTag:a for a in f['fvar'].axes}
        loc={'wght':w}
        if 'opsz' in ax: loc['opsz']= min(max(12,ax['opsz'].minValue),ax['opsz'].maxValue) if fam!='Inter' else 24
        f=I(f,loc)
        n=ren or fam; full=st
        for r in f['name'].names:
            if r.nameID in(1,16): r.string=n
            elif r.nameID in(2,17): r.string=full
            elif r.nameID==4: r.string=n+' '+full
            elif r.nameID==6: r.string=n.replace(' ','')+'-'+full
        bold=w>=600
        f['OS/2'].usWeightClass=w; s=f['OS/2'].fsSelection&~0x61; 
        f['OS/2'].fsSelection=s|(0x20 if bold else 0)|(1 if ital else 0)|(0 if bold or ital else 0x40)
        f['head'].macStyle=(1 if bold else 0)|(2 if ital else 0)
        f.save(f'out/{out}-{st}.ttf')
for s,i in(('',False),('-I',True)):
    k='Italic' if i else ''
    ws=[(400,k or 'Regular'),(700,'Bold'+k)]
    go(f'Literata{s}.ttf','Literata','Literata',ws,i)
    go(f'Bitter{s}.ttf','Bitter','Bitter',ws,i)
    go(f'EBG{s}.ttf','EB Garamond','EBGaramond',ws,i)
go('Inter.ttf','Inter','GlideUI',[(400,'Regular'),(600,'Bold')],False)
