#include "video/FrameBusBridge.h"

#include "core/QtExecutor.h"
#include "video/VideoView.h"

#include <QImage>

namespace evision {
namespace {

constexpr int kTickMs = 33;
constexpr qint64 kFpsWindowMs = 1000;
// Side-table bound: frames no consumer picked up must not accumulate.
constexpr std::size_t kMaxPendingMeta = 64;

} // namespace

FrameBusBridge::FrameBusBridge(QObject* parent)
    : QObject(parent)
{
    // NO QObject parent (shutdown double free): the bus Entry holds a
    // shared_ptr copy, and queued pump tasks keep the Entry alive past
    // the bridge — so ownership belongs to shared_ptr only. With `this`
    // as parent, deleteChildren() and _M_dispose() each deleted the same
    // executor (fasttop abort on main-window close).
    m_guiExecutor = std::make_shared<QtExecutor>();
    core::SubscriptionOptions options;
    // The picture only needs the newest frame; coalescing keeps the GUI
    // executor from replaying a backlog after a repaint stall.
    options.policy = core::DropPolicy::LatestOnly;
    options.queueDepth = 2;
    options.priority = 10;
    options.executor = m_guiExecutor;
    m_guiSub = m_bus.subscribe(this, options);

    m_timer = new QTimer(this);
    m_timer->setInterval(kTickMs);
    QObject::connect(m_timer, &QTimer::timeout, this, [this] { tick(); });
    m_timer->start();
    m_windowClock.start();
}

FrameBusBridge::~FrameBusBridge()
{
    m_timer->stop();
    m_bus.unsubscribe(m_guiSub);
}

void FrameBusBridge::setSource(std::shared_ptr<FrameSource> src)
{
    m_source = std::move(src);
    ++m_epoch;
    m_lastSourceSeq = 0;
    m_lastCacheKey = 0;
    m_lastContentKey = 0;
    std::lock_guard lock(m_metaMutex);
    m_meta.clear();
}

void FrameBusBridge::addView(VideoView* view)
{
    if (view == nullptr || m_views.contains(view))
        return;
    m_views.append(view);
    QObject::connect(view, &QObject::destroyed, this, [this, view] {
        m_views.removeAll(view);
    });
}

void FrameBusBridge::removeView(VideoView* view)
{
    m_views.removeAll(view);
}

core::SubscriptionStats FrameBusBridge::guiStats() const
{
    return m_bus.stats(m_guiSub);
}

void FrameBusBridge::tick()
{
    if (!m_source)
        return;

    // The desk gate lives in the views (CONFIG = streaming off, local pause
    // keeps the last picture). Poll the source only while somebody wants a
    // picture, like the old per-view pull timer did.
    bool active = false;
    for (VideoView* v : m_views) {
        if (v && v->streaming() && !v->paused()) {
            active = true;
            break;
        }
    }
    if (!active)
        return;

    const Frame f = m_source->grabFrame();
    if (!f.valid || f.image.isNull())
        return;

    // A source hands out its latest frame to every pull; publish each
    // captured frame once (the same de-dupe the views used in pull mode).
    const qint64 cacheKey = static_cast<qint64>(f.image.cacheKey());
    const bool fresh = (f.sequence != 0 ? f.sequence != m_lastSourceSeq
                                        : cacheKey != m_lastCacheKey);
    if (!fresh)
        return;
    m_lastSourceSeq = f.sequence;
    m_lastCacheKey = cacheKey;

    publishFrame(f);

    ++m_windowFrames;
    const qint64 elapsed = m_windowClock.elapsed();
    if (elapsed >= kFpsWindowMs) {
        m_fps = double(m_windowFrames) * 1000.0 / double(elapsed);
        m_windowFrames = 0;
        m_windowClock.restart();
    }
}

void FrameBusBridge::publishFrame(const Frame& in)
{
    // ZERO-COPY publish (no memcpy in favor of DMA): the bus frame borrows
    // the source QImage's own pixels — no per-frame full-image memcpy on
    // the GUI thread. Every capture source hands out a NEW QImage per
    // frame (V4L2 conversion, decoder, MJPEG), so the owning shared_ptr below
    // keeps that buffer alive while the source moves on to the next one;
    // the still-picture source reuses ONE immutable QImage, which is
    // exactly what zero-copy wants. RGB32 is the GUI's native scanline;
    // a non-RGB32 source is converted once here.
    const QImage image = in.image.format() == QImage::Format_RGB32
                             ? in.image
                             : in.image.convertToFormat(QImage::Format_RGB32);
    const auto stride = static_cast<std::size_t>(image.bytesPerLine());
    const std::size_t size = stride * std::size_t(image.height());
    auto owner = std::make_shared<QImage>(image);

    auto frame = std::make_shared<core::Frame>();
    frame->buffer.type = core::MemoryType::Cpu;
    frame->buffer.cpu.data =
        reinterpret_cast<const std::byte*>(owner->constBits());
    frame->buffer.cpu.size = size;
    frame->buffer.cpu.owner = owner;
    frame->buffer.planes[0].stride = static_cast<std::uint32_t>(stride);
    frame->width = static_cast<std::uint32_t>(image.width());
    frame->height = static_cast<std::uint32_t>(image.height());
    frame->format = core::PixelFormat::BGRA32;   // QImage::Format_RGB32 layout
    frame->colorSpace = core::ColorSpace::SRGB;
    frame->colorRange = core::ColorRange::Full;
    frame->sequenceNumber = ++m_nextSequence;
    // Content identity, keyed by the SOURCE image: a still picture keeps one
    // serial across its synthetic 30 fps ticks (consumers skip re-analysis),
    // every decoded frame gets a fresh one. QImage cache keys are globally
    // unique and never reused, so a new frame can never alias an old serial.
    const qint64 contentKey = static_cast<qint64>(in.image.cacheKey());
    if (contentKey != m_lastContentKey) {
        m_lastContentKey = contentKey;
        ++m_contentSerial;
    }
    frame->contentSerial = m_contentSerial;
    frame->timestampNs = in.captureMs > 0
                             ? in.captureMs * 1'000'000
                             : in.timestampMs * 1'000'000;
    // Block boundary: publish stamp. Consumers subtract it from their
    // worker start to see their own queue wait.
    const qint64 publishedMs = monoMsNow();
    frame->publishedNs = publishedMs * 1'000'000;
    frame->sourceId = 1;
    frame->sourceEpoch = m_epoch;

    Meta meta;
    meta.objects = in.objects;
    meta.sequence = in.sequence;
    meta.timestampMs = in.timestampMs;
    meta.captureMs = in.captureMs;
    meta.dequeuedMs = in.dequeuedMs;
    meta.convertedMs = in.convertedMs;
    meta.grabMs = in.grabMs > 0 ? in.grabMs : in.deliveredMs;
    meta.publishedMs = publishedMs;
    // Open the per-frame trace BEFORE the bus hands the frame to any
    // consumer — a worker can record its queue span the moment the
    // publish returns, and the record must already exist.
    if (m_traceSink) {
        FrameMetaTrace trace;
        trace.busSequence = frame->sequenceNumber;
        trace.sourceSequence = in.sequence;
        trace.sourceEpoch = m_epoch;
        trace.captureMs = in.captureMs;
        trace.dequeuedMs = in.dequeuedMs;
        trace.convertedMs = in.convertedMs;
        trace.grabMs = meta.grabMs;
        trace.publishedMs = publishedMs;
        m_traceSink->framePublished(trace);
    }
    {
        std::lock_guard lock(m_metaMutex);
        m_meta.emplace(frame->sequenceNumber, std::move(meta));
        while (m_meta.size() > kMaxPendingMeta)
            m_meta.erase(m_meta.begin());
    }

    m_bus.publish(frame);
    ++m_published;
}

void FrameBusBridge::onFrame(std::shared_ptr<const core::Frame> frame)
{
    if (!frame || frame->format != core::PixelFormat::BGRA32
        || frame->cpuData() == nullptr)
        return;

    Meta meta;
    bool haveMeta = false;
    {
        std::lock_guard lock(m_metaMutex);
        const auto it = m_meta.find(frame->sequenceNumber);
        if (it != m_meta.end()) {
            meta = std::move(it->second);
            m_meta.erase(it);
            haveMeta = true;
        }
    }
    if (!haveMeta) {
        // The source was replaced between publish and delivery; the frame is
        // still valid pixels, but without objects/stamps it belongs to the
        // previous session — dropping it keeps the views consistent.
        ++m_missingMeta;
        return;
    }

    // Wrap the bus frame's borrowed pixels into the GUI image. Keeping the
    // whole core::Frame alive as the cleanup holder covers both memory
    // layouts (owned vector or borrowed producer buffer) and costs no copy —
    // still zero-copy on this side of the bus.
    auto holder = new std::shared_ptr<const core::Frame>(frame);
    const auto width = static_cast<int>(frame->width);
    const auto height = static_cast<int>(frame->height);
    const std::uint32_t stride = frame->buffer.planes[0].stride != 0
                                     ? frame->buffer.planes[0].stride
                                     : frame->width * 4u;
    QImage image(
        const_cast<uchar*>(reinterpret_cast<const uchar*>(frame->cpuData())),
        width, height, static_cast<qsizetype>(stride), QImage::Format_RGB32,
        [](void* info) {
            delete static_cast<std::shared_ptr<const core::Frame>*>(info);
        },
        holder);

    Frame out;
    out.image = image;
    out.timestampMs = meta.timestampMs;
    out.objects = std::move(meta.objects);
    out.valid = true;
    out.sequence = meta.sequence;
    out.busSequence = frame->sequenceNumber;
    out.captureMs = meta.captureMs;
    out.dequeuedMs = meta.dequeuedMs;
    out.convertedMs = meta.convertedMs;
    out.grabMs = meta.grabMs;
    out.publishedMs = meta.publishedMs;
    // The bus hand-off is the new "delivered to the GUI" stamp, so the
    // metrics segment includes the queueing the multi-consumer path adds.
    out.deliveredMs = monoMsNow();
    // The display branch starts at this stamp (bus queue ends).
    if (m_traceSink)
        m_traceSink->frameDelivered(frame->sequenceNumber, out.deliveredMs);

    for (VideoView* v : m_views) {
        if (!v || !v->streaming() || v->paused())
            continue;
        v->present(out);
    }
}

} // namespace evision
