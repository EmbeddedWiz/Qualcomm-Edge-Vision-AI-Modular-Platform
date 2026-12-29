// M4 checks for the ByteTrack port: id stability, survival through a short
// occlusion, buffer expiry without id reuse, independent multi-object
// tracking, skipped inference frames (real timeline), trails, empty input.
// Pure unit tests — no video, no model.

#include "evision/tracking/ByteTracker.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

namespace {

int failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::cerr << "FAIL " << __FILE__ << ':' << __LINE__ << "  "         \
                      << #condition << '\n';                                    \
            ++failures;                                                         \
        }                                                                       \
    } while (false)

using evision::tracking::ByteTracker;
using evision::tracking::Config;
using evision::tracking::Detection;
using evision::tracking::Track;
using evision::tracking::TrackState;

Detection det(double x, double y, double w, double h, float score,
              int classId = 0)
{
    Detection d;
    d.box = {x, y, w, h};
    d.score = score;
    d.classId = classId;
    return d;
}

// Deterministic jitter in [-2, 2] px (LCG: the test must be reproducible).
double jitter(std::uint32_t& state)
{
    state = state * 1664525u + 1013904223u;
    return (double((state >> 8) & 0xFF) / 255.0 - 0.5) * 4.0;
}

void testStableIdUnderJitter()
{
    ByteTracker bt;
    std::uint32_t seed = 7;
    int firstId = -1;
    for (int f = 1; f <= 60; ++f) {
        const Detection d =
            det(100.0 + 3.0 * f + jitter(seed), 200.0 + 1.0 * f,
                40.0, 90.0, 0.9f);
        const std::vector<Track> tracks =
            bt.update({d}, std::uint64_t(f), std::int64_t(f) * 33);
        CHECK(tracks.size() == 1u);
        if (tracks.empty())
            continue;
        if (firstId < 0)
            firstId = tracks[0].trackId;
        CHECK(tracks[0].trackId == firstId);
        CHECK(tracks[0].state == TrackState::Tracked);
        CHECK(tracks[0].frameSequence == std::uint64_t(f));
        CHECK(tracks[0].timestampMs == std::int64_t(f) * 33);
    }
    const auto st = bt.stats();
    CHECK(st.nextId == 1);
    CHECK(st.removed == 0);
    CHECK(st.lost == 0);
}

void testOcclusionKeepsId()
{
    ByteTracker bt;
    int idBefore = -1;
    for (int f = 1; f <= 20; ++f) {
        const std::vector<Track> tracks = bt.update(
            {det(100.0 + 5.0 * f, 150.0, 50.0, 110.0, 0.92f)},
            std::uint64_t(f), std::int64_t(f) * 33);
        if (!tracks.empty())
            idBefore = tracks[0].trackId;
    }
    CHECK(idBefore > 0);

    // 10 frames without detections: inside the 30-frame buffer.
    for (int f = 21; f <= 30; ++f) {
        const std::vector<Track> tracks =
            bt.update({}, std::uint64_t(f), std::int64_t(f) * 33);
        CHECK(tracks.empty());
    }
    CHECK(bt.stats().lost == 1);

    // Reappears where the constant-velocity model expects it.
    const std::vector<Track> back = bt.update(
        {det(100.0 + 5.0 * 31.0, 150.0, 50.0, 110.0, 0.90f)},
        std::uint64_t(31), 31 * 33);
    CHECK(back.size() == 1u);
    if (!back.empty()) {
        CHECK(back[0].trackId == idBefore);
        CHECK(back[0].state == TrackState::Tracked);
    }
}

void testBufferExpiryNoIdReuse()
{
    Config cfg;
    cfg.trackBuffer = 10;   // 10 frames at 30 fps
    ByteTracker bt(cfg);
    int oldId = -1;
    for (int f = 1; f <= 5; ++f) {
        const std::vector<Track> tracks = bt.update(
            {det(300.0, 300.0, 60.0, 60.0, 0.95f)}, std::uint64_t(f),
            std::int64_t(f) * 33);
        if (!tracks.empty())
            oldId = tracks[0].trackId;
    }
    CHECK(oldId > 0);

    for (int f = 6; f <= 40; ++f)
        (void)bt.update({}, std::uint64_t(f), std::int64_t(f) * 33);

    const auto st = bt.stats();
    CHECK(st.lost == 0);        // expired, not accumulating forever
    CHECK(st.removed >= 1);

    // A new object is a NEW track id — retired ids are never re-issued.
    const std::vector<Track> fresh = bt.update(
        {det(300.0, 300.0, 60.0, 60.0, 0.95f)}, 41, 41 * 33);
    CHECK(fresh.size() == 1u);
    if (!fresh.empty())
        CHECK(fresh[0].trackId != oldId);
}

void testTwoObjectsStayDistinct()
{
    ByteTracker bt;
    int idA = -1;
    int idB = -1;
    for (int f = 1; f <= 40; ++f) {
        const std::vector<Track> tracks = bt.update(
            {det(100.0 + 2.0 * f, 100.0, 40.0, 80.0, 0.9f),
             det(600.0 - 2.0 * f, 400.0, 40.0, 80.0, 0.85f, 2)},
            std::uint64_t(f), std::int64_t(f) * 33);
        CHECK(tracks.size() == 2u);
        for (const Track& t : tracks) {
            const bool isA = t.box.x < 400.0;
            if (isA) {
                if (idA < 0)
                    idA = t.trackId;
                CHECK(t.trackId == idA);
                CHECK(t.classId == 0);
            } else {
                if (idB < 0)
                    idB = t.trackId;
                CHECK(t.trackId == idB);
                CHECK(t.classId == 2);
            }
        }
    }
    CHECK(idA > 0 && idB > 0 && idA != idB);
}

