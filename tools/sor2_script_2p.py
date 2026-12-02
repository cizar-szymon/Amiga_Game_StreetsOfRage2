ev=[]
for f in range(1600,2800,150): ev+= [f"{f}:start+",f"{f+6}:start-"]
ev += ["2700:start+", "2706:start-"]          # zdejmij pauzę z walk1 (start @2650)
ev += ["2950:2start+", "2956:2start-", "3010:2start+", "3016:2start-", "3070:2start+", "3076:2start-"]
f=3150
while f<4200:
    ev+= [f"{f}:right+", f"{f+60}:right-", f"{f+62}:b+", f"{f+66}:b-"]
    ev+= [f"{f}:2right+", f"{f+40}:2right-", f"{f+50}:2b+", f"{f+54}:2b-", f"{f+70}:2c+", f"{f+74}:2c-"]
    f+=100
open("build/walk2p.txt","w").write(" ".join(ev))
