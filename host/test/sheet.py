"""Junta capturas .bmp de 32 bits en un .png. Uso: sheet.py salida.png COLUMNAS REDUCCIÓN captura.bmp…"""
import struct,zlib,glob,os,sys
def rd(p):
    d=open(p,'rb').read(); w,h=struct.unpack_from('<ii',d,18); return abs(h),w,d[54:]
out,cols,div=sys.argv[1],int(sys.argv[2]),int(sys.argv[3]); fs=sys.argv[4:]
H,W,_=rd(fs[0]); h,w=len(range(0,H,div)),len(range(0,W,div)); rows=(len(fs)+cols-1)//cols
img=[bytearray(cols*(w+4)*3) for _ in range(rows*(h+4))]
for k,f in enumerate(fs):
    _,_,p=rd(f); x0=(k%cols)*(w+4); y0=(k//cols)*(h+4)
    for j,y in enumerate(range(0,H,div)):
        r=p[y*W*4:(y+1)*W*4]; o=bytearray(w*3)
        o[0::3]=r[2::4*div][:w]; o[1::3]=r[1::4*div][:w]; o[2::3]=r[0::4*div][:w]
        img[y0+j][x0*3:(x0+w)*3]=o
c=lambda t,b: struct.pack('>I',len(b))+t+b+struct.pack('>I',zlib.crc32(t+b))
open(out,'wb').write(b'\x89PNG\r\n\x1a\n'+c(b'IHDR',struct.pack('>IIBBBBB',cols*(w+4),len(img),8,2,0,0,0))+c(b'IDAT',zlib.compress(b''.join(b'\0'+bytes(r) for r in img)))+c(b'IEND',b''))
