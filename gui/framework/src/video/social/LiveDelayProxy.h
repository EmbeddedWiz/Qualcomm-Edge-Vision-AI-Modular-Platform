#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include <atomic>
#include <memory>
#include <thread>

namespace evision::social {

// Input Source -> DVR lag slider, plan B from the seek experiments:
// a seek on a live HLS pipeline hangs in GStreamer 1.24, so the lag is
// served by a LOCAL "delayed live" playlist instead. The proxy re-fetches
// the signed media playlist (off the rolling sessions' fresh variant URL)
// and serves hlsdemux a copy whose live edge is shifted lagMs back:
// publishing the segment window that ended `lag` seconds ago makes
// hlsdemux play it as an ordinary live stream, in real time.
//
// Threading: start()/stop() pair like a worker; url()/ready()/windowMs may
// be polled from anywhere; setSourceUrl()/setLagMs() are thread-safe
// setters the session threads feed. One proxy = one local HTTP endpoint.
class LiveDelayProxy {
public:
    LiveDelayProxy();
    ~LiveDelayProxy();

    LiveDelayProxy(const LiveDelayProxy&) = delete;
    LiveDelayProxy& operator=(const LiveDelayProxy&) = delete;

    void start();
    void stop();

    bool isRunning() const;
    QString url() const;        // "http://127.0.0.1:<port>/live.m3u8"
    bool ready() const;         // a playlist was fetched at least once

    // Fresh signed variant URL from a resolver run; the fetch timer picks
    // up the latest one within its 5 s tick.
    void setSourceUrl(const QString& variantUrl);

    void setLagMs(qint64 lagMs);
    qint64 lagMs() const;

    // DVR depth of the last parsed playlist (sum of segment durations);
    // 0 until the first successful fetch.
    qint64 playlistWindowMs() const;

private:
    void run();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

namespace detail {

// One entry of an HLS media playlist.
struct PlaylistSegment {
    qint64 sequence = 0;
    qint64 durationMs = 0;
    QString uri;
};

struct ParsedPlaylist {
    int targetDuration = 5;
    QVector<PlaylistSegment> segments;

    bool isEmpty() const { return segments.isEmpty(); }
    qint64 totalMs() const;
};

// Strict enough for YouTube's live media playlists: reads
// #EXT-X-TARGETDURATION, #EXTINF pairs and absolute segment URIs; entries
// keep their sequence numbers from #EXT-X-MEDIA-SEQUENCE.
bool parseMediaPlaylist(const QByteArray& text, ParsedPlaylist* out);

// The delayed live window: `lagMs` before the newest segment, eight
// segments long (hlsdemux needs a few to start). MEDIA-SEQUENCE of the
// rewritten playlist is the first served segment's sequence, so hlsdemux
// sees a normal sliding live window.
QByteArray buildDelayedPlaylist(const ParsedPlaylist& playlist, qint64 lagMs,
                                int windowSegments = 8);

} // namespace detail

} // namespace evision::social
