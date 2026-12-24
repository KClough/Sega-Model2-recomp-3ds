// Event schedule for the recompiled sound 68000, counted in completed
// instructions (the same model as the i960's rt::Lockstep). Recompiled code
// calls boundary() before each instruction; when the count reaches the next
// event the due callbacks run and, in free run, a pending interrupt the mask
// allows is taken. The lockstep checker instead takes interrupts where MAME's
// log says, from its own callbacks.
#pragma once

#include "runtime/sound/snd_cpu.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>

namespace snd {

class Sched {
public:
    explicit Sched(Cpu68k &c) : c_(c) {}

#ifdef M2_SND_COUNTDOWN // (the New 3DS: n3ds/snd_countdown.py rewrites the recompiled code to count `left` down)
    int32_t left = 0;                // instructions before the next event or the end; past 0: boundary() must look
    uint64_t now() const { return limit_ - int64_t(left); } // completed instructions
    void end_at(uint64_t c) { end_count = c; rearm(); }
#else
    uint64_t count = 0;              // completed instructions
    uint64_t now() const { return count; }
    void end_at(uint64_t c) { end_count = c; }
#endif
    uint64_t end_count = UINT64_MAX; // recompiled code returns once this is reached
    uint64_t next_count = UINT64_MAX;
    bool auto_irq = true;            // free run: take c.irq_line when the mask allows

    bool boundary() {
        const uint64_t count = now();
        if (count < next_count && count < end_count) { rearm(); return false; }
        const bool leave = apply();
        rearm();
        return leave;
    }
    bool finished() const { return now() >= end_count; }

    // Run fn once `at` instructions have completed (at >= count).
    void at(uint64_t when, std::function<void()> fn) {
        events_.emplace(std::max(when, now()), std::move(fn));
        next_count = std::min(next_count, events_.begin()->first);
        rearm();
    }
    // The interrupt line or mask changed: re-check at the next boundary.
    void poke() { next_count = std::min(next_count, now() + 1); rearm(); }

private:
#ifdef M2_SND_COUNTDOWN
    uint64_t limit_ = 0;
    void rearm() {
        const uint64_t c = now(), to = std::min(std::min(next_count, end_count), c + (1u << 30));
        limit_ = std::max(to, c), left = int32_t(limit_ - c);
    }
#else
    void rearm() {}
#endif
    bool apply() {
        const uint32_t pc = c_.pc;
        while (!events_.empty() && events_.begin()->first <= now()) {
            auto fn = std::move(events_.begin()->second);
            events_.erase(events_.begin());
            fn();
        }
        if (auto_irq && c_.irq_line > c_.mask()) c_.take_irq(c_.irq_line);
        next_count = events_.empty() ? UINT64_MAX : events_.begin()->first;
        return c_.pc != pc || finished();
    }

    Cpu68k &c_;
    std::multimap<uint64_t, std::function<void()>> events_;
};

} // namespace snd
