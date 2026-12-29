#include "metrics/PercentileChartView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QButtonGroup>
#include <QDateTime>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>
#include <limits>

namespace evision {

namespace {
constexpr int kMinBars = 4;
constexpr int kMaxBars = 1500;
constexpr int kDefaultBars = 60;
// The four header timeframes in ms: 1m / 5m / 15m / 1h.
const qint64 kTimeframes[4] = {60000, 300000, 900000, 3600000};
const char* kTfLabels[4] = {"1m", "5m", "15m", "1h"};

WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}

} // namespace

// ------------------------------------------------------------------ #
PercentileChartView::PercentileChartView(const QString& title,
                                         const QString& stage,
                                         LatencyMonitor* monitor,
                                         QWidget* parent)
    : PercentileChartView(title, QStringList{stage}, monitor, parent)
{
}

PercentileChartView::PercentileChartView(const QString& title,
                                         const QStringList& stages,
                                         LatencyMonitor* monitor,
                                         QWidget* parent)
    : QWidget(parent)
    , m_stages(stages)
    , m_stage(stages.value(0))
    , m_monitor(monitor)
{
    setContentsMargins(0, 0, 0, 0);
    setMouseTracking(true);
    setMinimumSize(220, 104);

    // UNIFIED HEADER: no title row of its own — the frame's 26 px band
    // carries [title] … [extras] [–][×]. This view exposes the action
    // row below through HeaderExtrasProvider.
    Q_UNUSED(title);

    m_stageLabel = new QLabel(m_stage, this);
    m_stageLabel->setFont(Theme::uiFont(8));
    m_stageLabel->setStyleSheet(
        QStringLiteral("color: %1;").arg(Theme::TextDim.name()));
    if (m_stages.size() > 1) {
        // The block selector: the caption carries a chevron and opens a
        // menu of the monitored stages (one window holds the whole
        // pipeline breakdown).
        m_stageLabel->setText(m_stage + QStringLiteral(" ▾"));
        m_stageLabel->setCursor(Qt::PointingHandCursor);
        m_stageLabel->setToolTip(QStringLiteral("Switch the measured block"));
    }

    const QString btnStyle = QStringLiteral(
        "QPushButton { background: %1; border: 1px solid %2; color: %3;"
        " border-radius: 2px; padding: 0px 4px; }"
        "QPushButton:hover { background: %4; }"
        "QPushButton:pressed { background: %5; }")
        .arg(Theme::Panel2.name(), Theme::Border.name(), Theme::Text.name(),
             Theme::Panel.name(), Theme::Bg.name());
    const QString chipStyle = btnStyle + QStringLiteral(
        "QPushButton:checked { background: %1; border-color: %1; color: %2; }")
        .arg(Theme::Accent.name(), Theme::Bg.name());

    m_chipGroup = new QButtonGroup(this);
    m_chipGroup->setExclusive(true);
    for (int i = 0; i < 4; ++i) {
        auto* chip = new QPushButton(QString::fromLatin1(kTfLabels[i]), this);
        chip->setCheckable(true);
        chip->setFont(Theme::uiFont(8));
        chip->setFixedHeight(14);
        chip->setCursor(Qt::PointingHandCursor);
        chip->setStyleSheet(chipStyle);
        chip->setFocusPolicy(Qt::NoFocus);
        m_chipGroup->addButton(chip, i);
        m_chips.push_back(chip);
        connect(chip, &QPushButton::clicked, this, [this, i] {
            setTimeframeMs(kTimeframes[i]);
        });
    }

    m_clear = new QPushButton(QStringLiteral("Clear"), this);
    m_clear->setFont(Theme::uiFont(8));
    m_clear->setFixedHeight(16);
    m_clear->setCursor(Qt::PointingHandCursor);
    m_clear->setStyleSheet(btnStyle);
    m_clear->setFocusPolicy(Qt::NoFocus);
    connect(m_clear, &QPushButton::clicked, this,
            [this] { emit clearRequested(); });

    // The header action row: the frame reparents this container into the
    // 26 px band (HeaderExtrasProvider), right of the title.
    m_extras = new QWidget(this);
    m_extras->setObjectName(QStringLiteral("evisionPctExtras"));
    m_extras->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* head = new QHBoxLayout(m_extras);
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(4);
    head->addWidget(m_stageLabel);
    for (QPushButton* c : m_chips) {
        c->setFixedHeight(16);
        head->addWidget(c);
    }
    head->addWidget(m_clear);
    m_headH = 0;   // the header lives in the host frame now

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    lay->addStretch();

    updateChips();

    // The repaint clock: 2 Hz is enough for a live latency view and
    // keeps the cost of the widget negligible next to the measurement.
    m_tick = new QTimer(this);
    m_tick->setInterval(500);
    connect(m_tick, &QTimer::timeout, this, [this] {
        if (isVisible() && chartVisible())
            update();
    });
    m_tick->start();

    // Chrome claim over the header extras (the log/status mechanism).
    // The container may live in the host frame once it is constructed;
    // the filter follows its QObject, so reparenting changes nothing.
    for (QWidget* w : QList<QWidget*>{m_extras, m_stageLabel, m_clear}) {
        w->installEventFilter(this);
        w->setMouseTracking(true);
    }
    for (QPushButton* c : m_chips) {
        c->installEventFilter(this);
        c->setMouseTracking(true);
    }
}

