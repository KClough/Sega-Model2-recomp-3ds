// New 3DS replacement of src/runtime/video/geo.h (after platform/vita/overrides'): the unmodified
// geometrizer, renamed rt::GeoCore, run on the second core. rt::Geo has the interface M2Board uses.
//   parse() copies buffer RAM and queues the parse. The frontend draws every second board frame, F; only F's
//   polygons are parsed in full (skip_objects). F+1's light parse (it keeps the geometrizer's state) is queued
//   behind F's, which so has until the picture is drawn, after board frame F+1: show() waits for it.
//   After a parse the same thread ranks the polygons (polygon_depth): the game's draw order as one depth each.
#ifndef N3DS_GEO_CORE_INCLUDED
#define N3DS_GEO_CORE_INCLUDED
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <stdexcept>
#include <vector>
#define Geo GeoCore
#include "../../../../src-model2/src/runtime/video/geo.h"
#ifndef N3DS_GEO_CORE_TU
#undef Geo
#endif
#endif

#if !defined(N3DS_GEO_CORE_TU) && !defined(N3DS_GEO_WRAPPER_INCLUDED)
#define N3DS_GEO_WRAPPER_INCLUDED
namespace rt {
class Geo {
public:
    static constexpr uint32_t kBufferWords = 0x8000;
    Geo(std::vector<uint8_t> polygons, std::vector<uint8_t> textures, uint32_t *buffer);
    ~Geo();
    Geo(const Geo &) = delete;
    Geo &operator=(const Geo &) = delete;
    void parse(uint32_t read_start);
    void zclip_w(uint32_t data) { zclip_ = data; }
    void set_wide_margin(int pixels);
    int windows() const { return front_windows_; }
    bool skip_objects = false;
    class PolyList {
    public:
        size_t size() const;                                              // the newest parse's count (joins it)
        operator const std::vector<GeoPoly> &() const { return g_->front_; } // the shown list
    private:
        friend class Geo;
        explicit PolyList(Geo *g) : g_(g) {}
        Geo *g_;
    };
    PolyList polys{this};

    static Geo *current();                                  // the board's (there is one)
    const std::vector<float> &depths() const { return front_depth_; } // of the shown list, larger in front
    uint64_t take_busy();                                   // ticks of the thread's jobs since last asked
    uint64_t wait_ticks = 0, count_reads = 0, count_wait = 0, order_ticks = 0, full = 0, parses = 0; 
    void run_job();                                         // the geometry thread's
    void show();                                            // wait for the last parse in full: its list is the shown one

private:

    void finish_one();
    void join() { while (queued_) finish_one(); }
    struct Job { std::unique_ptr<uint32_t[]> buffer; uint32_t start = 0, zclip = 0; bool skip = false; size_t count = 0; std::exception_ptr error; };
    uint32_t *live_;
    std::unique_ptr<uint32_t[]> buffer_; // the geometrizer's: the running job's copy
    GeoCore core_;
    Job jobs_[2];
    unsigned put_ = 0, take_ = 0, run_ = 0, queued_ = 0; // places in jobs_: main, main, the thread; jobs not finished
    uint32_t zclip_ = 0;
    std::vector<GeoPoly> front_, ready_;
    std::vector<float> front_depth_, ready_depth_;
    int front_windows_ = 0, ready_windows_ = 0;
    size_t count_ = 0;
    struct Thread;
    std::unique_ptr<Thread> thread_;
};
} // namespace rt
#endif
