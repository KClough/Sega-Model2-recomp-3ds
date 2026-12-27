// See geo.h in this directory.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>
#include "runtime/tgp/buffer_pages.h"
#define N3DS_GEO_CORE_TU 1
#include "../../../../src/runtime/video/geo.cpp"
#undef Geo
#undef N3DS_GEO_CORE_TU
#include "runtime/video/geo.h"
#include "render/polygon_order.h"
#include "n3ds_thread.h"

namespace rt {
static Geo *g_geo = nullptr;
Geo *Geo::current() { return g_geo; }
struct Geo::Thread {
    vita::PolygonOrder order;
    n3ds::Worker worker; // (last: closed first)
};
Geo::Geo(std::vector<uint8_t> polygons, std::vector<uint8_t> textures, uint32_t *buffer)
    : live_(buffer), core_(std::move(polygons), std::move(textures), buffer),
      thread_(std::make_unique<Thread>()) {
    for (Job &j : jobs_) j.buffer.reset(new uint32_t[kBufferWords]);
    thread_->worker.open([](void *p) { static_cast<Geo *>(p)->run_job(); }, this, n3ds::kGeometryPriority);
    g_geo = this;
}
Geo::~Geo() {
    while (queued_) { thread_->worker.finish(); --queued_; }
    g_geo = nullptr;
}
void Geo::run_job() {
    Job &j = jobs_[run_];
    run_ ^= 1;
    try {
        core_.set_buffer(j.buffer.get());
        core_.zclip_w(j.zclip);
        core_.skip_objects = j.skip;
        core_.parse(j.start);
        if (!j.skip) { // (the main thread takes these once this job is finished, before another full parse is queued)
            const uint64_t t = svcGetSystemTick();
            vita::polygon_depth(core_.polys, false, thread_->order, ready_depth_);
            order_ticks += svcGetSystemTick() - t;
            ready_.swap(core_.polys);
            ready_windows_ = core_.windows();
            j.count = ready_.size();
        } else j.count = core_.polys.size();
    } catch (...) { j.error = std::current_exception(); }
}
void Geo::finish_one() {
    wait_ticks += thread_->worker.finish();
    Job &j = jobs_[take_];
    take_ ^= 1;
    --queued_;
    count_ = j.count;
    if (j.error) std::rethrow_exception(std::exchange(j.error, nullptr));
    if (!j.skip) {
        front_.swap(ready_);
        front_depth_.swap(ready_depth_);
        front_windows_ = ready_windows_;
    }
}
void Geo::show() {
    while (queued_ && !(queued_ == 1 && jobs_[take_].skip)) finish_one();
}
void Geo::parse(uint32_t read_start) {
    if (!skip_objects) join();
    while (queued_ >= 2) finish_one();
    Job &j = jobs_[put_];
    put_ ^= 1;
    const uint8_t mine = uint8_t(1 << (&j - jobs_));
    for (uint32_t p = 0, n; p < std::size(g_buffer_pages); p = n + 1) { // the pages written since this copy was made, in runs
        for (n = p; n < std::size(g_buffer_pages) && (g_buffer_pages[n] & mine); ++n) g_buffer_pages[n] &= uint8_t(~mine);
        if (n > p) std::memcpy(j.buffer.get() + p * 256, live_ + p * 256, (n - p) * 1024);
    }
#ifdef GEO_PAGES_CHECK
    if (std::memcmp(j.buffer.get(), live_, kBufferWords * 4)) throw std::runtime_error("a page was not marked");
#endif
    j.start = read_start;
    j.zclip = zclip_;
    j.skip = skip_objects;
    ++queued_;
    ++parses;
    full += !j.skip;
    thread_->worker.start();
}
void Geo::set_wide_margin(int pixels) { join(); core_.set_wide_margin(pixels); }
uint64_t Geo::take_busy() { static uint64_t last = 0; const uint64_t now = thread_->worker.ticks; return now - std::exchange(last, now); }
size_t Geo::PolyList::size() const {
    ++g_->count_reads;
    const uint64_t before = g_->wait_ticks;
    g_->join();
    g_->count_wait += g_->wait_ticks - before;
    return g_->count_;
}
} // namespace rt
