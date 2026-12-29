#pragma once

#include <QImage>
#include <QSize>
#include <QString>

#include <atomic>
#include <functional>

namespace evision::social {

// In-process GStreamer HLS player. One instance belongs to one worker
// thread; play() blocks until stop, error or EOS. No GStreamer call is
// made from another thread: stop is a plain atomic flag.
class HlsPlayer {
public:
    struct Callbacks {
        // captureMs: appsink arrival; convertedMs: after RGB32 conversion.
        std::function<void(const QImage& image, qint64 captureMs,
                           qint64 convertedMs)> onFrame;
        std::function<void(QSize size)> onVideoSize;
        std::function<void(const QString& text)> onError;
        std::function<void()> onEos;
        std::function<void()> onTick;
    };

    HlsPlayer();
    ~HlsPlayer();

    HlsPlayer(const HlsPlayer&) = delete;
    HlsPlayer& operator=(const HlsPlayer&) = delete;

    // playlistUrl is the selected media/variant playlist (signed).
    // Returns true if at least one frame was delivered.
    bool play(const QString& playlistUrl, std::atomic<bool>* stop,
              const Callbacks& callbacks);
};

} // namespace evision::social
