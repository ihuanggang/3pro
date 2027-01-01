"""Exercise the actual OPD2513 manifest parser with in-memory headers only."""
import ctypes as c
import os, re, struct, subprocess, tempfile
from pathlib import Path

pkg = Path(__file__).resolve().parents[1] / 'package'
src = (pkg/'IcelandSourceStorage.cpp').read_text()
api = (pkg/'IcelandUfsApi.h').read_text()
def block(text, a, b):
    left = text.index(a)
    return text[left:text.index(b, left)]
cpp = """
using uint64_t = unsigned long long;
using uint32_t = unsigned int;
using uint8_t = unsigned char;
#define memcpy __builtin_memcpy
#define strlen __builtin_strlen
#define memcmp __builtin_memcmp
#define strncmp __builtin_strncmp
#define IOFree(a,b) ((void)0)
#define IOLog(...) ((void)0)
#define strlcpy(d,s,n) (void)memcpy(d,s,strlen(s)+1)
"""
cpp += block(src,'#ifndef ICELAND_OS_VOLUME_UUID','extern "C"')
cpp += block(api,'struct IcelandWindowSpec {','};')+'};\n'
cpp += block(src,'static bool parse_hex32','static void heartbeat_tick')
cpp += 'extern "C" bool validate(uint8_t *hdr, uint64_t g_unixnu_total_sectors) {\n'
cpp += block(src,'    uint32_t version = rd_le32(hdr','    /* Load Apple')
cpp += 'return true; }'
mib = 1 << 20
hdr = bytearray(4096)
struct.pack_into('<8sIIQ',hdr,0,b'SHNGROOT',1,3,7*mib)
for i, name in enumerate(['OS','SystemOS','App']):
    pin = re.search(r'#define ICELAND_'+name.upper()+r'_IMAGE_SHA256 "([0-9a-f]+)"',src)[1]
    struct.pack_into('<32sQQII32s',hdr,24+i*128,name.encode(),(1+2*i)*mib,2*mib,512,1,bytes.fromhex(pin))
data_pages = 192 * (1 << 30) // 4096
bitmap_pages = (data_pages + 32767) // 32768
minimum = 7*256 + data_pages + 1 + bitmap_pages + 16384
with tempfile.TemporaryDirectory() as tmp:
    lib = Path(tmp)/'storage.so'
    subprocess.run([os.getenv('CXX','g++'),'-std=c++17','-nostdlib','-Wall','-Werror','-fPIC','-shared','-x','c++','-','-o',lib],
                   input=cpp,text=True,check=True)
    valid = c.CDLL(str(lib)).validate
    valid.argtypes,valid.restype=[c.c_char_p,c.c_uint64],c.c_bool
    assert valid(bytes(hdr),minimum)
    assert not valid(bytes(hdr),minimum-1)
    def changed(offset,fmt,value):
        sample = bytearray(hdr)
        struct.pack_into('<'+fmt,sample,offset,value)
        return bytes(sample)
    for idx in range(3):
        for offset,fmt,value in [(0,'B',0),(32,'Q',0),(32,'Q',(1<<64)-4096),(40,'Q',0),
                                 (40,'Q',(1<<64)-512),(48,'I',4096),(52,'I',3)]:
            assert not valid(changed(24+idx*128+offset,fmt,value),minimum)
        for j in range(32):
            pos=24+idx*128+56+j
            assert not valid(changed(pos,'B',hdr[pos]^1),minimum)
    assert not valid(changed(12,'I',2),minimum)
    assert not valid(changed(16,'Q',8*mib),minimum+256)
    struct.pack_into('<IIQ',hdr,8,2,4,8*mib)
    struct.pack_into('<32sQQII',hdr,24+3*128,b'object',7*mib,42,4096,3)
    assert valid(bytes(hdr),minimum+256)
    assert not valid(changed(24+3*128+32,'Q',mib),minimum+256)
    print('PASS manifest extents, pinned OS/SystemOS/App hashes, objects, overlay space and overflow cases')
