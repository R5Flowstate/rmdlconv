"""Semantic gate: decode two S30 mdl_ v20 bodies (+ stored .vg) and compare everything the engine reads.

usage: gate_v20.py <truth dir> <ours dir> [--verbose]
truth = retail bodies (+ .vg starpak slices), ours = writer output. Reports per-field mismatch counts.
Known, intended deviations are counted separately (never hidden):
  ins     per-LOD bone-state counts: ours = all states (upper bound), retail may be a prefix
  animdata ours carries no external animation (bind pose); retail references an asqd
  flag100  header flag 0x100, cleared by the S30 -> v17 reader before the writer sees the model
Round trip used to gate the writer: rmdlconv -v19s30 <retail dir> <out> -targetversion 20.
"""
import collections, glob, os, struct, sys
import ctypes

_OODLE = None


def oodle_decompress(comp, raw_len):
    global _OODLE
    if _OODLE is None:
        here = os.path.dirname(os.path.abspath(__file__))
        dll = os.environ.get('OODLE_DLL') or os.path.join(here, '..', '..', 'bin', 'Release', 'oo2core_8_win64.dll')
        _OODLE = ctypes.WinDLL(dll)
        _OODLE.OodleLZ_Decompress.restype = ctypes.c_ssize_t
        _OODLE.OodleLZ_Decompress.argtypes = [ctypes.c_void_p, ctypes.c_ssize_t, ctypes.c_void_p, ctypes.c_ssize_t,
                                              ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_void_p,
                                              ctypes.c_ssize_t, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p,
                                              ctypes.c_ssize_t, ctypes.c_int]
    src = ctypes.create_string_buffer(bytes(comp), len(comp))
    dst = ctypes.create_string_buffer(raw_len)
    n = _OODLE.OodleLZ_Decompress(src, len(comp), dst, raw_len, 1, 0, 0, None, 0, None, None, None, 0, 3)
    if n != raw_len:
        raise RuntimeError('OodleLZ_Decompress returned %d, expected %d' % (n, raw_len))
    return dst.raw

INS = 16


def dec(o):
    return (o & 0xFFFE) << (4 * (o & 1))


def so(v):
    return v + (INS if v >= 180 else 0)


def cstr(d, o):
    if o <= 0 or o >= len(d):
        return None
    e = d.find(b'\0', o)
    return d[o:e].decode('latin1') if e >= 0 else None


class M:
    def __init__(self, d, vg):
        self.d, self.vg = d, vg

    def u8(self, o):
        return self.d[o]

    def u16(self, o):
        return struct.unpack_from('<H', self.d, o)[0]

    def i32(self, o):
        return struct.unpack_from('<i', self.d, o)[0]

    def h(self, v17off):
        return self.u16(so(v17off))

    def hd(self, v17off):
        return dec(self.h(v17off))


HDR_ABS = [8, 52, 118, 120, 124, 132, 136, 138, 142, 146, 152, 156, 160, 164, 166, 168, 174, 198, 200, 202,
           206, 208, 212, 214, 220, 222]


def header_scalars(m):
    off = {so(f) for f in HDR_ABS} | {176, so(180), so(184)}
    skip = set()
    for o in off:
        skip |= {o, o + 1}
    skip |= set(range(180, 196))
    return bytes(b for i, b in enumerate(m.d[:244]) if i not in skip)


