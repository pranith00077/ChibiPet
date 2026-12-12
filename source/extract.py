from PIL import Image
import numpy as np
from scipy import ndimage as nd
im=np.array(Image.open('Chibi_Pixel_Desktop_Pet_Sprite_Sheet.png').convert('RGBA')).astype(int)
A=im[...,3]; rgb=im[...,:3]
def rows(n,xs,y0,y1): return {f'{n}{i}':(xs[i],y0,xs[i+1],y1) for i in range(len(xs)-1)}
C={}
C.update(rows('idle',[308,450,594,738,874],88,338))
C.update(rows('walk',[896,1028,1155,1277,1394,1514],92,338))
C.update(rows('run',[18,134,251,377,495,618],428,642))
C.update(rows('sit',[640,775,912,1036],430,640))
C.update(rows('sleep',[1056,1193,1361,1520],460,640))
C.update(rows('jump',[20,145,280,403,515],724,952))
C.update(rows('play',[534,666,799,928,1046],730,940))
C.update(rows('stretch',[1064,1181,1297,1405,1514],735,948))
out={}
for n,(x0,y0,x1,y1) in C.items():
    a=A[y0:y1,x0:x1]; c=rgb[y0:y1,x0:x1]
    m=a>232
    m=nd.binary_opening(m,iterations=1)
    lab,k=nd.label(m); sizes=nd.sum(m,lab,range(1,k+1))
    m=lab==(1+np.argmax(sizes))
    # remove the baked-in floor shadow (flat tan ellipse under the feet)
    r,g,b=c[...,0],c[...,1],c[...,2]
    shadow=(r>188)&(r<242)&(g>152)&(g<214)&(b>128)&(b<192)&(r-b>32)&(r-b<80)&(r-g>18)
    ys=np.where(m.any(1))[0]; bottom=ys.max()
    zone=np.zeros_like(m); zone[bottom-22:]=True
    cand=m&zone&shadow
    if n in ('jump1','jump2') or n in ('run0','run1','run2','run3'): cand[:]=False
    # only pale areas reachable from outside (keeps enclosed white shoes)
    dark=(r+g+b)<230
    barrier=nd.binary_dilation(dark,iterations=1)
    seeds=cand&nd.binary_dilation(~m,iterations=2)&~barrier
    reach=nd.binary_propagation(seeds,mask=cand&~barrier)
    reach=nd.binary_dilation(reach,iterations=1)&cand
    m&=~reach
    m=nd.binary_opening(m,iterations=1)
    lab,k=nd.label(m); sizes=nd.sum(m,lab,range(1,k+1))
    m=lab==(1+np.argmax(sizes))
    closed=nd.binary_fill_holes(nd.binary_closing(np.pad(m,8),np.ones((3,3)),iterations=5))[8:-8,8:-8]
    low=np.zeros_like(m); low[bottom-24:bottom+1]=True
    m=nd.binary_fill_holes(m|(closed&low&(a>232)&((r+g+b)>600)))
    black=np.pad((r+g+b)<170,8)
    shoe=nd.binary_fill_holes(nd.binary_closing(black,np.ones((3,3)),iterations=2))[8:-8,8:-8]
    m=nd.binary_fill_holes(m|(shoe&low&(a>232)))
    alpha=np.clip(nd.gaussian_filter(m.astype(float),0.6)*1.6-0.3,0,1)
    f=np.dstack([c,(alpha*255).astype(int)]).astype(np.uint8)
    img=Image.fromarray(f,'RGBA'); img=img.crop(img.getbbox()); out[n]=img
    img.save(f'frames/{n}.png')
W=max(i.width for i in out.values());H=max(i.height for i in out.values())
cols=6; sheet=Image.new('RGBA',(cols*170,((len(out)+cols-1)//cols)*240),(40,110,160,255))
for i,(n,img) in enumerate(out.items()):
    x,y=(i%cols)*170,(i//cols)*240
    sheet.alpha_composite(img,(x+(170-img.width)//2,y+232-img.height))
sheet.save('contact.png'); print(W,H,{n:i.size for n,i in out.items()})
