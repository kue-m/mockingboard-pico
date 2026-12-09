"""Usage: python3 check_capture.py REF.wav CAND.wav  (REF from MAME -wavwrite, CAND from audition --stock)"""
import sys
import wave
import numpy as np

HOP_S = 0.05
WIN_S = 0.1
F_LO = 55.0


def load(path):
    w = wave.open(path)
    rate, n, ch = w.getframerate(), w.getnframes(), w.getnchannels()
    x = np.frombuffer(w.readframes(n), dtype=np.int16).astype(np.float64).reshape(-1, ch) / 32768
    return x, rate


def bands(sig, rate):
    win = int(WIN_S * rate)
    hop = int(HOP_S * rate)
    freqs = np.fft.rfftfreq(win, 1 / rate)
    edges = F_LO * 2 ** ((np.arange(0, 12 * 7 + 1) - 0.5) / 12)
    idx = np.digitize(freqs, edges) - 1
    window = np.hanning(win)
    frames = []
    for s in range(0, len(sig) - win, hop):
        mag = np.abs(np.fft.rfft(sig[s:s + win] * window)) ** 2
        b = np.zeros(len(edges) - 1)
        ok = (idx >= 0) & (idx < len(b))
        np.add.at(b, idx[ok], mag[ok])
        frames.append(b)
    return np.array(frames)


def main(ref_path, cand_path):
    ref, rr = load(ref_path)
    cand, cr = load(cand_path)
    for ch, name in ((0, "L"), (1, "R")):
        a, b = bands(ref[:, ch], rr), bands(cand[:, ch], cr)
        la, lb = np.log10(a + 1e-9), np.log10(b + 1e-9)
        la = (la - la.mean(1, keepdims=True)) / (la.std(1, keepdims=True) + 1e-12)
        lb = (lb - lb.mean(1, keepdims=True)) / (lb.std(1, keepdims=True) + 1e-12)
        best, lag = -2, 0
        for L in range(0, len(la) - len(lb) // 2):
            n = min(len(lb), len(la) - L)
            c = np.mean(np.sum(la[L:L + n] * lb[:n], 1)) / la.shape[1]
            if c > best:
                best, lag = c, L
        n = min(len(lb), len(la) - lag)
        A, B = np.log10(a[lag:lag + n] + 1e-9), np.log10(b[:n] + 1e-9)
        loud = (a[lag:lag + n].sum(1) > 1e-3 * a.sum(1).max()) & (b[:n].sum(1) > 1e-3 * b.sum(1).max())
        cos = [np.dot(x - x.mean(), y - y.mean()) / (np.linalg.norm(x - x.mean()) * np.linalg.norm(y - y.mean()) + 1e-12)
               for x, y in zip(A[loud], B[loud])]
        peak_same = np.mean(np.argmax(A[loud], 1) == np.argmax(B[loud], 1))
        print(f"{name}: lag {lag * HOP_S:.2f} s, align corr {best:.3f}, sounding frames {loud.sum()}/{n}, "
              f"spectral corr median {np.median(cos):.3f} p10 {np.percentile(cos, 10):.3f}, "
              f"strongest semitone equal {100 * peak_same:.1f}%")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
