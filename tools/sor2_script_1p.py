ev=[]
for f in range(1600,2800,150): ev+= [f"{f}:start+",f"{f+6}:start-"]
f=2900
while f<4000:
    ev+= [f"{f}:right+", f"{f+60}:right-", f"{f+62}:b+", f"{f+66}:b-", f"{f+80}:b+", f"{f+84}:b-"]
    f+=100
open("build/walk1.txt","w").write(" ".join(ev))
