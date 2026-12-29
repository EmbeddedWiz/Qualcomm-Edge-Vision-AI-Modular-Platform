#include "LiveWebFrameSource.h"

#include "HlsPlayer.h"
#include "LiveDelayProxy.h"
#include "LiveWebResolver.h"
#include "UrlTools.h"

#include <QMutexLocker>

#include <chrono>
#include <cstdio>
#include <memory>

namespace evision::social {
namespace {

// One resolved HLS session on its own thread. Rolling playback keeps two
// alive briefly: the successor warms up in the background while the
// current one still delivers, so the swap costs no empty window.
struct Session {
    std::thread thread;
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};
    std::atomic<bool> active{false};   // its frames reach the visible slot
    std::atomic<bool> gotFrame{false};
    std::atomic<bool> fatal{false};
    std::atomic<bool> stalled{false};  // HlsPlayer found an empty sink
    std::atomic<qint64> firstFrameMs{-1};
    std::atomic<qint64> lastFrameMs{-1};
    std::mutex textMutex;              // guards fatalText, written once
    QString fatalText;
};

} // namespace

LiveWebFrameSource::LiveWebFrameSource(QObject* parent)
    : evision::FrameSource(parent)
{
}

LiveWebFrameSource::~LiveWebFrameSource()
{
    m_destroying.store(true);
    std::lock_guard<std::mutex> life(m_lifecycle);
    stopWorker(false);
}

bool LiveWebFrameSource::open(const QString& spec)
{
    std::lock_guard<std::mutex> life(m_lifecycle);

    // One source = one worker: stop and join the previous attempt before
    // replacing the URL.
    m_stop.store(true);
    if (m_worker.joinable()
        && m_worker.get_id() != std::this_thread::get_id()) {
        m_worker.join();
    }
    m_stop.store(false);

    QString requested = spec.trimmed();
    if (requested.isEmpty()) {
        QMutexLocker lock(&m_mutex);
        requested = m_sourceUrl;
    }
    const QString canonical = canonicalUrl(requested);
    if (canonical.isEmpty()) {
        setErrorState(QStringLiteral(
            "Unsupported URL: expected a public YouTube live link"));
        m_open.store(false);
        return false;
    }

    {
        QMutexLocker lock(&m_mutex);
        m_sourceUrl = canonical;
        m_error.clear();
        m_latest = Frame{};
        m_hasLatest = false;
        m_size = QSize();
        m_sequence = 0;
    }
    m_firstFrame.store(false);
    m_silentReported.store(false);
    m_openStartMs.store(monoMsNow());
    m_open.store(true);

    // The DVR lag proxy (a local "delayed live" playlist) lives for the
    // whole open session; lag 0 does not use it, but starting it here
    // keeps a slider drag from having to wait for a socket bind later.
    if (!m_proxy)
        m_proxy = std::make_unique<LiveDelayProxy>();
    m_proxy->start();
    m_proxy->setLagMs(m_lagMs.load());

    setState(Connecting);

    m_worker = std::thread(&LiveWebFrameSource::run, this);
    return true;
}

void LiveWebFrameSource::close()
{
    std::lock_guard<std::mutex> life(m_lifecycle);
    stopWorker(true);
}

void LiveWebFrameSource::stopWorker(bool emitState)
{
    m_stop.store(true);
    m_open.store(false);
    if (m_worker.joinable()
        && m_worker.get_id() != std::this_thread::get_id()) {
        m_worker.join();
    }
    if (m_proxy)
        m_proxy->stop();
    {
        QMutexLocker lock(&m_mutex);
        m_latest = Frame{};
        m_hasLatest = false;
    }
    if (emitState)
        setState(Stopped);
}

Frame LiveWebFrameSource::grabFrame()
{
    Frame frame;
    {
        QMutexLocker lock(&m_mutex);
        if (!m_hasLatest)
            return frame;
        frame = m_latest;
    }
    frame.deliveredMs = monoMsNow();
    return frame;
}

void LiveWebFrameSource::setFirstFrameTimeoutMs(int ms)
{
    m_firstFrameTimeoutMs.store(qBound(500, ms, 60000));
}

void LiveWebFrameSource::setLagMs(qint64 lagMs)
{
    // The known DVR depth is ~4 h; larger values clamp into the playlist
    // window anyway, the worker restarts the session on any change.
    m_lagMs.store(qBound<qint64>(qint64(0), lagMs, qint64(4 * 3600 * 1000)));
}

