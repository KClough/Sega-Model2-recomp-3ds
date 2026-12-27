// The sound board's 68000, run from the player's ROM set: in place of the code that tools/m2sndrecomp makes (sndgen::run and
// sndgen::has_code), with its results. The instructions are decoded once, at the start; the semantics are src/runtime/sound/snd_cpu.h's.
#include "romcode/romcode.h"
#include "m68k/decode.h"
#include "m68k/reach.h"
#include "runtime/sound/snd_gen_support.h"
#include <cstring>
#include <deque>
#include <memory>
#include <utility>

namespace {
using m68k::Mode; using O = m68k::Op; using snd::Cpu68k; using snd::Sched;

struct E { Mode mode; uint8_t reg, xreg, xlong; uint32_t v; }; // v: displacement, address or immediate
struct S {
    const S *(*fn)(Cpu68k &, Sched &, const S *); // the instruction; returns the next, or null: c.pc says
    const S *to;                                  // a branch's target
    uint32_t pc, next;
    E src, dst;
    uint16_t mask; uint8_t cond, to_mem;
};

constexpr uint32_t kRom = 0x600000, kRomSize = 0x80000;
const uint8_t *g_rom = nullptr;
std::vector<const S *> g_at;       // by (address - kRom) / 2
std::deque<std::vector<S>> g_code;
size_t g_count = 0;

inline uint32_t xreg(const Cpu68k &c, const E &e) { const uint32_t r = e.xreg >= 8 ? c.a[e.xreg & 7] : c.d[e.xreg & 7]; return e.xlong ? r : uint32_t(int32_t(int16_t(r))); }
// M: the operand's mode when the handler was made for it (pick()), else kAny: looked at each time.
constexpr Mode kAny = Mode(255);
#define MODE(M, e) (M == kAny ? (e).mode : M)
template <unsigned Z, Mode M = kAny> inline __attribute__((always_inline)) uint32_t addr(Cpu68k &c, const E &e) {
    constexpr uint32_t one = 1; const uint32_t step = Z == one && e.reg == 7 ? 2 : Z; uint32_t &A = c.a[e.reg];
    switch (MODE(M, e)) {
    case Mode::Ind: return A;
    case Mode::PostInc: { const uint32_t a = A; A += step; return a; }
    case Mode::PreDec: return A -= step;
    case Mode::Disp: return A + e.v;
    case Mode::Index: return A + e.v + xreg(c, e);
    case Mode::PcIndex: return e.v + xreg(c, e);
    default: return e.v;
    }
}
template <unsigned Z> inline uint32_t rd(Cpu68k &c, uint32_t a) { if constexpr (Z == 1) return c.r8(a); else if constexpr (Z == 2) return c.r16(a); else return c.r32(a); }
template <unsigned Z> inline void wr(Cpu68k &c, uint32_t a, uint32_t v) { if constexpr (Z == 1) c.w8(a, v); else if constexpr (Z == 2) c.w16(a, v); else c.w32(a, v); }
template <unsigned Z, Mode M = kAny> inline __attribute__((always_inline)) uint32_t get(Cpu68k &c, const E &e) {
    switch (MODE(M, e)) {
    case Mode::Dn: return c.d[e.reg] & snd::kMask<Z>;
    case Mode::An: return c.a[e.reg] & snd::kMask<Z>;
    case Mode::Imm: return e.v;
    default: return rd<Z>(c, addr<Z, M>(c, e));
    }
}
// A destination: where it is, then read and written (its address is worked out once).
template <unsigned Z, Mode M = kAny> struct Dst {
    Cpu68k &c; const E &e; uint32_t a;
    Mode m() const { return MODE(M, e); }
    __attribute__((always_inline)) Dst(Cpu68k &cc, const E &ee) : c(cc), e(ee), a(m() == Mode::Dn || m() == Mode::An ? 0 : addr<Z, M>(cc, ee)) {}
    bool mem() const { return m() != Mode::Dn && m() != Mode::An; }
    __attribute__((always_inline)) uint32_t get() const { return m() == Mode::Dn ? c.d[e.reg] & snd::kMask<Z> : m() == Mode::An ? c.a[e.reg] & snd::kMask<Z> : m() == Mode::Imm ? e.v : rd<Z>(c, a); }
    __attribute__((always_inline)) void set(uint32_t v) const {
        if (m() == Mode::Dn) c.d[e.reg] = (c.d[e.reg] & ~snd::kMask<Z>) | (v & snd::kMask<Z>);
        else if (m() == Mode::An) c.a[e.reg] = v; else wr<Z>(c, a, v);
    }
};
void privileged(Cpu68k &c) { if (!(c.sys & 0x2000)) c.fatal("privilege violation"); }

using Fn = decltype(S::fn);
template <O K, unsigned Z, Mode SM = kAny, Mode DM = kAny> const S *op(Cpu68k &c, Sched &s, const S *i) {
    uint32_t *const D = c.d, *const A = c.a; const S *const next = i + 1;
#define IS(x) (K == O::x)
    if constexpr (IS(Move)) { const uint32_t v = snd::logic<Z>(c, get<Z, SM>(c, i->src)); Dst<Z, DM>(c, i->dst).set(v); }
    else if constexpr (IS(Movea)) A[i->dst.reg] = snd::sext<Z>(get<Z, SM>(c, i->src));
    else if constexpr (IS(Moveq)) D[i->dst.reg] = snd::logic<4>(c, i->src.v);
    else if constexpr (IS(Lea)) A[i->dst.reg] = addr<4, SM>(c, i->src);
    else if constexpr (IS(Pea)) { const uint32_t a = addr<4, SM>(c, i->src); c.push32(a); }
    else if constexpr (IS(Clr)) { Dst<Z, DM> d(c, i->dst); if (d.mem()) (void)d.get(); d.set(snd::logic<Z>(c, 0)); }
    else if constexpr (IS(Tst)) snd::logic<Z>(c, get<Z, SM>(c, i->src));
    else if constexpr (IS(Not)) { Dst<Z, DM> d(c, i->dst); d.set(snd::logic<Z>(c, ~d.get())); }
    else if constexpr (IS(Neg)) { Dst<Z, DM> d(c, i->dst); d.set(snd::neg<Z>(c, d.get())); }
    else if constexpr (IS(Negx)) { Dst<Z, DM> d(c, i->dst); d.set(snd::negx<Z>(c, d.get())); }
    else if constexpr (IS(Ext)) { uint32_t &r = D[i->dst.reg]; if (Z == 2) r = (r & 0xffff0000u) | snd::logic<2>(c, snd::sext<1>(r)); else r = snd::logic<4>(c, snd::sext<2>(r)); }
    else if constexpr (IS(Swap)) { uint32_t &r = D[i->dst.reg]; r = snd::logic<4>(c, r << 16 | r >> 16); }
    else if constexpr (IS(And) || IS(Andi)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::logic<Z>(c, v & d.get())); }
    else if constexpr (IS(Or) || IS(Ori)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::logic<Z>(c, v | d.get())); }
    else if constexpr (IS(Eor) || IS(Eori)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::logic<Z>(c, v ^ d.get())); }
    else if constexpr (IS(Add) || IS(Addi)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::add<Z>(c, v, d.get())); }
    else if constexpr (IS(Sub) || IS(Subi)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::sub<Z>(c, v, d.get())); }
    else if constexpr (IS(Addx)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::addx<Z>(c, v, d.get())); }
    else if constexpr (IS(Subx)) { const uint32_t v = get<Z, SM>(c, i->src); Dst<Z, DM> d(c, i->dst); d.set(snd::subx<Z>(c, v, d.get())); }
    else if constexpr (IS(Addq)) { if (MODE(DM, i->dst) == Mode::An) A[i->dst.reg] += i->src.v; else { Dst<Z, DM> d(c, i->dst); d.set(snd::add<Z>(c, i->src.v, d.get())); } }
    else if constexpr (IS(Subq)) { if (MODE(DM, i->dst) == Mode::An) A[i->dst.reg] -= i->src.v; else { Dst<Z, DM> d(c, i->dst); d.set(snd::sub<Z>(c, i->src.v, d.get())); } }
    else if constexpr (IS(Adda)) { const uint32_t v = snd::sext<Z>(get<Z, SM>(c, i->src)); A[i->dst.reg] += v; }
    else if constexpr (IS(Suba)) { const uint32_t v = snd::sext<Z>(get<Z, SM>(c, i->src)); A[i->dst.reg] -= v; }
    else if constexpr (IS(Cmp) || IS(Cmpi) || IS(Cmpm)) { const uint32_t v = get<Z, SM>(c, i->src); snd::cmp<Z>(c, v, Dst<Z, DM>(c, i->dst).get()); }
    else if constexpr (IS(Cmpa)) { const uint32_t v = snd::sext<Z>(get<Z, SM>(c, i->src)); snd::cmp<4>(c, v, A[i->dst.reg]); }
    else if constexpr (IS(Mulu)) { const uint32_t v = get<2>(c, i->src); uint32_t &r = D[i->dst.reg]; r = snd::logic<4>(c, (r & 0xffffu) * v); }
    else if constexpr (IS(Muls)) { const uint32_t v = get<2>(c, i->src); uint32_t &r = D[i->dst.reg]; r = snd::logic<4>(c, uint32_t(int32_t(int16_t(r)) * int32_t(int16_t(v)))); }
    else if constexpr (IS(Divu)) {
        const uint32_t v = get<2>(c, i->src); uint32_t &r = D[i->dst.reg]; if (!v) c.fatal("divide by zero");
        const uint32_t q = r / v, m = r % v; c.c = 0; if (q > 0xffffu) c.v = 1, c.n = 1; else { r = m << 16 | q; snd::logic<2>(c, q); }
    } else if constexpr (IS(Divs)) {
        const uint32_t v = get<2>(c, i->src); uint32_t &r = D[i->dst.reg]; if (!v) c.fatal("divide by zero");
        const int64_t n = int32_t(r), d = int16_t(v), q = n / d, m = n % d; c.c = 0;
        if (q > 32767 || q < -32768) c.v = 1, c.n = 1; else { r = uint32_t(m) << 16 | (uint32_t(q) & 0xffffu); snd::logic<2>(c, uint32_t(q)); }
    } else if constexpr (IS(Exg)) { uint32_t &x = i->src.mode == Mode::Dn ? D[i->src.reg] : A[i->src.reg], &y = i->dst.mode == Mode::Dn ? D[i->dst.reg] : A[i->dst.reg]; std::swap(x, y); }
    else if constexpr (IS(Btst) || IS(Bchg) || IS(Bclr) || IS(Bset)) {
        const uint32_t n = MODE(SM, i->src) == Mode::Imm ? i->src.v : D[i->src.reg];
        const auto go = [&](auto d, uint32_t bit) { const uint32_t v = d.get(); c.z = v & bit ? 0 : 1; if (IS(Bchg)) d.set(v ^ bit); if (IS(Bclr)) d.set(v & ~bit); if (IS(Bset)) d.set(v | bit); };
        if (MODE(DM, i->dst) == Mode::Dn) go(Dst<4, Mode::Dn>(c, i->dst), 1u << (n & 31)); else go(Dst<1, DM == Mode::Dn ? kAny : DM>(c, i->dst), 1u << (n & 7));
    } else if constexpr (K >= O::Asl && K <= O::Ror) {
        const auto f = [&](auto d, unsigned n) {
            constexpr unsigned W = Z; const uint32_t v = d.get();
            d.set(IS(Asl) ? snd::asl<W>(c, v, n) : IS(Asr) ? snd::asr<W>(c, v, n) : IS(Lsl) ? snd::lsl<W>(c, v, n) : IS(Lsr) ? snd::lsr<W>(c, v, n)
                : IS(Roxl) ? snd::roxl<W>(c, v, n) : IS(Roxr) ? snd::roxr<W>(c, v, n) : IS(Rol) ? snd::rol<W>(c, v, n) : snd::ror<W>(c, v, n));
        };
        if (MODE(SM, i->src) == Mode::None) f(Dst<2>(c, i->dst), 1); else f(Dst<Z, DM>(c, i->dst), MODE(SM, i->src) == Mode::Imm ? i->src.v : D[i->src.reg] & 63u);
    } else if constexpr (IS(Scc)) { Dst<1> d(c, i->dst); d.set(snd::cond(c, i->cond) ? 0xffu : 0u); }
    else if constexpr (IS(Dbcc)) { if (!snd::cond(c, i->cond)) { uint32_t &r = D[i->dst.reg]; const uint32_t w = (r - 1) & 0xffffu; r = (r & 0xffff0000u) | w; if (w != 0xffffu) return i->to; } }
    else if constexpr (IS(Bcc)) return snd::cond(c, i->cond) ? i->to : next;
    else if constexpr (IS(Bra)) return i->to;
    else if constexpr (IS(Bsr)) { c.push32(i->next); return i->to; }
    else if constexpr (IS(Jmp) || IS(Jsr)) {
        const uint32_t a = i->to ? 0 : addr<4, SM>(c, i->src); if (IS(Jsr)) c.push32(i->next);
        if (i->to) return i->to; c.pc = a; return nullptr;
    } else if constexpr (IS(Rts)) { c.pc = c.pop32(); return nullptr; }
    else if constexpr (IS(Rtr)) { const uint16_t cc = c.pop16(); c.pc = c.pop32(); c.set_ccr(cc); return nullptr; }
    else if constexpr (IS(Rte)) { privileged(c); const uint16_t sr = c.pop16(); c.pc = c.pop32(); c.set_sr(sr); s.poke(); return nullptr; }
    else if constexpr (IS(MoveToSr)) { privileged(c); c.set_sr(get<2>(c, i->src)); s.poke(); }
    else if constexpr (IS(MoveFromSr)) { Dst<2> d(c, i->dst); d.set(c.sr()); }
    else if constexpr (IS(MoveToCcr)) c.set_ccr(get<2>(c, i->src) & 0xffu);
    else if constexpr (IS(AndiSr) || IS(OriSr) || IS(EoriSr)) { privileged(c); const uint32_t v = c.sr(), m = i->src.v; c.set_sr(IS(AndiSr) ? v & m : IS(OriSr) ? v | m : v ^ m); s.poke(); }
    else if constexpr (IS(AndiCcr) || IS(OriCcr) || IS(EoriCcr)) { const uint32_t v = c.sr(), m = i->src.v; c.set_ccr((IS(AndiCcr) ? v & m : IS(OriCcr) ? v | m : v ^ m) & 0xffu); }
    else if constexpr (IS(Movem)) {
        const auto reg = [&](int k) -> uint32_t & { return k < 8 ? D[k] : A[k - 8]; };
        if (i->to_mem && i->dst.mode == Mode::PreDec) { uint32_t a = A[i->dst.reg]; for (int b = 0; b < 16; ++b) if (i->mask & (1u << b)) { a -= Z; wr<Z>(c, a, reg(15 - b)); } A[i->dst.reg] = a; }
        else if (i->to_mem) { uint32_t a = addr<Z>(c, i->dst); for (int b = 0; b < 16; ++b) if (i->mask & (1u << b)) { wr<Z>(c, a, reg(b)); a += Z; } }
        else {
            const bool post = i->src.mode == Mode::PostInc; uint32_t a = post ? A[i->src.reg] : addr<Z>(c, i->src);
            for (int b = 0; b < 16; ++b) if (i->mask & (1u << b)) { reg(b) = Z == 2 ? snd::sext<2>(rd<2>(c, a)) : rd<4>(c, a); a += Z; }
            if (post) A[i->src.reg] = a;
        }
    } else if constexpr (IS(Link)) { uint32_t &r = A[i->dst.reg]; c.push32(r); r = A[7]; A[7] += i->src.v; }
    else if constexpr (IS(Unlk)) { uint32_t &r = A[i->dst.reg]; A[7] = r; r = c.pop32(); }
    else if constexpr (IS(Nop)) {}
