// Copyright (c) 2026, CafeFPS
// See LICENSE.txt for licensing information (GPL v3)
//
// S21 client v17 -> S30 client mdl_ v20.
//
// Layout (every rule measured on S30 retail models):
// - header: v17 228 B + 16 B at file offset 180 = u16[8] bone-state counts per
//   LOD (LOD 0 = all bone states, never more than numbonestates, 0 past numlods);
// - bone records 128 -> 16 B (parent, unk, flags, contents, proctype,
//   procindex relative to the 16 B record) followed by an 8-array linear block
//   (flags, parent, pos, quat, rot, pose-to-bone, qalignment, scale), which
//   replaces the v17 linear block;
// - bone table and bone states u8 -> u16;
// - seqdesc 112 -> 116, animdesc 40 -> 48. A sequence keeps no animation data:
//   with no external data the engine poses from the linear block (bind pose).
//   Sequences with events, layers, locks, modifiers or ik are refused;
// - vertex groups are Oodle Kraken compressed per group record (compression 3),
//   16-byte aligned in the stored blob; .vg and .vg_static carry the same blob.
// Everything else is carried with every offset relocated.

#include <pch.h>
#include <studio/studio.h>
#include <studio/versions.h>
#include <core/utils.h>
#include <core/oodle.h>

namespace {

constexpr size_t kV17Hdr = 228;
constexpr size_t kInsAt = 180;
constexpr size_t kInsSize = 16;
constexpr size_t kSeq17 = 112;
constexpr size_t kSeq30 = 116;
constexpr size_t kAnim17 = 40;
constexpr size_t kAnim30 = 48;
constexpr size_t kBone17 = 128;
constexpr size_t kBone30 = 16;
constexpr size_t kSeqBlock = 4 + kAnim30;
constexpr int32_t kPackedBoneIndexFlag = 0x4000;

// Header u16 offsets relative to the body start (v17 positions).
const int kHdrAbs[] = { 8, 52, 118, 120, 124, 132, 136, 138, 142, 146, 152, 156,
	160, 164, 166, 168, 174, 198, 200, 202, 206, 208, 212, 214, 220, 222 };

inline size_t DecOff(uint16_t o) { return static_cast<size_t>(o & 0xFFFE) << (4 * (o & 1)); }

uint16_t EncOff(size_t v, const char* what)
{
	if (v < 0x10000 && (v & 1) == 0)
		return static_cast<uint16_t>(v);
	if ((v & 0x1F) == 0 && (v >> 4) <= 0xFFFE)
		return static_cast<uint16_t>((v >> 4) | 1);
	throw std::runtime_error(std::string("offset not encodable: ") + what);
}

struct Region
{
	size_t os, oe, ns;
	std::string kind;
};

class V17ToS30
{
public:
	V17ToS30(const char* p, size_t n) : d(p), size(n) {}

	std::vector<char> Run()
	{
		Parse();
		Emit();
		return out;
	}

	// Header-relative group record table in the output.
	size_t GroupTableOut() const { return So(180) + DecOff(OU16(So(180))); }
	uint16_t GroupCount() const { return U16(182); }

private:
	const char* d;
	size_t size;
	std::vector<char> out;
	std::vector<Region> regions;

	struct Piece { size_t s, e; std::string kind; };
	std::vector<Piece> pieces;
	int nb = 0;
	size_t seq0 = 0;
	int nseq = 0;
	size_t linearOut = 0;
	size_t v17Linear = 0;

	void Need(size_t o, size_t n) const
	{
		if (n > size || o > size - n)
			throw std::runtime_error("v17 model truncated");
	}
	uint8_t U8(size_t o) const { Need(o, 1); return static_cast<uint8_t>(d[o]); }
	uint16_t U16(size_t o) const { Need(o, 2); uint16_t v; memcpy(&v, d + o, 2); return v; }
	int32_t I32(size_t o) const { Need(o, 4); int32_t v; memcpy(&v, d + o, 4); return v; }
	uint16_t OU16(size_t o) const { uint16_t v; memcpy(&v, &out[o], 2); return v; }
	void W16(size_t o, uint16_t v) { memcpy(&out[o], &v, 2); }
	void W32(size_t o, int32_t v) { memcpy(&out[o], &v, 4); }
	static size_t So(size_t v) { return v + (v >= kInsAt ? kInsSize : 0); }

	void Add(size_t s, size_t n, const char* kind)
	{
		if (n)
			pieces.push_back({ s, s + n, kind });
	}

