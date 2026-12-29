#pragma once

#include <QString>

#include <atomic>

namespace evision::social {

// Experiment for the DVR lag slider: can the live HLS session be
// rewound inside GStreamer (hlsdemux over the playlist's retained
// segments), or must the lag be served from a local ring buffer? One run:
// stream a few frames to learn the live-edge PTS, seek to
// (live edge - backMs) clamped into the playlist window, then watch which
// PTS the pipeline delivers.
//
// An early run proved that an unclamped seek on a PLAYING live
// pipeline never returns from gst_element_send_event (>5 min). This probe
// therefore measures the playlist window first and guards the call with a
// watchdog thread.
struct SeekProbeReport {
    bool reachedStream = false;    // the pipeline delivered samples
    QString error;                 // last error, empty on a clean run
    qint64 firstPtsMs = -1;        // PTS of the first delivered frame
    qint64 preSeekLastPtsMs = -1;  // latest PTS right before the seek
    qint64 targetMs = -1;          // requested seek target (source clock)
    qint64 afterMinPtsMs = -1;     // earliest PTS delivered after the seek
    qint64 afterMaxPtsMs = -1;     // latest PTS delivered after the seek
    int framesBefore = 0;
    int framesAfter = 0;
    bool seekAccepted = false;     // GStreamer accepted the seek event
    bool seekCallReturned = false; // send_event returned within the watchdog
    // The seek really moved backwards (not just "frames kept flowing").
    bool wentBack = false;

    // Media-playlist window measured before the seek.
    int playlistSegments = 0;
    qint64 playlistWindowMs = -1;  // sum of #EXTINF durations
    qint64 effectiveBackMs = -1;   // clamp(backMs) into the window
};

struct SeekProbeConfig {
    qint64 backMs = 60000;      // jump this far before the live edge
    int warmupTimeoutMs = 30000;
    int watchAfterMs = 15000;
    int minFramesBefore = 5;
    int playlistTimeoutMs = 10000;
    int seekWatchdogMs = 10000; // send_event must return within this
    // Paused-start mode: with a target PTS known from an earlier run,
    // skip the warmup and seek BEFORE going PLAYING (the standard
    // "start at position" path of the HLS player). -1 = live seek mode.
    qint64 startTargetMs = -1;
    int pausedPrerollTimeoutMs = 20000;
    // Mode C: warm up the stream first, then PAUSE the pipeline (the
    // demux has the playlist/segments by then), seek, and resume.
    bool pausedAfterWarmup = false;
};

// Blocking; call from a worker thread (same contract as HlsPlayer::play).
// `stop` aborts between sample pulls.
SeekProbeReport runSeekProbe(const QString& playlistUrl,
                             const SeekProbeConfig& config,
                             std::atomic<bool>* stop);

} // namespace evision::social
