#include "video/ImageFileFrameSource.h"

#include <QFileInfo>
#include <QImageReader>
#include <QTimer>

namespace evision {

namespace {
// Synthetic signal rate: fast enough to look like a camera, cheap enough
// that a still costs nothing (the pixels are re-used, only stamps move).
constexpr double kDefaultFps = 30.0;
constexpr double kMinFps = 1.0;
constexpr double kMaxFps = 120.0;

int intervalFor(double fps)
{
    return qMax(1, qRound(1000.0 / fps));
}
} // namespace

ImageFileFrameSource::ImageFileFrameSource(QObject* parent)
    : FrameSource(parent)
{
    ensureClock();
}

ImageFileFrameSource::ImageFileFrameSource(const QString& path, QObject* parent)
    : FrameSource(parent)
    , m_path(path)
{
    m_fps = kDefaultFps;
    ensureClock();
}

ImageFileFrameSource::~ImageFileFrameSource() = default;

void ImageFileFrameSource::ensureClock()
{
    if (m_clock != nullptr)
        return;
    // Precise: a stream clock that free-ran at coarse 5% granularity would
    // make the FPS metric wobble for no reason.
    m_clock = new QTimer(this);
    m_clock->setTimerType(Qt::PreciseTimer);
    QObject::connect(m_clock, &QTimer::timeout, this, &ImageFileFrameSource::onTick);
}

void ImageFileFrameSource::onTick()
{
    if (m_image.isNull())
        return;
    // One tick = one stream frame: bump the counter and stamp the capture
    // moment. grabFrame() reads these; the pixels never change.
    ++m_seq;
    m_tickMs = monoMsNow();
}

void ImageFileFrameSource::setFrameRate(double fps)
{
    m_fps = qBound(kMinFps, fps, kMaxFps);
    if (m_clock != nullptr && m_clock->isActive())
        m_clock->start(intervalFor(m_fps));
}

void ImageFileFrameSource::setActive(bool active)
{
    if (m_active == active)
        return;
    m_active = active;
    ensureClock();
    if (!active) {
        m_clock->stop();
        return;
    }
    if (isOpen()) {
        onTick();                          // resume with a frame NOW
        m_clock->start(intervalFor(m_fps));
    }
}

bool ImageFileFrameSource::open(const QString& spec)
{
    // Several views share one source: the binding's open("") is a no-op
    // while the picture is loaded. A NON-empty spec always re-loads (the
    // explicit "replace the picture" path).
    const bool forced = !spec.trimmed().isEmpty();
    if (!forced && isOpen())
        return true;
    const QString want = forced ? spec.trimmed() : m_path;
    if (want.isEmpty()) {
        m_error = QStringLiteral("No image file selected.");
        return false;
    }
    const QFileInfo info(want);
    if (!info.exists() || !info.isFile()) {
        m_error = QStringLiteral("Image file not found: %1").arg(want);
        return false;
    }
    // QImageReader picks the decoder by content; the explicit format hint
    // keeps error messages readable for unsupported extensions.
    QImageReader reader(want);
    reader.setAutoTransform(true);   // honour EXIF orientation (phone shots)
    const QImage image = reader.read();
    if (image.isNull()) {
        m_error = QStringLiteral("Cannot decode %1: %2")
                      .arg(want, reader.errorString());
        return false;
    }
    m_path = want;
    m_error.clear();
    // Normalize once: the presentation pipeline and the model tract both
    // want a plain RGB image, not a palette/16-bit variant.
    m_image = image.convertToFormat(QImage::Format_RGB32);
    // Start the synthetic stream: the clock origin is the first open, a
    // picture replacement just keeps the same clock running.
    if (m_streamStartMs == 0)
        m_streamStartMs = monoMsNow();
    ensureClock();
    // A parked source (desk gate) loads the picture without starting the
    // stream; setActive(true) resumes it.
    if (m_active) {
        m_clock->start(intervalFor(m_fps));
        onTick();   // the first frame is due NOW, not one interval later
    }
    return true;
}

void ImageFileFrameSource::close()
{
    if (m_clock != nullptr)
        m_clock->stop();
    m_image = QImage();
    m_error.clear();
    // m_seq keeps counting across close/open — VideoMetrics drops frames
    // whose sequence is not above the last one it saw, so a reset would
    // silence the first seconds of the next picture.
    m_streamStartMs = 0;
    m_tickMs = 0;
}

Frame ImageFileFrameSource::grabFrame()
{
    // The still is handed out on EVERY pull: several views and the model
    // tract may share one source, each consumer reading the same picture
    // (a one-shot hand-out starved every consumer but the first). Every
    // pull carries the CURRENT tick, so VideoView presents a new frame
    // per sequence while the metrics measure the synthetic stream.
    Frame f;
    if (m_image.isNull())
        return f;
    f.image = m_image;
    f.valid = true;
    f.sequence = m_seq;
    // timestampMs = stream clock (ms since open), the same meaning a video
    // file gives it; capture/converted are the tick's monotonic stamp.
    const qint64 tick = m_tickMs > 0 ? m_tickMs : monoMsNow();
    f.timestampMs = tick - m_streamStartMs;
    f.captureMs = tick;
    f.convertedMs = tick;
    f.deliveredMs = monoMsNow();
    return f;
}

} // namespace evision
