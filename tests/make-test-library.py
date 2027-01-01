#!/usr/bin/env python3
"""Creates a small library with every supported format plus deliberately broken files.
usage: make-test-library.py OUTDIR [EPUB3_SAMPLES_DIR] [TESTDATA_DIR]"""
import io, os, struct, sys, zipfile, zlib, shutil, random, tarfile
out=sys.argv[1]; samples=sys.argv[2] if len(sys.argv)>2 else None; td=sys.argv[3] if len(sys.argv)>3 else None
os.makedirs(out+'/Comics',exist_ok=True); os.makedirs(out+'/Broken',exist_ok=True)
def png(w,h,f):
    raw=b''.join(b'\0'+bytes(f(x,y) for x in range(w)) for y in range(h))
    c=lambda t,d: struct.pack('>I',len(d))+t+d+struct.pack('>I',zlib.crc32(t+d))
    return b'\x89PNG\r\n\x1a\n'+c(b'IHDR',struct.pack('>IIBBBBB',w,h,8,0,0,0,0))+c(b'IDAT',zlib.compress(raw))+c(b'IEND',b'')
def comic(n): return png(600,900,lambda x,y:0 if (x%300<6 or y%300<6) else (255 if ((x-150-n*40)**2+(y-150*(n+1))**2)>9000 else 60+n*30))
W="the quick reader turned another page while evening settled over the harbour and conversation drifted towards extraordinary circumstances misunderstanding responsibility characteristically".split()
R=random.Random(4)
def para(n=70): s=' '.join(R.choice(W) for _ in range(n)); return s[0].upper()+s[1:]+'.'
def epub(path,title,author,chapters,lang='en',cover=None,enc=False):
    z=zipfile.ZipFile(path,'w'); z.writestr('mimetype','application/epub+zip')
    z.writestr('META-INF/container.xml','<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="O/c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
    if enc: z.writestr('META-INF/encryption.xml','<encryption xmlns="urn:oasis:names:tc:opendocument:xmlns:container" xmlns:enc="http://www.w3.org/2001/04/xmlenc#"><enc:EncryptedData><enc:EncryptionMethod Algorithm="http://www.w3.org/2001/04/xmlenc#aes128-cbc"/><enc:CipherData><enc:CipherReference URI="O/c0.xhtml"/></enc:CipherData></enc:EncryptedData></encryption>'); z.writestr('META-INF/rights.xml','<rights/>')
    items=[]; spine=[]
    if cover: z.writestr('O/cover.png',cover); z.writestr('O/cover.xhtml','<html xmlns="http://www.w3.org/1999/xhtml"><body><div><img src="cover.png"/></div></body></html>'); items.append('<item id="cv" href="cover.xhtml" media-type="application/xhtml+xml"/><item id="ci" href="cover.png" media-type="image/png"/>'); spine.append('<itemref idref="cv"/>')
    for i,c in enumerate(chapters):
        z.writestr(f'O/c{i}.xhtml',f'<html xmlns="http://www.w3.org/1999/xhtml" xml:lang="{lang}"><head><title>x</title><style>p{{margin:0;text-indent:1.2em}} h2{{text-align:center}} .n{{font-family:serif}}</style></head><body>{c}</body></html>'); items.append(f'<item id="c{i}" href="c{i}.xhtml" media-type="application/xhtml+xml"/>'); spine.append(f'<itemref idref="c{i}"/>')
    nav=''.join(f'<navPoint id="n{i}"><navLabel><text>Chapter {i+1}</text></navLabel><content src="c{i}.xhtml"/><navPoint id="m{i}"><navLabel><text>Chapter {i+1}, second half</text></navLabel><content src="c{i}.xhtml#half"/></navPoint></navPoint>' for i in range(len(chapters)))
    z.writestr('O/t.ncx','<ncx xmlns="http://www.daisy.org/z3986/2005/ncx/"><navMap>'+nav+'</navMap></ncx>')
    z.writestr('O/c.opf',f'<package xmlns="http://www.idpf.org/2007/opf" version="2.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>{title}</dc:title><dc:creator>{author}</dc:creator><dc:language>{lang}</dc:language></metadata><manifest><item id="ncx" href="t.ncx" media-type="application/x-dtbncx+xml"/>{"".join(items)}</manifest><spine toc="ncx">{"".join(spine)}</spine></package>'); z.close()
def chap(i,n=45): return f'<h2>Chapter {i+1}</h2>'+''.join((f'<h3 id="half">Halfway</h3>' if k==n//2 else '')+f'<p>{"needle in a haystack " if k==7 else ""}{para()}'+(f' <a href="c{(i+3)%12}.xhtml#half">see note</a>' if k==0 else '')+'</p>' for k in range(n))
epub(out+'/The Harbour.epub','The Harbour','Ada Lindqvist',[chap(i) for i in range(12)],cover=comic(1))
epub(out+'/Long.kepub.epub','A Very Long Book With a Title That Cannot Possibly Fit','Jean-François Éloi',[chap(i,60) for i in range(60)])
epub(out+'/Broken/Protected.epub','Protected','Someone',[chap(0)],enc=True)
if samples:
    for d in sorted(os.listdir(samples)):
        p=os.path.join(samples,d)
        if not os.path.isdir(p): continue
        z=zipfile.ZipFile(f'{out}/{d}.epub','w'); z.write(p+'/mimetype','mimetype')
        for r,_,fs in os.walk(p):
            for f in fs:
                if f!='mimetype': q=os.path.join(r,f); z.write(q,os.path.relpath(q,p))
        z.close()
if td:
    for f in ('paper.pdf','2col.pdf','tall.pdf','juliet.epub','leaves.epub','sample.txt'): shutil.copy(f'{td}/{f}',out)
with zipfile.ZipFile(out+'/Comics/Night Train.cbz','w') as z:
    for i in range(6): z.writestr(f'p{i:02}.png',comic(i))
with tarfile.open(out+'/Comics/Tar Heel.cbt','w') as t:
    for i in range(3): d=comic(i); ti=tarfile.TarInfo(f'p{i}.png'); ti.size=len(d); t.addfile(ti,io.BytesIO(d))
def rar4(path,files):   # RAR 4, stored
    def blk(t,fl,body,add=0): h=struct.pack('<BHH',t,fl,7+len(body))+body; return struct.pack('<H',zlib.crc32(h)&0xffff)+h
    b=b'Rar!\x1a\x07\0'+blk(0x73,0,b'\0'*6)
    for n,d in files: n=n.encode(); b+=blk(0x74,0x8000,struct.pack('<IIBIIBBHI',len(d),len(d),3,zlib.crc32(d),0,20,0x30,len(n),0x20)+n)+d
    open(path,'wb').write(b+blk(0x7b,0x4000,b''))
rar4(out+'/Comics/Rar Window.cbr',[(f'p{i}.png',comic(i)) for i in range(4)])
open(out+'/Winter.fb2','w').write('<?xml version="1.0" encoding="utf-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><description><title-info><author><first-name>Ivan</first-name><last-name>Orlov</last-name></author><book-title>Зимняя дорога</book-title><lang>ru</lang></title-info></description><body>'+''.join(f'<section><title><p>Глава {i+1}</p></title>'+'<p>Снег падал всю ночь, и дорога исчезла под белым покровом задолго до рассвета.</p>'*40+'</section>' for i in range(5))+'</body></FictionBook>')
def mobi(path,title,html):
    d=html.encode(); recs=[d[i:i+4096] for i in range(0,len(d),4096)]; t=title.encode()
    pd=struct.pack('>HHIHHHH',1,0,len(d),len(recs),4096,0,0)
    mh=bytearray(232); mh[0:4]=b'MOBI'; struct.pack_into('>III',mh,4,232,2,65001); struct.pack_into('>I',mh,20,6)
    struct.pack_into('>I',mh,92-16,9)
    struct.pack_into('>II',mh,0x54-16,16+232,len(t)); struct.pack_into('>I',mh,0x6c-16,len(recs)+1)
    r0=pd+bytes(mh)+t+b'\0'*4; recs=[r0]+recs
    off=78+8*len(recs)+2; hdr=b'x'.ljust(32,b'\0')+struct.pack('>HHIIIIII',0,0,0,0,0,0,0,0)+b'BOOKMOBI'+struct.pack('>IIH',0,0,len(recs)); tab=b''
    for i,r in enumerate(recs): tab+=struct.pack('>II',off,i); off+=len(r)
    open(path,'wb').write(hdr+tab+b'\0\0'+b''.join(recs))
mobi(out+'/Old Kindle.mobi','Old Kindle Book','<html><body>'+''.join(f'<h1>Part {i+1}</h1>'+'<p>'+para()+'</p>'*1+'<p>'+para()+'</p><mbp:pagebreak/>' for i in range(20))+'</body></html>')
open(out+'/notes.html','w').write('<html><head><title>Notes</title></head><body><h1>Notes</h1>'+'<p>'+para()+'</p>'*20+'</body></html>')
open(out+'/readme.md','w').write('# Hello\n\n'+'\n\n'.join(para() for _ in range(10)))
with zipfile.ZipFile(out+'/Letter.docx','w') as z:
    z.writestr('[Content_Types].xml','<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="xml" ContentType="application/xml"/><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/></Types>')
    z.writestr('_rels/.rels','<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Id="r1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/></Relationships>')
    z.writestr('word/_rels/document.xml.rels','<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"/>')
    z.writestr('word/document.xml','<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main"><w:body>'+''.join(f'<w:p><w:r><w:t>{para()}</w:t></w:r></w:p>' for _ in range(30))+'</w:body></w:document>')
g=open(out+'/The Harbour.epub','rb').read()
B=out+'/Broken/'
open(B+'truncated.epub','wb').write(g[:len(g)//2]); open(B+'garbage.pdf','wb').write(bytes(R.randrange(256) for _ in range(20000))); open(B+'empty.epub','wb').close(); open(B+'not-a-zip.cbz','w').write('hello'); open(B+'noise.mobi','wb').write(b'\0'*60+b'BOOKMOBI'+bytes(R.randrange(256) for _ in range(3000)))
for k in range(6):
    b=bytearray(open(out+['/The Harbour.epub','/Winter.fb2','/Old Kindle.mobi','/Comics/Night Train.cbz','/Comics/Rar Window.cbr','/Letter.docx'][k],'rb').read())
    for _ in range(len(b)//400+5): b[R.randrange(len(b))]=R.randrange(256)
    open(B+f'fuzz{k}.'+['epub','fb2','mobi','cbz','cbr','docx'][k],'wb').write(b)
