// The geometry coprocessor's program (Fujitsu MB86234), run as the main program uploads it: in place of the code that
// tools/m2tgprecomp makes, with its results. The semantics are src/runtime/tgp/tgp.h's, which are MAME's
// (BSD-3-Clause, Olivier Galibert; see there).
//
// Each instruction becomes one to three small operations. An instruction computes in its ALU from the registers as they were and
// moves a word at the same time: here the ALU runs first, unless the move reads the register it changes (then: read, ALU, write),
// and a move into a register that the ALU sets is dropped, as the ALU's result lands last. An empty input FIFO is looked for
// before anything else, since the instruction runs again from the start when a word has come.
#include "runtime/tgp/tgp.h"
#include <cstring>
#include <memory>

namespace {
using rt::Tgp;
struct U {
    const void *h;
    union { uint32_t imm; uint32_t *p; const U *t; };
    int16_t disp, post; // an address: added to it; added to the index register afterwards
};
#define MODES(X, n) X(n##D) X(n##B) X(n##I) X(n##P) X(n##Q) X(n##R) X(n##S)
#define UOPS(X) \
    X(BAD) X(NEED) X(REPEAT) X(REPN) X(REPR) X(CLR) X(LIPL) X(MODE) X(LDI) X(LDIR) \
    X(A01) X(A02) X(A03) X(A04) X(A05) X(A06) X(A07) X(A08) X(A09) X(A0A) X(A0B) X(A0C) X(A0D) X(A0E) X(A0F) X(A10) X(A11) X(A13) X(A14) \
    X(A16) X(A17) X(A18) X(A19) X(A1A) X(A1B) \
    MODES(X, RD0) MODES(X, RD1) MODES(X, RI0) MODES(X, RI1) MODES(X, RP0) MODES(X, LB1) MODES(X, LBI) MODES(X, WD1) MODES(X, WI1) \
    MODES(X, LW1) MODES(X, SW1) X(RW) X(RR) X(RF) X(WW) X(WR) X(WF) X(FW) X(WFW) X(MVW) X(R16) X(R8) X(W16) X(W8) X(LDI16) X(REXP) X(RMANT) X(BANK) \
    X(LABDD) X(LABDQ) X(COPYQQ) X(COPYDD) X(LOOP) \
    X(J) X(CALL) X(JV) X(CALLV) X(RET) \
    X(BZ) X(BNZ) X(BP) X(BM) X(BLE) X(BGT) X(BG) X(BNG) X(BC0) X(BNC0) X(BC1) X(BNC1)
enum Kind : unsigned {
#define X(n) K_##n,
    UOPS(X)
#undef X
    K_COUNT
};
const void *g_h[K_COUNT];
std::vector<U> g_ops; std::vector<uint32_t> g_at; // the operations; each word's first
Tgp *g_for = nullptr;

uint32_t get_any(Tgp &t, uint32_t r) {
    switch (r & 0x3f) {
    case 0x00: return t.b0; case 0x01: return t.b1; case 0x02: return t.x0; case 0x03: return t.x1; case 0x0c: return t.c0; case 0x0d: return t.c1;
    case 0x10: return t.a; case 0x11: return Tgp::get_exp(t.a); case 0x12: return Tgp::get_mant(t.a);
    case 0x13: return t.b; case 0x14: return Tgp::get_exp(t.b); case 0x15: return Tgp::get_mant(t.b);
    case 0x19: return t.d; case 0x1a: return Tgp::get_exp(t.d); case 0x1b: return Tgp::get_mant(t.d);
    case 0x1c: return t.p; case 0x1d: return Tgp::get_exp(t.p); case 0x1e: return Tgp::get_mant(t.p); case 0x1f: return t.sft; case 0x34: return t.rpc;
    default: return 0;
    }
}
void set_any(Tgp &t, uint32_t r, uint32_t v) {
    r &= 0x3f;
    if (r >= 0x20 && r < 0x30) return t.rf_w(r & 0x1f, v);
    switch (r) {
    case 0x00: t.b0 = uint16_t(v); break; case 0x01: t.b1 = uint16_t(v); break; case 0x02: t.x0 = uint16_t(v); break; case 0x03: t.x1 = uint16_t(v); break;
    case 0x05: t.i0 = uint16_t(v); break; case 0x06: t.i1 = uint16_t(v); break; case 0x08: t.sp = uint16_t(v); break;
    case 0x0a: t.vsm = v & 7; t.vsmr = uint16_t((8 << t.vsm) - 1); break;
    case 0x0c: t.c0 = uint8_t(v); break; case 0x0d: t.c1 = uint8_t(v); break;
    case 0x10: t.a = v; break; case 0x11: t.a = Tgp::set_exp(t.a, v); break; case 0x12: t.a = Tgp::set_mant(t.a, v); break;
    case 0x13: t.b = v; break; case 0x14: t.b = Tgp::set_exp(t.b, v); break; case 0x15: t.b = Tgp::set_mant(t.b, v); break;
    case 0x19: t.d = v; break; case 0x1a: t.d = Tgp::set_exp(t.d, v); break; case 0x1b: t.d = Tgp::set_mant(t.d, v); break;
    case 0x1c: t.p = v; break; case 0x1d: t.p = Tgp::set_exp(t.p, v); break; case 0x1e: t.p = Tgp::set_mant(t.p, v); break;
    case 0x1f: t.sft = uint8_t(v); break; case 0x34: t.rpc = uint8_t(v); break; case 0x3c: t.mask = uint16_t(v); break;
    default: break;
    }
}

struct Builder {
    Tgp &t; uint32_t n; std::vector<std::pair<uint32_t, uint32_t>> jumps; // (operation, word)
    U &put(unsigned k) { g_ops.emplace_back(); U &u = g_ops.back(); std::memset(&u, 0, sizeof u); u.h = g_h[k]; return u; }
    void jump(unsigned k, uint32_t to) { put(k); jumps.emplace_back(uint32_t(g_ops.size() - 1), to); }
    uint32_t *word(uint32_t r) { r &= 0x3f; return r == 0x10 ? &t.a : r == 0x13 ? &t.b : r == 0x19 ? &t.d : r == 0x1c ? &t.p : nullptr; }
    uint16_t *half(uint32_t r) { switch (r & 0x3f) { case 0: return &t.b0; case 1: return &t.b1; case 2: return &t.x0; case 3: return &t.x1; case 5: return &t.i0; case 6: return &t.i1; default: return nullptr; } }
    uint8_t *byte(uint32_t r) { switch (r & 0x3f) { case 0x0c: return &t.c0; case 0x0d: return &t.c1; case 0x1f: return &t.sft; default: return nullptr; } }
    void read_reg(uint32_t r) { if (word(r)) put(K_RW).p = word(r); else if (r < 4) put(K_R16).p = reinterpret_cast<uint32_t *>(half(r)); else if (r == 0x11 || r == 0x14 || r == 0x1a || r == 0x1d) put(K_REXP).p = word(r - 1); else if (r == 0x12 || r == 0x15 || r == 0x1b || r == 0x1e) put(K_RMANT).p = word(r - 2);
        else if (byte(r)) put(K_R8).p = reinterpret_cast<uint32_t *>(byte(r)); else put(K_RR).imm = r; }
    void write_reg(uint32_t r) {
        if (word(r)) { if (!g_ops.empty() && size_t(g_at[now]) < g_ops.size() && g_ops.back().h == g_h[K_RW]) { U &u = g_ops.back(); u.disp = int16_t(reinterpret_cast<char *>(u.p) - reinterpret_cast<char *>(&t)); u.h = g_h[K_MVW]; u.p = word(r); } else put(K_WW).p = word(r); }
        else if (half(r)) put(K_W16).p = reinterpret_cast<uint32_t *>(half(r)); else if (byte(r)) put(K_W8).p = reinterpret_cast<uint32_t *>(byte(r)); else put(K_WR).imm = r;
    }
    void load(uint32_t r, uint32_t v) { if (r == 0x23) put(K_BANK).imm = v; else if (word(r)) { U &u = put(K_LDI); u.imm = v; u.disp = int16_t(reinterpret_cast<char *>(word(r)) - reinterpret_cast<char *>(&t)); } else if (half(r)) { U &u = put(K_LDI16); u.p = reinterpret_cast<uint32_t *>(half(r)); u.disp = int16_t(v); } else { U &u = put(K_LDIR); u.imm = v; u.disp = int16_t(r); } }
    uint32_t now = 0; // the word being decoded
    static bool fifo(uint32_t r) { return (r & 0x3f) == 0x21; }
    void mem(unsigned base, uint32_t r, uint32_t bank) { // base: the first of a row of seven (MODES)
        unsigned m; int16_t disp = int16_t(bank), post = 0;
        if ((r & 0x180) == 0) m = 0, disp = int16_t(disp + (r & 0x7f));
        else if ((r & 0x180) == 0x080) m = 1, disp = int16_t(disp + (r & 0x7f));
        else if ((r & 0x180) == 0x100) m = 2, disp = int16_t(disp + (r & 0x7f));
        else m = 3 + ((r >> 5) & 3), post = int16_t(int32_t(r << 27) >> 27);
        U &u = put(base + m); u.disp = disp, u.post = post;
    }
    void alu(uint32_t a) {
        static const uint8_t k[0x1c] = {0, K_A01, K_A02, K_A03, K_A04, K_A05, K_A06, K_A07, K_A08, K_A09, K_A0A, K_A0B, K_A0C, K_A0D, K_A0E, K_A0F, K_A10, K_A11, 0, K_A13, K_A14, 0, K_A16, K_A17, K_A18, K_A19, K_A1A, K_A1B};
        if (a) put(k[a]);
    }
    static bool sets_d(uint32_t a) { return a && a != 0x05 && a != 0x08; }
    static bool sets_p(uint32_t a) { return a == 0x08 || a == 0x09 || a == 0x0a || a == 0x0d; }
    static bool whole(uint32_t a) { return a <= 4 || a == 0x0e || a == 0x0f || a >= 0x16; } // integer: lands before the move
    bool one(uint32_t pc, uint32_t o);
    void build();
};

// false: not an instruction MAME implements
bool Builder::one(uint32_t pc, uint32_t o) {
    const uint32_t type = o >> 26;
    if (type == 0x00 || type == 0x07) {
        const uint32_t r1 = o & 0x1ff, r2 = (o >> 9) & 0x1ff, a = (o >> 21) & 0x1f, op = (o >> 18) & 7;
        if (!Tgp::alu_known(a)) return false;
        if (type == 0) { // two loads, into a and b
            if (op != 0 && op != 1 && op != 3 && op != 4) return false;
            alu(a); mem(K_RD0D, r1, op == 4 ? 0x200 : 0); mem(op < 2 ? K_LBID : K_LB1D, r2, op == 3 ? 0x200 : 0); return true;
        }
        const uint32_t kind = op == 7 ? r2 >> 6 : 0;
        if (op == 6 || (op == 7 && kind == 7)) return false;
        // The register read or written, if any.
        const bool from_reg = op == 7 && (kind == 0 || kind == 1 || kind == 6), to_reg = op == 7 && kind >= 2;
        const uint32_t from = (kind == 6 ? r1 : r2) & 0x3f, to = r2 & 0x3f;
        if (from_reg && fifo(from) && a) put(K_NEED).imm = pc;
        const bool late = from_reg && ((sets_d(a) && from >= 0x19 && from <= 0x1b) || (sets_p(a) && from >= 0x1c && from <= 0x1e));
        const bool dropped = to_reg && !whole(a) && ((sets_d(a) && to >= 0x19 && to <= 0x1b) || (sets_p(a) && to >= 0x1c && to <= 0x1e));
        if (!late) alu(a);
        uint32_t *const w = !late && to_reg && !dropped ? word(to) : nullptr;
        // a move from one register to one that takes no writes: the program's way to compute and move nothing
        if (op == 7 && kind == 6 && !fifo(from) && (to == 0x0f || to == 0x20)) return true;
        // whole moves in one operation
        if (op == 7 && w && (kind == 2 || kind == 3)) { mem(K_LW1D, r1, kind == 2 ? 0x200 : 0); g_ops.back().p = w; return true; }
        if (op == 7 && kind == 6 && w && fifo(from)) { U &u = put(K_FW); u.p = w; u.disp = int16_t(pc); return true; }
        if (op == 7 && !late && kind == 0 && word(from)) { mem(K_SW1D, r1, 0); g_ops.back().p = word(from); return true; }
        if (op == 7 && !late && kind == 6 && word(from) && to == 0x22) { put(K_WFW).p = word(from); return true; }
        // the read
        switch (op) {
        case 0: case 1: case 3: mem(K_RD0D, r1, 0); break;
        case 2: mem(K_RI0D, r1, 0); break;
        case 4: mem(K_RD0D, r1, 0x200); break;
        case 5: mem(K_RP0D, r1, 0); break;
        default:
            if (from_reg) {
                if (fifo(from)) put(K_RF).imm = pc; else read_reg(from);
            } else if (kind == 2) mem(K_RD1D, r1, 0x200); else if (kind == 3) mem(K_RD1D, r1, 0); else if (kind == 4) mem(K_RI1D, r1, 0); else mem(K_RP0D, r1, 0);
        }
        if (late) alu(a);
        // the write
        switch (op) {
        case 0: case 1: mem(K_WI1D, r2, 0); break;
        case 2: case 4: case 5: mem(K_WD1D, r2, 0); break;
        case 3: mem(K_WD1D, r2, 0x200); break;
        default:
            if (kind == 0) mem(K_WD1D, r1, 0); else if (kind == 1) mem(K_WI1D, r1, 0);
            else if (dropped) {} else if (to == 0x22) put(K_WF); else write_reg(to);
        }
        return true;
    }
    if (type == 0x0d) { if (((o >> 17) & 7) != 5) return false; put(K_MODE).imm = o & 0xffff; return true; }
    if (type == 0x0e) {
        const uint32_t s = Tgp::sext24(o), k = (o >> 24) & 3;
        if (k == 0) put(K_LIPL).imm = o & 0xffffff; else load(k == 1 ? 0x10 : k == 2 ? 0x13 : 0x19, s);
        return true;
    }
    if (type == 0x0f) {
        const uint32_t a = (o >> 20) & 0x1f, sub = (o >> 17) & 7;
        if (!Tgp::alu_known(a)) return false;
        if (sub == 2) { if (!(o & 0x8000)) put(K_REPN).imm = o & 0xff; else if (fifo(o)) { put(K_RF).imm = pc; put(K_REPR); } else { read_reg(o & 0x3f); put(K_REPR); } return true; }
        // (only the integer results are kept here; d cleared, then set by them)
        if (whole(a)) alu(a);
        if (sub == 0 && (o & (whole(a) && a ? 0x0c : 0x1c))) put(K_CLR).imm = o & (whole(a) && a ? 0x0c : 0x1c);
        return true;
    }
    if (type >= 0x10 && type <= 0x1f) { load((o >> 24) & 0x3f, Tgp::sext24(o)); return true; }
    if (type == 0x2f || type == 0x3f) {
        const uint32_t cond = (o >> 20) & 0x1f, sub = (o >> 17) & 7, data = o & 0xffff; const bool inv = o & 0x40000000;
        if (!Tgp::cond_known(cond) || sub == 4 || sub == 7) return false;
        // The kinds that go when the condition holds, and when it does not (they count c0, c1 down too).
        unsigned yes, no; bool always = false, never = false;
        switch (cond) {
        case 0x00: yes = K_BZ, no = K_BNZ; break; case 0x01: yes = K_BP, no = K_BM; break; case 0x02: yes = K_BLE, no = K_BGT; break;
        case 0x0a: yes = K_BG, no = K_BNG; break; case 0x10: yes = K_BC0, no = K_BNC0; break; case 0x11: yes = K_BC1, no = K_BNC1; break;
        case 0x16: yes = no = 0, always = true; break; default: yes = no = 0, never = true;
        }
        if (inv) { std::swap(yes, no); std::swap(always, never); }
        const bool counts = cond == 0x10 || cond == 0x11;
        if (counts && sub >= 2) return false; // (these do not count down: not in this program)
        if (never) return true;
        if (sub == 0) { jump(always ? K_J : yes, data); return true; }
        if (!always) jump(no, pc + 1); // over the rest
        const bool reg = o & 0x4000;
        switch (sub) {
        case 2: jump(K_CALL, data); g_ops.back().disp = int16_t(pc + 1); break;
        case 1: case 3:
            if (!reg) mem(K_RD0D, o & 0x1ff, 0); else if (fifo(o)) put(K_RF).imm = pc; else read_reg(o & 0x3f);
            put(sub == 1 ? K_JV : K_CALLV).imm = pc + 1; break;
        case 5: put(K_RET); break;
        default: mem(K_RD0D, o & 0x1ff, 0); { const uint32_t to = (o >> 9) & 0x3f; write_reg(to); }
        }
        return true;
    }
    return false;
}

void Builder::build() {
    g_ops.clear(); g_ops.reserve(8 * n); g_at.assign(n + 1, 0);
    const auto rep = [&](uint32_t w) { return (w >> 26) == 0x0f && ((w >> 17) & 7) == 2; };
    for (uint32_t pc = 0; pc < n; ++pc) {
        g_at[pc] = uint32_t(g_ops.size()); now = pc;
        const size_t js = jumps.size();
        if (!one(pc, t.prog[pc])) { g_ops.resize(g_at[pc]); jumps.resize(js); put(K_BAD).imm = pc; continue; }
        const auto is = [&](size_t back, unsigned k) { return g_ops.size() >= back + g_at[pc] && g_ops[g_ops.size() - back].h == g_h[k]; };
        const bool repeats = pc && rep(t.prog[pc - 1]);
        const unsigned two = is(2, K_RD0D) && is(1, K_LB1D) ? K_LABDD : is(2, K_RD0D) && is(1, K_LB1Q) ? K_LABDQ : is(2, K_RD0D) && is(1, K_WD1D) ? K_COPYDD : is(2, K_RD0Q) && is(1, K_WD1Q) ? repeats && g_ops.size() == g_at[pc] + 2 ? K_LOOP : K_COPYQQ : 0;
        if (two) g_ops[g_ops.size() - 2].h = g_h[two];
        if (repeats) jump(K_REPEAT, pc);
    }
    g_at[n] = uint32_t(g_ops.size()); put(K_BAD).imm = n;
    for (auto &[at, to] : jumps) g_ops[at].t = &g_ops[g_at[std::min(to, n)]];
}

constexpr uint32_t kWords = 1665;

void exec(Tgp *tp) {
    static const void *const labels[] = {
#define X(n) &&L_##n,
        UOPS(X)
#undef X
    };
    if (!tp) { std::copy(std::begin(labels), std::end(labels), g_h); return; }
    Tgp &t = *tp; uint32_t *const M = t.data; rt::WordFifo &in = *t.in_fifo;
    uint32_t v = 0, f = t.st & Tgp::F_ZRD ? 0u : t.st & Tgp::F_SGD ? 0x80000000u : 1u; // f: the last ALU result, for the conditions
    const U *o;
#define NEXT do { ++o; goto *o->h; } while (0)
#define FP(x) Tgp::u2f(x)
#define BITS(x) Tgp::f2u(x)
#define FFLAG(r) f = (r) << 1 ? (r) : 0u
dispatch:
    if (t.pc >= kWords) t.fatal(t.pc, "control outside the program");
    o = &g_ops[g_at[t.pc]]; goto *o->h;
stalled:
    t.st = (t.st & ~(Tgp::F_ZRD | Tgp::F_SGD | Tgp::F_ZC0 | Tgp::F_ZC1)) | (f == 0 ? Tgp::F_ZRD : f >> 31 ? Tgp::F_SGD : 0u) | (t.c0 == 1 ? Tgp::F_ZC0 : 0u) | (t.c1 == 1 ? Tgp::F_ZC1 : 0u);
    return;
L_BAD: t.fatal(uint16_t(o->imm), "word is not an instruction MAME implements");
L_NEED: if (__builtin_expect(in.empty(), 0)) { t.pc = uint16_t(o->imm); goto stalled; } NEXT;
L_REPEAT: if (t.r != 1) { t.r--; o = o->t; goto *o->h; } NEXT;
L_REPN: t.r = uint8_t(o->imm); NEXT;
L_REPR: t.r = uint8_t(v); NEXT;
L_CLR: if (o->imm & 4) t.a = 0; if (o->imm & 8) t.b = 0; if (o->imm & 0x10) t.d = 0; NEXT;
L_LIPL: t.p = (t.p & 0xff000000u) | o->imm; NEXT;
L_MODE: t.m = uint16_t(o->imm); NEXT;
L_LDI: *reinterpret_cast<uint32_t *>(reinterpret_cast<char *>(&t) + o->disp) = o->imm; NEXT;
L_LDIR: set_any(t, uint32_t(o->disp), o->imm); NEXT;
#define INT(name, expr) L_##name: { const uint32_t r = (expr); t.d = r; f = r; NEXT; }
#define FLT(name, expr) L_##name: { const uint32_t r = (expr); t.d = r; FFLAG(r); NEXT; }
    INT(A01, t.d & t.a) INT(A02, t.d | t.a) INT(A03, t.d ^ t.a) INT(A04, ~t.d)
L_A05: { const uint32_t r = BITS(FP(t.d) - FP(t.a)); FFLAG(r); NEXT; }
    FLT(A06, BITS(FP(t.d) + FP(t.a))) FLT(A07, BITS(FP(t.d) - FP(t.a)))
L_A08: t.p = BITS(FP(t.a) * FP(t.b)); NEXT;
L_A09: { const float r = FP(t.d) + FP(t.p); t.p = BITS(FP(t.a) * FP(t.b)); const uint32_t w = BITS(r); t.d = w; FFLAG(w); NEXT; }
L_A0A: { const float r = FP(t.d) - FP(t.p); t.p = BITS(FP(t.a) * FP(t.b)); const uint32_t w = BITS(r); t.d = w; FFLAG(w); NEXT; }
    FLT(A0B, t.d & 0x7fffffffu) FLT(A0C, BITS(FP(t.d) + FP(t.p)))
L_A0D: { const uint32_t r = t.p; t.p = BITS(FP(t.a) * FP(t.b)); t.d = r; FFLAG(r); NEXT; }
    INT(A0E, BITS(float(int32_t(t.d))))
L_A0F: { const float x = FP(t.d); uint32_t r; switch ((t.m >> 1) & 3) { case 0: r = Tgp::to_s32(::roundf(x)); break; case 1: r = Tgp::to_s32(::ceilf(x)); break; case 2: r = Tgp::to_s32(::floorf(x)); break; default: r = Tgp::to_s32(x); } t.d = r; f = r; NEXT; }
    FLT(A10, BITS(FP(t.d) / FP(t.a))) FLT(A11, t.d ? t.d ^ 0x80000000u : 0u) FLT(A13, BITS(FP(t.b) + FP(t.a))) FLT(A14, BITS(FP(t.b) - FP(t.a)))
    INT(A16, t.d >> (t.sft & 31)) INT(A17, t.d << (t.sft & 31)) INT(A18, uint32_t(int32_t(t.d) >> (t.sft & 31))) INT(A19, t.d << (t.sft & 31)) INT(A1A, t.d + t.a) INT(A1B, t.d - t.a)
// The address forms: a is the address, POST the index register's step.
#define ALL(name, u, body) \
    L_##name##D: { const uint32_t a = uint16_t(o->disp); body; NEXT; } \
    L_##name##B: { const uint32_t a = uint16_t(o->disp + t.b##u + t.x##u); body; NEXT; } \
    L_##name##I: { const uint32_t a = uint16_t(o->disp + t.b##u + t.x##u); t.x##u = uint16_t(t.x##u + t.i##u); body; NEXT; } \
    L_##name##P: { const uint32_t a = uint16_t(o->disp + t.b##u + t.x##u); t.x##u = uint16_t(t.x##u + o->post); body; NEXT; } \
    L_##name##Q: { const uint32_t a = uint16_t(o->disp + t.x##u); t.x##u = uint16_t(t.x##u + o->post); body; NEXT; } \
    L_##name##R: { const uint32_t a = uint16_t(o->disp + t.b##u + (t.x##u & t.vsmr)); t.x##u = uint16_t(t.x##u + o->post); body; NEXT; } \
    L_##name##S: { const uint32_t a = uint16_t(o->disp + (t.x##u & t.vsmr)); t.x##u = uint16_t(t.x##u + o->post); body; NEXT; }
#define GET(a) (__builtin_expect((a) < 0x400u, 1) ? M[a] : 0u) // (0x100-0x1ff is never written: 0)
#define PUT(a, w) if (__builtin_expect((a) < 0x400u && ((a) & 0x300u) != 0x100u, 1)) M[a] = (w)
    ALL(RD0, 0, v = GET(a)) ALL(RD1, 1, v = GET(a)) ALL(RI0, 0, v = t.io_r(uint16_t(a))) ALL(RI1, 1, v = t.io_r(uint16_t(a))) ALL(RP0, 0, v = t.prog_r(uint16_t(a)))
    ALL(LB1, 1, t.a = v; t.b = GET(a)) ALL(LBI, 1, const uint32_t w = t.io_r(uint16_t(a)); t.a = v; t.b = w)
    ALL(WD1, 1, PUT(a, v)) ALL(WI1, 1, t.io_w(uint16_t(a), v)) ALL(LW1, 1, *o->p = GET(a)) ALL(SW1, 1, PUT(a, *o->p))
L_RW: v = *o->p; NEXT;
L_RR: v = get_any(t, o->imm); NEXT;
L_RF: if (__builtin_expect(in.empty(), 0)) { t.pc = uint16_t(o->imm); goto stalled; } v = in.front(); in.pop_front(); NEXT;
L_FW: if (__builtin_expect(in.empty(), 0)) { t.pc = uint16_t(o->disp); goto stalled; } *o->p = in.front(); in.pop_front(); NEXT;
L_WW: *o->p = v; NEXT;
L_WR: set_any(t, o->imm, v); NEXT;
L_WF: t.out_fifo->push_back(v); NEXT;
L_WFW: t.out_fifo->push_back(*o->p); NEXT;
L_MVW: *o->p = *reinterpret_cast<const uint32_t *>(reinterpret_cast<const char *>(&t) + o->disp); NEXT;
L_REXP: v = Tgp::get_exp(*o->p); NEXT;
L_RMANT: v = Tgp::get_mant(*o->p); NEXT;
L_BANK: t.bank_reg = o->imm; NEXT; // (TgpBus::bank_w only watches)
L_R16: v = *reinterpret_cast<const uint16_t *>(o->p); NEXT;
L_R8: v = *reinterpret_cast<const uint8_t *>(o->p); NEXT;
L_W16: *reinterpret_cast<uint16_t *>(o->p) = uint16_t(v); NEXT;
L_W8: *reinterpret_cast<uint8_t *>(o->p) = uint8_t(v); NEXT;
L_LDI16: *reinterpret_cast<uint16_t *>(o->p) = uint16_t(o->disp); NEXT;
// two operations that often follow each other (pair()); the second one's fields are in the next place
L_LABDD: { const uint32_t w = GET(uint16_t(o->disp)); ++o; t.a = w; t.b = GET(uint16_t(o->disp)); NEXT; }
L_LABDQ: { const uint32_t w = GET(uint16_t(o->disp)); ++o; const uint32_t a = uint16_t(o->disp + t.x1); t.x1 = uint16_t(t.x1 + o->post); t.a = w; t.b = GET(a); NEXT; }
L_COPYDD: { const uint32_t w = GET(uint16_t(o->disp)); ++o; const uint32_t a = uint16_t(o->disp); PUT(a, w); NEXT; }
L_COPYQQ: { const uint32_t f0 = uint16_t(o->disp + t.x0); t.x0 = uint16_t(t.x0 + o->post); const uint32_t w = GET(f0); ++o; const uint32_t a = uint16_t(o->disp + t.x1); t.x1 = uint16_t(t.x1 + o->post); PUT(a, w); NEXT; }
L_LOOP: { // a repeated copy, RAM to RAM
        const U *const q = o + 1; uint32_t n = uint8_t(t.r - 1) + 1u, x0 = t.x0, x1 = t.x1;
        do { const uint32_t s0 = uint16_t(o->disp + x0), a = uint16_t(q->disp + x1); x0 = uint16_t(x0 + o->post), x1 = uint16_t(x1 + q->post); const uint32_t w = GET(s0); PUT(a, w); } while (--n);
        t.x0 = uint16_t(x0), t.x1 = uint16_t(x1), t.r = 1; o += 2; NEXT;
    }
L_J: o = o->t; goto *o->h;
L_CALL: t.pc = uint16_t(o->disp); t.pcs_push(); o = o->t; goto *o->h;
L_JV: t.pc = uint16_t(v); goto dispatch;
L_CALLV: t.pc = uint16_t(o->imm); t.pcs_push(); t.pc = uint16_t(v); goto dispatch;
L_RET: t.pcs_pop(); goto dispatch;
#define BR(name, c) L_##name: if (c) { o = o->t; goto *o->h; } NEXT;
    BR(BZ, f == 0) BR(BNZ, f != 0) BR(BP, int32_t(f) >= 0) BR(BM, int32_t(f) < 0) BR(BLE, int32_t(f) <= 0) BR(BGT, int32_t(f) > 0) BR(BG, t.gpio0) BR(BNG, !t.gpio0)
#define BRC(name, cn, taken) L_##name: { const bool more = t.cn != 1; if (more) t.cn--; if (more == taken) { o = o->t; goto *o->h; } NEXT; }
    BRC(BC0, c0, true) BRC(BNC0, c0, false) BRC(BC1, c1, true) BRC(BNC1, c1, false)
}
} // namespace

namespace rt::tgpgen {
extern const uint32_t program_crc32 = 0x072484b1u, program_words = kWords; // (src/games/srallyc.cpp: the board checks the upload against them)
void run(Tgp &t, uint64_t) {
    if (__builtin_expect(g_for != &t, 0)) { // (the board takes only the one program)
        exec(nullptr); Builder{t, kWords, {}}.build(); g_for = &t;
    }
    exec(&t);
}
} // namespace rt::tgpgen
