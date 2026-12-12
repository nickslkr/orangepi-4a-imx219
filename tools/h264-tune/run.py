# SPDX-License-Identifier: MIT
# usage: run.py "KBPS PROFILE GOP MAXQP IQP VUI" ...   input: DIR/src.yuv, 120 frames of full-range I420 (DIR from $TUNE_DIR)
# quality of H.264 settings against the recorded sequence: PSNR, key-frame jump ("breathing"), temporal noise, kept detail
import subprocess,numpy as np,os,re
D=os.environ.get('TUNE_DIR','/dev/shm/noise')+'/'; W,H=1920,1080; N=120; env=dict(os.environ,LD_LIBRARY_PATH=os.environ.get('CEDARC','/opt/cedarc/usr')+'/lib/aarch64-linux-gnu')
src=np.memmap(D+'src.yuv',np.uint8,'r',shape=(N,W*H*3//2))[:,:W*H].reshape(N,H,W)
R=src[:,200:1080:2,:]                      # every 2nd row below the top is enough
def row(a,name,info=''):
    a=a[:,200:1080:2,:]; d=np.array([abs(a[i].astype(int)-a[i-1]).mean() for i in range(1,N)])
    e=np.mean([((a[i].astype(int)-R[i])**2).mean() for i in range(60,N)]); t=np.median(a[60:N:2].astype(np.float32).std(0))
    s=a[70].astype(int); det=(2*s[:,1:-1]-s[:,:-2]-s[:,2:]).std()
    P=d[35:]; J=P[P>1.3*np.median(P)+.25]; print('%-28s PSNR %.2f  change/frame median %.2f  jumps>%d of %.2f  t.std %.2f  detail %.2f  %s'%(name,10*np.log10(65025/max(e,1e-9)),np.median(P),len(J),J.mean() if len(J) else 0,t,det,info),flush=True)
row(src,'source (MJPEG)')
import sys
for c in sys.argv[1:]:
    o=D+'t.h264'; r=subprocess.run(['./h264_tune',D+'src.yuv',o]+c.split(),env=env,capture_output=True,text=True)
    if r.returncode: print(c,'FAILED',r.stderr[-300:]); continue
    if 'rc=' in r.stderr: print('  ',re.findall(r'(?:vui|iqp offset) rc=-?\d+',r.stderr))
    p=subprocess.run(['ffmpeg','-nostdin','-v','error','-i',o,'-f','rawvideo','-'],stdout=subprocess.PIPE).stdout
    a=np.frombuffer(p,np.uint8).reshape(-1,W*H*3//2)[:,:W*H].reshape(-1,H,W); row(a[:N],c,r.stdout.splitlines()[-1])