PercentileChartView::PercentileChartView(const QString& title,
                                         LatencyMonitor* monitor,
                                         const QStringList& preferredOrder,
                                         const QString& initialStage,
                                         QWidget* parent)
    : PercentileChartView(title, QStringList{initialStage}, monitor, parent)
{
    // Dynamic all-stages mode: the dropdown lists what the monitor has
    // ACTUALLY recorded, so a source appears the moment its producer
    // starts. The caption is a generic trigger — the chosen source name
    // is the host frame's title (stageChanged).
    m_dynamic = true;
    m_preferred = preferredOrder;
    if (m_stageLabel) {
        m_stageLabel->setText(QStringLiteral("Sources ▾"));
        m_stageLabel->setCursor(Qt::PointingHandCursor);
        m_stageLabel->setToolTip(QStringLiteral("Switch the measured source"));
    }
}

QStringList PercentileChartView::availableStages() const
{
    if (!m_dynamic)
        return m_stages;
    const QStringList recorded = m_monitor ? m_monitor->stages() : QStringList{};
    QStringList out;
    for (const QString& s : m_preferred)
        if (recorded.contains(s))
            out << s;
    for (const QString& s : recorded)
        if (!out.contains(s))
            out << s;
    // Nothing recorded yet: offering the known set lets the user pick a
    // source first and watch it fill as samples arrive.
    if (out.isEmpty())
        out = m_preferred;
    return out;
}

// ------------------------------------------------------------------ #
void PercentileChartView::setTimeframeMs(qint64 ms)
{
    ms = qMax<qint64>(1000, ms);
    if (ms == m_tfMs)
        return;
    m_tfMs = ms;
    m_panBars = 0.0;   // a timeframe switch starts at live
    updateChips();
    update();
}

void PercentileChartView::setVisibleBars(int n)
{
    const int nb = qBound(kMinBars, n, kMaxBars);
    if (nb == m_visibleBars)
        return;
    m_visibleBars = nb;
    clampPan();
    update();
}

void PercentileChartView::panByBars(double bars)
{
    m_panBars += bars;
    clampPan();
    update();
}

void PercentileChartView::panByPixels(int dx)
{
    const QRect pr = plotRect();
    if (pr.width() <= 0)
        return;
    panByBars(double(dx) * m_visibleBars / double(pr.width()));
}