def decode(m):
    d = m.d
    r = {}
    nb = m.h(116)
    r['hdr'] = header_scalars(m)
    r['ins'] = d[180:196]
    bh = m.hd(118)
    r['bonenames'] = [cstr(d, bh + 12 * i + dec(m.u16(bh + 12 * i + 10))) for i in range(nb)]
    r['bonehdr_rest'] = [d[bh + 12 * i:bh + 12 * i + 6] + d[bh + 12 * i + 8:bh + 12 * i + 10] for i in range(nb)]
    bd = m.hd(120)
    recs = []
    procs = []
    for i in range(nb):
        rec = d[bd + 16 * i:bd + 16 * i + 16]
        recs.append(rec[:10] + rec[12:])
        pt, pi = rec[9], struct.unpack_from('<H', rec, 10)[0]
        procs.append(d[bd + 16 * i + dec(pi):bd + 16 * i + dec(pi) + 120] if pt and pi else None)
    r['bonerecs'] = recs
    r['procbones'] = procs
    lb = m.hd(202)
    if lb:
        idx = struct.unpack_from('<8H', d, lb + 2)
        sz = [4, 2, 12, 16, 12, 48, 16, 12]
        r['linear'] = [d[lb + idx[k]:lb + idx[k] + sz[k] * nb] for k in range(8)]
    else:
        r['linear'] = None
    bt = m.hd(174)
    r['bonetable'] = [m.u16(bt + 2 * i) for i in range(nb)]
    att = m.hd(132)
    r['attach'] = [(cstr(d, att + 56 * i + dec(m.u16(att + 56 * i))), d[att + 56 * i + 2:att + 56 * i + 56])
                   for i in range(m.u8(so(131)))]
    hs = m.hd(52)
    sets = []
    for i in range(m.u8(54)):
        s = hs + 6 * i
        n = m.u16(s + 2)
        hb = s + dec(m.u16(s + 4))
        sets.append((cstr(d, s + dec(m.u16(s))), [(d[hb + 32 * j:hb + 32 * j + 28], cstr(d, hb + 32 * j + dec(m.u16(hb + 32 * j + 28))))
                                                   for j in range(n)]))
    r['hitboxsets'] = sets
    tx = m.hd(146)
    r['textures'] = [d[tx + 8 * i:tx + 8 * i + 8] for i in range(m.h(144))]
    nref, nfam = m.h(148), m.h(150)
    sk = m.hd(152)
    r['skins'] = d[sk:sk + 2 * nref * nfam] if nref and nfam else b''
    r['skinnames'] = [cstr(d, m.u16(sk + 2 * nref * nfam + 2 * i)) for i in range(nfam - 1)] if nfam > 1 else []
    bp = m.hd(156)
    parts = []
    for i in range(m.h(154)):
        b = bp + 16 * i
        mi = b + dec(m.u16(b + 2))
        models = []
        for j in range(m.i32(b + 8)):
            mj = mi + 10 * j
            ms = mj + dec(m.u16(mj + 8))
            models.append((cstr(d, mj + dec(m.u16(mj))), d[mj + 2:mj + 8],
                           [d[ms + 20 * k:ms + 20 * k + 20] for k in range(m.u16(mj + 2))]))
        parts.append((cstr(d, b + dec(m.u16(b))), d[b + 4:b + 16], models))
    r['bodyparts'] = parts
    pp = m.hd(164)
    r['poseparams'] = [(cstr(d, pp + 16 * i + dec(m.u16(pp + 16 * i))), d[pp + 16 * i + 2:pp + 16 * i + 16]) for i in range(m.h(162))]
    ik = m.hd(142)
    chains = []
    for i in range(m.h(140)):
        c = ik + 12 * i
        nl = m.u16(c + 4)
        li = c + dec(m.u16(c + 6))
        chains.append((cstr(d, c + dec(m.u16(c))), d[c + 2:c + 6] + d[c + 8:c + 12], d[li:li + 16 * nl]))
    r['ikchains'] = chains
    g = so(180) + dec(m.u16(so(180)))
    ng = m.h(182)
    r['grouprecs'] = [d[g + 16 * i + 8:g + 16 * i + 12] + d[g + 16 * i + 13:g + 16 * i + 16] for i in range(ng)]
    bs = 176 + dec(m.u16(176))
    r['bonestates'] = [m.u16(bs + 2 * i) for i in range(m.h(178))]
    lo = so(184) + dec(m.u16(so(184)))
    r['lods'] = d[lo:lo + 4 * m.h(186)]
    fo = m.hd(212)
    r['followers'] = d[fo:fo + 2 * m.h(210)]
    r['procmap'] = d[m.hd(208):m.hd(208) + nb] if m.h(204) else b''
    bvh = m.hd(214)
    r['bvh'] = d[bvh:] if bvh else b''
    if r['bvh']:
        r['bvh'] = r['bvh'].rstrip(b'\0')
    sq = m.hd(124)
    seqs = []
    animdata = []
    for i in range(m.h(122)):
        s = sq + 116 * i
        desc = bytearray(d[s:s + 116])
        for f in (0, 2, 0x0e, 0x2a, 0x50, 0x5a, 0x60, 0x6c, 0x70):
            desc[f:f + 2] = b'\0\0'
        ai = s + dec(m.u16(s + 0x2a))
        an = s + m.u16(ai)
        anim = d[an:an + 48]
        seqs.append((cstr(d, s + dec(m.u16(s))), cstr(d, s + dec(m.u16(s + 2))), bytes(desc),
                     anim[0:4] + anim[8:12], cstr(d, an + dec(struct.unpack_from('<H', anim, 12)[0]))))
        animdata.append((struct.unpack_from('<i', anim, 4)[0], anim[16:48]))
    r['seqs'] = seqs
    r['animdata'] = animdata
    r['vg'] = vg_groups(m, g, ng)
    return r


