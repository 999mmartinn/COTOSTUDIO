from reportlab.pdfgen import canvas
from reportlab.lib.colors import HexColor as H
from reportlab.pdfbase import pdfmetrics as fm
from reportlab.pdfbase.ttfonts import TTFont
from pathlib import Path
import math
root=Path(__file__).resolve().parents[2]
for a,b in [('r','Inter-Regular'),('b','Inter-Bold'),('m','JetBrainsMono-Bold')]:
 fm.registerFont(TTFont(a,str(root/'Resources/Fonts'/(b+'.ttf'))))
pages=[]
for line in (root/'docs/guia/texto.txt').read_text().splitlines():
 if not line: continue
 if line.startswith('#'):
  group,title=line[1:].split(' | '); body=[]; pages.append((group,title,body))
 else: body.append(line)
W=595; D=842; L=41; U=W-2*L
ink='#19162A'; txt='#39384A'; grey='#59576E'; purple='#6137BE'; lav='#B9A1FF'; mint='#64E6BC'; off='#F7F7FB'; white='#FFFFFF'; orange='#FFAE64'
def rect(x,y,w,h,color,r=0):
 c.setFillColor(H(color));c.roundRect(x,D-y-h,w,h,r,fill=1,stroke=0)
def t(x,y,s,size=10,f='r',color=ink,right=False):
 c.setFillColor(H(color)); c.setFont(f,size)
 if right: x-=fm.stringWidth(s,f,size)
 assert x>=0 and x+fm.stringWidth(s,f,size)<=W+1,(x,s)
 c.drawString(x,D-y-size,s)
def lines(s,w,f,z):
 a=[]
 for word in s.split():
  if a and fm.stringWidth(a[-1]+' '+word,f,z)<=w:a[-1]+=' '+word
  else:a.append(word)
 return a
def link(n,x,y,w,h):
 c.linkRect('',str(n),(x,D-y-h,x+w,D-y),relative=0,thickness=0)
def bookmark(n,name):
 c.bookmarkPage(str(n));c.addOutlineEntry(name,str(n))
def wave(x,y,w,h,col,N=100):
 for i in range(N):
  a=i/N;b=(.21+.79*abs(math.sin(i*17.3)))*(.4+.6*math.cos(10*a)**2)*math.sin(math.pi*a)**.45
  rect(x+i*w/N,y-h*b/2,w/N*.62,1+h*b,col,0.65)