void testSkippedFramesKeepTimeline()
{
    // The model answers every 3rd source frame; the object moves 12 px per
    // source frame, so the filter must step through the gaps and still
    // associate (id stability proves the extended timeline).
    ByteTracker bt;
    int id = -1;
    for (int f = 1; f <= 49; f += 3) {
        const std::vector<Track> tracks = bt.update(
            {det(100.0 + 12.0 * f, 200.0, 100.0, 100.0, 0.9f)},
            std::uint64_t(f), std::int64_t(f) * 33);
        CHECK(tracks.size() == 1u);
        if (tracks.empty())
            continue;
        if (id < 0)
            id = tracks[0].trackId;
        CHECK(tracks[0].trackId == id);
    }
    CHECK(bt.stats().frames == 17u);
    CHECK(bt.stats().nextId == 1);
}

void testTrailCappedAndCurrent()
{
    Config cfg;
    cfg.trailLength = 8;
    ByteTracker bt(cfg);
    for (int f = 1; f <= 20; ++f)
        (void)bt.update({det(100.0 + 4.0 * f, 200.0, 80.0, 80.0, 0.9f)},
                        std::uint64_t(f), std::int64_t(f) * 33);
    const auto tracks =
        bt.update({det(100.0 + 4.0 * 21.0, 200.0, 80.0, 80.0, 0.9f)}, 21,
                  21 * 33);
    CHECK(!tracks.empty());
    if (tracks.empty())
        return;
    const Track& t = tracks[0];
    CHECK(t.trail.size() == 8u);
    // Oldest first, newest point == current box centre.
    const double cx = t.box.x + t.box.w / 2.0;
    const double cy = t.box.y + t.box.h / 2.0;
    CHECK(std::fabs(double(t.trail.back().x) - cx) < 0.5);
    CHECK(std::fabs(double(t.trail.back().y) - cy) < 0.5);
    CHECK(t.trail.front().x < t.trail.back().x);
}

void testEmptyInputIsSafe()
{
    ByteTracker bt;
    for (int f = 1; f <= 5; ++f) {
        const std::vector<Track> tracks =
            bt.update({}, std::uint64_t(f), std::int64_t(f) * 33);
        CHECK(tracks.empty());
    }
    CHECK(bt.stats().frames == 5u);
    CHECK(bt.stats().nextId == 0);
}

void testTentativeThenConfirmed()
{
    Config cfg;
    cfg.reportTentative = true;
    ByteTracker bt(cfg);
    // Frame 1: upstream activates everything on frame_id == 1.
    auto a = bt.update({det(50.0, 50.0, 40.0, 90.0, 0.9f)}, 1, 33);
    CHECK(a.size() == 1u);
    if (!a.empty())
        CHECK(a[0].state == TrackState::Tracked);
    const int id = a.empty() ? -1 : a[0].trackId;

    // A brand-new object on frame 2 is Tentative (not yet confirmed)...
    auto b = bt.update(
        {det(50.0, 50.0, 40.0, 90.0, 0.9f), det(400.0, 300.0, 40.0, 90.0, 0.9f)},
        2, 66);
    CHECK(b.size() == 2u);
    bool sawTentative = false;
    bool sawStable = false;
    for (const Track& t : b) {
        if (t.trackId == id) {
            sawStable = true;
            CHECK(t.state == TrackState::Tracked);
        } else {
            sawTentative = true;
            CHECK(t.state == TrackState::Tentative);
        }
    }
    CHECK(sawStable && sawTentative);

    // ...and becomes Tracked on its second match (same id).
    auto c = bt.update(
        {det(50.0, 50.0, 40.0, 90.0, 0.9f), det(400.0, 300.0, 40.0, 90.0, 0.9f)},
        3, 99);
    CHECK(c.size() == 2u);
    for (const Track& t : c)
        CHECK(t.state == TrackState::Tracked);
}

void testResetStartsFresh()
{
    ByteTracker bt;
    for (int f = 1; f <= 5; ++f)
        (void)bt.update({det(10.0, 10.0, 30.0, 30.0, 0.9f)},
                        std::uint64_t(f), std::int64_t(f) * 33);
    CHECK(bt.stats().nextId == 1);
    bt.reset();
    CHECK(bt.stats().nextId == 0);
    CHECK(bt.stats().frames == 0u);
    const auto tracks =
        bt.update({det(500.0, 500.0, 30.0, 30.0, 0.9f)}, 1, 33);
    CHECK(tracks.size() == 1u);
    if (!tracks.empty())
        CHECK(tracks[0].trackId == 1);
}

} // namespace

int main()
{
    testStableIdUnderJitter();
    testOcclusionKeepsId();
    testBufferExpiryNoIdReuse();
    testTwoObjectsStayDistinct();
    testSkippedFramesKeepTimeline();
    testTrailCappedAndCurrent();
    testEmptyInputIsSafe();
    testTentativeThenConfirmed();
    testResetStartsFresh();

    if (failures == 0) {
        std::cout << "all checks passed\n";
        return 0;
    }
    std::cerr << failures << " check(s) failed\n";
    return 1;
}
