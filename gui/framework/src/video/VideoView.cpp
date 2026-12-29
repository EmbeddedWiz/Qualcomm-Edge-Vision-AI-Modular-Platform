#include "video/VideoView.h"
#include "theme/Theme.h"

#include <QImage>
#include <QPainter>
#include <QPen>
#include <QRegion>
#include <QTime>
#include <QTimer>
#include <QElapsedTimer>

namespace evision {
namespace {

// ROI frame + chips, mapped from source pixels into the displayed image
// rect: "ID: 042  0.96" above the box, the class chip below it; the
// TARGET detection turns green with a "Target ✓" chip, every other one
// stays blue (Accent). The tracker's trail (a fading centre path under
// the boxes) and the tentative style (dashed, muted: ByteTrack has not
// confirmed the id yet). `onlyTarget` = the selective mode: every
// detection stays in memory, but only the chosen target is painted;
// with no target nothing is drawn at all.
void drawObjects(QPainter& p, const QRect& target, const QSize& src,
                 const QVector<TrackedObject>& objects, int targetReIdId,
                 int targetId, bool trailsOn, bool onlyTarget)
{
    if (objects.isEmpty() || src.isEmpty())
        return;
    const double sx = target.width() / double(src.width());
    const double sy = target.height() / double(src.height());
    p.setFont(Theme::dataFont(8));
    const QFontMetrics fm(p.font());

    // Identity-first target match. A known ReID Object ID wins and
    // survives the ByteTrack id changing (the loop boundary); a
    // detection whose Object ID is not assigned yet still answers to
    // the track id it was picked on.
    auto isTargetDet = [targetReIdId, targetId](const TrackedObject& o) {
        if (targetReIdId > 0)
            return o.reIdObjectId == targetReIdId
                   || (o.reIdObjectId == 0 && targetId >= 0
                       && o.objectId == targetId);
        return targetId >= 0 && o.objectId == targetId;
    };

    auto chip = [&p, &fm](const QPoint& topLeft, const QString& text,
                          const QColor& face, const QColor& ink) {
        const int w = fm.horizontalAdvance(text) + 10;
        const int h = fm.height() + 2;
        const QRect r(topLeft.x(), topLeft.y(), w, h);
        p.setPen(Qt::NoPen);
        p.setBrush(face);
        p.drawRoundedRect(r, 2, 2);
        p.setPen(ink);
        p.drawText(r, Qt::AlignCenter, text);
        return r;
    };

    // Trails first so the boxes sit on top. Oldest segment faintest.
    if (trailsOn) {
        for (const TrackedObject& o : objects) {
            const bool isTarget = isTargetDet(o);
            if (onlyTarget && !isTarget)
                continue;
            if (o.trail.size() < 2)
                continue;
            const QColor base = isTarget ? QColor(Theme::Person)
                                         : QColor(Theme::Accent);
            const int n = o.trail.size();
            QPointF prev(target.x() + o.trail[0].x() * sx,
                         target.y() + o.trail[0].y() * sy);
            for (int i = 1; i < n; ++i) {
                const QPointF cur(target.x() + o.trail[i].x() * sx,
                                  target.y() + o.trail[i].y() * sy);
                QColor seg = base;
                seg.setAlphaF(0.12 + 0.7 * double(i) / double(n));
                p.setPen(QPen(seg, 1.6, Qt::SolidLine, Qt::RoundCap));
                p.drawLine(prev, cur);
                prev = cur;
            }
        }
    }

    for (const TrackedObject& o : objects) {
        const bool isTarget = isTargetDet(o);
        if (onlyTarget && !isTarget)
            continue;
        const bool tentative = o.phase == TrackPhase::Tentative;
        const QColor c = tentative
                             ? QColor(Theme::TextDim)
                             : isTarget ? QColor(Theme::Person)
                                        : QColor(Theme::Accent);
        const QRectF b = QRectF(target.x() + o.box.x() * sx,
                                target.y() + o.box.y() * sy,
                                o.box.width() * sx,
                                o.box.height() * sy);
        // One-pixel edges for every box, the target included: the frame
        // must mark the object without covering the image around it.
        p.setPen(tentative ? QPen(c, 1.0, Qt::DashLine) : QPen(c, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRect(b);

        // Top chip. With ReID active the PRIMARY id is the persistent
        // Object id ("O:012 ✓ 0.87" matched, "O:012 ? 0.61" uncertain
        // refusal, "O:012 new") — it survives replay loops, while the
        // ByteTrack id (TrackedObject::objectId) restarts nothing and
        // grows every loop, so it follows as a diagnostic "#101".
        // Without ReID the chip stays "ID: 042  0.96" (+" new" for a
        // tentative track the tracker has not confirmed yet).
        QString top;
        if (o.reIdObjectId > 0) {
            const QString id = QStringLiteral("%1").arg(o.reIdObjectId, 3,
                                                        10, QLatin1Char('0'));
            switch (o.reIdState) {
            case ReIdState::Matched:
                top = QStringLiteral("O:%1 ✓ %2").arg(id).arg(
                    double(o.reIdSimilarity), 0, 'f', 2);
                break;
            case ReIdState::Uncertain:
                top = QStringLiteral("O:%1 ? %2").arg(id).arg(
                    double(o.reIdSimilarity), 0, 'f', 2);
                break;
            case ReIdState::New:
                top = QStringLiteral("O:%1 new").arg(id);
                break;
            default:
                top = QString::number(o.confidence, 'f', 2);
                break;
            }
            if (o.objectId > 0)
                top += QStringLiteral("  #%1").arg(o.objectId);
        } else {
            top = QString::number(o.confidence, 'f', 2);
            if (o.objectId > 0)
                top = QStringLiteral("ID: %1  ").arg(o.objectId, 3, 10,
                                                     QLatin1Char('0')) + top;
            if (tentative)
                top += QStringLiteral(" new");
        }
        chip(QPoint(int(b.left()), int(b.top()) - fm.height() - 3), top,
             c, QColor(Theme::Bg));

        // Bottom chip: the class name, or "Target ✓" on the target box.
        const QString bottom = isTarget ? QStringLiteral("Target ✓")
                                        : o.label.section(QLatin1Char(' '), 0, 0);
        chip(QPoint(int(b.left()), int(b.bottom()) + 2),
             bottom.isEmpty() ? QStringLiteral("Object") : bottom, c,
             QColor(Theme::Bg));
    }
}

// Display-side brightness/contrast/saturation (a LUT + per-pixel blend),
// all 0 = identity (no copy). Only ever applied to the LAST image —
// the source pipeline is untouched (same split as zoom).
QImage adjustImage(const QImage& in, int b, int c, int s)
{
    if ((b | c | s) == 0 || in.isNull())
        return in;
    QImage img = in.convertToFormat(QImage::Format_RGB32);
    const double cf = qBound(0.0, 1.0 + c / 100.0, 3.0);   // contrast factor
    const int off = qRound(b * 255.0 / 100.0);             // brightness shift
    const double sf = qBound(0.0, 1.0 + s / 100.0, 3.0);   // saturation factor
    quint8 lut[256];
    for (int i = 0; i < 256; ++i) {
        const int v = int((i - 128.0) * cf + 128.0 + off);
        lut[i] = static_cast<quint8>(qBound(0, v, 255));
    }
    for (int y = 0; y < img.height(); ++y) {
        QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < img.width(); ++x) {
            const QRgb q = row[x];
            int R = lut[qRed(q)], G = lut[qGreen(q)], B = lut[qBlue(q)];
            if (sf != 1.0) {
                const double lum = 0.299 * R + 0.587 * G + 0.114 * B;
                R = int(qBound(0.0, lum + (R - lum) * sf, 255.0));
                G = int(qBound(0.0, lum + (G - lum) * sf, 255.0));
                B = int(qBound(0.0, lum + (B - lum) * sf, 255.0));
            }
            row[x] = qRgba(R, G, B, qAlpha(q));
        }
    }
    return img;
}
} // namespace

VideoView::VideoView(QWidget* parent)
    : QWidget(parent)
{    setObjectName(QStringLiteral("evisionVideoView"));
    setMinimumSize(240, 135);
    // Pull mode: ~30 fps from the source. A YOLOv8 backend that pushes
    // finished frames via present() can leave the source null.
    m_timer = new QTimer(this);
    m_timer->setInterval(33);
    m_timerDebug = new QElapsedTimer;
    m_timerDebug->start();
    // showSwitching() fallback: a dead source must not leave the notice
    // forever — after 5 s the normal NO SIGNAL / PAUSED body returns.
    m_switchTimer = new QTimer(this);
    m_switchTimer->setSingleShot(true);
    m_switchTimer->setInterval(5000);
    QObject::connect(m_switchTimer, &QTimer::timeout, this, [this] {
        if (m_switching.isEmpty())
            return;
        m_switching.clear();
        update();
    });
    QObject::connect(m_timer, &QTimer::timeout, this, [this] {
        // Debug tick timer (the Linux-port hook): the console qDebug
        // output was removed (it spammed the host console); restart()
        // stays so the elapsed measurement still runs if the port agent
        // re-instruments it.
        m_timerDebug->restart();
        // Local pause (toolbar ⏸): the timer keeps ticking but the
        // grab is skipped, so the last frame stays on screen and the
        // source clock does not run ahead of the display.
        // A source that has nothing NEW (video frame-rate slower than the
        // pull clock, capture gap) returns an invalid frame — presenting it
        // would wipe the last picture ("NO SIGNAL" flicker), so only valid
        // frames land.
        //
        // Several views may share ONE source (the desk allows more than
        // one video window). File sources hand out their latest frame to
        // whoever pulls, so a per-view "already shown" check is what keeps
        // the frame counter honest: a still (sequence 0) presents ONCE per
        // view via its image identity, a video frame once per sequence.
        if (m_source && !m_paused) {
            const Frame f = m_source->grabFrame();
            const bool fresh =
                f.sequence != 0 ? f.sequence != m_lastDisplayedSeq
                                : (m_frame.image.isNull() ||
                                   f.image.cacheKey() !=
                                       m_frame.image.cacheKey());
            if (f.valid && fresh)
                present(f);
        }
    });
}

VideoView::~VideoView()
{
    m_timer->stop();
    delete m_timerDebug;
    if (m_source && m_source.use_count() == 1)
        m_source->close();
}

void VideoView::setSource(std::shared_ptr<FrameSource> src)
{
    m_timer->stop();
    if (m_source && m_source != src && m_source.use_count() == 1)
        m_source->close();

    m_source = std::move(src);
    if (m_source && !m_source->open(QStringLiteral(""))) {
        // A real backend can fail to open (busy device, missing file).
        // Do not keep a half-open source: show the NO SIGNAL state.
        m_source.reset();
        m_frame = Frame{};
    }
    // Pull-timer gate: start()/stop() only. NEVER start(bool) — the
    // bool would convert to an int and start(0) means "run at 0 ms
    // intervals", i.e. the timer keeps spinning full-speed instead of
    // stopping (this once made the CONFIG desk stream live).
    if (m_streaming && m_source != nullptr)
        m_timer->start();      // 33 ms interval set in the ctor
    else
        m_timer->stop();
    update();
}

void VideoView::setStreaming(bool on)
{
    if (m_streaming == on)
        return;
    m_streaming = on;
    if (on && m_source != nullptr)
        m_timer->start();      // 33 ms interval set in the ctor
    else
        m_timer->stop();
    if (!on) {
        // CONFIG desk (stream OFF = video not running): drop the last
        // frame so the body shows the calm "STREAM PAUSED" placeholder
        // instead of a frozen detection scene that would read as a live
        // video (the online stream runs only in the WORKING desk).
        m_frame = Frame{};
        clearDetectionOverlay();
    }
    update();
}

void VideoView::present(const Frame& frame)
{
    // The first real frame of the new source ends the switching notice.
    if (frame.valid && !m_switching.isEmpty()) {
        m_switching.clear();
        if (m_switchTimer)
            m_switchTimer->stop();
    }
    m_frame = frame;
    m_display = adjustImage(frame.image, m_adjB, m_adjC, m_adjS);
    update();
    emit frameShown(frame);
}

void VideoView::setAdjust(int brightness, int contrast, int saturation)
{
    m_adjB = qBound(-100, brightness, 100);
    m_adjC = qBound(-100, contrast, 100);
    m_adjS = qBound(-100, saturation, 100);
    if (m_frame.valid)
        m_display = adjustImage(m_frame.image, m_adjB, m_adjC, m_adjS);
    update();
}

void VideoView::setOverlayOn(bool on)
{
    if (m_overlayOn == on)
        return;
    m_overlayOn = on;
    update();
}

void VideoView::setTargetIdentity(int reIdId, int trackId)
{
    const int oid = reIdId > 0 ? reIdId : 0;
    const int tid = trackId >= 0 ? trackId : -1;
    if (m_targetReIdId == oid && m_targetId == tid)
        return;
    m_targetReIdId = oid;
    m_targetId = tid;
    update();
}

void VideoView::setSelectiveBoxes(bool on)
{
    // Selective mode: detections stay in the overlay (objectAt keeps
    // working) but only the chosen target is painted.
    if (m_selectiveBoxes == on)
        return;
    m_selectiveBoxes = on;
    update();
}

void VideoView::setHudOn(bool on)
{
    if (m_hudOn == on)
        return;
    m_hudOn = on;
    update();
}

void VideoView::setDetectionOverlay(const QVector<TrackedObject>& objects,
                                    quint64 busSequence, qint64 stampMs)
{
    // A prediction for a frame this view has already moved past (older bus
    // sequence) must not repaint older boxes over a newer picture.
    if (busSequence < m_overlaySeq)
        return;
    m_overlayObjects = objects;
    m_overlaySeq = busSequence;
    m_overlayStampMs = stampMs;
    update();
}

void VideoView::clearDetectionOverlay()
{
    if (m_overlayObjects.isEmpty() && m_overlaySeq == 0)
        return;
    m_overlayObjects.clear();
    m_overlaySeq = 0;
    m_overlayStampMs = 0;
    update();
}

void VideoView::setPaused(bool on)
{
    if (m_paused == on)
        return;
    m_paused = on;
    update();
}

void VideoView::setSourceOnline(bool on)
{
    if (m_online == on)
        return;
    m_online = on;
    update();
}

void VideoView::showSwitching(const QString& text)
{
    m_switching = text.trimmed();
    // The previous source's picture must not linger behind the notice, and
    // neither must its detections (they describe the old scene).
    m_frame = Frame{};
    m_display = QImage();
    clearDetectionOverlay();
    if (m_switchTimer) {
        if (m_switching.isEmpty())
            m_switchTimer->stop();
        else
            m_switchTimer->start();   // 5 s, single shot (the ctor)
    }
    update();
}

void VideoView::setZoom(double z)
{
    m_zoom = qBound(0.25, z, 16.0);
    update();
}

void VideoView::setAimCursor(bool on)
{
    if (m_aimOn == on)
        return;
    m_aimOn = on;
    if (!on)
        m_aimPos = QPoint(-1, -1);
    update();
}

void VideoView::setAimPosition(const QPoint& pos)
{
    // The host frame forwards the pointer on every hover move. Off or
    // unchanged = nothing to repaint (the moving cross is cheap, the
    // standing video stream repaints anyway).
    if (!m_aimOn || m_aimPos == pos)
        return;
    const QPoint old = m_aimPos;
    m_aimPos = pos;
    // Redraw only the two hairline strips of the old and the new cross:
    // the painter is clipped to the update region, so the freshly
    // painted image in those strips shows/hides the cross correctly.
    QRegion dirty;
    for (const QPoint& q : {old, pos}) {
        if (q.x() < 0 || q.y() < 0)
            continue;
        dirty += QRect(0, q.y(), width(), 1);
        dirty += QRect(q.x(), 0, 1, height());
    }
    if (!dirty.isEmpty())
        update(dirty);
}

void VideoView::paintEvent(QPaintEvent* e)
{
    QPainter p(this);
    p.fillRect(rect(), Theme::Bg);

    // A source switch is in flight: the old picture is gone and the body
    // says so until the first valid frame lands.
    if (!m_switching.isEmpty()) {
        p.setPen(Theme::TextDim);
        p.setFont(Theme::uiFont(9));
        p.drawText(rect(), Qt::AlignCenter, m_switching);
        return;
    }

    if (!m_frame.valid || m_frame.image.isNull()) {
        // Gate closed: an explicit stream pause (host API, e.g. a real
        // YOLO backend between runs). "NO SIGNAL" would read as broken;
        // a paused stream says so plainly.
        if (!m_streaming) {
            p.setPen(Theme::TextDim);
            p.setFont(Theme::uiFont(9));
            p.drawText(rect(), Qt::AlignCenter, QStringLiteral("STREAM PAUSED"));
        } else if (m_paused) {
            p.setPen(Theme::TextDim);
            p.setFont(Theme::uiFont(9));
            p.drawText(rect(), Qt::AlignCenter, QStringLiteral("PAUSED"));
        } else {
            // Gate open but no frame yet (source not open / no data).
            p.setPen(Theme::TextDim);
            p.setFont(Theme::uiFont(9));
            p.drawText(rect(), Qt::AlignCenter, QStringLiteral("NO SIGNAL"));
        }
        return;
    }

    const bool newFrame = updateDisplayMetrics();
    // Measure the picture layer itself. The overall paintEvent time
    // (row 8.1 fps on the busy desk) also covers the HUD, text and Qt's
    // own flush; the trace wants exactly this frame's drawing cost.
    const qint64 paintStartMs = monoMsNow();
    paintContent(p, rect());
    if (newFrame) {
        const qint64 paintEndMs = monoMsNow();
        emit framePainted(m_frame, paintStartMs, double(paintEndMs - paintStartMs));
    }

    // AIM CROSSHAIR: the reticle KEEPS its old type — the same 32 px
    // cross centred on the pointer — but the rendering is a true
    // inversion: difference against white flips the picture pixels under
    // every hairline, so the aim owns no colour and cannot blend into a
    // bright sky or a dark object. Drawn LAST, over picture, boxes and
    // HUD.
    if (m_aimOn && m_aimPos.x() >= 0 && m_aimPos.y() >= 0) {
        constexpr int kArm = 16;   // the old 32 px reticle extent
        const QPoint c = m_aimPos;
        p.save();
        p.setCompositionMode(QPainter::CompositionMode_Difference);
        p.setPen(QPen(QColor(255, 255, 255), 1));
        p.drawLine(c.x() - kArm, c.y(), c.x() + kArm, c.y());
        p.drawLine(c.x(), c.y() - kArm, c.x(), c.y() + kArm);
        p.restore();
    }
}

// Display end of the video-path metrics: one emit per NEW source frame
// (repaints of the same frame skip). Runs right before the paint so the
// HUD drawn by paintContent shows the fresh FPS.
bool VideoView::updateDisplayMetrics()
{
    if (m_frame.sequence == 0 || m_frame.sequence == m_lastDisplayedSeq)
        return false;
    m_lastDisplayedSeq = m_frame.sequence;
    Frame shown = m_frame;
    shown.shownMs = monoMsNow();
    // HUD FPS: a one-second sliding window of painted source frames.
    ++m_fpsFrames;
    if (m_fpsWindowStart == 0)
        m_fpsWindowStart = shown.shownMs;
    const qint64 winMs = shown.shownMs - m_fpsWindowStart;
    if (winMs >= 1000) {
        m_dispFps = double(m_fpsFrames) * 1000.0 / double(winMs);
        m_fpsFrames = 0;
        m_fpsWindowStart = shown.shownMs;
    }
    emit frameDisplayed(shown);
    return true;
}

// The picture layer shared by paintEvent and snapshotImage(): image,
// pause badge, detection overlay, HUD — all laid out against `view`.
void VideoView::paintContent(QPainter& p, const QRect& view) const
{
    // Zoom-aware aspect-fit (fittedRect): m_zoom == 1.0 is the plain
    // aspect-fit; >1.0 crops (the painter clips to the widget rect —
    // nothing escapes the 2 px bodyless inset) and <1.0 letterboxes
    // more. Overlay boxes are mapped through the SAME final transform
    // so they stay glued to the image at any zoom.
    const QImage& shown = m_display.isNull() ? m_frame.image : m_display;
    const QSize src = shown.size();
    const QRect target = fittedRect(view);

    p.drawImage(target, shown,
                QRectF(0, 0, src.width(), src.height()));

    if (m_paused) {
        // Local pause (toolbar ⏸): the last frame stays on screen; the
        // badge says so plainly (distinct from the host "STREAM
        // PAUSED" placeholder above).
        p.setPen(QColor(255, 255, 255, 200));
        QFont f = Theme::uiFont(10);
        f.setBold(true);
        p.setFont(f);
        p.drawText(QRect(target.left() + 6, target.top() + 6, 200, 20),
                   Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("PAUSED"));
    }

    if (m_overlayOn) {
        drawObjects(p, target, src, m_frame.objects, m_targetReIdId,
                    m_targetId, m_trailsOn, m_selectiveBoxes);
        // Independent YOLO prediction: drawn over the frame's own objects
        // (a live source carries none) until it goes stale (2 s) — a dead
        // inference thread must not leave boxes glued to the picture.
        const bool fresh = !m_overlayObjects.isEmpty()
                           && monoMsNow() - m_overlayStampMs < 2000;
        if (fresh)
            drawObjects(p, target, src, m_overlayObjects, m_targetReIdId,
                        m_targetId, m_trailsOn, m_selectiveBoxes);
        if (m_hudOn)
            paintHud(p, target, fresh ? m_overlayObjects : m_frame.objects);
    }
}

// The zoom-aware aspect-fit rect of the picture inside `view`. Integer
// centering offset from the view origin, NOT QRect::center(): center()
// of an even width sits half a pixel left/below, which would shave a
// column/row off a picture that exactly fills the view (the snapshot
// test caught 638x360 for a 320-wide window).
QRect VideoView::fittedRect(const QRect& view) const
{
    const QImage& shown = m_display.isNull() ? m_frame.image : m_display;
    const QSize fitArea(qMax(1, int(view.width() * m_zoom)),
                        qMax(1, int(view.height() * m_zoom)));
    const QSize fit = shown.size().scaled(fitArea, Qt::KeepAspectRatio);
    return QRect(view.x() + (view.width() - fit.width()) / 2,
                 view.y() + (view.height() - fit.height()) / 2,
                 fit.width(), fit.height());
}

// Click-to-target hit test: the box DRAWN under the point, exactly
// where the painter put it (fittedRect — zoom, aspect fit, centering,
// letterbox). The scan walks the same two lists
// paintContent draws: the frame's own detections and, while fresh, the
// independent YOLO prediction.
int VideoView::objectAt(const QPoint& viewPos) const
{
    TrackedObject hit;
    return objectInfoAt(viewPos, hit) ? hit.objectId : -1;
}

bool VideoView::objectInfoAt(const QPoint& viewPos, TrackedObject& out) const
{
    if (!m_overlayOn)
        return false;
    const QImage& shown = m_display.isNull() ? m_frame.image : m_display;
    const QSize src = shown.size();
    const QRect view = rect();
    if (src.isEmpty() || view.isEmpty())
        return false;
    const QRect target = fittedRect(view);
    // Letterbox / padding is not part of the picture: an empty click.
    if (!target.contains(viewPos))
        return false;

    const double sx = target.width() / double(src.width());
    const double sy = target.height() / double(src.height());
    const bool fresh = !m_overlayObjects.isEmpty()
                       && monoMsNow() - m_overlayStampMs < 2000;

    const TrackedObject* best = nullptr;
    double bestArea = 0.0;
    auto scan = [&](const QVector<TrackedObject>& objects) {
        for (const TrackedObject& o : objects) {
            // Untracked: no id could name one row in Detected Objects
            // (every box would share "0"), so it cannot be a target.
            if (o.objectId <= 0)
                continue;
            const QRectF box(target.x() + o.box.x() * sx,
                             target.y() + o.box.y() * sy,
                             o.box.width() * sx,
                             o.box.height() * sy);
            if (!box.contains(QPointF(viewPos)))
                continue;
            // Overlapping boxes: the smallest one is the innermost
            // (nearest) object under the cursor.
            const double area = box.width() * box.height();
            if (!best || area < bestArea) {
                best = &o;
                bestArea = area;
            }
        }
    };
    scan(m_frame.objects);
    if (fresh)
        scan(m_overlayObjects);
    if (!best)
        return false;
    out = *best;
    return true;
}

// Snapshot (⊞): re-render the on-screen composition at native density.
// The saved pixel grid is the VISIBLE part of the source picture — one
// saved pixel per source pixel, so a window smaller than the picture no
// longer loses detail (the old ⊞ saved only the raw frame without the
// shown overlay/zoom, and users read that as "does not work") and a
// window larger than it cannot invent pixels (no artificial upscale).
QImage VideoView::snapshotImage() const
{
    if (!m_switching.isEmpty() || !m_frame.valid || m_frame.image.isNull())
        return {};
    const QImage& shown = m_display.isNull() ? m_frame.image : m_display;
    const QSize src = shown.size();
    const QRect view = rect();
    if (src.isEmpty() || view.isEmpty())
        return {};

    // Same integer centering as paintContent (fittedRect).
    const QRect target = fittedRect(view);
    const QRect visible = target.intersected(view);
    if (visible.isEmpty())
        return {};

    // Source pixels per screen pixel, per axis. The fitted target rect is
    // integer-sized, so the two ratios differ by a fraction of a pixel —
    // drawImage stretches the source into exactly that rect, and the
    // snapshot must use the sane per-axis mapping (one shared ratio would
    // lose a row: 960x540 picture -> 960x539 file).
    const double sx = double(src.width()) / double(target.width());
    const double sy = double(src.height()) / double(target.height());
    const QSize outSize(qMax(1, int(qRound(visible.width() * sx))),
                        qMax(1, int(qRound(visible.height() * sy))));
    QImage img(outSize, QImage::Format_RGB32);
    img.fill(Theme::Bg);
    QPainter p(&img);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    // Map screen coordinates to the saved native grid and repaint the
    // very same content the window shows.
    p.scale(sx, sy);
    p.translate(-visible.topLeft());
    paintContent(p, view);
    p.end();
    return img;
}

// ROI HUD: FPS + latency top-left, LIVE top-right, the ROI Mode hint
// bottom-left, and the Tracking Target panel bottom-right when the
// target row is present.
void VideoView::paintHud(QPainter& p, const QRect& frameRect,
                         const QVector<TrackedObject>& objects) const
{
    auto pill = [&p](const QRect& r, const QColor& face, qreal radius) {
        p.setPen(Qt::NoPen);
        p.setBrush(face);
        p.drawRoundedRect(QRectF(r), radius, radius);
    };
    const QColor panel(0, 0, 0, 165);
    const QFont small = Theme::uiFont(8);
    const QFontMetrics fm(small);
    p.setFont(small);

    // Top-left: "FPS: 32.4   Latency: 28.7 ms".
    double latency = 0.0;
    if (m_frame.captureMs > 0) {
        const qint64 now = monoMsNow();
        if (now > m_frame.captureMs && now - m_frame.captureMs < 10000)
            latency = double(now - m_frame.captureMs);
    }
    const QString stats = QStringLiteral("FPS: %1   Latency: %2 ms")
        .arg(QString::number(m_dispFps, 'f', 1))
        .arg(QString::number(latency, 'f', 1));
    const QRect statsRect(frameRect.left() + 6, frameRect.top() + 6,
                          fm.horizontalAdvance(stats) + 14,
                          fm.height() + 6);
    pill(statsRect, panel, 3);
    p.setPen(QColor(Theme::Text));
    p.drawText(statsRect, Qt::AlignCenter, stats);

    // Top-right: red dot + LIVE — ONLINE sources only (a video file or
    // still picture is offline, so there is no LIVE badge).
    if (m_online) {
        const QString live = QStringLiteral("LIVE");
        const int liveW = fm.horizontalAdvance(live) + 34;
        const QRect liveRect(frameRect.right() - 6 - liveW,
                             frameRect.top() + 6, liveW, fm.height() + 6);
        pill(liveRect, panel, 3);
        const bool running = m_streaming && !m_paused;
        p.setBrush(running ? QColor(Theme::Alert) : QColor(Theme::TextDim));
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(liveRect.left() + 10,
                              liveRect.center().y()), 3.5, 3.5);
        p.setPen(running ? QColor(Theme::Text) : QColor(Theme::TextDim));
        p.drawText(liveRect.adjusted(18, 0, 0, 0), Qt::AlignVCenter,
                   running ? live : QStringLiteral("PAUSED"));
    }