def unpack10(group, flags):
    """Undo the 10-bit vertex bone index packing (header flag 0x4000) in one decompressed group."""
    if not flags & 0x4000:
        return group
    b = bytearray(group)
    lc = b[1]
    lb = 4 + struct.unpack_from('<I', b, 4)[0]
    for l in range(lc):
        le = lb + 8 * l
        mc = b[le]
        mb = le + 4 + struct.unpack_from('<I', b, le + 4)[0]
        for k in range(mc):
            me = mb + 48 * k
            fl = struct.unpack_from('<I', b, me)[0]
            vc = struct.unpack_from('<I', b, me + 8)[0]
            vs = struct.unpack_from('<H', b, me + 12)[0]
            if not vc or not fl & 0x5000:
                continue
            ba = (0, 12, 8, 6)[fl & 3]
            vb = me + 24 + struct.unpack_from('<I', b, me + 24)[0]
            for v in range(vc):
                p = vb + v * vs + ba + 4
                b5, b6 = b[p + 1], b[p + 2]
                b[p + 1] = (b5 >> 2) | (b6 << 6)
                b[p + 2] = 0
    return bytes(b)


def vg_groups(m, g, ng):
    if m.vg is None:
        return None
    flags = m.i32(0)
    out = []
    for i in range(ng):
        off, cs, ds = struct.unpack_from('<iii', m.d, g + 16 * i)
        comp = m.d[g + 16 * i + 12]
        if ds == 0:
            out.append(b'')
            continue
        blob = m.vg[off:off + cs]
        raw = oodle_decompress(blob, ds) if comp == 3 else blob
        out.append(unpack10(raw, flags))
    return out


def main():
    truth, ours = sys.argv[1], sys.argv[2]
    verbose = '--verbose' in sys.argv
    fails = collections.Counter()
    known = collections.Counter()
    n = ok = 0
    examples = {}
    for p in sorted(glob.glob(os.path.join(ours, '*.rmdl'))):
        gid = os.path.basename(p)
        t = os.path.join(truth, gid)
        if not os.path.exists(t):
            continue
        n += 1
        tv = t[:-5] + '.vg'
        ov = p[:-5] + '.vg'
        a = decode(M(open(t, 'rb').read(), open(tv, 'rb').read() if os.path.exists(tv) else None))
        b = decode(M(open(p, 'rb').read(), open(ov, 'rb').read() if os.path.exists(ov) else None))
        # the writer clears the 10-bit flag (it emits plain indices); compare the rest of the header
        bad = []
        for k in a:
            x, y = a[k], b[k]
            if k == 'hdr':
                x = bytes([x[0]]) + bytes([x[1] & ~0x40]) + x[2:]
                if x != y and x[1] & 1 and bytes([x[0], x[1] & ~1]) + x[2:] == y:
                    known['flag100'] += 1
                    continue
            if k in ('ins', 'animdata'):
                if x != y:
                    known[k] += 1
                continue
            if k == 'bvh' and y.startswith(x):
                continue
            if x != y:
                bad.append(k)
        if bad:
            for k in bad:
                fails[k] += 1
                examples.setdefault(k, gid)
        else:
            ok += 1
        if verbose and bad:
            print(gid, bad)
    print('models %d  identical (outside known deviations) %d' % (n, ok))
    print('field mismatches:', dict(fails))
    print('examples:', examples)
    print('known deviations:', dict(known))
    return 0 if ok == n else 1


if __name__ == '__main__':
    sys.exit(main())
