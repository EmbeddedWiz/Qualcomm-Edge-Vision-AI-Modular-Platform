#pragma once

#include <memory>

#include <QString>

class QImage;

namespace evision::broadcast {

struct Config;

// Minimal Venus H.265 -> RTP encoder (Stage 1 broadcast):
//   appsrc (NV12) ! v4l2h265enc ! h265parse ! rtph265pay ! udpsink
//
// Lives on the broadcast worker thread: start(), pushRgb32() and stop()
// are called there, never from the GUI. stats() is lock-free and safe
// from any thread.
//
// GStreamer is hidden behind the implementation so consumers (the demo)
// do not need the gst dev headers. The teardown wedge F5 is honoured by
// parking the pipeline in PAUSED and deliberately leaking it: a running
// pipeline is never set to NULL, because a streamoff under load can hang
// for minutes. Stage 1 starts one pipeline per process.
class VenusH265Encoder {
public:
    struct Stats {
        quint64 framesIn = 0;       // RGB32 frames accepted and converted
        quint64 framesOut = 0;      // encoded buffers seen at the parser
        quint64 bytesOut = 0;       // encoded byte-stream bytes
        double elapsedSec = 0.0;    // since start()
    };

    VenusH265Encoder();
    ~VenusH265Encoder();

    bool start(const Config& config, int width, int height, QString* error);
    void stop();
    bool isRunning() const;

    // Converts one RGB32 frame to NV12 and pushes it. Blocks while the
    // appsrc queue is full (block=TRUE bounds memory at 16 MB); that is
    // the intended backpressure for the broadcast worker.
    bool pushRgb32(const QImage& image);

    Stats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace evision::broadcast
