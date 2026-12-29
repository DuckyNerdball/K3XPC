# test_before.py: pairs.before(x, y) against repr(x) < repr(y), on random values with shared parts, neighbours that differ in one place, and numbers whose texts begin alike
import random,sys,os; sys.path.insert(0,os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','..','tools','spurecomp')); sys.dont_write_bytecode=True
from pairs import before
R=random.Random(7); n=bad=0; words=['a','ai','fa','fma','ld','ldu','w','sh','k',"it's",'']; nums=[0,1,2,12,120,-1,-12,128,384,2**32-1,True,None,1.5]
def leaf(): return R.choice(words) if R.random()<.5 else R.choice(nums)
def make(pool):
    k=R.choice((0,1,1,2,2,3,3,4)); return tuple(R.choice(pool) if R.random()<.75 else leaf() for _ in range(k))
def fresh(v): return tuple([fresh(x) for x in v]) if type(v) is tuple else v
def change(v):
    if type(v) is not tuple or not v or R.random()<.2: return leaf()
    i=R.randrange(len(v)); return v[:i]+(change(v[i]),)+v[i+1:]
for turn in range(4000):
    pool=[leaf() for _ in range(3)]
    for _ in range(R.randrange(2,14)):
        v=make(pool)
        if len(repr(v))<20000: pool.append(v)
    for _ in range(40):
        a,b=R.choice(pool),R.choice(pool); c=R.random()
        if c<.4: b=change(a)
        elif c<.5: b=fresh(a)
        for x,y in ((a,b),(b,a)): n+=1; bad+=before(x,y)!=(repr(x)<repr(y))
x=('x',1)
for _ in range(400): x=('fa',x,x)
y=('fa',x,('fa',x,x)); assert not before(x,x) and before(('fa',x,1),('fa',x,2)) and not before(('fa',x,2),('fa',x,1)) # 2^400 characters
print(f'before: {n} checks, {bad} wrong'); sys.exit(bad>0)