void PercentileChartView::zoomBy(int steps, int anchorX)
{
    if (steps == 0)
        return;
    const QRect pr = plotRect();
    double frac = 0.5;
    if (anchorX >= 0 && pr.width() > 0)
        frac = qBound(0.0, double(anchorX - pr.left()) / pr.width(), 1.0);
    const int oldBars = m_visibleBars;
    const int nb = qBound(kMinBars,
                          int(qRound(m_visibleBars * std::pow(0.82, steps))),
                          kMaxBars);
    if (nb == oldBars)
        return;
    // Keep the slot under the cursor anchored.
    m_panBars += (1.0 - frac) * double(oldBars - nb);
    m_visibleBars = nb;
    clampPan();
    update();
}

void PercentileChartView::resetView()
{
    m_visibleBars = m_defaultBars;
    m_panBars = 0.0;
    update();
}

void PercentileChartView::clampPan()
{
    double maxPan = 0.0;
    // "Has data" is hasData(): oldestMs() returns -1 only when the stage is
    // absent, while a real sample may carry a negative mono stamp right
    // after boot (tests record 12 min back; the guard used to reject that
    // and silently pin the view to live).
    if (m_monitor && m_monitor->hasData(m_stage)) {
        const qint64 oldest = m_monitor->oldestMs(m_stage);
        const double span = double(m_monitor->nowMs() - oldest) / m_tfMs;
        maxPan = qMax(0.0, span - 1.0);
    }
    m_panBars = qBound(0.0, m_panBars, maxPan);
}

qint64 PercentileChartView::viewEndMs() const
{
    if (!m_monitor)
        return 0;
    return m_monitor->nowMs() - qint64(m_panBars * double(m_tfMs));
}

QVector<LatencyMonitor::Candle> PercentileChartView::visibleCandles() const
{
    if (!m_monitor)
        return {};
    return m_monitor->candles(m_stage, m_tfMs, m_visibleBars, viewEndMs());
}

QRect PercentileChartView::chartRect() const
{
    QRect r = rect();
    r.setTop(m_headH);
    return r;
}

QRect PercentileChartView::plotRect() const
{
    const QRect cr = chartRect();
    // left = Y labels, bottom = time labels, small top/right padding.
    return QRect(cr.left() + 38, cr.top() + 6,
                 cr.width() - 38 - 8, cr.height() - 6 - 15);
}

bool PercentileChartView::chartVisible() const
{
    return chartRect().height() > 24;
}

void PercentileChartView::setDeskEditable(bool)
{
    // Timeframe chips and the chart interactions are DATA VIEW actions:
    // live on both desks. Nothing else here follows the lock (the
    // collapse is handled by the frame itself).
}

void PercentileChartView::fold(bool hidden)
{
    // The header row stays; only the data-view controls fold away with
    // the chart (the log console's rule: Clear hides on collapse).
    for (QPushButton* c : m_chips)
        c->setVisible(!hidden);
    if (m_clear)
        m_clear->setVisible(!hidden);
    update();
}

int PercentileChartView::foldedHeight() const
{
    return m_headH;
}

void PercentileChartView::updateChips()
{
    for (int i = 0; i < m_chips.size(); ++i)
        m_chips[i]->setChecked(kTimeframes[i] == m_tfMs);
}

void PercentileChartView::setStage(const QString& stage)
{
    if (stage.isEmpty() || stage == m_stage)
        return;
    m_stage = stage;
    if (m_stageLabel && !m_dynamic) {
        m_stageLabel->setText(m_stages.size() > 1
                                  ? stage + QStringLiteral(" ▾")
                                  : stage);
    }
    m_panBars = 0.0;   // a block switch starts at live
    update();
    emit stageChanged(m_stage);
}

void PercentileChartView::showStageMenu()
{
    const QStringList list = availableStages();
    if (list.isEmpty() || !m_stageLabel)
        return;
    if (!m_dynamic && list.size() < 2)
        return;
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    for (const QString& s : list) {
        auto* act = menu->addAction(s);
        act->setCheckable(true);
        act->setChecked(s == m_stage);
        QObject::connect(act, &QAction::triggered, this,
                         [this, s] { setStage(s); });
    }
    menu->exec(m_stageLabel->mapToGlobal(
        QPoint(0, m_stageLabel->height())));
}

