#pragma once

// ByteTrack (multi-object tracking), ported to Qt-free C++20.
//
// Upstream: https://github.com/ifzhang/ByteTrack, MIT, Copyright (c)
// 2021 Yifu Zhang, commit d1bf0191adff59bc8fcfeaa0b33d3d1642552a99.
// See LICENSE.BYTETrack. The algorithm is ported as-is: KalmanFilterXYAH,
// IoU + Hungarian two-stage association, track buffer, duplicate
// suppression. The upstream runtime needs numpy + lap; PyTorch is only
// used by the detectors and is NOT needed here. No ReID, no mot20 mode.
//
// Contract:
//   in  : detection boxes in SOURCE pixels (tlwh), score, class id, and the
//         SOURCE frame sequence + timestamp (inference may skip frames);
//   out : stable per-track ids, boxes, score, class, state, recent trail.
// The tracker is class-agnostic in association (IoU only), exactly like
// ByteTrack; classId rides the track for reporting only.

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace evision::tracking {

struct Rect { double x = 0, y = 0, w = 0, h = 0; };  // tlwh, source px
struct Point { float x = 0, y = 0; };

struct Detection {
    Rect box;
    float score = 0.0f;
    int classId = -1;
};

// ByteTrack's TrackState: New -> Tentative, Tracked -> Tracked,
// Lost/Removed stay internal (a Lost track keeps its id in the buffer).
// Removed ids are retired and never re-issued; it is never emitted.
enum class TrackState { Tentative, Tracked, Lost, Removed };

struct Track {
    int trackId = 0;          // stable while the track lives in the buffer
    Rect box;                 // tlwh, source px (Kalman-projected)
    float score = 0.0f;       // score of the last matched detection
    int classId = -1;
    TrackState state = TrackState::Tracked;
    std::uint64_t frameSequence = 0;  // source frame this result answers
    std::int64_t timestampMs = 0;     // capture stamp of that frame
    std::vector<Point> trail;         // box centres, oldest first
};

struct Config {
    // ByteTrack defaults (byte_tracker.py: track_thresh 0.5, match_thresh
    // 0.8, track_buffer 30 at 30 fps; det_thresh = track_thresh + 0.1).
    float highThreshold = 0.5f;   // args.track_thresh
    float lowThreshold = 0.1f;    // low-score detections still considered
    float matchThreshold = 0.8f;  // 1 - IoU*score acceptance (stage 1/3)
    int trackBuffer = 30;         // frames a LOST track is kept
    int fps = 30;                 // for max_time_lost = fps/30 * buffer
    bool fuseScore = true;        // not mot20
    bool reportTentative = true;  // emit 1-frame tracks as Tentative
    int trailLength = 32;         // centre history kept per track
};

struct Stats {
    int tracked = 0;     // confirmed tracks
    int tentative = 0;   // confirmed-set tracks not activated yet
    int lost = 0;        // tracks waiting in the buffer
    int removed = 0;     // ids retired (never reused)
    int nextId = 0;
    std::uint64_t frames = 0;
};

// Phase 8A instrumentation: exact per-track state including Lost tracks,
// which update() never emits. Bench-only (the consumer copies it only when
// a harness asks). The caller must be the thread that runs update().
struct TrackInfo {
    int trackId = 0;
    TrackState state = TrackState::Tracked;
    int startFrame = 0;
    int lastFrameId = 0;
};

// One instance per video stream. update() runs on a single worker thread;
// setConfig() may be called from any thread (copied at update entry).
class ByteTracker {
public:
    explicit ByteTracker(Config config = {});
    ~ByteTracker();

    ByteTracker(const ByteTracker&) = delete;
    ByteTracker& operator=(const ByteTracker&) = delete;

    // Drops all tracks and restarts the id counter (new stream/session).
    void reset();
    void setConfig(const Config& config);
    Config config() const;

    // frameSequence/timestampMs are the SOURCE stamps of the analysed
    // frame. Skipped inference frames are predicted through, so the motion
    // model and the track buffer keep a real frame timeline.
    std::vector<Track> update(const std::vector<Detection>& detections,
                              std::uint64_t frameSequence,
                              std::int64_t timestampMs);

    Stats stats() const;

    // Phase 8A: exact state of every live track (tracked + lost), for
    // lifecycle tracing. Same-thread contract as update().
    [[nodiscard]] std::vector<TrackInfo> trackInfos() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    mutable std::mutex m_configMutex;
    Config m_config;
};

} // namespace evision::tracking