def diagram(kind,y):
 rect(L,y,U,111,ink,10)
 if kind=='route':
  for j,(s,d) in enumerate([('CANAL','Voz'),('INSERT','EQ + compresor'),('MÁSTER','Salida')]):
   x=L+17+166*j;rect(x,y+21,145,69,'#332D4C',7);t(x+12,y+34,s,9,'m',mint);t(x+12,y+51,d,13,'b',white)
   if j<2:t(x+149,y+44,'→',15,'b',lav)
 elif kind=='wave':
  wave(L+18,y+59,U-36,71,lav,146)
  for x,label in [(L+19,'ENTRADA'),(L+U-75,'SALIDA')]: t(x,y+9,label,9,'m',mint)
  for j in range(2):
   c.setStrokeColor(H(mint));c.setLineWidth(1.7)
   c.line(L+18+j*(U-36),D-y-96,L+87+j*(U-174),D-y-30)
 else:
  isbeat=kind=='beat'
  for i in range(16):
   x=L+91+i*25.4
   if isbeat or i%4==0:t(x+3,y+8,str(i+1 if isbeat else i//4+1),8,'m',lav)
  names={'beat':['Kick','Clap','Hat'],'arr':['Batería','Bajo','Voz'],'comp':['Toma 1','Toma 2','Toma 3']}[kind]
  for j,a in enumerate(names):
   yy=y+25+j*25;t(L+14,yy+3,a,9,'b',white)
   for i in range(16):
    x=L+91+i*25.4
    on=([i%4==0,i in (4,12),i%4==2][j] if isbeat else [True,i>=4,i>=8][j] if kind=='arr' else [False,i<8,i>=8][j])
    rect(x,yy,22.7,19,([orange,lav,mint][j] if on else ['#2E2944','#393253'][i//4%2]),3)
    if kind=='comp':wave(x+1,yy+9,21,15,ink if on else '#8D84AA',7)
def cover():
 bookmark(1,'COTOSTUDIO 2.7.0');rect(0,0,W,D,ink)
 t(L,42,'GUÍA  /  2.7.0',12,'m',mint); t(W-L,42,'WINDOWS   +   LINUX',10,'m',lav,True)
 t(L,125,'COTOSTUDIO',67,'b',white); t(L,213,'Guía de usuario',34,'b',lav)
 t(L,282,'De tu primer ritmo a una sesión compartida',17,'r',white)
 for j in range(11):
  y=358+j*22
  for i in range(16):
   x=L+i*32.1;rect(x,y,30,20,'#29243E' if i//4%2==0 else '#302A49',2)
 for i,j,w in [(0,7,3),(3,5,1),(4,4,3),(7,2,1),(8,1,3),(11,4,1),(12,5,4),(0,10,2),(4,9,2),(8,7,3),(12,8,2),(15,7,1)]:
  rect(L+32.1*i,358+22*j,w*32.1-2,20,lav if j<7 else orange,3)
 rect(L+32.1*10,345,1.8,268,mint);rect(L+32.1*10-3,345,8,8,mint,2)
 wave(L,655,U,56,mint,140)
 for x,w,s,n in [(L,160,'Abrir índice   →',2),(L+170,170,'Ver atajos   →',27)]:
  rect(x,722,w,39,mint if n==2 else lav,9);t(x+15,733,s,12,'b');link(n,x,722,w,39)
 t(W-L,733,'v2.7.0',15,'m',white,True);t(L,795,'EDICIÓN EN ESPAÑOL     /     VOCAL STUDIO',9,'m',lav);c.showPage()
def head(n,group,title,mini):
 rect(0,0,W,D,white);rect(L,30,9,9,purple,2)
 t(L+16,28,'COTOSTUDIO   /   2.7.0',9,'m',ink);t(W-L,28,group.upper(),9,'m',purple,True)
 size=min(31,U/fm.stringWidth(title,'b',1))
 t(L,58,title,size,'b')
 rect(L,795,U,1,'#DDD9E9')
 if mini:t(L,806,'REFERENCIA RÁPIDA   /   WINDOWS + LINUX',8.5,'m',grey)
 else:
  for x,d,k in [(L,2,'←  Índice'),(L+102,27,'Atajos')]:
   t(x,805,k,9,'b',purple);link(d,x,798,80,26)
 t(W-L,805,('%02d   /   %02d'%(n,3 if mini else len(pages)+2)),9,'m',grey,True)
def toc():
 bookmark(2,'Índice');head(2,'Guía de usuario','¿Qué quieres hacer?',False)
 t(L,109,'Pulsa un capítulo para abrirlo. El pie de cada página te trae de vuelta.',11,'r',txt)
 for j,(x,n,s) in enumerate([(L,5,'Crear una base'),(L+174,14,'Grabar mi voz'),(L+348,27,'Ver los atajos')]):
  rect(x,149,165,59,[ink,purple,'#166253'][j],9);t(x+12,159,'IR A  /  %02d'%n,8.5,'m',white);t(x+12,176,s+'  →',12,'b',white);link(n,x,149,165,59)
 for i,(g,s,_) in enumerate(pages):
  y=219+i*20.6
  if i%2==0:rect(L,y,U,20.6,off,4)
  t(L+8,y+4,'%02d'%(i+3),10,'m',purple)
  t(L+39,y+4,s,10.6,'b',ink); t(W-L-10,y+4,g[3:],9.6,'r',grey,True);link(i+3,L,y,U,20.6)
 c.showPage()
def render(body,z,draw=False,mini=False):
 y=109
 def block(x,y,s,w,f='r',size=z,color=txt,leading=1.39):
  for ln in lines(s,w,f,size):
   if draw:t(x,y,ln,size,f,color)
   y+=size*leading
  return y
 for i,r in enumerate(body):
  k=r[0];value=r[1:]
  if k in '+:=!':a,b=value.split(' | ',1)
  if k=='@':
   h=U*980/1600
   if draw:c.drawImage(str(root/'docs/guia/imagenes'/(value+'.png')),L,D-y-h,U,h)
   y+=h+12
  elif k=='%':
   if draw:diagram(value,y)
   y+=124
  elif k=='+':
   if draw:
    rect(L,y+1,23,17,'#EDE6FF',4);t(L+5,y+3,a,9,'m',purple)
    t(L+31,y,b,z+2,'b')
   y+=z+9
  elif k in ':=':
   ishead=k=='='
   left=176 if body[0].startswith(('En Windows','Haz clic en el editor','La misma')) else 153
   sz=z-.65;gap=5.1;f='b' if ishead else 'r'
   h=max(len(lines(a,left-18,'b',sz)),len(lines(b,U-left-18,f,sz)))*sz*1.32+gap*2
   if draw:
    rect(L,y,U,h,ink if ishead else [off,'#F0EEF7'][i%2],4 if ishead else 0)
    block(L+9,y+gap,a,left-18,'b',sz,mint if ishead else purple,1.32)
    block(L+left+7,y+gap,b,U-left-18,f,sz,white if ishead else txt,1.32)
   y+=h
   if body[i+1][0]!=':':y+=11
  elif k=='!':
   if mini and a.startswith('Para volver'):a,b='Foco del teclado','Si un atajo no responde, sal del campo de texto o del plugin y haz clic en el panel correspondiente.'
   h=36+len(lines(b,U-28,'r',z-.5))*(z-.5)*1.36
   if draw:
    top=781-h
    rect(L,top,U,h,'#E1F7EE',8);t(L+13,top+8,a,z,'b','#11584C')
    block(L+13,top+24,b,U-28,'r',z-.5,'#16483F',1.36)
   y+=h
  else:
   if not i:y=block(L,y,r,U,'r',z+.85,purple)+14
   else:y=block(L,y,r,U)+10
 return y
for mini in (False,True):
 name='cotostudio-'+('atajos' if mini else 'guia-de-usuario')+'-2-7-0'
 c=canvas.Canvas(str(root/'docs'/(name+'.pdf')),pagesize=(W,D),pageCompression=1)
 c.setCreator('COTOSTUDIO'); c.setSubject('Guía en español para Windows y Linux · Versión 2.7.0'); c.setTitle('COTOSTUDIO 2.7.0 · '+('Atajos y gestos' if mini else 'Guía de usuario'));c.setAuthor('COTOSTUDIO')
 if not mini:cover();toc()
 for n,(group,title,body) in enumerate(pages,3):
  if mini and n<27:continue
  bookmark(n,title);head(n-26 if mini else n,group,title,mini)
  z=12.3
  while render(body,z,False,mini)>780:z-=.1
  h=render(body,z,True,mini)
  print(n,round(z,1),int(781-h))
  c.showPage()
 c.save()
