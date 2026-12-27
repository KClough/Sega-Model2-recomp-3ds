// The game's i960 program, run from the player's own ROM set: nothing of it is in this program. In place of the code that
// tools/m2recomp makes (the same functions, gen::run and gen::has_code), with its results and its --fast_inaccuracy
// bookkeeping (interrupts and events looked at where a block starts, the instruction count added where one ends).
//
// The instructions reachable from the boot record are decoded at the start into an array of
// small operations, each with the address of the code below that carries it out. Code reached at another address is decoded then.
// Literals are registers 32-63 (Cpu::m_r). The semantics are tools/m2recomp's, which are MAME's.
#include "romcode/romcode.h"
#include "i960/decode.h"
#include "i960/reach.h"
#include "games/game.h"
#include "runtime/board/m2_board.h"
#include "runtime/cpu/i960_gen_support.h"
#include <algorithm>
#include <deque>
#include <set>

namespace {
using i960::EaMode; using i960::Format; using i960::Insn;

struct Op {
    const void *h;
    uint8_t a, b, d, n;    // registers; n: a block's length at its last operation, an index's shift in a load or store
    uint32_t imm;
    union { const Op *t; uint8_t *p; const Insn *in; };
};
// X(name): the operations' labels in exec(), in this order.
#define MEM(X, n) X(n##_P) X(n##_B) X(n##_X)
#define CMPB(X, n) X(n##1) X(n##2) X(n##3) X(n##4) X(n##5) X(n##6) X(n##7)
#define OPS(X) \
    X(END) X(AWAY) X(LONG) X(NOTBIT) X(AND) X(ANDNOT) X(SETBIT) X(NOTAND) X(XOR) X(OR) X(NOR) X(XNOR) X(NOT) X(ORNOT) X(CLRBIT) X(NOTOR) \
    X(NAND) X(ALTERBIT) X(ADD) X(SUB) X(SHR) X(SHRDI) X(SHRI) X(SHL) X(ROT) X(CMPO) X(CMPI) X(CHKBIT) X(MOV) X(MOVI) X(LDA_B) X(LDA_X) \
    X(MOVL) X(MOVT) X(MOVQ) X(MUL) X(REMO) X(DIVO) X(REMI) X(DIVI) X(TEST) X(B) X(BNO) X(BCC) X(BAL) X(CALL) X(RET) X(BX_B) X(BX_X) X(BALX) \
    X(CALLX) X(BBC) X(BBS) CMPB(X, CBO) CMPB(X, CBI) MEM(X, LD) MEM(X, ST) MEM(X, LDOS) MEM(X, STOS) MEM(X, LDOB) MEM(X, STOB) MEM(X, LDIS) \
    MEM(X, LDIB) MEM(X, LDL) MEM(X, STL) MEM(X, LDT) MEM(X, STT) MEM(X, LDQ) MEM(X, STQ) \
    X(MOVR) X(MOVRL) X(ADDR) X(SUBR) X(MULR) X(DIVR) X(CMPR) X(CVTIR) X(CVTZRI) X(WAIT) X(RTOF) X(FTOR) X(LTOF) X(FTOL) X(ADDL) X(SUBL) X(MULL) X(DIVL) X(CMPL) X(FP) X(REST) X(SYS) X(MODPC)
enum Kind : unsigned {
#define X(n) K_##n,
    OPS(X)
#undef X
    K_COUNT
};
const void *g_h[K_COUNT];

// ---------------------------------------------------------------------------------------- the decoded program
constexpr uint32_t kRomEnd = 0x200000, kCopy = 0x5a0000, kCopySize = 0x60000, kCopyRom = 0x1000; // (the boot copies ROM 0x1000 on to work RAM)
struct Program {
    rt::M2Board *board = nullptr;
    std::vector<uintptr_t> low, copy;             // an Op by instruction address (>> 2): ROM below kLow, the copy; bit 0: inside a block
    static constexpr uint32_t kLow = 0x10000;
    std::deque<std::vector<Op>> ops;
    std::deque<std::vector<uint32_t>> pcs;        // each operation's instruction address
    std::deque<Insn> kept;                        // the instructions of FP, REST, SYS, MODPC
    size_t count = 0;