	void Parse()
	{
		Need(0, kV17Hdr);
		nb = U16(116);
		if (nb < 1)
			throw std::runtime_error("model has no bones");

		static const struct { int off; const char* what; } kRefused[] = {
			{ 134, "nodes" }, { 218, "header list at +218" } };
		for (const auto& r : kRefused)
			if (U16(r.off))
				throw std::runtime_error(std::string("unsupported: ") + r.what);

		Add(DecOff(U16(118)), 12ull * nb, "bonehdr");
		Add(DecOff(U16(120)), kBone17 * nb, "bonedata");
		Add(DecOff(U16(174)), nb, "bonetable");
		if (U8(131))
			Add(DecOff(U16(132)), 56ull * U8(131), "attachments");

		const size_t hs = DecOff(U16(52));
		for (int i = 0; i < U8(54); i++)
		{
			const size_t set = hs + 6ull * i;
			Add(set, 6, "hitboxset");
			if (U16(set + 2))
				Add(set + DecOff(U16(set + 4)), 32ull * U16(set + 2), "hitboxes");
		}

		nseq = U16(122);
		seq0 = DecOff(U16(124));
		Add(seq0, kSeq17 * nseq, "seq");
		for (int i = 0; i < nseq; i++)
			ParseSeq(seq0 + kSeq17 * i);

		if (U16(144))
			Add(DecOff(U16(146)), 8ull * U16(144), "textures");
		if (U16(148) && U16(150))
		{
			const size_t sk = DecOff(U16(152));
			Add(sk, 2ull * U16(148) * U16(150), "skins");
			if (U16(150) > 1)
				Add(sk + 2ull * U16(148) * U16(150), 2ull * (U16(150) - 1), "skinnames");
		}

		const size_t bp = DecOff(U16(156));
		Add(bp, 16ull * U16(154), "bodyparts");
		for (int i = 0; i < U16(154); i++)
		{
			const size_t b = bp + 16ull * i;
			const size_t mi = b + DecOff(U16(b + 2));
			for (int j = 0; j < I32(b + 8); j++)
			{
				const size_t mj = mi + 10ull * j;
				Add(mj, 10, "model");
				Add(mj + DecOff(U16(mj + 8)), 20ull * U16(mj + 2), "meshes");
			}
		}

		if (U16(162))
			Add(DecOff(U16(164)), 16ull * U16(162), "poseparams");
		if (U16(140))
		{
			const size_t ik = DecOff(U16(142));
			Add(ik, 12ull * U16(140), "ikchains");
			for (int i = 0; i < U16(140); i++)
				if (U16(ik + 12ull * i + 4))
					Add(ik + 12ull * i + DecOff(U16(ik + 12ull * i + 6)), 16ull * U16(ik + 12ull * i + 4), "iklinks");
		}
		if (U16(158))
			Add(DecOff(U16(160)), 16ull * U16(158), "uipanels");
		// mstudiosrcbonetransform_t: int sznameindex + two 3x4 matrices, same on v17 and v20.
		if (U16(196))
			Add(DecOff(U16(198)), 100ull * U16(196), "srcbones");

		if (U16(202))
		{
			v17Linear = DecOff(U16(202));
			// v17 linear block: u16 count, 6 u16 array offsets, then the arrays.
			size_t end = 14;
			const size_t sz[6] = { 4ull * nb, 2ull * nb, 12ull * nb, 16ull * nb, 12ull * nb, 48ull * nb };
			for (int i = 0; i < 6; i++)
				end = (std::max)(end, static_cast<size_t>(U16(v17Linear + 2 + 2ull * i)) + sz[i]);
			Add(v17Linear, end, "v17linear");
		}

		const size_t groups = 180 + DecOff(U16(180));
		if (U16(182))
			Add(groups, 16ull * U16(182), "groups");
		if (U16(178))
			Add(176 + DecOff(U16(176)), U16(178), "bonestate");
		if (U16(186))
			Add(184 + DecOff(U16(184)), 4ull * U16(186), "lods");
		if (U16(210))
			Add(DecOff(U16(212)), 2ull * U16(210), "followers");
		if (U16(204))
		{
			// Jiggle blocks are self-contained; they run to the procedural bone map.
			const size_t pb = DecOff(U16(206)), pm = DecOff(U16(208));
			if (pm <= pb)
				throw std::runtime_error("procedural bone map precedes its bones");
			Add(pb, pm - pb, "procbones");
			Add(pm, nb, "procmap");
		}
		if (U16(214))
			Add(DecOff(U16(214)), size - DecOff(U16(214)), "bvh");

		std::sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return a.s < b.s || (a.s == b.s && a.e < b.e); });
		std::vector<Piece> uniq;
		for (const Piece& p : pieces)
		{
			if (!uniq.empty() && uniq.back().s == p.s && uniq.back().e == p.e && uniq.back().kind == p.kind)
				continue;
			uniq.push_back(p);
		}
		pieces.swap(uniq);
		for (size_t i = 0; i + 1 < pieces.size(); i++)
		{
			if (pieces[i + 1].s < pieces[i].e)
				throw std::runtime_error("model pieces overlap: " + pieces[i].kind + " / " + pieces[i + 1].kind);
		}
		if (!pieces.empty() && pieces[0].s < kV17Hdr)
			throw std::runtime_error("model piece inside the header");
		for (const Piece& p : pieces)
			Need(p.s, p.e - p.s);
	}

	void ParseSeq(size_t s)
	{
		Need(s, kSeq17);
		const int blends = (std::max)(1, U8(s + 84) * U8(s + 85));
		static const size_t kMustBeZero[] = { 0x0c, 0x4c, 0x4e, 0x58, 0x5c, 0x62, 0x6e };
		for (size_t f : kMustBeZero)
			if (U16(s + f))
				throw std::runtime_error("sequence carries events/layers/locks/modifiers/fixups (field +" + std::to_string(f) + ")");
		const size_t ai = s + DecOff(U16(s + 0x2a));
		Add(ai, 2ull * blends, "seqaux");
		for (int b = 0; b < blends; b++)
		{
			const size_t anim = s + U16(ai + 2ull * b);
			Need(anim, kAnim17);
			if (U16(anim + 0x0e) || U16(anim + 0x14))
				throw std::runtime_error("animation carries movement or ik rules");
			Add(anim, kAnim17, "seqaux");
			if (b == 0 && I32(anim + 8) > 1)
				printf("[v20]   NOTE: sequence animation has %d frames; S30 output poses from the bind pose\n", I32(anim + 8));
		}
	}

	void Phase(size_t old)
	{
		while (out.size() % 16 != old % 16)
			out.push_back(0);
	}
	void Align(size_t a)
	{
		while (out.size() % a)
			out.push_back(0);
	}

	void Emit()
	{
		out.assign(d, d + kInsAt);
		out.resize(kInsAt + kInsSize, 0);
		out.insert(out.end(), d + kInsAt, d + kV17Hdr);

		size_t pos = kV17Hdr;
		bool seqDone = false;
		for (const Piece& p : pieces)
		{
			if (p.s > pos)
			{
				Phase(pos);
				regions.push_back({ pos, p.s, out.size(), "gap" });
				out.insert(out.end(), d + pos, d + p.s);
				// A string may end on the first (zero) byte of the next piece, which moves.
				if (out.back() != 0)
					out.push_back(0);
			}
			const std::string& k = p.kind;
			if (k == "bonedata")
				EmitBones(p);
			else if (k == "bonetable" || k == "bonestate")
			{
				Align(2);
				regions.push_back({ p.s, p.e, out.size(), k });
				for (size_t i = p.s; i < p.e; i++)
				{
					const uint16_t v = static_cast<uint8_t>(d[i]);
					out.insert(out.end(), reinterpret_cast<const char*>(&v), reinterpret_cast<const char*>(&v) + 2);
				}
			}
			else if (k == "seq")
			{
				if (!seqDone)
					EmitSeqs();
				seqDone = true;
			}
			else if (k == "seqaux")
				;
			else if (k == "v17linear")
				regions.push_back({ p.s, p.e, SIZE_MAX, k });
			else if (k == "bvh")
			{
				Align(64);
				regions.push_back({ p.s, p.e, out.size(), k });
				out.insert(out.end(), d + p.s, d + p.e);
			}
			else
			{
				if (k == "groups" || k == "lods")
				{
					const size_t field = So(k == "groups" ? 180 : 184);
					Align(16);
					while (out.size() - field >= 0x10000 && ((out.size() - field) & 0x1F))
						out.push_back(0);
				}
				else
					Phase(p.s);
				regions.push_back({ p.s, p.e, out.size(), k });
				out.insert(out.end(), d + p.s, d + p.e);
			}
			pos = (std::max)(pos, p.e);
		}
		if (pos < size)
		{
			Phase(pos);
			regions.push_back({ pos, size, out.size(), "gap" });
			out.insert(out.end(), d + pos, d + size);
		}
		Align(16);
		Relocate();
	}

	void EmitBones(const Piece& p)
	{
		Align(16);
		regions.push_back({ p.s, p.e, out.size(), "bonedata" });
		for (int i = 0; i < nb; i++)
		{
			const char* rec = d + p.s + kBone17 * i;
			out.insert(out.end(), rec + 116, rec + 128);
			out.resize(out.size() + 4, 0);
		}
		Align(16);
		linearOut = out.size();
		// Index order: flags, parent, pos, quat, rot, p2b, qalign, scale.
		// Physical order: flags, parent, pos, quat, qalign, scale, rot, p2b.
		struct Arr { size_t src, n; int slot; };
		const Arr arrs[8] = { { 120, 4, 0 }, { 116, 2, 1 }, { 64, 12, 2 }, { 76, 16, 3 },
			{ 48, 16, 6 }, { 104, 12, 7 }, { 92, 12, 4 }, { 0, 48, 5 } };
		uint16_t idx[8] = {};
		std::vector<char> body;
		for (const Arr& a : arrs)
		{
			while ((20 + body.size()) % 4)
				body.push_back(0);
			idx[a.slot] = static_cast<uint16_t>(20 + body.size());
			for (int i = 0; i < nb; i++)
			{
				const char* rec = d + p.s + kBone17 * i;
				body.insert(body.end(), rec + a.src, rec + a.src + a.n);
			}
		}
		if (20 + body.size() > 0xFFFF)
			throw std::runtime_error("linear bone block too large");
		const uint16_t count = static_cast<uint16_t>(nb);
		out.insert(out.end(), reinterpret_cast<const char*>(&count), reinterpret_cast<const char*>(&count) + 2);
		out.insert(out.end(), reinterpret_cast<const char*>(idx), reinterpret_cast<const char*>(idx) + 16);
		out.resize(out.size() + 2, 0);
		out.insert(out.end(), body.begin(), body.end());
	}

	void EmitSeqs()
	{
		Align(4);
		const size_t base = out.size();
		for (int i = 0; i < nseq; i++)
		{
			const size_t s = seq0 + kSeq17 * i;
			regions.push_back({ s, s + kSeq17, out.size(), "seqdesc" });
			out.insert(out.end(), d + s, d + s + kSeq17);
			out.resize(out.size() + 4, 0);
		}
		for (int i = 0; i < nseq; i++)
		{
			const size_t s = seq0 + kSeq17 * i;
			const size_t ns = base + kSeq30 * i;
			const size_t block = out.size();
			const uint16_t rel = static_cast<uint16_t>(block - ns);
			for (size_t f : { 0x0e, 0x2a, 0x50, 0x5a, 0x60 })
				W16(ns + f, rel);
			W16(ns + 0x52, 3);
			W16(ns + 0x6c, static_cast<uint16_t>(rel + kSeqBlock));
			W16(ns + 0x70, static_cast<uint16_t>(rel + kSeqBlock));
			W16(ns + 0x72, 0);
			const int blends = (std::max)(1, U8(s + 84) * U8(s + 85));
			const size_t tbl = (2ull * blends + 3) & ~static_cast<size_t>(3);
			std::vector<char> table(tbl, 0);
			for (int b = 0; b < blends; b++)
			{
				const uint16_t off = static_cast<uint16_t>(rel + tbl + kAnim30 * b);
				memcpy(&table[2 * b], &off, 2);
			}
			out.insert(out.end(), table.begin(), table.end());

			const size_t ai = s + DecOff(U16(s + 0x2a));
			for (int b = 0; b < blends; b++)
			{
				const size_t anim = s + U16(ai + 2ull * b);
				char a[kAnim30] = {};
				memcpy(a, d + anim, 4);         // fps
				memcpy(a + 8, d + anim + 8, 4); // numframes
				const size_t na = out.size();
				out.insert(out.end(), a, a + kAnim30);
				regions.push_back({ anim, anim + kAnim17, na, "animdesc" });
				const uint16_t nm = U16(anim + 12);
				if (nm)
					animNames.push_back({ na, anim + DecOff(nm) });
			}
		}
	}

	std::vector<std::pair<size_t, size_t>> animNames; // (new animdesc, old name target)

	size_t New(size_t t, const char* what) const
	{
		if (t < kV17Hdr)
			return So(t);
		for (const Region& r : regions)
		{
			if (r.os <= t && t < r.oe)
			{
				if (r.ns == SIZE_MAX)
					throw std::runtime_error(std::string(what) + " points into the dropped v17 linear block");
				if ((r.kind == "bonedata" || r.kind == "bonetable" || r.kind == "bonestate" || r.kind == "seqdesc" || r.kind == "animdesc") && t != r.os)
					throw std::runtime_error(std::string(what) + " points inside a reshaped " + r.kind);
				return r.ns + (t - r.os);
			}
		}
		if (t == size && !regions.empty())
			return out.size();
		throw std::runtime_error(std::string(what) + " target is not mapped");
	}

	// u16 relative ref at old struct base `ob` field `f`, rewritten at new struct base `nb_`.
	void Rel(size_t ob, size_t f, size_t nb_, const char* what)
	{
		const uint16_t v = U16(ob + f);
		if (!v)
			return;
		const size_t t = New(ob + DecOff(v), what);
		if (t < nb_)
			throw std::runtime_error(std::string(what) + " points backwards");
		W16(nb_ + f, EncOff(t - nb_, what));
	}

	// Count backing a header offset field; -1 when the field has none.
	int FieldCount(int f) const
	{
		switch (f)
		{
		case 198: return U16(196);
		case 160: return U16(158);
		case 142: return U16(140);
		case 136: case 138: return U16(134);
		case 164: return U16(162);
		case 212: return U16(210);
		case 206: case 208: return U16(204);
		case 132: return U8(131);
		case 156: return U16(154);
		case 152: return (U16(148) && U16(150)) ? 1 : 0;
		case 146: return U16(144);
		case 124: return U16(122);
		case 52: return U8(54);
		case 118: case 120: case 174: return U16(116);
		case 220: case 222: return U16(218);
		default: return -1;
		}
	}

	void Relocate()
	{
		// Header absolute offsets.
		for (int f : kHdrAbs)
		{
			const uint16_t v = U16(f);
			if (f == 202)
			{
				W16(So(f), EncOff(linearOut, "linear bones"));
				continue;
			}
			if (!v)
				continue;
			const std::string what = "header +" + std::to_string(f);
			if (FieldCount(f) == 0)
			{
				// Never dereferenced with a zero count; a stale target may not exist any more.
				try { W16(So(f), EncOff(New(DecOff(v), what.c_str()), what.c_str())); }
				catch (const std::exception&) { W16(So(f), 0); }
				continue;
			}
			W16(So(f), EncOff(New(DecOff(v), what.c_str()), what.c_str()));
		}
		// Field-relative: bone states (176), groups (180), lods (184).
		const size_t groupsOld = 180 + DecOff(U16(180));
		if (U16(182))
		{
			const size_t g = New(groupsOld, "groups");
			W16(So(180), EncOff(g - So(180), "groups"));
			const size_t gend = g + 16ull * U16(182);
			const size_t bs = U16(178) ? New(176 + DecOff(U16(176)), "bone states") : gend;
			W16(176, EncOff(bs - 176, "bone states"));
		}
		if (U16(186))
			W16(So(184), EncOff(New(184 + DecOff(U16(184)), "lods") - So(184), "lods"));

		// Per-LOD bone-state counts.
		const uint16_t nlod = U16(186);
		if (nb > 1)
			for (int l = 0; l < 8 && l < nlod; l++)
				W16(kInsAt + 2ull * l, U16(178));

		for (const Region& r : regions)
		{
			const std::string& k = r.kind;
			const size_t n = r.oe - r.os;
			if (k == "bonehdr")
			{
				const size_t surf = DecOff(U16(166));
				for (size_t i = 0; i < n / 12; i++)
				{
					Rel(r.os + 12 * i, 10, r.ns + 12 * i, "bone name");
					const uint16_t sp = U16(r.os + 12 * i + 6);
					if (sp && r.os + 12 * i + DecOff(sp) == surf)
						Rel(r.os + 12 * i, 6, r.ns + 12 * i, "bone surfaceprop");
				}
			}
			else if (k == "bonedata")
			{
				for (int i = 0; i < nb; i++)
				{
					const size_t ob = r.os + kBone17 * i, nr = r.ns + kBone30 * i;
					const uint16_t pi = U16(ob + 126);
					if (U8(ob + 125) && pi)
					{
						const size_t t = New(ob + DecOff(pi), "procedural bone");
						W16(nr + 10, EncOff(t - nr, "procedural bone"));
					}
				}
			}
			else if (k == "attachments")
			{
				for (size_t i = 0; i < n / 56; i++)
					Rel(r.os + 56 * i, 0, r.ns + 56 * i, "attachment name");
			}
			else if (k == "hitboxset")
			{
				Rel(r.os, 0, r.ns, "hitboxset name");
				if (U16(r.os + 2))
					Rel(r.os, 4, r.ns, "hitboxes");
			}
			else if (k == "hitboxes")
			{
				for (size_t j = 0; j < n / 32; j++)
					Rel(r.os + 32 * j, 28, r.ns + 32 * j, "hitbox name");
			}
			else if (k == "bodyparts")
			{
				for (size_t i = 0; i < n / 16; i++)
				{
					Rel(r.os + 16 * i, 0, r.ns + 16 * i, "bodypart name");
					Rel(r.os + 16 * i, 2, r.ns + 16 * i, "bodypart models");
				}
			}
			else if (k == "model")
			{
				Rel(r.os, 0, r.ns, "model name");
				Rel(r.os, 8, r.ns, "model meshes");
			}
			else if (k == "poseparams")
			{
				for (size_t i = 0; i < n / 16; i++)
					Rel(r.os + 16 * i, 0, r.ns + 16 * i, "pose parameter name");
			}
			else if (k == "ikchains")
			{
				for (size_t i = 0; i < n / 12; i++)
				{
					Rel(r.os + 12 * i, 0, r.ns + 12 * i, "ik chain name");
					if (U16(r.os + 12 * i + 4))
						Rel(r.os + 12 * i, 6, r.ns + 12 * i, "ik links");
				}
			}
			else if (k == "srcbones")
			{
				for (size_t i = 0; i < n / 100; i++)
				{
					const size_t t = New(r.os + 100 * i + static_cast<uint32_t>(I32(r.os + 100 * i)), "source bone name");
					W32(r.ns + 100 * i, static_cast<int32_t>(t - (r.ns + 100 * i)));
				}
			}
			else if (k == "uipanels")
			{
				for (size_t i = 0; i < n / 16; i++)
					for (size_t fo : { 4, 12 })
					{
						const size_t t = New(r.os + 16 * i + static_cast<uint32_t>(I32(r.os + 16 * i + fo)), "ui panel");
						W32(r.ns + 16 * i + fo, static_cast<int32_t>(t - (r.ns + 16 * i)));
					}
			}
			else if (k == "skinnames")
			{
				for (size_t i = 0; i < n / 2; i++)
				{
					const uint16_t v = U16(r.os + 2 * i);
					W16(r.ns + 2 * i, v ? EncOff(New(v, "skin name"), "skin name") : 0);
				}
			}
			else if (k == "seqdesc")
			{
				Rel(r.os, 0, r.ns, "sequence label");
				Rel(r.os, 2, r.ns, "activity name");
			}
		}
		for (const auto& an : animNames)
		{
			const size_t t = New(an.second, "animation name");
			W16(an.first + 12, EncOff(t - an.first, "animation name"));
		}
	}

	friend std::vector<char> CompressGroups(std::vector<char>&, const V17ToS30&, const std::vector<char>&);
};