    // Bottom-left: ROI Mode hint.
    const QString roi = QStringLiteral("▱ ROI Mode (Drag to select)");
    const QRect roiRect(frameRect.left() + 6,
                        frameRect.bottom() - 6 - (fm.height() + 6),
                        fm.horizontalAdvance(roi) + 14, fm.height() + 6);
    pill(roiRect, panel, 3);
    p.setPen(QColor(Theme::TextDim));
    p.drawText(roiRect, Qt::AlignCenter, roi);

    // Bottom-right: Tracking Target panel for the marked detection.
    // Identity-first: the persistent Object ID names the person, the
    // track id is only the fallback while it is unassigned.
    auto isTgt = [this](const TrackedObject& o) {
        if (m_targetReIdId > 0)
            return o.reIdObjectId == m_targetReIdId
                   || (o.reIdObjectId == 0 && m_targetId >= 0
                       && o.objectId == m_targetId);
        return m_targetId >= 0 && o.objectId == m_targetId;
    };
    const TrackedObject* tgt = nullptr;
    if (m_targetId >= 0 || m_targetReIdId > 0) {
        for (const TrackedObject& o : objects) {
            if (isTgt(o)) {
                tgt = &o;
                break;
            }
        }
    }
    if (!tgt)
        return;
    const QString l1 = QStringLiteral("Tracking Target");
    const QString l2 = m_targetReIdId > 0
                           ? QStringLiteral("Object ID: %1  Track: %2").arg(
                                 m_targetReIdId, 3, 10, QLatin1Char('0'))
                                 .arg(tgt->objectId, 3, 10,
                                      QLatin1Char('0'))
                           : QStringLiteral("Track ID: %1").arg(
                                 m_targetId, 3, 10, QLatin1Char('0'));
    const QString l3 = QStringLiteral("Re-ID Score: %1").arg(
        QString::number(tgt->confidence, 'f', 2));
    const QString l4 = QStringLiteral("Last Seen: %1").arg(
        QTime::currentTime().toString(QStringLiteral("HH:mm:ss")));
    const QStringList lines{l1, l2, l3, l4};
    int w = 0;
    for (const QString& s : lines)
        w = qMax(w, fm.horizontalAdvance(s));
    const int lh = fm.height() + 3;
    const QRect tp(frameRect.right() - 6 - (w + 24),
                   frameRect.bottom() - 6 - (lh * lines.size() + 12),
                   w + 24, lh * lines.size() + 12);
    pill(tp, panel, 4);
    p.setBrush(QColor(Theme::Person));
    p.setPen(Qt::NoPen);
    p.drawEllipse(QPointF(tp.left() + 10, tp.top() + 6 + lh / 2.0),
                  3.5, 3.5);
    p.setPen(QColor(Theme::Person));
    p.drawText(QRect(tp.left() + 18, tp.top() + 6, tp.width() - 20, lh),
               Qt::AlignVCenter, l1);
    p.setPen(QColor(Theme::TextDim));
    for (int i = 1; i < lines.size(); ++i)
        p.drawText(QRect(tp.left() + 10, tp.top() + 6 + i * lh,
                         tp.width() - 14, lh),
                   Qt::AlignVCenter, lines[i]);
}

} // namespace evision