    uintptr_t *slot(uint32_t a) {
        if (a & 3) return nullptr;
        if (a - kCopy < kCopySize) return &copy[(a - kCopy) >> 2];
        return a < kLow ? &low[a >> 2] : nullptr;
    }
    uint32_t pc_of(const Op *o) const {
        for (size_t i = 0; i < ops.size(); ++i) if (o >= ops[i].data() && o < ops[i].data() + ops[i].size()) return pcs[i][size_t(o - ops[i].data())];
        return 0;
    }
    std::optional<uint32_t> read(uint32_t a) const {
        if (a - kCopy < kCopySize) a = a - kCopy + kCopyRom; else if (a >= kRomEnd) return std::nullopt;
        if (a + 4 > kRomEnd) return std::nullopt;
        uint32_t v; std::memcpy(&v, board->program() + a, 4); return v;
    }
    void build(const std::vector<uint32_t> &from);
    uintptr_t find(uint32_t a) {
        uintptr_t *s = slot(a); if (!s) return 0;
        if (!*s && read(a)) build({a});
        return *s;
    }
} g;

uint8_t *plain(uint32_t a, unsigned bytes) { // the memory behind a fixed address, when it is plain RAM (or ROM, for loads)
    if (a & (bytes > 4 ? 3 : bytes - 1)) return nullptr;
    if (g.board->spin_addr(a)) return nullptr;
    if (a - 0x500000u <= 0x100000u - bytes) return g.board->work_ram() + (a - 0x500000u);
    if (a - 0x200000u <= 0x40000u - bytes) return g.board->main_ram() + (a - 0x200000u);
    return nullptr;
}
bool leaves(const Insn &in, bool &falls) { // does it end a block; can the next instruction follow it
    const uint16_t code = in.fmt == Format::Reg ? in.op->code : uint16_t(in.word >> 24);
    falls = true;
    switch (in.fmt) {
    case Format::Ctrl: falls = !(code >= 0x08 && code <= 0x0b); return true;
    case Format::Cobr: return code >= 0x30;
    case Format::Mem: if (code >= 0x84 && code <= 0x86) { falls = false; return true; } return false;
    default: return code == 0x602 || code == 0x655;
    }
}
[[noreturn]] void unsupported(const Insn &in) {
    char b[96]; std::snprintf(b, sizeof b, "i960 instruction %08x at %08x has no code", in.word, in.addr); throw rt::Fatal(b);
}
bool supported_real(uint16_t c);

void translate(const Insn &in, Op &o, std::deque<Insn> &kept) {
    const uint16_t code = in.fmt == Format::Reg ? in.op->code : uint16_t(in.word >> 24);
    const uint8_t s1 = uint8_t(in.src1 + (in.m1 ? 32 : 0)), s2 = uint8_t(in.src2 + (in.m2 ? 32 : 0));
    unsigned k = K_COUNT;
    o.a = s1, o.b = s2, o.d = in.dst;
    const auto keep = [&](unsigned kind) { kept.push_back(in); o.in = &kept.back(); k = kind; };
    switch (in.fmt) {
    case Format::Ctrl:
        o.imm = code == 0x09 || code == 0x0b ? in.addr + in.length : 0;
        switch (code) {
        case 0x08: k = K_B; break; case 0x09: k = K_CALL; break; case 0x0a: k = K_RET; break; case 0x0b: k = K_BAL; break; case 0x10: k = K_BNO; break;
        default: if (code >= 0x11 && code <= 0x17) k = K_BCC, o.imm = code & 7;
        }
        break;
    case Format::Cobr:
        o.b = in.src2; // (always a register)
        if (code >= 0x20 && code <= 0x27) k = K_TEST, o.a = in.src1, o.imm = code & 7;
        else if (code == 0x30) k = K_BBC; else if (code == 0x37) k = K_BBS;
        else if (code >= 0x31 && code <= 0x36) k = K_CBO1 + (code & 7) - 1;
        else if (code >= 0x39 && code <= 0x3e) k = K_CBI1 + (code & 7) - 1;
        break;
    case Format::Mem: {
        o.a = in.src1; o.b = 32; o.d = 32; o.n = 0; o.imm = 0; // (32: the literal 0)
        bool index = false;
        switch (in.ea) {
        case EaMode::Offset: o.imm = in.offset; break;
        case EaMode::AbaseOffset: o.b = in.src2; o.imm = in.offset; break;
        case EaMode::Abase: o.b = in.src2; break;
        case EaMode::IpDisp: o.imm = in.addr + 8 + in.disp; break;
        case EaMode::AbaseIndex: o.b = in.src2; index = true; break;
        case EaMode::Disp: o.imm = in.disp; break;
        case EaMode::AbaseDisp: o.b = in.src2; o.imm = in.disp; break;
        case EaMode::IndexDisp: o.imm = in.disp; index = true; break;
        case EaMode::AbaseIndexDisp: o.b = in.src2; o.imm = in.disp; index = true; break;
        default: unsupported(in);
        }
        if (index) o.d = in.index, o.n = in.scale;
        unsigned base = K_COUNT, bytes = 4;
        switch (code) {
        case 0x80: base = K_LDOB_P; bytes = 1; break; case 0x82: case 0xc2: base = K_STOB_P; bytes = 1; break;
        case 0x88: base = K_LDOS_P; bytes = 2; break; case 0x8a: case 0xca: base = K_STOS_P; bytes = 2; break;
        case 0xc0: base = K_LDIB_P; bytes = 1; break; case 0xc8: base = K_LDIS_P; bytes = 2; break;
        case 0x90: base = K_LD_P; break; case 0x92: base = K_ST_P; break;
        case 0x98: base = K_LDL_P; bytes = 8; o.a &= 0x1e; break; case 0x9a: base = K_STL_P; bytes = 8; o.a &= 0x1e; break;
        case 0xa0: base = K_LDT_P; bytes = 12; o.a &= 0x1c; break; case 0xa2: base = K_STT_P; bytes = 12; o.a &= 0x1c; break;
        case 0xb0: base = K_LDQ_P; bytes = 16; o.a &= 0x1c; break; case 0xb2: base = K_STQ_P; bytes = 16; o.a &= 0x1c; break;
        case 0x8c: k = index ? K_LDA_X : o.b == 32 ? K_MOVI : K_LDA_B; break;
        // (their shift is in d's place: n is the block's length)
        case 0x84: case 0x85: case 0x86:
            if (code == 0x84 && !index) { k = K_BX_B; break; }
            k = code == 0x84 ? K_BX_X : code == 0x85 ? K_BALX : K_CALLX; keep(k); break;
        default: break;
        }
        if (base != K_COUNT) {
            uint8_t *p = o.b == 32 && !index ? plain(o.imm, bytes) : nullptr;
            if (p) o.p = p, k = base; else k = base + (index ? 2 : 1);
        }
        break;
    }
    case Format::Reg:
        switch (code) {
        case 0x580: k = K_NOTBIT; break; case 0x581: k = K_AND; break; case 0x582: k = K_ANDNOT; break; case 0x583: k = K_SETBIT; break;
        case 0x584: k = K_NOTAND; break; case 0x586: k = K_XOR; break; case 0x587: k = K_OR; break; case 0x588: k = K_NOR; break;
        case 0x589: k = K_XNOR; break; case 0x58a: k = K_NOT; break; case 0x58b: k = K_ORNOT; break; case 0x58c: k = K_CLRBIT; break;
        case 0x58d: k = K_NOTOR; break; case 0x58e: k = K_NAND; break; case 0x58f: k = K_ALTERBIT; break;
        case 0x590: case 0x591: k = K_ADD; break; case 0x592: case 0x593: k = K_SUB; break; case 0x598: k = K_SHR; break;
        case 0x59a: k = K_SHRDI; break; case 0x59b: k = K_SHRI; break; case 0x59c: case 0x59e: k = K_SHL; break; case 0x59d: k = K_ROT; break;
        case 0x5a0: k = K_CMPO; break; case 0x5a1: k = K_CMPI; break; case 0x5ae: k = K_CHKBIT; break; case 0x5cc: k = K_MOV; break;
        case 0x5dc: case 0x5ec: case 0x5fc: // (a literal: every word the same, not a row of registers)
            if (in.m1) keep(K_REST); else k = code == 0x5dc ? K_MOVL : code == 0x5ec ? K_MOVT : K_MOVQ;
            o.d = in.dst & (code == 0x5dc ? 0x1e : 0x1c); break;
        case 0x701: case 0x741: k = K_MUL; break; case 0x708: k = K_REMO; break; case 0x70b: k = K_DIVO; break;
        case 0x748: k = K_REMI; break; case 0x74b: k = K_DIVI; break;
        case 0x600: case 0x602: keep(K_SYS); break; case 0x655: keep(K_MODPC); break;
        case 0x5a2: case 0x5a3: case 0x5a4: case 0x5a5: case 0x5a6: case 0x5a7: case 0x5ac: case 0x5b0: case 0x5b2: case 0x640: case 0x641:
        case 0x644: case 0x645: case 0x66d: case 0x670: case 0x671: case 0x749: keep(K_REST); break;
        default: {
            const bool r1 = !in.m1, r2 = !in.m2, r3 = !in.m3;
            const auto f = [](unsigned n) { return uint8_t(n < 4 ? n : n == 0x16 ? 5 : 4); }; // m_fp's: fp0-fp3, 0.0, 1.0
            if (code == 0x6c9 && r1 && r3) k = K_MOVR;
            else if (code == 0x6d9 && r1 && r3) k = K_MOVRL, o.a = in.src1 & 0x1e, o.d = in.dst & 0x1e;
            else if (code == 0x6c9 && r1 && in.dst < 4) k = K_RTOF;
            else if (code == 0x6d9 && r1 && in.dst < 4) k = K_LTOF, o.a = in.src1 & 0x1e;
            else if (code == 0x6c9 && r3) k = K_FTOR, o.a = f(in.src1);
            else if (code == 0x6d9 && r3) k = K_FTOL, o.a = f(in.src1), o.d = in.dst & 0x1e;
            else if ((code == 0x79f || code == 0x79d || code == 0x79c || code == 0x79b) && !r1 && !r2 && r3)
                k = code == 0x79f ? K_ADDL : code == 0x79d ? K_SUBL : code == 0x79c ? K_MULL : K_DIVL, o.a = f(in.src1), o.b = f(in.src2), o.d = in.dst & 0x1e;
            else if (code == 0x695 && !r1 && !r2) k = K_CMPL, o.a = f(in.src1), o.b = f(in.src2);
            else if (code == 0x78f && r1 && r2 && r3) k = K_ADDR; else if (code == 0x78d && r1 && r2 && r3) k = K_SUBR;
            else if (code == 0x78c && r1 && r2 && r3) k = K_MULR; else if (code == 0x78b && r1 && r2 && r3) k = K_DIVR;
            else if (code == 0x685 && r1 && r2) k = K_CMPR;
            else if (code == 0x674 && r3) k = K_CVTIR;
            else if (code == 0x6c2 && r1 && r3) k = K_CVTZRI;
            else if (supported_real(code)) {
                const bool to = code != 0x685 && code != 0x695;
                if ((to && in.m3 && in.dst >= 4) || (code >= 0x6c0 && code <= 0x6c3 && in.m3)) unsupported(in);
                keep(K_FP);
            }
        }
        }
        break;
    default: break;
    }
    if (k == K_COUNT) unsupported(in);
    o.h = g_h[k];
}

void Program::build(const std::vector<uint32_t> &from) {
    const auto rd = [this](uint32_t a) { return read(a); };
    i960::ReachResult r = i960::reach(from, rd);
    std::vector<const Insn *> insns; std::set<uint32_t> leaders(from.begin(), from.end());
    for (const auto &[a, in] : r.insns) {
        bool falls; if (leaves(in, falls)) leaders.insert(a + in.length);
        if (in.has_target) leaders.insert(in.fmt == Format::Ctrl && in.word >> 24 < 0x11 ? in.target : in.target & ~3u);
        uintptr_t *s = slot(a); if (s && !*s) insns.push_back(&in);
    }
    const size_t n = insns.size(); std::vector<char> lead(n + 1, 1);
    for (size_t i = 1; i < n; ++i) // (m2recomp's blocks, its parts of 1,500 instructions too: the same places to look at events)
        lead[i] = i % 1500 == 0 || leaders.count(insns[i]->addr) || insns[i - 1]->addr + insns[i - 1]->length != insns[i]->addr;
    ops.emplace_back(); pcs.emplace_back(); std::vector<Op> &v = ops.back(); std::vector<uint32_t> &pc = pcs.back();
    // Sized first: the slots point into it.
    size_t total = 0; unsigned pos = 0;
    for (size_t i = 0; i < n; ++i) { bool falls; const bool ends = leaves(*insns[i], falls); pos = lead[i] ? 0 : pos + 1; total += 1 + (ends && pos > 200) + (lead[i + 1] && !ends) + (falls && (i + 1 == n || insns[i + 1]->addr != insns[i]->addr + insns[i]->length)); }
    v.resize(total); pc.resize(total); size_t at = 0; std::vector<std::pair<Op *, uint32_t>> targets;
    pos = 0;
    for (size_t i = 0; i < n; ++i) {
        const Insn &in = *insns[i]; const uint32_t next = in.addr + in.length; bool falls; const bool ends = leaves(in, falls);
        pos = lead[i] ? 0 : pos + 1;
        const bool big = ends && pos > 200; // (n is a byte: a long block's length goes before its last instruction)
        if (big) { Op &e = v[at]; pc[at] = in.addr; std::memset(&e, 0, sizeof e); e.h = g_h[K_LONG]; e.imm = pos + 1; *slot(in.addr) = reinterpret_cast<uintptr_t>(&e) | 1u; ++at; }
        Op &o = v[at]; pc[at++] = in.addr; std::memset(&o, 0, sizeof o); translate(in, o, kept);
        if (!big) *slot(in.addr) = reinterpret_cast<uintptr_t>(&o) | (pos ? 1u : 0u);
        if (ends) o.n = uint8_t(big ? 0 : pos + 1);
        if (in.has_target) targets.emplace_back(&o, in.fmt == Format::Ctrl && in.word >> 24 < 0x11 ? in.target : in.target & ~3u);
        if (lead[i + 1] && !ends) { Op &e = v[at]; pc[at++] = next; std::memset(&e, 0, sizeof e); e.h = g_h[K_END]; e.imm = pos + 1; }
        if (falls && (i + 1 == n || insns[i + 1]->addr != next)) { Op &e = v[at]; pc[at++] = next; std::memset(&e, 0, sizeof e); e.h = g_h[K_AWAY]; e.imm = next; }
    }
    for (auto &[o, a] : targets) {
        uintptr_t *s = slot(a);
        if (s && *s && !(*s & 1)) { o->t = reinterpret_cast<const Op *>(*s); continue; }
        ops.emplace_back(1); pcs.emplace_back(1, a); Op &e = ops.back()[0]; std::memset(&e, 0, sizeof e); // out of reach: looked up when it happens
        e.h = g_h[K_AWAY]; e.imm = a; o->t = &e;
    }
    count += n;
    // A wait for the next frame (the game's idle loop, or one like it): video status read, a count, two operations on the word
    // read, a compare and back. Only an interrupt or an event ends it, and each pass is the same but for the count.
    for (size_t i = 0; i + 5 <= v.size(); ++i) {
        Op *const o = &v[i]; const uint32_t a = pc[i];
        const auto at = [&](unsigned k, unsigned kind) { return o[k].h == g_h[kind]; };
        if (at(0, K_LD_B) && o[0].b == 32 && o[0].imm == 0x98000c && at(1, K_ADD) && o[1].d < 32 && at(2, K_SHR) && at(3, K_AND) && at(4, K_CBI2) && o[4].t == o && o[4].n == 5 && *slot(a) == reinterpret_cast<uintptr_t>(o)
            && ((o[1].a == 33 && o[1].b == o[1].d) || (o[1].b == 33 && o[1].a == o[1].d)) && o[2].a >= 32 && o[2].b == o[0].a && o[2].d == o[0].a && o[3].a >= 32 && o[3].b == o[0].a && o[3].d == o[0].a
            && o[1].d != o[0].a && o[4].a != o[1].d && o[4].b != o[1].d) o[4].h = g_h[K_WAIT];
    }
}

// ---------------------------------------------------------------------------------------- the rarer instructions, from their fields
inline double real_in(const rt::Cpu &c, bool m, unsigned r, bool l) {
    if (!m) return l ? gen::u2d(uint64_t(c.m_r[r & 0x1e]) | uint64_t(c.m_r[(r & 0x1e) + 1]) << 32) : double(gen::u2f(c.m_r[r]));
    return r < 4 ? c.m_fp[r] : r == 0x16 ? 1.0 : 0.0;
}
inline void real_out(rt::Cpu &c, const Insn &in, double v, bool l) {
    if (in.m3) c.m_fp[in.dst & 3] = v;
    else if (l) { const uint64_t w = gen::d2u(v); c.m_r[in.dst & 0x1e] = uint32_t(w); c.m_r[(in.dst & 0x1e) + 1] = uint32_t(w >> 32); }
    else c.m_r[in.dst] = gen::f2u(float(v));
}
bool supported_real(uint16_t c) {
    static const uint16_t known[] = {0x674, 0x675, 0x676, 0x677, 0x680, 0x690, 0x681, 0x682, 0x692, 0x683, 0x685, 0x695, 0x688, 0x698, 0x689, 0x699, 0x68a, 0x69a,
        0x68b, 0x69b, 0x68c, 0x69c, 0x68d, 0x69d, 0x68e, 0x69e, 0x6c0, 0x6c1, 0x6c2, 0x6c3, 0x6c9, 0x6d9, 0x6e1, 0x6e2, 0x6e9, 0x78b, 0x79b, 0x78c, 0x79c, 0x78d, 0x79d, 0x78f, 0x79f};
    return std::find(std::begin(known), std::end(known), c) != std::end(known);
}
void real_op(rt::Cpu &c, const Insn &in) {
    const uint16_t code = in.op->code; const bool l = (code & 0x10) != 0; // (0x69x, 0x6dx, 0x79x: long)
    const auto i1 = [&] { return int32_t(c.m_r[in.src1 + (in.m1 ? 32 : 0)]); };
    const auto r1 = [&](bool w) { return real_in(c, in.m1, in.src1, w); };
    const auto r2 = [&](bool w) { return real_in(c, in.m2, in.src2, w); };
    double v;
    switch (code) {
    case 0x6c9: case 0x6d9: v = r1(l); break;
    case 0x78b: case 0x79b: v = r2(l) / r1(l); break;
    case 0x78c: case 0x79c: v = r2(l) * r1(l); break;
    case 0x78d: case 0x79d: v = r2(l) - r1(l); break;
    case 0x78f: case 0x79f: v = r2(l) + r1(l); break;
    case 0x685: case 0x695: c.m_AC = (c.m_AC & ~7u) | gen::cc_d(r1(l), r2(l)); return;
    case 0x674: real_out(c, in, double(i1()), false); return;
    case 0x675: real_out(c, in, double(i1()), true); return;
    case 0x676: real_out(c, in, r2(true) * std::pow(2.0, double(i1())), true); return;
    case 0x677: real_out(c, in, r2(false) * std::pow(2.0, double(i1())), false); return;
    case 0x680: case 0x690: v = std::atan2(r2(l), r1(l)); break;
    case 0x681: v = r2(false) * std::log2(r1(false) + 1.0); break;
    case 0x682: case 0x692: v = r2(l) * std::log2(r1(l)); break;
    case 0x683: v = std::fmod(r2(false), r1(false)); break;
    case 0x688: case 0x698: v = std::sqrt(r1(l)); break;
    case 0x689: case 0x699: v = std::pow(2.0, r1(l)) - 1.0; break;
    case 0x68a: case 0x69a: v = std::logb(r1(l)); break;
    case 0x68b: case 0x69b: v = gen::round_to_int(r1(l), c.m_AC); break;
    case 0x68c: case 0x69c: v = std::sin(r1(l)); break;
    case 0x68d: case 0x69d: v = std::cos(r1(l)); break;
    case 0x68e: case 0x69e: v = std::tan(r1(l)); break;
    case 0x6c0: case 0x6c1: case 0x6c2: case 0x6c3: {
        double t = r1(false); if (code < 0x6c2) t = gen::round_to_int(t, c.m_AC);
        if (code & 1) { const uint64_t w = uint64_t(int64_t(t)); c.m_r[in.dst] = uint32_t(w); c.m_r[in.dst + 1] = uint32_t(w >> 32); }
        else c.m_r[in.dst] = uint32_t(int32_t(t));
        return;
    }
    case 0x6e1: case 0x6e9: {
        uint32_t w[3];
        if (!in.m1) w[0] = c.m_r[in.src1 & 0x1c], w[1] = c.m_r[(in.src1 & 0x1c) + 1], w[2] = c.m_r[(in.src1 & 0x1c) + 2] & 0xffffu;
        else gen::double_to_ext(real_in(c, true, in.src1, true), w);
        if (!in.m3) c.m_r[in.dst & 0x1c] = w[0], c.m_r[(in.dst & 0x1c) + 1] = w[1], c.m_r[(in.dst & 0x1c) + 2] = w[2];
        else c.m_fp[in.dst & 3] = gen::ext_to_double(w);
        return;
    }
    default: { const double a = r1(true), b = r2(true); real_out(c, in, b >= 0.0 ? std::fabs(a) : -std::fabs(a), true); return; } // 0x6e2
    }
    real_out(c, in, v, l);
}
void rest_op(rt::Cpu &c, const Insn &in) {
    uint32_t *const R = c.m_r, &AC = c.m_AC; const uint32_t t1 = R[in.src1 + (in.m1 ? 32 : 0)], t2 = R[in.src2 + (in.m2 ? 32 : 0)];
    switch (in.op->code) {
    case 0x5dc: case 0x5ec: case 0x5fc: { const int n = in.op->code == 0x5dc ? 2 : in.op->code == 0x5ec ? 3 : 4; for (int i = 0; i < n; ++i) R[(in.dst & (n == 2 ? 0x1e : 0x1c)) + i] = t1; break; }
    case 0x5a2: if (!(AC & 4)) AC = (AC & ~7u) | (t1 <= t2 ? 2u : 1u); break;
    case 0x5a3: if (!(AC & 4)) AC = (AC & ~7u) | (int32_t(t1) <= int32_t(t2) ? 2u : 1u); break;
    case 0x5a4: AC = (AC & ~7u) | gen::cc_u(t1, t2); R[in.dst] = t2 + 1; break;
    case 0x5a5: AC = (AC & ~7u) | gen::cc_s(int32_t(t1), int32_t(t2)); R[in.dst] = t2 + 1; break;
    case 0x5a6: AC = (AC & ~7u) | gen::cc_u(t1, t2); R[in.dst] = t2 - 1; break;
    case 0x5a7: AC = (AC & ~7u) | gen::cc_s(int32_t(t1), int32_t(t2)); R[in.dst] = t2 - 1; break;
    case 0x5ac: { const uint32_t x = t1 ^ t2; AC &= ~7u; if (!(x & 0xff000000u) || !(x & 0xff0000u) || !(x & 0xff00u) || !(x & 0xffu)) AC |= 2; break; }
    case 0x5b0: { const uint64_t s = uint64_t(t2) + t1 + ((AC >> 1) & 1); const uint32_t w = uint32_t(s); R[in.dst] = w; AC &= ~3u; AC |= s >> 32 ? 2u : 0u; AC |= (w ^ t1) & (w ^ t2) & 0x80000000u ? 1u : 0u; break; }
    case 0x5b2: { const uint64_t s = uint64_t(t2) + uint64_t(~t1) + ((AC >> 1) & 1); const uint32_t w = uint32_t(s); R[in.dst] = w; AC &= ~7u; AC |= s & (uint64_t(1) << 32) ? 2u : 0u; AC |= (t2 ^ t1) & (t2 ^ w) & 0x80000000u ? 1u : 0u; break; }
    case 0x640: { AC &= ~7u; uint32_t v = ~0u; if (~t1) v = 31u - uint32_t(std::countl_zero(~t1)), AC |= 2u; R[in.dst] = v; break; }
    case 0x641: { AC &= ~7u; uint32_t v = ~0u; if (t1) v = 31u - uint32_t(std::countl_zero(t1)), AC |= 2u; R[in.dst] = v; break; }
    case 0x644: R[in.dst] = t1; AC &= 0xfff8u; if ((t1 & 0xff) < 0x30 || (t1 & 0xff) > 0x39) AC |= 2u; break;
    case 0x645: { const uint32_t old = AC; AC = (AC & ~t1) | (t2 & t1); R[in.dst] = old; break; }
    case 0x66d: c.flushreg(); break;
    case 0x670: { const uint64_t p = uint64_t(t1) * t2; R[in.dst] = uint32_t(p); R[in.dst + 1] = uint32_t(p >> 32); break; }
    case 0x671: { const uint64_t a = t1, b = in.m2 ? uint64_t(t2) : uint64_t(t2) | uint64_t(R[in.src2 + 1]) << 32; const uint32_t rem = uint32_t(b % a), quo = uint32_t(b / a); R[in.dst] = rem; R[in.dst + 1] = quo; break; }
    default: { const int32_t a = int32_t(t2), b = int32_t(t1); int32_t r = a - (a / b) * b; if ((b ^ a) < 0 && r != 0) r += b; R[in.dst] = uint32_t(r); break; } // 0x749 modi
    }
}
uint32_t ea_of(const rt::Cpu &c, const Op &o) { return c.m_r[o.b] + (o.in->ea == EaMode::AbaseIndex || o.in->ea == EaMode::IndexDisp || o.in->ea == EaMode::AbaseIndexDisp ? c.m_r[o.in->index] << o.in->scale : 0u) + o.imm; }

bool block_events(rt::Lockstep &ls) { // (tools/m2recomp's)
    const uint64_t now = ls.count;
    while (ls.next_count < now && ls.next_count < ls.end_count) {
        const uint64_t at = ls.next_count; ls.count = at; const bool taken = ls.boundary(); ls.count = now;
        if (taken) return true;
        if (ls.next_count == at) break;
    }
    return ls.boundary();
}
// A load or store of more than one word outside plain RAM: the address moves on only where the board says so.
__attribute__((noinline)) void words_in(rt::Cpu &c, rt::M2Board &b, uint32_t a, unsigned r, int n) {
    for (int i = 0; i < n; ++i) { c.m_r[r + unsigned(i)] = c.i960_read_dword_unaligned(a); if (i + 1 < n && b.flags(a) & rt::Cpu::BURST) a += 4; }
}
__attribute__((noinline)) void words_out(rt::Cpu &c, rt::M2Board &b, uint32_t a, unsigned r, int n) {
    for (int i = 0; i < n; ++i) { c.i960_write_dword_unaligned(a, c.m_r[r + unsigned(i)]); if (i + 1 < n && b.flags(a) & rt::Cpu::BURST) a += 4; }
}

template <class T> inline T get(const uint8_t *p) { T v; std::memcpy(&v, __builtin_assume_aligned(p, sizeof(T)), sizeof(T)); return v; }
template <class T> inline void put(uint8_t *p, T v) { std::memcpy(__builtin_assume_aligned(p, sizeof(T)), &v, sizeof(T)); }

#define EA_B (R[o->b] + o->imm)
#define EA_X (R[o->b] + (R[o->d] << o->n) + o->imm)
#define NEXT do { ++o; goto *o->h; } while (0)
#define GO goto *o->h
// The block ends (n instructions); on to o, with a look at the events when one is due.
#define ARRIVE do { if (__builtin_expect(left <= 0, 0)) goto events; GO; } while (0)
// The board needs the instruction count, and may change when the next event is.
#define SLOW(...) do { ls.count = limit - uint64_t(int64_t(left)); __VA_ARGS__; limit = until(ls); left = int32_t(int64_t(limit - ls.count)); } while (0)
inline uint64_t until(const rt::Lockstep &ls) { return std::min(std::min(ls.next_count, ls.end_count), ls.count + (1u << 30)); }

void exec(gen::Env *e) {
    static const void *const labels[] = {
#define X(n) &&L_##n,
        OPS(X)
#undef X
    };
    if (!e) { std::copy(std::begin(labels), std::end(labels), g_h); return; }
    rt::Cpu &c = e->c; rt::Lockstep &ls = e->ls; rt::M2Board &bus = *g.board;
    uint32_t *const R = c.m_r; uint8_t *const work = bus.work_ram(), *const ram = bus.main_ram();
    uint64_t limit = until(ls); int32_t left = int32_t(int64_t(limit - ls.count));
    const Op *o = nullptr;
dispatch:
    if (ls.finished()) return;
away: {
        const uintptr_t at = g.find(c.m_IP);
        if (!at) { ls.count = limit - uint64_t(int64_t(left)); return; }
        o = reinterpret_cast<const Op *>(at & ~uintptr_t(1));
        if (at & 1) { // inside a block: its whole length is added at its end
            uint32_t p = 0; for (uint32_t a = c.m_IP - 4;; a -= 4) { const uintptr_t *s = g.slot(a); if (!s || c.m_IP - a > 12000) break; if (*s) { ++p; if (!(*s & 1)) break; } }
            left += int32_t(p); GO;
        }
        ARRIVE;
    }
events:
    c.m_IP = g.pc_of(o); ls.count = limit - uint64_t(int64_t(left));
    { const bool taken = block_events(ls); limit = until(ls); left = int32_t(int64_t(limit - ls.count)); if (taken) goto dispatch; }
    GO;

L_END: left -= int32_t(o->imm); ++o; ARRIVE;
L_LONG: left -= int32_t(o->imm); NEXT;
L_AWAY: c.m_IP = o->imm; goto away;
#define TWO(name, expr) L_##name: { const uint32_t t1 = R[o->a], t2 = R[o->b]; R[o->d] = (expr); NEXT; }
    TWO(NOTBIT, t2 ^ (1u << (t1 & 31))) TWO(AND, t2 & t1) TWO(ANDNOT, t2 & ~t1) TWO(SETBIT, t2 | (1u << (t1 & 31))) TWO(NOTAND, ~t2 & t1)
    TWO(XOR, t2 ^ t1) TWO(OR, t2 | t1) TWO(NOR, ~t2 & ~t1) TWO(XNOR, ~(t2 ^ t1)) TWO(ORNOT, t2 | ~t1) TWO(CLRBIT, t2 & ~(1u << (t1 & 31)))
    TWO(NOTOR, ~t2 | t1) TWO(NAND, ~t2 | ~t1) TWO(ALTERBIT, c.m_AC & 2 ? t2 | (1u << (t1 & 31)) : t2 & ~(1u << (t1 & 31)))
    TWO(ADD, t2 + t1) TWO(SUB, t2 - t1) TWO(SHR, t1 >= 32 ? 0u : t2 >> t1) TWO(SHL, t1 >= 32 ? 0u : t2 << t1) TWO(ROT, std::rotl(t2, int(t1 & 31)))
    TWO(SHRI, uint32_t(int32_t(t2) >> (t1 >= 32 ? 31 : t1))) TWO(MUL, t2 * t1) TWO(REMO, t2 % t1) TWO(DIVO, t1 == 0 ? 0u : t2 / t1)
    TWO(REMI, uint32_t(int32_t(t2) % int32_t(t1))) TWO(DIVI, uint32_t(int32_t(t2) / int32_t(t1)))
    TWO(SHRDI, t1 >= 32 ? 0u : (int32_t(t2) < 0 ? ((t2 & ((1u << t1) - 1)) ? uint32_t((int32_t(t2) >> t1) + 1) : uint32_t(int32_t(t2) >> t1)) : t2 >> t1))
#undef TWO
L_NOT: R[o->d] = ~R[o->a]; NEXT;
L_CMPO: c.m_AC = (c.m_AC & ~7u) | gen::cc_u(R[o->a], R[o->b]); NEXT;
L_CMPI: c.m_AC = (c.m_AC & ~7u) | gen::cc_s(int32_t(R[o->a]), int32_t(R[o->b])); NEXT;
L_CHKBIT: c.m_AC = (c.m_AC & ~7u) | (R[o->b] >> (R[o->a] & 31) & 1) << 1; NEXT;
L_MOV: R[o->d] = R[o->a]; NEXT;
L_MOVI: R[o->a] = o->imm; NEXT;
L_LDA_B: R[o->a] = EA_B; NEXT;
L_LDA_X: R[o->a] = EA_X; NEXT;
L_MOVL: { const uint32_t a = R[o->a], b = R[o->a + 1]; R[o->d] = a, R[o->d + 1] = b; NEXT; }
L_MOVT: { const uint32_t a = R[o->a], b = R[o->a + 1], d = R[o->a + 2]; R[o->d] = a, R[o->d + 1] = b, R[o->d + 2] = d; NEXT; }
L_MOVQ: { const uint32_t a = R[o->a], b = R[o->a + 1], d = R[o->a + 2], f = R[o->a + 3]; R[o->d] = a, R[o->d + 1] = b, R[o->d + 2] = d, R[o->d + 3] = f; NEXT; }
L_TEST: R[o->a] = o->imm ? (c.m_AC & o->imm ? 1u : 0u) : (c.m_AC & 7 ? 0u : 1u); NEXT;

L_B: left -= o->n; o = o->t; ARRIVE;
L_BNO: left -= o->n; o = c.m_AC & 7 ? o + 1 : o->t; ARRIVE;
L_BCC: left -= o->n; o = c.m_AC & o->imm ? o->t : o + 1; ARRIVE;
L_BAL: R[30] = o->imm; left -= o->n; o = o->t; ARRIVE;
L_CALL: c.m_IP = o->imm; c.do_call(0, 0, 0); left -= o->n; o = o->t; ARRIVE; // (m_IP: stored again where it is read)
L_RET: if (__builtin_expect(R[0] & 7, 0)) SLOW(c.do_ret()); else c.do_ret_0(); left -= o->n; goto away;
L_BX_B: c.m_IP = EA_B; left -= o->n; goto away;
L_BX_X: c.m_IP = ea_of(c, *o); left -= o->n; goto away;
L_BALX: { const uint32_t t = ea_of(c, *o); R[o->a] = o->in->addr + o->in->length; c.m_IP = t; left -= o->n; goto away; }
L_CALLX: { const uint32_t t = ea_of(c, *o); c.m_IP = o->in->addr + o->in->length; c.do_call(t, 0, R[1]); left -= o->n; goto away; }
#define BIT(name, want) L_##name: { const bool y = ((R[o->b] >> (R[o->a] & 31)) & 1) == want; c.m_AC = (c.m_AC & ~7u) | (y ? 2u : 0u); left -= o->n; o = y ? o->t : o + 1; ARRIVE; }
    BIT(BBC, 0) BIT(BBS, 1)
#define CB1(name, m, cc) L_##name##m: { const uint32_t f = cc; c.m_AC = (c.m_AC & ~7u) | f; left -= o->n; o = f & m ? o->t : o + 1; ARRIVE; }
#define CB(name, cc) CB1(name, 1, cc) CB1(name, 2, cc) CB1(name, 3, cc) CB1(name, 4, cc) CB1(name, 5, cc) CB1(name, 6, cc) CB1(name, 7, cc)
    CB(CBO, gen::cc_u(R[o->a], R[o->b])) CB(CBI, gen::cc_s(int32_t(R[o->a]), int32_t(R[o->b])))

L_WAIT: { // the last instruction of the loop at Program::wait: the passes up to the next event at once
        const uint32_t f = gen::cc_s(int32_t(R[o->a]), int32_t(R[o->b])); c.m_AC = (c.m_AC & ~7u) | f; left -= o->n;
        if (!(f & 2)) { ++o; ARRIVE; }
        o = o->t; if (left > 0) { const uint32_t passes = (uint32_t(left) + 4) / 5; R[o[1].d] += passes; left -= int32_t(5 * passes); }
        goto events;
    }

// Loads and stores: at a fixed place in plain RAM; base + offset; base + scaled index + offset.
#define LOAD1(name, V, T, conv, fast, slow) L_##name##_##V: { const uint32_t a = EA_##V; uint32_t v; \
        if (__builtin_expect(a - 0x500000u < 0x100000u && !(a & (sizeof(T) - 1)), 1)) v = uint32_t(conv(get<T>(work + (a - 0x500000u)))); \
        else if (a - 0x200000u < 0x40000u && !(a & (sizeof(T) - 1))) v = uint32_t(conv(get<T>(ram + (a - 0x200000u)))); \
        else SLOW(v = uint32_t(conv(slow))); R[o->a] = v; NEXT; }
#define LOAD(name, T, conv, slow) L_##name##_P: R[o->a] = uint32_t(conv(get<T>(o->p))); NEXT; LOAD1(name, B, T, conv, , slow) LOAD1(name, X, T, conv, , slow)
#define S8(v) int32_t(int8_t(v))
#define S16(v) int32_t(int16_t(v))
    LOAD(LD, uint32_t, , c.i960_read_dword_unaligned(a)) LOAD(LDOS, uint16_t, , c.i960_read_word_unaligned(a)) LOAD(LDOB, uint8_t, , bus.M2Board::read_byte(a))
    LOAD(LDIS, uint16_t, S16, c.i960_read_word_unaligned(a)) LOAD(LDIB, uint8_t, S8, bus.M2Board::read_byte(a))
#define STORE1(name, V, T, slow) L_##name##_##V: { const uint32_t a = EA_##V, v = R[o->a]; \
        if (__builtin_expect(a - 0x500000u < 0x100000u && !(a & (sizeof(T) - 1)), 1)) put<T>(work + (a - 0x500000u), T(v)); \
        else if (a - 0x200000u < 0x40000u && !(a & (sizeof(T) - 1))) put<T>(ram + (a - 0x200000u), T(v)); \
        else SLOW(slow); NEXT; }