// ------------------------------------------------------------------ #
// Painting: the axis + the box-and-whisker candles. One slot per
// timeframe bucket, LEFT to right = oldest to newest.
void PercentileChartView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), Theme::Panel);
    const QRect cr = chartRect();
    if (cr.height() < 24)
        return;

    const QRectF plot = plotRect();
    if (plot.width() < 8 || plot.height() < 8)
        return;

    const QVector<LatencyMonitor::Candle> cs = visibleCandles();
    const qint64 now = m_monitor ? m_monitor->nowMs() : 0;

    // Y range: the VISIBLE min..max span (the axis must cover the true
    // extremes too — they are painted as dots), padded, with a sane
    // minimum span.
    double lo = std::numeric_limits<double>::max();
    double hi = std::numeric_limits<double>::lowest();
    for (const auto& c : cs) {
        if (c.count <= 0)
            continue;
        lo = qMin(lo, c.minV);
        hi = qMax(hi, c.maxV);
    }
    if (lo > hi) {
        p.setPen(Theme::TextDim);
        p.setFont(Theme::uiFont(8));
        p.drawText(cr, Qt::AlignCenter,
                   QStringLiteral("No samples in view"));
        return;
    }
    double span = hi - lo;
    if (span < 1.0)
        span = 1.0;
    lo -= span * 0.08;
    hi += span * 0.08;

    auto yOf = [&](double v) {
        return plot.bottom() - (v - lo) / (hi - lo) * plot.height();
    };

    // Plot frame + dashed value grid (the reference image).
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(Theme::Border, 1));
    p.drawRect(plot);

    p.setFont(Theme::uiFont(7));
    QPen grid(QColor(Theme::Border.red(), Theme::Border.green(),
                     Theme::Border.blue(), 160),
              1, Qt::DashLine);
    for (int i = 0; i <= 4; ++i) {
        const double v = lo + (hi - lo) * i / 4.0;
        const double y = yOf(v);
        p.setPen(grid);
        p.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        p.setPen(Theme::TextDim);
        const QString label = hi - lo >= 20.0
                                  ? QString::number(qRound(v))
                                  : QString::number(v, 'f', 1);
        p.drawText(QRectF(0, y - 6, plot.left() - 4, 12),
                   Qt::AlignRight | Qt::AlignVCenter, label);
    }
    p.setPen(Theme::TextDim);
    p.drawText(QRectF(2, plot.top() - 1, plot.left() - 6, 10),
               Qt::AlignLeft | Qt::AlignTop, QStringLiteral("ms"));

    // Right pad: the freshest bar must not touch the frame border. It is
    // 2.5 candle widths at the NORMAL (default zoom) scale and stays a
    // FIXED pixel value while zooming — otherwise it read differently for
    // every timeframe.
    const double slotW0 = plot.width() / double(qMax(1, m_defaultBars));
    const double boxW0 = qBound(1.5, slotW0 * 0.62, 18.0);
    const double padPx = qRound(2.5 * boxW0);
    const double dataW = qMax(8.0, plot.width() - padPx);

    // Candles.
    const double slotW = dataW / double(m_visibleBars);
    const double boxW = qBound(1.5, slotW * 0.62, 18.0);
    const QColor boxColor = Theme::Accent;
    const QColor medianColor = Theme::Vehicle;   // the vivid orange median
    const QColor whiskerColor = Theme::TextDim;

    p.setRenderHint(QPainter::Antialiasing, slotW > 3.0);
    for (int i = 0; i < cs.size(); ++i) {
        const auto& c = cs[i];
        if (c.count <= 0)
            continue;
        const double cx = plot.left() + (i + 0.5) * slotW;
        const bool partial = c.startMs + m_tfMs > now;
        const int alpha = partial ? 130 : 210;

        // Whisker = min/max WITHOUT outliers (Tukey fences) with caps;
        // the TRUE extremes are small dots beyond the whisker ends (the
        // reference box-and-whisker image).
        p.setPen(QPen(whiskerColor, slotW > 2.0 ? 1.0 : 1.0));
        const double cap = qMax(1.5, boxW * 0.55);
        p.drawLine(QPointF(cx, yOf(c.wLo)), QPointF(cx, yOf(c.wHi)));
        p.drawLine(QPointF(cx - cap, yOf(c.wLo)),
                   QPointF(cx + cap, yOf(c.wLo)));
        p.drawLine(QPointF(cx - cap, yOf(c.wHi)),
                   QPointF(cx + cap, yOf(c.wHi)));

        constexpr double kDotR = 1.6;
        if (c.minV < c.wLo - 1e-9) {
            QColor dot = whiskerColor;
            dot.setAlpha(alpha);
            p.setPen(Qt::NoPen);
            p.setBrush(dot);
            p.drawEllipse(QPointF(cx, yOf(c.minV)), kDotR, kDotR);
        }
        if (c.maxV > c.wHi + 1e-9) {
            QColor dot = whiskerColor;
            dot.setAlpha(alpha);
            p.setPen(Qt::NoPen);
            p.setBrush(dot);
            p.drawEllipse(QPointF(cx, yOf(c.maxV)), kDotR, kDotR);
        }
        p.setBrush(Qt::NoBrush);

        // Box P25..P75 + median P50.
        if (boxW >= 2.0) {
            QRectF box(cx - boxW / 2.0, yOf(c.p75), boxW,
                       qMax(1.0, yOf(c.p25) - yOf(c.p75)));
            QColor fill = boxColor;
            fill.setAlpha(alpha);
            p.fillRect(box, fill);
        }
        QColor med = medianColor;
        med.setAlpha(alpha + 30 > 255 ? 255 : alpha + 30);
        p.setPen(QPen(med, boxW >= 2.0 ? 1.5 : 1.0));
        p.drawLine(QPointF(cx - boxW / 2.0, yOf(c.p50)),
                   QPointF(cx + boxW / 2.0, yOf(c.p50)));
    }

    // Time labels (one per ~56 px).
    p.setPen(Theme::TextDim);
    p.setFont(Theme::uiFont(7));
    const int labelStep = qMax(1, int(std::ceil(56.0 / qMax(1.0, slotW))));
    const QString fmt = m_tfMs >= 900000 ? QStringLiteral("HH:mm")
                                         : QStringLiteral("HH:mm:ss");
    for (int i = cs.size() - 1; i >= 0; i -= labelStep) {
        if (cs[i].count <= 0 && cs[i].startMs == 0)
            continue;
        const double cx = plot.left() + (i + 0.5) * slotW;
        const QString text = QDateTime::fromMSecsSinceEpoch(
                                 m_monitor->wallTimeOf(cs[i].startMs))
                                 .toString(fmt);
        p.drawText(QRectF(cx - 30, plot.bottom() + 2, 60, 12),
                   Qt::AlignHCenter | Qt::AlignTop, text);
    }

    // Live marker: a small accent tick at the right edge while the view
    // follows "now" (pan = 0).
    if (isLive()) {
        // At the DATA edge (now), not at the frame border: the pad sits
        // to the right of it.
        const double right = plot.left() + dataW;
        p.setPen(QPen(Theme::Accent, 1));
        p.drawLine(QPointF(right - 1, plot.top()),
                   QPointF(right - 1, plot.bottom()));
    }
}

