import sys,struct; args=sys.argv[2:]; sys.argv=sys.argv[:2]; exec(open('build/heapread.py').read().split("if __name__")[0])
start=[e for e in EV if e[0]==3][-1][1]; print('job started %.3f ms ago'%((now-start)/1000))
raw=open(d+'/mem.bin','rb').read()
def refs(v,top=14):
    p=struct.pack('>I',v); r=[]; i=raw.find(p)
    while i>=0 and len(r)<top:
        k=i//65540; o=i-k*65540-4
        if o>=0 and o%4==0: r.append(struct.unpack_from('<I',raw,k*65540)[0]+o)
        i=raw.find(p,i+1)
    return r
for a in args:
    a=int(a,16); print('== %X: %s'%(a,' '.join('%08X'%x for x in w(a-8,20)))); history(a,6); print('  pointed to by',' '.join('%X'%x for x in refs(a)))
