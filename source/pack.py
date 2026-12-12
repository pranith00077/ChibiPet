# packs frames/*.png into src/sprites.bin (premultiplied BGRA) and src/pet.ico
from PIL import Image
import numpy as np, struct
NAMES="idle0 idle1 idle2 idle3 walk0 walk1 walk2 walk3 walk4 run0 run1 run2 run3 run4 sit0 sit1 sit2 sleep0 sleep1 sleep2 jump0 jump1 jump2 jump3 play0 play1 play2 play3 stretch0 stretch1 stretch2 stretch3".split()
blob=struct.pack('<I',len(NAMES))
for n in NAMES:
    im=np.array(Image.open(f'frames/{n}.png').convert('RGBA')).astype(np.uint32)
    h,w=im.shape[:2]; a=im[...,3]
    # horizontal anchor: centre of the head keeps him steady between frames
    if n.startswith(('sleep1','sleep2','play')): ax=w//2
    else:
        cols=np.where((a[:int(h*0.4)]>128).any(0))[0]; ax=int((cols.min()+cols.max())//2)
    p=np.dstack([(im[...,2]*a+127)//255,(im[...,1]*a+127)//255,(im[...,0]*a+127)//255,a]).astype(np.uint8)
    blob+=struct.pack('<III',w,h,ax)+p.tobytes()
open('src/sprites.bin','wb').write(blob)
head=Image.open('frames/idle0.png').crop((0,0,105,118))
sq=Image.new('RGBA',(118,118)); sq.paste(head,(6,0))
sq.resize((256,256),Image.LANCZOS).save('src/pet.ico',sizes=[(16,16),(24,24),(32,32),(48,48),(64,64),(256,256)])
