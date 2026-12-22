# Original 32x32, 16-colour icon: a teal speech bubble with typing dots and a stylus.
import sys
from PIL import Image, ImageDraw
pal=[(255,0,255),(18,52,66),(32,140,150),(94,200,200),(255,255,255),(250,200,70),(200,140,40),(60,66,82)]
im=Image.new('P',(32,32),0)
im.putpalette(sum((list(c) for c in pal),[])+[0]*(48-3*len(pal)))
d=ImageDraw.Draw(im)
d.rounded_rectangle((1,3,27,21),5,fill=2,outline=1)
d.polygon([(6,21),(6,28),(13,21)],fill=2); d.line([(6,21),(6,28),(13,21)],fill=1); d.line((7,21,11,21),fill=2)
d.line((6,5,22,5),fill=3)
for x in (7,13,19): d.rectangle((x,11,x+2,13),fill=4)
d.line((30,13,20,28),fill=1,width=5)
d.line((30,13,21,27),fill=5,width=3); d.line((31,14,22,28),fill=6)
d.polygon([(18,31),(19,26),(23,29)],fill=7)
im.save(sys.argv[1],transparency=0)
