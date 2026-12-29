# hints.py DIR [OUT.json]: the hints with controller pictures in Killzone 3's level texts, per language. DIR holds lumps extracted with
#   python tools/psarc/psarc.py "<disc>/PS3_GAME/USRDIR/data_ps3.psarc" extract DIR "*/localized.lumps.*.core"
# Records: [2c+1][c] or [0x81][2c+1 as 16 bits][c] or [0x81][2c+3 as 16 bits][0xFE][c as 16 bits], then c UTF-16BE characters.
import glob,json,sys,os
sys.stdout.reconfigure(encoding='utf-8')
MARK=[m.encode('utf-16-be') for m in ('[ICON group=default id=1]','[ICON group=default id=2]','id=GrabRightHand]','id=GrabLeftHand]')]
def header(d,s):
    if s>=6 and d[s-6]==0x81 and d[s-3]==0xFE:
        c=d[s-2]<<8|d[s-1]
        if (d[s-5]<<8|d[s-4])==2*c+3: return c
    if s>=4 and d[s-4]==0x81:
        c=d[s-1]
        if (d[s-3]<<8|d[s-2])==2*c+1 and 2*c+1>=128: return c
    if s>=2:
        c=d[s-1]
        if c<64 and d[s-2]==2*c+1: return c
    return None
def recs(d,needle):
    out=set(); i=d.find(needle)
    while i>=0:
        for s in range(i,max(1,i-3000),-1):
            c=header(d,s)
            if c is not None and s+2*c>=i+len(needle):
                out.add(d[s:s+2*c].decode('utf-16-be','replace')); break
        i=d.find(needle,i+1)
    return out
res={}
for p in sorted(glob.glob(os.path.join(sys.argv[1],'**','*.core'),recursive=True)):
    parts=p.replace('\\','/').split('/'); lang=parts[-2].lower(); lvl=parts[-1].split('.')[2].split('_')[0]
    d=open(p,'rb').read()
    for m in MARK:
        for t in recs(d,m): res.setdefault(lang,{}).setdefault(t,set()).add(lvl)
json.dump({l:{t:sorted(v) for t,v in r.items()} for l,r in res.items()},open(sys.argv[2] if len(sys.argv)>2 else 'hints.json','w',encoding='utf-8'),ensure_ascii=False,indent=1)
for t,v in res.get('english',{}).items(): print(sorted(v), repr(t))
print({l:len(x) for l,x in res.items()})
