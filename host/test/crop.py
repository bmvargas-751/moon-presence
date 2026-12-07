"""Amplía un trozo de una captura. Uso: crop.py captura.bmp salida.png X Y ANCHO ALTO AUMENTO [brillo]"""
import sys,struct,zlib
f,o,x0,y0,cw,ch,z=sys.argv[1],sys.argv[2],*map(int,sys.argv[3:8])
d=open(f,'rb').read(); off=struct.unpack_from('<I',d,10)[0]; w,h=struct.unpack_from('<ii',d,18); bpp=struct.unpack_from('<H',d,28)[0]//8
top=h<0; h=abs(h); st=(w*bpp+3)&~3; rows=[]
g=float(sys.argv[8]) if len(sys.argv)>8 else 1
for y in range(y0,y0+ch):
    r=off+(y if top else h-1-y)*st; row=bytearray()
    for x in range(x0,x0+cw):
        b,gg,rr=d[r+x*bpp:r+x*bpp+3]; row+=bytes(min(255,int(v*g)) for v in (rr,gg,b))*z
    rows+=[b'\0'+bytes(row)]*z
def ck(t,b): return struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b))
open(o,'wb').write(b'\x89PNG\r\n\x1a\n'+ck(b'IHDR',struct.pack('>IIBBBBB',cw*z,ch*z,8,2,0,0,0))+ck(b'IDAT',zlib.compress(b''.join(rows)))+ck(b'IEND',b''))