#define STORE(name, T, slow) L_##name##_P: put<T>(o->p, T(R[o->a])); NEXT; STORE1(name, B, T, slow) STORE1(name, X, T, slow)
    STORE(ST, uint32_t, c.i960_write_dword_unaligned(a, v)) STORE(STOS, uint16_t, c.i960_write_word_unaligned(a, uint16_t(v))) STORE(STOB, uint8_t, bus.M2Board::write_byte(a, uint8_t(v)))
#define PLAIN(a, k) (!((a) & 3) && (a) - 0x500000u <= 0x100000u - 4u * (k) ? work + ((a) - 0x500000u) : !((a) & 3) && (a) - 0x200000u <= 0x40000u - 4u * (k) ? ram + ((a) - 0x200000u) : nullptr)
#define ROWIN(p, k) { uint32_t *const r = R + o->a; for (int i = 0; i < k; ++i) r[i] = get<uint32_t>((p) + 4 * i); }
#define ROWOUT(p, k) { const uint32_t *const r = R + o->a; for (int i = 0; i < k; ++i) put<uint32_t>((p) + 4 * i, r[i]); }
#define ROW(name, V, k, fast, slow) L_##name##_##V: { const uint32_t a = EA_##V; if (uint8_t *const p = PLAIN(a, k)) fast(p, k) else SLOW(slow(c, bus, a, o->a, k)); NEXT; }
#define ROWS(name, k, fast, slow) L_##name##_P: fast(o->p, k) NEXT; ROW(name, B, k, fast, slow) ROW(name, X, k, fast, slow)
    // (a base register among those loaded: the address is taken first, as in MAME)
    ROWS(LDL, 2, ROWIN, words_in) ROWS(LDT, 3, ROWIN, words_in) ROWS(LDQ, 4, ROWIN, words_in)
    ROWS(STL, 2, ROWOUT, words_out) ROWS(STT, 3, ROWOUT, words_out) ROWS(STQ, 4, ROWOUT, words_out)

