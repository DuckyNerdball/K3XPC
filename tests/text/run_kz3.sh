#!/bin/bash
# Killzone 3: the port's texts in all 20 languages, against the hints in the player's own archive (the disc next to the project; KZ_DISC names it otherwise).
# The level texts are extracted once into build/tests/text_kz3. `bash tests/text/run_kz3.sh 1` also prints every exchange.
set -e; cd "$(dirname "$0")/../.."; . ./env.sh; W=build/tests/text_kz3; mkdir -p $W
D="${KZ_DISC:-../KILLZONE 3 USA BRAZIL}"
if [ ! -f $W/hints.tsv ]; then
  python tools/psarc/psarc.py "$D/PS3_GAME/USRDIR/data_ps3.psarc" extract $W/lumps "*/localized.lumps.*.core" > /dev/null
  python tools/kz3/hints.py $W/lumps $W/hints.json > /dev/null
  python - $W/hints.json $W/hints.tsv <<'P'
import json,sys
order=['english','french','italian','german','spanish','dutch','portuguese','danish','finnish','norwegian','polish','swedish','russian','japanese','korean','chinese_traditional','english_uk','latamsp','latampor','tur']
r=json.load(open(sys.argv[1],encoding='utf-8')); o=open(sys.argv[2],'w',encoding='utf-8')
for l,d in r.items():
    if l not in order: continue
    for t in d: o.write('%d\t%s\n'%(order.index(l),t))
P
fi
if [ ! -f $W/dpad.tsv ]; then python - $W/lumps $W/dpad.tsv <<'P'
import sys,glob
out=sys.argv[2]; src=open('tools/kz3/hints.py',encoding='utf-8').read().split('res={}')[0]; exec(src)
order=['english','french','italian','german','spanish','dutch','portuguese','danish','finnish','norwegian','polish','swedish','russian','japanese','korean','chinese_traditional','english_uk','latamsp','latampor','tur']; r=set()
for p in glob.glob(sys.argv[1]+'/**/*.core',recursive=True):
    l=p.replace('\\','/').split('/')[-2].lower(); d=open(p,'rb').read()
    if l in order:
        for k in ('SelectUp]','SelectDown]','SelectLeft]','SelectRight]'):
            for t in recs(d,k.encode('utf-16-be')): r.add((order.index(l),t.replace('\n','/')))
open(out,'w',encoding='utf-8').write(''.join('%d\t%s\n'%x for x in sorted(r)))
P
fi
if [ ! -f $W/warning.tsv ]; then
  [ -d $W/menu ] || python tools/psarc/psarc.py "$D/PS3_GAME/USRDIR/data_ps3.psarc" extract $W/menu "*/assets_description.menu.*menu.core" > /dev/null
  python - $W/menu $W/warning.tsv <<'P'
import sys,glob
out=sys.argv[2]; src=open('tools/kz3/hints.py',encoding='utf-8').read().split('res={}')[0]; exec(src)
order=['english','french','italian','german','spanish','dutch','portuguese','danish','finnish','norwegian','polish','swedish','russian','japanese','korean','chinese_traditional','english_uk','latamsp','latampor','tur']; r=set()
for p in glob.glob(sys.argv[1]+'/**/*basemenu.core',recursive=True):
    l=p.replace('\\','/').split('/')[-2].lower()
    if l in order: # the warning is the longest text that names the PS3 (the other: "already activated on a different PS3")
        t=max(recs(open(p,'rb').read(),'PS3'.encode('utf-16-be')),key=len); r.add((order.index(l),t.replace('\n',' ')))
open(out,'w',encoding='utf-8').write(''.join('%d\t%s\n'%x for x in sorted(r)))
P
fi
clang-cl -nologo -std:c++20 -O1 -EHsc -D_CRT_SECURE_NO_WARNINGS -Iruntime/include tests/text/kz3_test.cpp runtime/src/port_text.cpp -Fe$W/test.exe -Fo$W/ 2>&1 | grep -E "error" || true
$W/test.exe $W/hints.tsv $W/dpad.tsv $W/warning.tsv "$@"
