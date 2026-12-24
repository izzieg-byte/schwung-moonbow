# Plays the instrument and measures what comes out: python3 test/test.py path/to/dsp.so
import ctypes as C,numpy as np,sys,os
from scipy.io import wavfile
FS=44100;L=C.CDLL(sys.argv[1]);F=C.CFUNCTYPE;P=C.c_void_p
class A(C.Structure): _fields_=[('v',C.c_uint32),('create',F(P,C.c_char_p,C.c_char_p)),('destroy',F(None,P)),('midi',F(None,P,C.c_char_p,C.c_int,C.c_int)),('set',F(None,P,C.c_char_p,C.c_char_p)),('get',F(C.c_int,P,C.c_char_p,C.c_char_p,C.c_int)),('err',F(C.c_int,P,C.c_char_p,C.c_int)),('render',F(None,P,P,C.c_int))]
L.move_plugin_init_v2.restype=C.POINTER(A);L.move_plugin_init_v2.argtypes=[P];api=L.move_plugin_init_v2(None).contents
mf=lambda n:440*2**((n-69)/12)
def play(ev,d,**p):
    i=api.create(b'',None)
    for k,v in p.items(): api.set(i,k.encode(),str(v).encode())
    s=np.zeros((int(d*FS)//128*128,2),np.int16);ev=sorted(ev,key=lambda e:e[0]);j=0
    for b in range(len(s)//128):
        while j<len(ev) and ev[j][0]*FS<=b*128: api.midi(i,bytes(ev[j][1]),3,0);j+=1
        api.render(i,s.ctypes.data+b*512,128)
    api.destroy(i);return s/32768
on=lambda t,n,v=90:(t,(0x90,n,v)); of=lambda t,n:(t,(0x80,n,0))
lean=lambda n,t0,t1,a,b:[(t0+(t1-t0)*k/12,(0xA0,n,int(a+(b-a)*k/12))) for k in range(13)]
rms=lambda y,a,b:20*np.log10(np.sqrt(np.mean(y[int(a*FS):int(b*FS)]**2))+1e-6)
def pk(y,a,b,f):
    z=y[int(a*FS):int(b*FS)];z=z*np.hanning(len(z));S=np.abs(np.fft.rfft(z,1<<19));fr=np.fft.rfftfreq(1<<19,1/FS);m=(fr>f*.96)&(fr<f*1.04);q=np.argmax(S*m);return 1200*np.log2(max(fr[q],1)/f),20*np.log10(S[q]/len(z)*4+1e-9)
if __name__=='__main__':
    bad=0
    def ck(n,ok,i=''):
        global bad;bad+=not ok;print('PASS' if ok else 'FAIL',n,i)
    for n in(40,45,52,60,67,72,79,84,88):
        y=play([on(0,n)],8,harmonics=0,vibrato=0)[:,0];c,l=pk(y,4,7.5,mf(n));ck(f'note {n} sings in tune',abs(c)<5 and -32<rms(y,5,7)<-6 and abs(rms(y,3,4)-rms(y,6.5,7.5))<2,f'{c:+.1f}c {rms(y,5,7):.0f}dB, under half a second {rms(y,.3,.5):.0f}')
    rng=np.random.default_rng(3);w=[]
    for t in range(60):
        a,b=int(rng.integers(45,64)),int(rng.integers(64,85));y=play([on(0,a),of(1,a),on(1.02,b)],3.4,harmonics=float(rng.choice([0,.5])))[:,0]
        w.append(pk(y,2,3.3,mf(b)/2)[1]-max(pk(y,2,3.3,mf(b))[1],pk(y,2,3.3,mf(b)*2)[1]))
    ck('never drops an octave',max(w)<-25,f'loudest octave-below {max(w):.0f}dB')
    y=play([on(0,52),on(2,54),of(3.5,54),of(5,52)],8,harmonics=0,vibrato=0,release=1)[:,0];ck('hammer, pull, let go',abs(pk(y,2.5,3.4,mf(54))[0])<5 and abs(pk(y,4,4.9,mf(52))[0])<5 and rms(y,7,7.9)<-70)
    y=play([on(0,52)],6,pick=1,grab=0,harmonics=0,vibrato=0)[:,0];ck('pick with no bow dies like a guitar',rms(y,.05,.2)-rms(y,5,5.9)>12 and rms(y,.02,.1)>-25,' '.join(f'{rms(y,a,a+.2):.0f}' for a in(0,.5,1,2,3,4,5)))
    y=play([on(0,52,40)],5)[:,0];z=play([on(0,52,125)],5)[:,0];ck('softer and louder',rms(z,3,4.5)>rms(y,3,4.5)+4)
    ev=[]
    for k in range(400): q=int(rng.integers(36,97));a=k*.09;ev+=[(a,(0x90,q,int(rng.integers(20,127)))),(a+float(rng.uniform(.03,.3)),(0x80,q,0))]
    y=play(ev,38,pick=1,grab=1,harmonics=1,swell=0);ck('hammering it stays sane',abs(y).max()<.999,f'peak {abs(y).max():.2f}')
    i=api.create(b'',None);b=C.create_string_buffer(400);api.get(i,b'state',b,400);print(b.value.decode());print('FAILED',bad)
    sys.exit(1 if bad else 0)