// ------------------------------------------------------------------ #
// Interaction: wheel zoom, drag pan, double click reset. Chrome pixels
// (8-zone ring / chip corner) still forward to the host frame.
void PercentileChartView::mousePressEvent(QMouseEvent* e)
{
    auto* fr = hostFrame(this);
    const QPointF pos = e->position();
    if (fr) {
        const QPoint fp = mapTo(fr, pos.toPoint());
        if (fr->isChromePoint(fp)) {
            fr->forwardChromePress(fp);
            return;
        }
    }
    if (e->button() == Qt::LeftButton && chartRect().contains(pos.toPoint())) {
        m_panning = true;
        m_pressX = int(pos.x());
        m_pressPan = m_panBars;
        setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }
    if (fr)
        fr->forwardChromePress(mapTo(fr, pos.toPoint()));
}

void PercentileChartView::mouseMoveEvent(QMouseEvent* e)
{
    auto* fr = hostFrame(this);
    const QPointF pos = e->position();
    if (m_panning) {
        const QRect pr = plotRect();
        if (pr.width() > 0) {
            m_panBars = m_pressPan
                + double(pos.x() - m_pressX) * m_visibleBars / double(pr.width());
            clampPan();
            update();
        }
        return;
    }
    if (fr) {
        const QPoint fp = mapTo(fr, pos.toPoint());
        fr->forwardChromeMove(fp, e->buttons());
        setCursor(fr->chromeCursorAt(fp));
    }
    QWidget::mouseMoveEvent(e);
}

