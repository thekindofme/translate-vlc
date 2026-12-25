#!/usr/bin/env python3
"""Build a test movie from FLEURS clips with known text and timing. Put the clips (huggingface.co/datasets/google/fleurs) in tests/fleurs/LANG/.
mkmovie.py OUT.mkv LANG N [--music] [--video WxH]  -> OUT.mkv + OUT.ref.tsv (start end text)"""
import sys, csv, random, subprocess, pathlib, numpy as np
R=pathlib.Path(__file__).resolve().parents[2]
out,lang,n=sys.argv[1],sys.argv[2],int(sys.argv[3]); music='--music' in sys.argv
rows=[r for r in csv.reader(open(R/f'tests/fleurs/{lang}/test.tsv'),delimiter='\t',quoting=csv.QUOTE_NONE)]
random.seed(7); random.shuffle(rows)
sr=16000; parts=[]; ref=[]; t=0.0
def pad(s):
    global t; parts.append(np.zeros(int(s*sr),np.float32)); t+=int(s*sr)/sr
pad(3)
for r in rows[:n]:
    raw=subprocess.run(['ffmpeg','-v','error','-i',str(R/f'tests/fleurs/{lang}/test/{r[1]}'),'-ar',str(sr),'-ac','1','-f','f32le','-'],capture_output=True).stdout
    a=np.frombuffer(raw,np.float32).copy(); a*=0.12/max(1e-4,np.sqrt((a**2).mean()))
    w=np.sqrt((a[:len(a)//480*480].reshape(-1,480)**2).mean(1)); loud=np.convolve(w>max(.02,np.percentile(w,95)*.18),np.ones(5),'same')>=4   # clips start and end with room noise
    i=np.flatnonzero(loud); a=a[max(0,(i[0]-2)*480):(i[-1]+3)*480]
    ref.append((t,t+len(a)/sr,r[2])); parts.append(a); t+=len(a)/sr; pad(random.choice([.4,.8,1.5,3,9]))
a=np.concatenate(parts)
if music:
    x=np.arange(len(a))/sr; m=np.zeros(len(a),np.float32)
    for k in range(0,int(len(a)/sr),2):
        s=slice(k*sr,(k+2)*sr); y=x[s]-k
        for f in random.choice([(220,277,330),(196,247,294),(262,330,392),(174,220,262)]): m[s]+=np.sin(2*np.pi*f*y)*np.exp(-y)
    a=a+m*0.02+np.random.default_rng(1).normal(0,.004,len(a)).astype(np.float32)
a=np.clip(a,-1,1).astype(np.float32)
open(out.rsplit('.',1)[0]+'.ref.tsv','w').writelines(f'{s:.3f}\t{e:.3f}\t{x}\n' for s,e,x in ref)
iso={'hi':'hin','ta':'tam','te':'tel','ja':'jpn','cm':'zho','ko':'kor','en':'eng','bn':'ben'}.get(lang[:2],'und')
tag=['-metadata:s:a:0','language='+iso] if '--tag' in sys.argv else []
rate=2 if '--video' in sys.argv else 24
subprocess.run(['ffmpeg','-y','-v','error','-f','lavfi','-i','testsrc2=size=' + (sys.argv[sys.argv.index('--video')+1] if '--video' in sys.argv else '1280x720') + f':rate={rate}:duration={len(a)/sr}','-f','f32le','-ar',str(sr),'-ac','1','-i','-','-c:v','libx264','-preset','ultrafast','-crf','30','-c:a','aac','-ar','48000','-ac','2','-b:a','160k',*tag,out],input=a.tobytes(),check=True)
print(out,round(len(a)/sr),'s')