qint64 LiveWebFrameSource::lagMs() const
{
    return m_lagMs.load();
}

qint64 LiveWebFrameSource::playlistWindowMs() const
{
    return m_proxy ? m_proxy->playlistWindowMs() : 0;
}

bool LiveWebFrameSource::isOpen() const
{
    return m_open.load();
}

LiveWebFrameSource::State LiveWebFrameSource::state() const
{
    QMutexLocker lock(&m_mutex);
    return m_state;
}

QString LiveWebFrameSource::lastError() const
{
    QMutexLocker lock(&m_mutex);
    return m_error;
}

QString LiveWebFrameSource::sourceUrl() const
{
    QMutexLocker lock(&m_mutex);
    return m_sourceUrl;
}

QString LiveWebFrameSource::displayUrl() const
{
    QMutexLocker lock(&m_mutex);
    return m_sourceUrl;   // canonical watch URL, no signed parameters
}

QSize LiveWebFrameSource::videoSize() const
{
    QMutexLocker lock(&m_mutex);
    return m_size;
}

void LiveWebFrameSource::setState(State newState)
{
    static const char* const kNames[] = {"Stopped", "Connecting", "Streaming",
                                         "Error", "Silent"};
    bool changed = false;
    {
        QMutexLocker lock(&m_mutex);
        if (m_state == newState)
            return;
        m_state = newState;
        changed = true;
    }
    if (changed && !m_destroying.load()) {
        std::fprintf(stderr, "[SOCIAL] state -> %s\n",
                     kNames[int(newState)]);
        emit stateChanged(int(newState));
    }
}

void LiveWebFrameSource::setErrorState(const QString& text)
{
    bool changed = false;
    {
        QMutexLocker lock(&m_mutex);
        if (m_state == Error && m_error == text)
            return;
        m_error = text;
        m_state = Error;
        changed = true;
    }
    if (changed && !m_destroying.load()) {
        emit stateChanged(int(Error));
        emit streamError(text);
    }
}

void LiveWebFrameSource::setLastError(const QString& text)
{
    QMutexLocker lock(&m_mutex);
    m_error = text;
}

void LiveWebFrameSource::setVideoSize(QSize size)
{
    bool changed = false;
    {
        QMutexLocker lock(&m_mutex);
        if (m_size == size)
            return;
        m_size = size;
        changed = true;
    }
    if (changed && !m_destroying.load())
        emit videoSizeChanged(size);
}

void LiveWebFrameSource::acceptFrame(const QImage& image, qint64 captureMs,
                                     qint64 convertedMs)
{
    if (image.isNull())
        return;
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    if (rgb.isNull())
        return;

    bool sizeChanged = false;
    {
        QMutexLocker lock(&m_mutex);
        m_latest = Frame{};
        m_latest.image = rgb;
        m_latest.valid = true;
        m_latest.sequence = ++m_sequence;
        m_latest.timestampMs = captureMs;
        m_latest.captureMs = captureMs;
        m_latest.convertedMs = convertedMs;
        m_hasLatest = true;
        if (m_size != rgb.size()) {
            m_size = rgb.size();
            sizeChanged = true;
        }
    }
    if (sizeChanged && !m_destroying.load())
        emit videoSizeChanged(rgb.size());

    m_firstFrame.store(true);
    setState(Streaming);
}

void LiveWebFrameSource::maybeWatchdog()
{
    if (m_destroying.load() || !m_open.load() || m_firstFrame.load()
        || m_silentReported.load())
        return;

    const qint64 start = m_openStartMs.load();
    if (start <= 0)
        return;
    const int timeout = m_firstFrameTimeoutMs.load();
    if (monoMsNow() - start < timeout)
        return;

    if (m_silentReported.exchange(true))
        return;
    setState(Silent);
    if (m_destroying.load())
        return;
    emit streamSilent(QStringLiteral(
        "YouTube live is reachable, but no video frame arrived within "
        "%1 ms. HLS start-up normally takes 3-15 s; the worker keeps "
        "reconnecting.").arg(timeout));
}