#undef IS
    return next;
}
template <unsigned CC> const S *bcc(Cpu68k &c, Sched &, const S *i) { return snd::cond(c, CC) ? i->to : i + 1; }
const S *bra(Cpu68k &, Sched &, const S *i) { return i->to; }
const S *away(Cpu68k &c, Sched &s, const S *i) { ++s.left; c.pc = i->pc; return nullptr; } // the code goes on elsewhere (not an instruction)

// Handlers made for the operands' modes, for the instructions that the driver runs most.
template <O K, unsigned Z, Mode D, size_t... I> Fn by_src(Mode m, std::index_sequence<I...>) { static constexpr Fn t[] = {op<K, Z, Mode(I), D>...}; return t[size_t(m)]; }
template <O K, unsigned Z, Mode X, size_t... I> Fn by_dst(Mode m, std::index_sequence<I...>) { static constexpr Fn t[] = {op<K, Z, X, Mode(I)>...}; return t[size_t(m)]; }
template <O K, unsigned Z, size_t... I> Fn by_both(Mode a, Mode b, std::index_sequence<I...>) { static constexpr Fn t[] = {op<K, Z, Mode(I / 13), Mode(I % 13)>...}; return t[size_t(a) * 13 + size_t(b)]; }
template <size_t... I> Fn by_cond(unsigned cc, std::index_sequence<I...>) { static constexpr Fn t[] = {bcc<I>...}; return t[cc & 15]; }
template <unsigned Z> Fn made(const m68k::Insn &in) {
    constexpr auto all = std::make_index_sequence<13>(); const Mode s = in.src.mode, d = in.dst.mode;
    switch (in.op) {
    case O::Move: return by_both<O::Move, Z>(s, d, std::make_index_sequence<169>());
#define SRC(x, D) case O::x: if (d == Mode::D) return by_src<O::x, Z, Mode::D>(s, all); break;
#define DST(x) case O::x: if (s == Mode::Imm) return by_dst<O::x, Z, Mode::Imm>(d, all); break;
#define REG(x) case O::x: if (s == Mode::Imm && d == Mode::Dn) return op<O::x, Z, Mode::Imm, Mode::Dn>; break;
    SRC(Movea, An) SRC(Lea, An) SRC(Adda, An) SRC(Cmp, Dn) SRC(Add, Dn) SRC(Sub, Dn) SRC(And, Dn) SRC(Or, Dn) SRC(Tst, None)
    DST(Btst) DST(Bset) DST(Bclr) DST(Cmpi) DST(Andi) DST(Ori) DST(Addi) DST(Subi) DST(Addq) DST(Subq)
    REG(Asl) REG(Asr) REG(Lsl) REG(Lsr) REG(Rol) REG(Ror)
#undef SRC
#undef DST
#undef REG
    case O::Bcc: return by_cond(in.cond, std::make_index_sequence<16>());
    case O::Bra: return bra;
    case O::Jmp: return m68k::is_indirect(in) ? nullptr : bra;
    default: break;
    }
    return nullptr;
}
Fn pick(const m68k::Insn &in) {
    if (const Fn f = in.size == 1 ? made<1>(in) : in.size == 2 ? made<2>(in) : made<4>(in)) return f;
#define P(x) case O::x: return in.size == 1 ? op<O::x, 1> : in.size == 2 ? op<O::x, 2> : op<O::x, 4>;
    switch (in.op) {
    P(Move) P(Movea) P(Moveq) P(Lea) P(Pea) P(Clr) P(Tst) P(Not) P(Neg) P(Negx) P(Ext) P(Swap) P(And) P(Andi) P(Or) P(Ori) P(Eor) P(Eori) P(Add) P(Addi) P(Sub) P(Subi)
    P(Addx) P(Subx) P(Addq) P(Subq) P(Adda) P(Suba) P(Cmp) P(Cmpi) P(Cmpm) P(Cmpa) P(Mulu) P(Muls) P(Divu) P(Divs) P(Exg) P(Btst) P(Bchg) P(Bclr) P(Bset)
    P(Asl) P(Asr) P(Lsl) P(Lsr) P(Roxl) P(Roxr) P(Rol) P(Ror) P(Scc) P(Dbcc) P(Bcc) P(Bra) P(Bsr) P(Jmp) P(Jsr) P(Rts) P(Rtr) P(Rte) P(MoveToSr) P(MoveFromSr) P(MoveToCcr)
    P(AndiSr) P(OriSr) P(EoriSr) P(AndiCcr) P(OriCcr) P(EoriCcr) P(Movem) P(Link) P(Unlk) P(Nop)
    default: return nullptr;
    }
#undef P
}
E operand(const m68k::Ea &e) {
    E r{e.mode, e.reg, e.xreg, uint8_t(e.xlong), 0};
    r.v = e.mode == Mode::Imm ? e.imm : e.mode == Mode::Disp || e.mode == Mode::Index ? uint32_t(e.disp) : e.addr; return r;
}
std::optional<uint16_t> word(uint32_t a) { a = (a & 0xffffff) - kRom; if (a >= kRomSize - 1) return std::nullopt; return uint16_t(g_rom[a] << 8 | g_rom[a + 1]); }
const S **slot(uint32_t a) { a -= kRom; return a < kRomSize && !(a & 1) ? &g_at[a >> 1] : nullptr; }