// Blend block per vertex: w0 u16, w1 u16, b4 b5 b6 u8, count u8 (influences - 1).
// Retail layout: bone[0] = b4 with w0, bone[last] = b5 with the implicit remainder, middle influences
// in the mesh's extra-weight buffer starting at index w1. Meshes without that buffer from older tools
// store a third influence inline (b5 with weight w1, b6 last). S30 cannot address b6, so move those
// middle influences into an extra-weight buffer appended to the group.
void MoveInlineThirdBoneToExtraWeights(std::vector<char>& g)
{
	auto rd32 = [&](size_t o) { uint32_t v; memcpy(&v, g.data() + o, 4); return v; };
	auto wr32 = [&](size_t o, uint32_t v) { memcpy(g.data() + o, &v, 4); };
	if (g.size() < 8)
		throw std::runtime_error("vertex group payload too small");
	struct Pending { size_t me; std::vector<int16_t> ew; };
	std::vector<Pending> pending;
	const uint8_t lodCount = static_cast<uint8_t>(g[1]);
	const size_t lodBase = 4 + rd32(4);
	for (uint8_t l = 0; l < lodCount; l++)
	{
		const size_t le = lodBase + static_cast<size_t>(l) * 8;
		if (le + 8 > g.size())
			throw std::runtime_error("vertex group lod entry out of range");
		const uint8_t meshCount = static_cast<uint8_t>(g[le]);
		const size_t meshBase = le + 4 + rd32(le + 4);
		for (uint8_t m = 0; m < meshCount; m++)
		{
			const size_t me = meshBase + static_cast<size_t>(m) * 48;
			if (me + 48 > g.size())
				throw std::runtime_error("vertex group mesh entry out of range");
			const uint32_t flags = rd32(me);
			const uint32_t vertCount = rd32(me + 8);
			uint16_t vertSize;
			memcpy(&vertSize, g.data() + me + 12, 2);
			if (vertCount == 0 || !(flags & 0x5000) || rd32(me + 36) != 0)
				continue;
			static const size_t kPosSize[4] = { 0, 12, 8, 6 };
			const size_t blendAt = kPosSize[flags & 3];
			const size_t vertBase = me + 24 + rd32(me + 24);
			if (vertBase + static_cast<size_t>(vertCount) * vertSize > g.size() || blendAt + 8 > vertSize)
				throw std::runtime_error("vertex buffer out of range");
			Pending p{ me, {} };
			for (uint32_t v = 0; v < vertCount; v++)
			{
				uint8_t* pB = reinterpret_cast<uint8_t*>(g.data() + vertBase + static_cast<size_t>(v) * vertSize + blendAt);
				const uint8_t count = pB[7];
				if (count > 2)
					throw std::runtime_error("inline-weight vertex with more than three influences");
				if (count == 0)
				{
					pB[5] = pB[4];
					pB[6] = 0;
					continue;
				}
				if (count == 1)
				{
					pB[6] = 0;
					continue;
				}
				int16_t w1;
				memcpy(&w1, pB + 2, 2);
				const size_t at = p.ew.size() / 2;
				if (at > 0xFFFF)
					throw std::runtime_error("extra-weight buffer exceeds 65535 entries");
				p.ew.push_back(w1);
				p.ew.push_back(static_cast<int16_t>(pB[5]));
				const uint16_t idx = static_cast<uint16_t>(at);
				memcpy(pB + 2, &idx, 2);
				pB[5] = pB[6];
				pB[6] = 0;
			}
			if (!p.ew.empty())
				pending.push_back(std::move(p));
		}
	}
	for (const Pending& p : pending)
	{
		while (g.size() % 16)
			g.push_back(0);
		const size_t at = g.size();
		const size_t bytes = p.ew.size() * 2;
		g.resize(at + bytes);
		memcpy(g.data() + at, p.ew.data(), bytes);
		wr32(p.me + 32, static_cast<uint32_t>(at - (p.me + 32)));
		wr32(p.me + 36, static_cast<uint32_t>(bytes));
	}
	if (!pending.empty())
		while (g.size() % 16)
			g.push_back(0);
}