L_MOVR: { uint32_t v = R[o->a]; if (__builtin_expect((v & 0x7f800000u) == 0x7f800000u && (v & 0x7fffffu), 0)) v |= 0x400000u; R[o->d] = v; NEXT; } // (through a double: a NaN comes out quiet)
L_MOVRL: { const uint32_t a = R[o->a], b = R[o->a + 1]; R[o->d] = a, R[o->d + 1] = b; NEXT; }
// Singles: MAME's double sum, product or quotient rounded to single is the single one (53 bits hold more than twice 24 + 2).
L_ADDR: R[o->d] = gen::f2u(gen::u2f(R[o->b]) + gen::u2f(R[o->a])); NEXT;
L_SUBR: R[o->d] = gen::f2u(gen::u2f(R[o->b]) - gen::u2f(R[o->a])); NEXT;
L_MULR: R[o->d] = gen::f2u(gen::u2f(R[o->b]) * gen::u2f(R[o->a])); NEXT;
L_DIVR: R[o->d] = gen::f2u(gen::u2f(R[o->b]) / gen::u2f(R[o->a])); NEXT;
L_CMPR: { const float a = gen::u2f(R[o->a]), b = gen::u2f(R[o->b]); c.m_AC = (c.m_AC & ~7u) | (a < b ? 4u : a == b ? 2u : a > b ? 1u : 0u); NEXT; }
L_CVTIR: R[o->d] = gen::f2u(float(int32_t(R[o->a]))); NEXT;
L_CVTZRI: R[o->d] = uint32_t(int32_t(gen::u2f(R[o->a]))); NEXT;
L_RTOF: c.m_fp[o->d] = double(gen::u2f(R[o->a])); NEXT;
L_FTOR: R[o->d] = gen::f2u(float(c.m_fp[o->a])); NEXT;
L_LTOF: std::memcpy(&c.m_fp[o->d], R + o->a, 8); NEXT;
L_FTOL: std::memcpy(R + o->d, &c.m_fp[o->a], 8); NEXT;
#define LONG(name, op) L_##name: { const double v = c.m_fp[o->b] op c.m_fp[o->a]; std::memcpy(R + o->d, &v, 8); NEXT; }
    LONG(ADDL, +) LONG(SUBL, -) LONG(MULL, *) LONG(DIVL, /)
