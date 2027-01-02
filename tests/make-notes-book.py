#!/usr/bin/env python3
"""An EPUB with footnotes.  usage: make-notes-book.py OUT.epub"""
import sys,zipfile,random
R=random.Random(5); W="the quick reader turned another page while evening settled over the harbour and conversation drifted towards extraordinary circumstances".split()
p=lambda n: ' '.join(R.choice(W) for _ in range(n))
H='<html xmlns="http://www.w3.org/1999/xhtml"><head><title>x</title><style>sup{font-size:70%}</style></head><body>'
c0=H+f'''<p id="r1">First {p(12)}<a href="n.xhtml#n1"><sup>1</sup></a> {p(20)}.</p><p id="r2">Second {p(12)} <a href="n.xhtml#n2">[2]</a> {p(20)}.</p>
<p id="r3">Third {p(12)}<a href="n.xhtml#n3"><sup>3</sup></a> {p(20)}.</p><p id="r4">Fourth {p(10)}<a href="#star">*</a> {p(9)}.</p><p>Fifth <a href="n.xhtml#n2">see the notes</a> {p(20)}.</p><p id="star">* A note in the same chapter.</p><p>{p(60)}.</p></body></html>'''
c1=H+'<h2>Notes</h2>'+f'<p id="n1"><a href="c.xhtml#r1">1</a>. ALPHA note with <i>italics</i>.</p><p id="n2"><a href="c.xhtml#r2">2</a>. BETA {p(40)}.</p><p id="n3"><a href="c.xhtml#r3">3</a>. GAMMA {p(900)}.</p><p id="n4"><a href="c.xhtml#r4">4</a>. DELTA.</p></body></html>'
z=zipfile.ZipFile(sys.argv[1],'w'); z.writestr('mimetype','application/epub+zip')
z.writestr('META-INF/container.xml','<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
z.writestr('c.xhtml',c0); z.writestr('n.xhtml',c1)
z.writestr('c.opf','<package xmlns="http://www.idpf.org/2007/opf" version="2.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Voilà, Šárka</dc:title><dc:creator>Рассказ Éloi</dc:creator></metadata><manifest><item id="a" href="c.xhtml" media-type="application/xhtml+xml"/><item id="b" href="n.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="a"/><itemref idref="b"/></spine></package>'); z.close()