// S30 skinned vertices pack the bone index pair as 10 bits each:
// idx0 = b4 | (b5 & 3) << 8, idx1 = b5 >> 2 | b6 << 6 (studiohdr flag kPackedBoneIndexFlag).
// Returns true if any mesh carries blend data.
bool PackVGBoneIndices(char* pGroup, size_t groupSize)
{
	auto rd32 = [&](size_t o) { uint32_t v; memcpy(&v, pGroup + o, 4); return v; };
	if (groupSize < 8)
		throw std::runtime_error("vertex group payload too small");
	bool packed = false;
	const uint8_t lodCount = static_cast<uint8_t>(pGroup[1]);
	const size_t lodBase = 4 + rd32(4);
	for (uint8_t l = 0; l < lodCount; l++)
	{
		const size_t le = lodBase + static_cast<size_t>(l) * 8;
		if (le + 8 > groupSize)
			throw std::runtime_error("vertex group lod entry out of range");
		const uint8_t meshCount = static_cast<uint8_t>(pGroup[le]);
		const size_t meshBase = le + 4 + rd32(le + 4);
		for (uint8_t m = 0; m < meshCount; m++)
		{
			const size_t me = meshBase + static_cast<size_t>(m) * 48;
			if (me + 48 > groupSize)
				throw std::runtime_error("vertex group mesh entry out of range");
			const uint32_t flags = rd32(me);
			const uint32_t vertCount = rd32(me + 8);
			uint16_t vertSize;
			memcpy(&vertSize, pGroup + me + 12, 2);
			if (vertCount == 0 || !(flags & 0x5000))
				continue;
			static const size_t kPosSize[4] = { 0, 12, 8, 6 };
			const size_t blendAt = kPosSize[flags & 3];
			const size_t vertBase = me + 24 + rd32(me + 24);
			if (vertBase + static_cast<size_t>(vertCount) * vertSize > groupSize || blendAt + 8 > vertSize)
				throw std::runtime_error("vertex buffer out of range");
			for (uint32_t v = 0; v < vertCount; v++)
			{
				uint8_t* pIdx = reinterpret_cast<uint8_t*>(pGroup + vertBase + static_cast<size_t>(v) * vertSize + blendAt + 4);
				if (pIdx[2])
					throw std::runtime_error("vertex uses a third inline bone index; S30 packs only two");
				const unsigned idx1 = pIdx[1];
				pIdx[1] = static_cast<uint8_t>((idx1 & 0x3F) << 2);
				pIdx[2] = static_cast<uint8_t>(idx1 >> 6);
			}
			packed = true;
		}
	}
	return packed;
}