L_CMPL: c.m_AC = (c.m_AC & ~7u) | gen::cc_d(c.m_fp[o->a], c.m_fp[o->b]); NEXT;
L_FP: real_op(c, *o->in); NEXT;
L_REST: rest_op(c, *o->in); NEXT;
L_SYS: { // synmov, synmovq
        const Insn &in = *o->in; const uint32_t t1 = R[o->a], t2 = R[o->b], next = in.addr + in.length;
        if (in.op->code == 0x600) { SLOW(if (t1 == 0xff000004u) c.m_ICR = bus.read_dword(t2); else bus.write_dword(t1, bus.read_dword(t2))); c.m_AC = (c.m_AC & ~7u) | 2u; NEXT; }
        c.m_IP = next;
        SLOW(if (t1 == 0xff000010u) c.send_iac(t2); else for (uint32_t k = 0; k < 16; k += 4) bus.write_dword(t1 + k, bus.read_dword(t2 + k)));
        c.m_AC = (c.m_AC & ~7u) | 2u; left -= o->n;
        if (c.m_IP != next) goto away; // (an IAC can start the program again)
        ++o; ARRIVE;
    }
L_MODPC: {
        const Insn &in = *o->in; const uint32_t t1 = c.m_PC, t2 = R[o->b], next = in.addr + in.length;
        c.m_PC = (c.m_PC & ~t2) | (R[in.dst] & t2); R[in.dst] = t1; c.m_IP = next;
        if ((t1 >> 16 & 0x1f) > (c.m_PC >> 16 & 0x1f)) SLOW(c.check_pending_irqs());
        left -= o->n; if (c.m_IP != next) goto dispatch;
        ++o; ARRIVE;
    }
}
} // namespace

