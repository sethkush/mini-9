import sys, zlib, struct
def read_ppm(p):
    d=open(p,'rb').read()
    # parse header: P6 whitespace w h maxval
    parts=[]; i=2
    while len(parts)<3:
        while i<len(d) and d[i:i+1].isspace(): i+=1
        if d[i:i+1]==b'#':
            while d[i:i+1] not in (b'\n',b''): i+=1
            continue
        s=i
        while i<len(d) and not d[i:i+1].isspace(): i+=1
        parts.append(int(d[s:i]))
    i+=1
    w,h,mx=parts
    return w,h,d[i:i+w*h*3]
def write_png(p,w,h,rgb):
    raw=b''.join(b'\x00'+rgb[y*w*3:(y+1)*w*3] for y in range(h))
    def chunk(t,data):
        c=struct.pack('>I',len(data))+t+data
        return c+struct.pack('>I',zlib.crc32(t+data)&0xffffffff)
    png=b'\x89PNG\r\n\x1a\n'
    png+=chunk(b'IHDR',struct.pack('>IIBBBBB',w,h,8,2,0,0,0))
    png+=chunk(b'IDAT',zlib.compress(raw,6))
    png+=chunk(b'IEND',b'')
    open(p,'wb').write(png)
w,h,rgb=read_ppm(sys.argv[1])
write_png(sys.argv[2],w,h,rgb)
print(f"{w}x{h} -> {sys.argv[2]}")