bool g_keepS21VertexLayout = false;

// v17 raw VG -> per-group Kraken blob; patches the group records and header flags in `body`.
std::vector<char> CompressGroups(std::vector<char>& body, const V17ToS30& cvt, const std::vector<char>& raw)
{
	bool packed = false;
	std::vector<char> stored;
	const size_t table = cvt.GroupTableOut();
	size_t run = 0;
	for (uint16_t i = 0; i < cvt.GroupCount(); i++)
	{
		char* rec = &body[table + 16ull * i];
		int32_t ds;
		memcpy(&ds, rec + 8, 4);
		if (ds < 0 || run + static_cast<size_t>(ds) > raw.size())
			throw std::runtime_error("vertex group " + std::to_string(i) + " lies outside the .vg");
		if (ds == 0)
		{
			memset(rec, 0, 12);
			rec[12] = 0;
			continue;
		}
		std::vector<char> grp(raw.begin() + run, raw.begin() + run + ds);
		if (!g_keepS21VertexLayout)
		{
			MoveInlineThirdBoneToExtraWeights(grp);
			packed |= PackVGBoneIndices(grp.data(), grp.size());
		}
		const int32_t newDs = static_cast<int32_t>(grp.size());
		memcpy(rec + 8, &newDs, 4);
		const std::vector<char> c = Oodle::CompressKraken(grp.data(), grp.size());
		if (c.empty())
			throw std::runtime_error("oodle compression failed (oo2core DLL missing?)");
		while (stored.size() % 16)
			stored.push_back(0);
		const int32_t off = static_cast<int32_t>(stored.size()), cs = static_cast<int32_t>(c.size());
		memcpy(rec, &off, 4);
		memcpy(rec + 4, &cs, 4);
		rec[12] = 3;
		stored.insert(stored.end(), c.begin(), c.end());
		run += static_cast<size_t>(ds);
	}
	if (run != raw.size())
		throw std::runtime_error("the .vg has " + std::to_string(raw.size() - run) + " bytes no vertex group claims");
	if (packed)
	{
		int32_t hdrFlags;
		memcpy(&hdrFlags, body.data(), 4);
		hdrFlags |= kPackedBoneIndexFlag;
		memcpy(body.data(), &hdrFlags, 4);
	}
	return stored;
}