namespace gen {
bool has_code(uint32_t a) { return g.find(a) != 0; }
void run(Env &e) { exec(&e); }
uint64_t native_instructions() { return g.count; }
extern const int inline_board = -1;
} // namespace gen

namespace romcode {
size_t prepare_i960(rt::M2Board &board) {
    exec(nullptr);
    g = {}; g.board = &board; g.low.assign(Program::kLow >> 2, 0); g.copy.assign(kCopySize >> 2, 0);
    const auto rd = [](uint32_t a) { return g.read(a); };
    std::vector<uint32_t> from = i960::boot_seeds(rd).all();
    // Most code is reached through tables of addresses. So that little is decoded during a race: every address in the ROM
    // that follows the end of some code or a table (small numbers, addresses) and from which valid code runs up to an unconditional jump or return.
    std::set<uint32_t> looked;
    for (uint32_t at = 0; at < kRomEnd; at += 4) {
        const uint32_t a = *g.read(at); if (a - kCopy >= kCopySize || a == kCopy || a & 3 || !looked.insert(a).second) continue;
        const uint32_t before = *g.read(a - 4); if (const uint32_t op = before >> 24; before >= 0x10000 && before - kCopy >= kCopySize && op != 0x08 && op != 0x0a && op != 0x84 && op != 0x85) continue;
        for (uint32_t pc = a, n = 0; n < 4000; ++n) {
            const auto w = g.read(pc); if (!w || !*w) break;
            const Insn in = i960::decode(pc, *w, g.read(pc + 4).value_or(0)); if (!in.executable() || (in.has_target && (in.target & ~3u) - kCopy >= kCopySize)) break;
            const i960::Flow f = in.flow(); if (f == i960::Flow::Branch || f == i960::Flow::Ret || f == i960::Flow::BranchInd) { from.push_back(a); break; }
            pc += in.length;
        }
    }
    g.build(from);
    return g.count;
}
} // namespace romcode
