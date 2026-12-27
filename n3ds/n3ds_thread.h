// Jobs, in order, on the New 3DS's second application core (core 2).
#pragma once
#include <3ds.h>
#include <cstdio>
#include <stdexcept>
#include <utility>
namespace n3ds {
inline u32 read_fpscr() { u32 v; __asm__ volatile("vmrs %0, fpscr" : "=r"(v)); return v; }
inline void write_fpscr(u32 v) { __asm__ volatile("vmsr fpscr, %0" : : "r"(v)); }
// Lower = first. The geometry goes first: the picture waits for it; the sound has several frames queued ahead.
constexpr int kGeometryPriority = 0x28, kSoundPriority = 0x2c;
inline volatile u64 g_over = 0; // ticks of the jobs that run over others (the geometry's)
class Worker {
public:
    using Job = void (*)(void *);
    void open(Job job, void *arg, int priority) {
        job_ = job; arg_ = arg; priority_ = priority;
        LightSemaphore_Init(&go_, 0, 8); LightSemaphore_Init(&done_, 0, 8);
        thread_ = threadCreate([](void *p) { static_cast<Worker *>(p)->loop(); }, this, 256 * 1024, priority, 2, false);
        if (!thread_) throw std::runtime_error("no thread on core 2 (this needs a New 3DS)");
    }
    void again() { LightSemaphore_Release(&go_, 1); } // (from any thread: a job with the arithmetic as it was)
    void start() { fpscr_ = read_fpscr(); LightSemaphore_Release(&go_, 1); }
    u64 finish() { // one job; ticks spent waiting
        const u64 t = svcGetSystemTick(); LightSemaphore_Acquire(&done_, 1); return svcGetSystemTick() - t;
    }
    void close() {
        if (!thread_) return;
        stop_ = true; LightSemaphore_Release(&go_, 1); threadJoin(thread_, U64_MAX); threadFree(thread_); thread_ = nullptr;
    }
    ~Worker() { close(); }
    bool uncounted = false; // set by a job: one nobody waits for (finish())
    volatile u64 ticks = 0; // all jobs', without the geometry that ran over them
private:
    void loop() {
        for (;;) {
            LightSemaphore_Acquire(&go_, 1);
            if (stop_) return;
            write_fpscr(fpscr_); // (the job's arithmetic as the starting thread's)
            const u64 t = svcGetSystemTick(), over = g_over; job_(arg_);
            const bool counted = !std::exchange(uncounted, false);
            const u64 ran = g_over - over, took = svcGetSystemTick() - t - ran; ticks = ticks + took;
            if (priority_ == kGeometryPriority) g_over = g_over + took;
            if (counted) LightSemaphore_Release(&done_, 1);
        }
    }
    Job job_ = nullptr; void *arg_ = nullptr;
    LightSemaphore go_, done_;
    Thread thread_ = nullptr;
    u32 fpscr_ = 0; int priority_ = 0;
    volatile bool stop_ = false;
};
} // namespace n3ds
