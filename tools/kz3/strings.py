# strings.py EBOOT OUT: every printable string of 5+ characters with file offset and address (Killzone 3 1.14's layout: text at file+0x10000, data 0x1340000 at file 0x1330000)
import re,sys
d=open(sys.argv[1],'rb').read()
out=open(sys.argv[2],'w',encoding='latin1')
for m in re.finditer(rb'[\x20-\x7e]{5,}',d):
    o=m.start(); va=o+0x10000 if o<0x1330000 else o-0x1330000+0x1340000
    out.write('%07X %07X %s\n'%(o,va,m.group().decode('latin1')))
