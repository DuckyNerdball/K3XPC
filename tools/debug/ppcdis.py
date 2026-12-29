# ppcdis.py ADDR [END]: PowerPC disassembly of the executable (KZ_EBOOT, default Killzone 3 1.14) with capstone, from ADDR to END or the first blr.
import os
EBOOT = os.environ.get('KZ_EBOOT', os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'BCUS98234', 'USRDIR', 'EBOOT.elf'))
import capstone,sys,struct
d=open(EBOOT,'rb').read()
md=capstone.Cs(capstone.CS_ARCH_PPC, capstone.CS_MODE_64|capstone.CS_MODE_BIG_ENDIAN)
a=int(sys.argv[1],16); e=int(sys.argv[2],16) if len(sys.argv)>2 else None
o=a-0x10000
n=0
while True:
    w=d[o:o+4]
    ins=list(md.disasm(w,a))
    s=('%s %s'%(ins[0].mnemonic,ins[0].op_str)) if ins else '.long 0x%08x'%struct.unpack('>I',w)[0]
    print('%08X: %s'%(a,s))
    a+=4;o+=4;n+=1
    if e is None and (s.startswith('blr') and n>2): break
    if e is not None and a>=e: break