void PercentileChartView::mouseReleaseEvent(QMouseEvent* e)
{
    if (m_panning && e->button() == Qt::LeftButton) {
        m_panning = false;
        setCursor(Qt::ArrowCursor);
        e->accept();
        return;
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
}

void PercentileChartView::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() == Qt::LeftButton
        && chartRect().contains(e->position().toPoint())) {
        resetView();
        e->accept();
        return;
    }
    QWidget::mouseDoubleClickEvent(e);
}

void PercentileChartView::wheelEvent(QWheelEvent* e)
{
    if (!chartVisible() || !chartRect().contains(e->position().toPoint())) {
        QWidget::wheelEvent(e);
        return;
    }
    const int steps = e->angleDelta().y() / 120;
    zoomBy(steps, int(e->position().x()));
    e->accept();
}

void PercentileChartView::leaveEvent(QEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

// ------------------------------------------------------------------ #
// Chrome claim over the header children (the log/status mechanism).
bool PercentileChartView::eventFilter(QObject* o, QEvent* e)
{
    if (o == m_stageLabel && (m_dynamic || m_stages.size() > 1)) {
        const auto* me = dynamic_cast<const QMouseEvent*>(e);
        if (me && e->type() == QEvent::MouseButtonRelease) {
            showStageMenu();
            e->accept();
            return true;
        }
    }
    chromeFilter(o, e);
    return QWidget::eventFilter(o, e);
}

void PercentileChartView::chromeFilter(QObject* o, QEvent* e)
{
    const auto* me = dynamic_cast<const QMouseEvent*>(e);
    QWidget* w = qobject_cast<QWidget*>(o);
    if (!me || !w)
        return;
    WorkspaceWindow* fr = hostFrame(this);
    if (!fr)
        return;
    const QPoint p = w->mapTo(fr, me->position().toPoint());
    switch (e->type()) {
    case QEvent::MouseButtonPress:
        if (!fr->isChromePoint(p))
            return;   // the child claims its own pixels
        m_chromePress = true;
        fr->forwardChromePress(p);
        e->accept();
        break;
    case QEvent::MouseMove:
        if (m_chromePress) {
            fr->forwardChromeMove(p, me->buttons());
            e->accept();
            break;
        }
        if (fr->isChromePoint(p))
            w->setCursor(fr->chromeCursorAt(p));
        else if (w->cursor().shape() != Qt::ArrowCursor
                 && w->cursor().shape() != Qt::PointingHandCursor)
            w->setCursor(Qt::ArrowCursor);
        break;
    case QEvent::MouseButtonRelease:
        if (m_chromePress) {
            m_chromePress = false;
            fr->forwardChromeRelease(p);
            e->accept();
        }
        break;
    default:
        break;
    }
}

} // namespace evision
