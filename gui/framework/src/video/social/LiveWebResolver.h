#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>

namespace evision::social {

struct ResolvedStream {
    QString videoId;
    QString title;
    QString playability;
    QString masterUrl;     // signed; NEVER log or persist
    QString variantUrl;    // signed; NEVER log or persist
    int width = 0;
    int height = 0;
    bool isLive = false;
};

struct ResolveResult {
    bool ok = false;
    // Terminal errors must not be retried: not live, VOD, playability
    // refusal, unsupported URL. Network/HTTP/playlist failures are
    // transient and reconnect with backoff.
    bool fatal = false;
    QString error;
    ResolvedStream stream;
};

namespace detail {

struct WatchPageFields {
    QString visitorData;
    QString apiKey;
};

struct PlayerInfo {
    QString status;
    QString reason;
    QString videoId;
    QString title;
    QString hlsManifestUrl;
    bool isLive = false;
};

struct HlsVariant {
    QString url;
    int width = 0;
    int height = 0;
    QString codecs;
};

// Pure parsers, unit-tested against saved fixtures.
bool extractWatchPageFields(const QString& html, WatchPageFields& out);
bool parsePlayerResponse(const QByteArray& json, PlayerInfo& out, QString& error);
QVector<HlsVariant> parseMasterPlaylist(const QString& text, const QString& baseUrl);
// Preferred order: avc1 1280x720, then 854x480, then 640x360; then the
// highest avc1 <= maxHeight; then the lowest avc1; then anything.
int pickVariantIndex(const QVector<HlsVariant>& variants, int maxHeight = 720);

} // namespace detail

// Blocking, QtNetwork-only resolver. Call from a worker thread; it spins
// a local QEventLoop per request. `cancel` is polled every 100 ms and
// aborts the pending reply. `tick` runs on the same cadence for the
// caller's watchdog.
class LiveWebResolver {
public:
    // `maxHeight` caps the picked rendition: the source lowers it after a
    // stall, because the uplink cannot sustain the current bitrate.
    ResolveResult resolve(const QString& url,
                          std::atomic<bool>* cancel = nullptr,
                          const std::function<void()>& tick = {},
                          int maxHeight = 720) const;
};

} // namespace evision::social
