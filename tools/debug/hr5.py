import sys,struct; exec(open('build/heapread.py').read().split("if __name__")[0])
ago=lambda us:(now-us)%2**32/1000 if (now-us)%2**32<2**31 else -((us-now)%2**32)/1000
raw=open(d+'/dma.bin','rb').read(); DM=[struct.unpack_from('<6I',raw,i) for i in range(0,len(raw),24)]
import re; g=re.search(r"SPU (\w+) \(wws12.*address (\w+)",open(d+"/log.txt",encoding="latin1").read()); A=int(g[2],16); spu=int(g[1],16)
last=[x for x in DM if x[4]==A and x[1]==spu]
MY=[x for x in DM if x[1]==spu]; end=len(MY)-1
for x in MY[max(0,end-45):end+1]: print('%8.3f ms %s ls %05X ea %08X size %X'%(ago(x[0]),'PUT' if x[2] else 'GET',x[3],x[4],x[5]))
print('character jobs:'); 
for e in [e for e in EV if e[0] in (3,4)][-10:]: print('  %s %.3f ms thread %d by %s'%('sent' if e[0]==3 else 'done',ago(e[1]),e[2],' '.join('%X'%x for x in e[6:16] if x)))
start=[e for e in EV if e[0]==3][-1][1]; print('--- all of this job'); JOB=[x for x in MY if (x[0]-start)%2**32<2**31]
for x in JOB:
    if x[5]: print('%8.3f %s ls %05X ea %08X size %X'%(((x[0]-start)%2**32)/1000,'PUT' if x[2] else 'GET',x[3],x[4],x[5]))
print('--- blocks read that were freed before or during the job, and not handed out again')
last={}
for e in EV:
    if e[0]==2: last[e[3]]=e
    elif e[0]==1: last.pop(e[3],None)
B=sorted(last); 
for x in JOB:
    if x[2] or not x[5]: continue
    for b in B[max(0,bisect.bisect_right(B,x[4])-1):bisect.bisect_left(B,x[4]+x[5])]:
        e=last[b]
        if b+max(e[4],16)>x[4]: print('GET %08X+%X touches %X size %X freed %.3f ms before the job started, thread %d, first %08X: %s'%(x[4],x[5],b,e[4],((start-e[1]+2**31)%2**32-2**31)/1000,e[2],e[5],' '.join('%X'%y for y in e[6:] if y)))
