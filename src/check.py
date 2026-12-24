# Loads the instrument in its own process, plays one note, says how it went.
import ctypes as C, array, math, os, time
L = C.CDLL(os.path.join(os.path.dirname(os.path.abspath(__file__)), "dsp.so"))
P = C.c_void_p; F = C.CFUNCTYPE
class Api(C.Structure):
    _fields_ = [("v", C.c_uint32), ("create", F(P, C.c_char_p, C.c_char_p)), ("destroy", F(None, P)),
                ("midi", F(None, P, C.c_char_p, C.c_int, C.c_int)), ("set", F(None, P, C.c_char_p, C.c_char_p)),
                ("get", F(C.c_int, P, C.c_char_p, C.c_char_p, C.c_int)), ("err", F(C.c_int, P, C.c_char_p, C.c_int)),
                ("render", F(None, P, P, C.c_int))]
L.move_plugin_init_v2.restype = C.POINTER(Api); L.move_plugin_init_v2.argtypes = [P]
a = L.move_plugin_init_v2(None).contents
i = a.create(b"", None)
a.set(i, b"harmonics", b"0"); a.set(i, b"vibrato", b"0"); a.set(i, b"tone", b"0")
a.midi(i, bytes([0x90, 69, 100]), 3, 0)
worst = total = 0.0; tail = []; N = 1723
for k in range(N):
    b = array.array("h", [0] * 256); p = b.buffer_info()[0]
    t0 = time.perf_counter(); a.render(i, p, 128)
    e = (time.perf_counter() - t0) * 1e6; total += e; worst = max(worst, e)
    if k >= N - 344: tail.extend(b[0::2])
a.destroy(i)
level = math.sqrt(sum(x * x for x in tail) / len(tail))
ups = sum(1 for x, y in zip(tail, tail[1:]) if x < 0 <= y); hz = ups * 44100.0 / len(tail)
print("Moonbow check: " + ("PASSED" if level > 500 and abs(hz - 440) < 3 else "FAILED"))
print("Holding at %.0f hertz, level %.0f." % (hz, level))
print("Average load %.1f percent, worst block %.1f percent." % (total / N / 29.02, worst / 29.02))
raise SystemExit(0 if level > 500 and abs(hz - 440) < 3 else 1)
