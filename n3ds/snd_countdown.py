"""The recompiled sound program for the New 3DS (build.sh): at each instruction one 32-bit countdown (snd::Sched::left,
M2_SND_COUNTDOWN) instead of two 64-bit comparisons, and the program counter stored only where something reads it."""
import re

def rewrite(path):
    s = path.read_text()
    n = s.count('if (s.boundary()) goto dispatch;')
    s, k = re.subn(r'(?m)^(\s*)(c\.pc = 0x[0-9a-f]+u;)\n\s*if \(s\.boundary\(\)\) goto dispatch;',
                   r'\1if (__builtin_expect(s.left <= 0, 0)) { \2 if (s.boundary()) goto dispatch; }', s)
    c = s.count('++s.count')
    s = s.replace('++s.count', '--s.left')
    if not n or k != n or c != n or 's.count' in s:
        raise SystemExit(f'snd_countdown: {n} boundaries, {k} rewritten, {c} counts: the generated code has changed')
    path.write_text(s)