bool LiveWebFrameSource::waitFor(int ms)
{
    const auto end = std::chrono::steady_clock::now()
                   + std::chrono::milliseconds(ms);
    while (!m_stop.load() && !m_destroying.load()
           && std::chrono::steady_clock::now() < end) {
        maybeWatchdog();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return !m_stop.load() && !m_destroying.load();
}

int LiveWebFrameSource::backoffMs(int attempt)
{
    if (attempt < 3)
        return 2000;       // 2 s x3
    if (attempt == 3)
        return 4000;
    if (attempt == 4)
        return 8000;
    return 10000;
}

void LiveWebFrameSource::run()
{
    QString url;
    {
        QMutexLocker lock(&m_mutex);
        url = m_sourceUrl;
    }

    // Rolling playback: a
    // signed YouTube live playlist follows the broadcast only up to the
    // signed sequence; the legacy hlsdemux then patches forward to a
    // segment the CDN refuses (HTTP 403 on every retry, the sink starves
    // for good — refreshing the playlist does not revive the session).
    // A single pipeline therefore cannot outlive its signed anchor, so
    // the source keeps the picture alive by ROLLING sessions: once a
    // session has streamed for a while, a successor is resolved and
    // warmed up in parallel, and its first frame takes the picture over
    // without an empty window. Rolling starts only after a session has
    // died on its own — a stable stream never pays for a second
    // pipeline.
    constexpr qint64 kRotateAfterMs = 12000;   // successor launch point

    std::unique_ptr<Session> cur;
    std::unique_ptr<Session> next;
    // Roll from the very first session: the signed anchor dies without
    // warning at ~25 s, and a handoff is only seamless when the
    // successor is already warm. Starting passive cost the FIRST
    // transition a 5-7 s empty window (749
    // frames, then a 10 s window with no frame at all).
    bool rolling = true;
    bool quickRestart = false;   // skip the backoff once after a lag change
    int failures = 0;   // consecutive sessions that delivered nothing
    // Rendition cap for new sessions. A stall after the picture was up
    // means the uplink cannot sustain this bitrate (a board probe showed:
    // ~2.95 Mbit/s channel, 720p needs 2448 kbps plus HLS overhead);
    // step down instead of looping on the same rendition.
    int maxHeight = 720;

    const auto tick = [this] { maybeWatchdog(); };

    const auto launch = [this, url, tick, &maxHeight](
                            std::unique_ptr<Session>& slot) {
        const int cap = maxHeight;
        slot = std::make_unique<Session>();
        Session* session = slot.get();
        session->thread = std::thread([this, url, tick, session, cap] {
            {
                LiveWebResolver resolver;
                const ResolveResult resolved =
                    resolver.resolve(url, &session->stop, tick, cap);
                if (session->stop.load())
                    return;
                if (!resolved.ok) {
                    if (resolved.fatal) {
                        std::lock_guard<std::mutex> lock(
                            session->textMutex);
                        session->fatalText = resolved.error;
                        session->fatal.store(true);
                    }
                    return;
                }

                if (qEnvironmentVariableIsSet("LIVEWEB_DUMP_URL"))
                    std::fprintf(stderr, "[SOCIAL] variant: %s\n",
                                 qPrintable(resolved.stream.variantUrl));

                // DVR lag: feed the proxy a FRESH signed URL (they
                // age out in minutes) and play its delayed live window.
                // Lag 0 keeps the direct signed playlist.
                QString playlistUrl = resolved.stream.variantUrl;
                const qint64 lag = m_lagMs.load();
                if (lag > 0 && m_proxy) {
                    m_proxy->setSourceUrl(resolved.stream.variantUrl);
                    m_proxy->setLagMs(lag);
                    // hlsdemux gives up on the proxy's 503; wait for the
                    // first successful playlist fetch (1 s tick + fetch).
                    for (int i = 0; i < 100 && !m_proxy->ready()
                         && !session->stop.load() && !m_stop.load()
                         && !m_destroying.load(); ++i) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(100));
                    }
                    if (m_proxy->ready())
                        playlistUrl = m_proxy->url();
                }

                HlsPlayer player;
                HlsPlayer::Callbacks callbacks;
                callbacks.onFrame = [this, session](const QImage& image,
                                                    qint64 captureMs,
                                                    qint64 convertedMs) {
                    const qint64 now = monoMsNow();
                    session->gotFrame.store(true);
                    session->lastFrameMs.store(now);
                    qint64 expected = -1;
                    session->firstFrameMs.compare_exchange_strong(expected,
                                                                 now);
                    if (session->active.load())
                        acceptFrame(image, captureMs, convertedMs);
                };
                callbacks.onVideoSize = [this](QSize size) {
                    setVideoSize(size);
                };
                callbacks.onError = [this, session](const QString& text) {
                    if (text.contains(QLatin1String("stalled")))
                        session->stalled.store(true);
                    setLastError(text);
                };
                callbacks.onEos = [this] {
                    setLastError(QStringLiteral("HLS stream ended"));
                };
                callbacks.onTick = tick;

                player.play(playlistUrl, &session->stop, callbacks);
            }
            session->done.store(true);
        });
    };

    while (!m_stop.load() && !m_destroying.load()) {
        tick();

        // DVR lag change: the live pipeline cannot be rewound, so
        // the sessions restart at the proxy's new playlist edge.
        const qint64 lag = m_lagMs.load();
        if (lag != m_appliedLagMs) {
            m_appliedLagMs = lag;
            if (m_proxy)
                m_proxy->setLagMs(lag);
            for (auto* slot : {&cur, &next}) {
                if (*slot) {
                    (*slot)->stop.store(true);
                    if ((*slot)->thread.joinable())
                        (*slot)->thread.join();
                    slot->reset();
                }
            }
            failures = 0;
            quickRestart = true;
            std::fprintf(stderr, "[SOCIAL] lag -> %lld ms\n",
                         static_cast<long long>(lag));
        }

        if (!cur && !next) {
            if (!quickRestart && !waitFor(backoffMs(failures)))
                break;
            quickRestart = false;
            setState(Connecting);
            launch(cur);
            // The first session is the visible one: only a successor
            // starts muted behind the current picture.
            cur->active.store(true);
        }

        // The successor's first frame arrived: hand the picture over,
        // then retire the old session (its anchor is at the dead edge).
        if (next && !next->done.load() && next->firstFrameMs.load() >= 0) {
            next->active.store(true);
            if (cur) {
                cur->active.store(false);
                cur->stop.store(true);
                if (cur->thread.joinable())
                    cur->thread.join();
            }
            std::fprintf(stderr, "[SOCIAL] session handoff\n");
            failures = 0;
            cur = std::move(next);
        }

        // Warm the successor up while the current session still plays.
        if (rolling && cur && !next && !cur->done.load()
            && cur->firstFrameMs.load() >= 0
            && monoMsNow() - cur->firstFrameMs.load() > kRotateAfterMs) {
            std::fprintf(stderr, "[SOCIAL] next session warming up\n");
            launch(next);
        }

        // Reap a finished current session.
        if (cur && cur->done.load()) {
            if (cur->thread.joinable())
                cur->thread.join();
            if (cur->fatal.load()) {
                QString text = QStringLiteral("HLS stream is not live");
                {
                    std::lock_guard<std::mutex> lock(cur->textMutex);
                    if (!cur->fatalText.isEmpty())
                        text = cur->fatalText;
                }
                cur.reset();
                if (next) {
                    next->stop.store(true);
                    if (next->thread.joinable())
                        next->thread.join();
                    next.reset();
                }
                setErrorState(text);
                m_open.store(false);
                break;
            }
            if (cur->gotFrame.load()) {
                failures = 0;
                rolling = true;
                // The picture was up and then starved: the rendition is
                // too heavy for the link. Lower the cap for the next
                // session, 720 -> 480 -> 360, one step per stall.
                if (cur->stalled.load() && maxHeight > 360) {
                    maxHeight = maxHeight > 480 ? 480 : 360;
                    std::fprintf(stderr,
                                 "[SOCIAL] quality -> %dp after stall\n",
                                 maxHeight);
                }
            } else {
                ++failures;
                // A session that never produced a frame on this rendition
                // is as much a bandwidth verdict as a mid-stream stall:
                // step down so the retry has a chance on a slow link.
                if (maxHeight > 360) {
                    maxHeight = maxHeight > 480 ? 480 : 360;
                    std::fprintf(stderr,
                                 "[SOCIAL] quality -> %dp after empty start\n",
                                 maxHeight);
                }
            }
            cur.reset();
        }

        // A warm-up that died before its first frame is discarded; the
        // current session keeps playing and rotation retries later.
        if (next && next->done.load()) {
            if (next->thread.joinable())
                next->thread.join();
            if (!next->gotFrame.load())
                ++failures;
            next.reset();
        }

        if (!cur && !next)
            setState(Connecting);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    for (auto* slot : {&cur, &next}) {
        if (*slot) {
            (*slot)->stop.store(true);
            if ((*slot)->thread.joinable())
                (*slot)->thread.join();
            slot->reset();
        }
    }

    m_open.store(false);
}

} // namespace evision::social