void build(const std::vector<uint32_t> &from) {
    const m68k::ReachResult r = m68k::reach(from, word);
    std::vector<const m68k::Insn *> in; for (const auto &[a, i] : r.insns) if (const S **p = slot(a); p && !*p) in.push_back(&i);
    g_code.emplace_back(); std::vector<S> &v = g_code.back(); v.reserve(in.size() * 2 + 1);
    const auto gone = [&](std::vector<S> &w, uint32_t pc) { S s{}; s.fn = away; s.pc = pc; w.push_back(s); };
    for (size_t k = 0; k < in.size(); ++k) {
        const m68k::Insn &i = *in[k]; S s{}; s.fn = pick(i);
        if (!s.fn) { char b[64]; std::snprintf(b, sizeof b, "68000 instruction %04x at %06x has no code", i.opcode, i.addr); throw rt::Fatal(b); }
        s.pc = i.addr, s.next = i.addr + i.length, s.src = operand(i.src), s.dst = operand(i.dst), s.mask = i.mask, s.cond = i.cond, s.to_mem = i.to_mem;
        if (i.op == O::Link) s.src.v = i.data;
        v.push_back(s); *slot(i.addr) = &v.back();
        if (!m68k::ends_block(i) && (k + 1 == in.size() || in[k + 1]->addr != s.next)) gone(v, s.next);
    }
    size_t at = 0; std::vector<std::pair<S *, uint32_t>> far;
    for (const m68k::Insn *i : in) {
        while (v[at].fn == away) ++at; S &s = v[at++];
        if (!m68k::is_branch(*i) && !((i->op == O::Jmp || i->op == O::Jsr) && !m68k::is_indirect(*i))) continue;
        const uint32_t a = m68k::is_branch(*i) ? i->target : i->src.addr; const S **p = slot(a);
        if (p && *p) s.to = *p; else far.emplace_back(&s, a);
    }
    for (auto &[s, a] : far) { g_code.emplace_back(); gone(g_code.back(), a); s->to = &g_code.back()[0]; }
    g_count += in.size();
}
const S *find(uint32_t a) { const S **p = slot(a); if (!p) return nullptr; if (!*p && word(a)) build({a}); return *p; }
void prepare(const uint8_t *rom) {
    g_rom = rom; g_code.clear(); g_count = 0; g_at.assign(kRomSize / 2, nullptr);
    build(m68k::vector_seeds([](uint32_t a) { return a < 0x400 ? word(kRom + a) : word(a); }));
}
} // namespace

namespace sndgen {
bool has_code(uint32_t a) { return !g_rom || find(a); } // (before the first run there is no ROM to look in: run gets it from the board)
uint64_t native_instructions() { return g_count; }
void run(Env &e) {
    Cpu68k &c = e.c; Sched &s = e.s;
    if (g_rom != c.rom) prepare(c.rom);
    while (!s.finished()) {
        const S *i = find(c.pc); if (!i) return;
        do {
            if (__builtin_expect(s.left <= 0, 0)) { c.pc = i->pc; if (s.boundary()) break; }
            i = i->fn(c, s, i); --s.left;
        } while (i);
    }
}
} // namespace sndgen
namespace snd::dspgen { extern const int program_steps = 0; } // (this game loads no program into the SCSP DSP)
