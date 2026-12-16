"""Generate the matching portable DriftOS icon without extra dependencies."""
from pathlib import Path
import struct
import zlib


def chunk(name, data):
    return struct.pack('>I', len(data)) + name + data + struct.pack('>I', zlib.crc32(name + data) & 0xffffffff)


def inside(x, y, poly):
    return all((b[0]-a[0])*(y-a[1]) - (b[1]-a[1])*(x-a[0]) >= 0
               for a,b in zip(poly, poly[1:]+poly[:1]))


def png(size):
    bronze = (169, 227, 214, 255)
    dark = (20, 44, 48, 255)
    outer = ((.25,.25),(.55,.25),(.77,.47),(.77,.55),(.55,.77),(.25,.77))
    inner = ((.39,.39),(.51,.39),(.64,.51),(.51,.63),(.39,.63))
    data = bytearray()
    for y in range(size):
        data.append(0)
        for x in range(size):
            xx, yy = (x+.5)/size, (y+.5)/size
            # Rounded square tile, transparent outside the silhouette.
            dx, dy = max(abs(xx-.5)-.31,0), max(abs(yy-.5)-.31,0)
            color = (0,0,0,0) if dx*dx+dy*dy > .15**2 else dark if inside(xx,yy,outer) and not inside(xx,yy,inner) else bronze
            data.extend(color)
    header = struct.pack('>IIBBBBB',size,size,8,6,0,0,0)
    return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',header)+chunk(b'IDAT',zlib.compress(data,9))+chunk(b'IEND',b'')


def icon(path: Path, mac: bool):
    body = png(256)
    if mac:
        field = b'ic08' + struct.pack('>I',len(body)+8) + body
        path.write_bytes(b'icns' + struct.pack('>I',len(field)+8) + field)
    else:
        path.write_bytes(struct.pack('<HHHBBBBHHII',0,1,1,0,0,0,0,1,32,len(body),22)+body)