bool ReadAll(const std::string& path, std::vector<char>& data)
{
	std::ifstream ifs(path, std::ios::in | std::ios::binary);
	if (!ifs.is_open())
		return false;
	ifs.seekg(0, std::ios::end);
	data.resize(static_cast<size_t>(ifs.tellg()));
	ifs.seekg(0, std::ios::beg);
	if (!data.empty())
		ifs.read(data.data(), static_cast<std::streamsize>(data.size()));
	return true;
}

void WriteAll(const std::string& path, const std::vector<char>& data)
{
	std::filesystem::create_directories(std::filesystem::path(path).parent_path());
	std::ofstream ofs(path, std::ios::out | std::ios::binary);
	if (!ofs.is_open())
		throw std::runtime_error("could not write " + path);
	if (!data.empty())
		ofs.write(data.data(), static_cast<std::streamsize>(data.size()));
}

} // anonymous namespace

void SetS30KeepS21VertexLayout(bool keep)
{
	g_keepS21VertexLayout = keep;
}

bool ConvertRMDL17ToS30(const char* pIn, size_t inSize, const std::vector<char>* pRawVG,
	std::vector<char>& outBody, std::vector<char>& outVG, std::string& err)
{
	try
	{
		V17ToS30 cvt(pIn, inSize);
		outBody = cvt.Run();
		outVG.clear();
		if (pRawVG && !pRawVG->empty())
			outVG = CompressGroups(outBody, cvt, *pRawVG);
		else if (cvt.GroupCount())
		{
			// No vertex data: the records must not claim any.
			for (uint16_t i = 0; i < cvt.GroupCount(); i++)
			{
				int32_t ds;
				memcpy(&ds, &outBody[cvt.GroupTableOut() + 16ull * i + 8], 4);
				if (ds)
					throw std::runtime_error("vertex groups declared but no .vg given");
			}
		}
	}
	catch (const std::exception& e)
	{
		err = e.what();
		return false;
	}
	return true;
}

void ConvertClientModel_17ToS30(const std::string& inputFile, const std::string& outputFile)
{
	const std::string name = std::filesystem::path(inputFile).filename().u8string();
	std::vector<char> in;
	if (!ReadAll(inputFile, in))
		throw std::runtime_error("could not open input file");
	if (in.size() < kV17Hdr)
		throw std::runtime_error("input too small for a v17 header");

	std::vector<char> raw;
	const std::string vgIn = ChangeExtension(inputFile, "vg");
	const bool hasVG = FILE_EXISTS(vgIn) && ReadAll(vgIn, raw) && !raw.empty();
	std::vector<char> body, stored;
	std::string err;
	if (!ConvertRMDL17ToS30(in.data(), in.size(), hasVG ? &raw : nullptr, body, stored, err))
		throw std::runtime_error("v20 convert failed: " + err);

	WriteAll(outputFile, body);
	if (!stored.empty())
	{
		WriteAll(ChangeExtension(outputFile, "vg"), stored);
		if (FILE_EXISTS(ChangeExtension(inputFile, "vg_static")))
			WriteAll(ChangeExtension(outputFile, "vg_static"), stored);
	}
	const std::string phyIn = ChangeExtension(inputFile, "phy");
	if (FILE_EXISTS(phyIn))
	{
		std::vector<char> phy;
		if (!ReadAll(phyIn, phy))
			throw std::runtime_error("could not read sibling .phy");
		WriteAll(ChangeExtension(outputFile, "phy"), phy);
	}
	printf("[v20] '%s': %zu -> %zu bytes, vg %zu -> %zu\n", name.c_str(), in.size(), body.size(), raw.size(), stored.size());
}
