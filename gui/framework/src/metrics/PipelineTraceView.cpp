#include "metrics/PipelineTraceView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QButtonGroup>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHash>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>

namespace evision {

namespace {

constexpr int kHeaderH = 18;
constexpr int kRowH = 17;
constexpr int kIndent = 12;

// One entry per Column, in declaration order. The first is the flexible
// name column (0 = takes the remainder); the rest are fixed pixels.
// Compact widths (keep the table narrow and short): type glyph 12 px,
// numbers 36, FPS/Drop 32/30, health dot 16.
const int kColW[] = {0, 12, 36, 36, 36, 36, 32, 30, 16};
const char* kColNames[] = {"Name", "", "P50", "P95", "P99",
                           "Max", "FPS", "Drop", "H"};

const qint64 kWindows[3] = {1000, 10000, 60000};
const char* kWindowLabels[3] = {"1s", "10s", "60s"};

QString fmtMs(double v)
{
    if (v < 10.0)
        return QString::number(v, 'f', 2);
    if (v < 100.0)
        return QString::number(v, 'f', 1);
    return QString::number(qint64(std::llround(v)));
}

QString fmtStat(const FrameTraceMonitor::Stats& s, int col)
{
    if (s.n <= 0)
        return QStringLiteral("—");
    switch (col) {
    case 2:  // P50
        return fmtMs(s.p50);
    case 3:  // P95
        return fmtMs(s.p95);
    case 4:  // P99
        return fmtMs(s.p99);
    case 5:  // Max
        return fmtMs(s.maxV);
    case 6:  // FPS
        return QString::number(s.fps, 'f', 1);
    default:
        return QString();
    }
}

QColor healthColor(int health)
{
    switch (health) {
    case 1:
        return Theme::FrameActive;
    case 2:
        return Theme::Alert;
    default:
        return Theme::Person;
    }
}

QString healthText(const FrameTraceMonitor::NodeRow& r)
{
    if (r.budgetMs <= 0.0 || r.stats.n <= 0)
        return QStringLiteral("—");
    switch (r.health) {
    case 1:
        return QStringLiteral("warn");
    case 2:
        return QStringLiteral("crit");
    default:
        return QStringLiteral("ok");
    }
}

QString kindText(const FrameTraceMonitor::NodeRow& r)
{
    if (r.mode == AggMode::Union)
        return QStringLiteral("union");
    if (r.mode == AggMode::Flow)
        return QStringLiteral("flow");
    switch (r.kind) {
    case SpanKind::Queue:
        return QStringLiteral("wait");
    case SpanKind::Flow:
        return QStringLiteral("flow");
    default:
        return QStringLiteral("proc");
    }
}

// The compact type marker of the table (ASCII glyphs, always present in
// a UI font): parallel branch / queue wait / branch end-to-end / compute.
QString kindGlyph(const FrameTraceMonitor::NodeRow& r)
{
    if (r.mode == AggMode::Union)
        return QStringLiteral("||");
    if (r.mode == AggMode::Flow || r.kind == SpanKind::Flow)
        return QStringLiteral(">");
    if (r.kind == SpanKind::Queue)
        return QStringLiteral("~");
    return QString();
}

WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}

} // namespace

// ------------------------------------------------------------------ #
PipelineTraceView::PipelineTraceView(FrameTraceMonitor* monitor,
                                     QWidget* parent)
    : QWidget(parent)
    , m_monitor(monitor)
{
    setContentsMargins(0, 0, 0, 0);
    setMinimumSize(320, 96);
    // The body is mouse-OPAQUE (wireFrame: setContentMouseTransparent(
    // false)), so this view owns every body pixel: without tracking the
    // hover MouseMove never arrives and the cursor mirrored from the
    // host frame (chromeCursorAt) stays stale — no plain arrow over the
    // table, no resize cursors on the 6 px edges, no move cursor in the
    // header band. Every other opaque view (Source/Models/Percentile)
    // enables it.
    setMouseTracking(true);

    const QString btnStyle = QStringLiteral(
        "QPushButton { background: %1; border: 1px solid %2; color: %3;"
        " border-radius: 2px; padding: 0px 2px; }"
        "QPushButton:hover { background: %4; }"
        "QPushButton:pressed { background: %5; }")
        .arg(Theme::Panel2.name(), Theme::Border.name(), Theme::Text.name(),
             Theme::Panel.name(), Theme::Bg.name());
    const QString chipStyle = btnStyle + QStringLiteral(
        "QPushButton:checked { background: %1; border-color: %1; color: %2; }")
        .arg(Theme::Accent.name(), Theme::Bg.name());

    auto makeButton = [this, &btnStyle](const QString& text, bool checkable) {
        auto* b = new QPushButton(text, this);
        b->setFont(Theme::uiFont(7));
        b->setFixedHeight(15);
        b->setCursor(Qt::PointingHandCursor);
        b->setStyleSheet(btnStyle);
        b->setFocusPolicy(Qt::NoFocus);
        b->setCheckable(checkable);
        return b;
    };

    // SYNC badge: the coarse view of ValidationSummary. Click = the
    // counters and the first frames that failed.
    m_sync = makeButton(QStringLiteral("SYNC"), false);
    m_sync->setToolTip(QStringLiteral("Measurement reliability counters"));
    connect(m_sync, &QPushButton::clicked, this,
            [this] { showIssuesMenu(); });

    m_chipGroup = new QButtonGroup(this);
    m_chipGroup->setExclusive(true);
    for (int i = 0; i < 3; ++i) {
        auto* chip = makeButton(QString::fromLatin1(kWindowLabels[i]), true);
        chip->setStyleSheet(chipStyle);
        m_chipGroup->addButton(chip, i);
        m_chips.push_back(chip);
        connect(chip, &QPushButton::clicked, this,
                [this, i] { setWindowMs(kWindows[i]); });
    }

    // Short labels keep the 26 px band narrow (the window itself is
    // compact); tooltips carry the full wording.
    m_freeze = makeButton(QStringLiteral("Frz"), true);
    m_freeze->setToolTip(
        QStringLiteral("Freeze the table (data keeps accumulating)"));
    connect(m_freeze, &QPushButton::toggled, this,
            [this](bool on) { setFrozen(on); });

    m_clear = makeButton(QStringLiteral("Clr"), false);
    m_clear->setToolTip(QStringLiteral("Clear the frame trace"));
    connect(m_clear, &QPushButton::clicked, this,
            [this] { emit clearRequested(); });

    m_export = makeButton(QStringLiteral("TSV"), false);
    m_export->setToolTip(QStringLiteral("Export the snapshot as TSV"));
    connect(m_export, &QPushButton::clicked, this,
            [this] { emit exportRequested(); });

    // The header action row: the frame reparents this container into the
    // 26 px band (HeaderExtrasProvider), right of the title.
    m_extras = new QWidget(this);
    m_extras->setObjectName(QStringLiteral("evisionTraceExtras"));
    m_extras->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* head = new QHBoxLayout(m_extras);
    head->setContentsMargins(0, 0, 0, 0);
    head->setSpacing(3);
    head->addWidget(m_sync);
    for (QPushButton* c : m_chips)
        head->addWidget(c);
    head->addWidget(m_freeze);
    head->addWidget(m_clear);
    head->addWidget(m_export);

    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);
    lay->addStretch();

    updateChips();
    updateSyncBadge();
    updateFreezeStyle();
    refresh();   // first data the moment the window opens

    // 2 Hz like the Profiling view: enough for a latency table, light
    // next to the measurement itself. Frozen = no re-read at all; data
    // keeps accumulating in the monitor while the table holds still.
    m_tick = new QTimer(this);
    m_tick->setInterval(500);
    connect(m_tick, &QTimer::timeout, this, [this] {
        if (!isVisible() || m_frozen)
            return;
        refresh();
    });
    m_tick->start();

    // Chrome claim over the header extras (the log/status mechanism).
    for (QWidget* w : QList<QWidget*>{m_extras, m_sync, m_freeze, m_clear,
                                      m_export}) {
        w->installEventFilter(this);
        w->setMouseTracking(true);
    }
    for (QPushButton* c : m_chips) {
        c->installEventFilter(this);
        c->setMouseTracking(true);
    }
}

// ------------------------------------------------------------------ #
void PipelineTraceView::setPersistKey(const QString& key)
{
    m_persistKey = key;
    loadState();
}

void PipelineTraceView::setWindowMs(qint64 ms)
{
    ms = qMax<qint64>(1000, ms);
    if (ms == m_windowMs)
        return;
    m_windowMs = ms;
    m_scroll = 0;
    updateChips();
    saveState();
    refresh();
}

void PipelineTraceView::setSort(TraceSortKey key, bool ascending)
{
    if (key == m_sort && ascending == m_asc)
        return;
    m_sort = key;
    m_asc = ascending;
    saveState();
    refresh();
}

void PipelineTraceView::setFrozen(bool on)
{
    if (on == m_frozen)
        return;
    m_frozen = on;
    if (m_freeze && m_freeze->isChecked() != on) {
        QSignalBlocker block(m_freeze);
        m_freeze->setChecked(on);
    }
    updateFreezeStyle();
    if (!on)
        refresh();   // catch up at once when the freeze is lifted
}

void PipelineTraceView::setNodeCollapsed(TraceNodeId node, bool collapsed)
{
    if (node == kInvalidTraceNode)
        return;
    if (collapsed)
        m_collapsed.insert(node);
    else
        m_collapsed.remove(node);
    saveState();
    update();
}

// ------------------------------------------------------------------ #
void PipelineTraceView::refresh()
{
    if (!m_monitor || m_frozen)
        return;
    m_last = m_monitor->snapshot(m_windowMs, FrameTraceMonitor::nowMs(),
                                 m_sort, m_asc);
    updateSyncBadge();
    update();
}

QVector<int> PipelineTraceView::visibleIndices() const
{
    QVector<int> out;
    QHash<TraceNodeId, bool> hidden;
    for (int i = 0; i < m_last.rows.size(); ++i) {
        const auto& r = m_last.rows[i];
        bool h = false;
        if (r.parent != kInvalidTraceNode) {
            h = hidden.value(r.parent, false)
                || m_collapsed.contains(r.parent);
        }
        hidden.insert(r.id, h);
        if (!h)
            out.push_back(i);
    }
    return out;
}

int PipelineTraceView::expandedRowCount() const
{
    return visibleIndices().size();
}

int PipelineTraceView::expandedRowIndex(TraceNodeId node) const
{
    const QVector<int> vis = visibleIndices();
    for (int k = 0; k < vis.size(); ++k)
        if (m_last.rows[vis[k]].id == node)
            return k;
    return -1;
}

int PipelineTraceView::rowHeight() const
{
    return kRowH;
}

int PipelineTraceView::viewportRows() const
{
    return qMax(1, tableRect().height() / kRowH);
}

void PipelineTraceView::clampScroll()
{
    const int n = visibleIndices().size();
    m_scroll = qBound(0, m_scroll, qMax(0, n - viewportRows()));
}

bool PipelineTraceView::traceVisible() const
{
    return tableRect().height() > kRowH;
}

void PipelineTraceView::setDeskEditable(bool)
{
    // Window chips / Freeze / sorting are DATA VIEW actions: live on
    // both desks (the Profiling ruling). The collapse is the frame's.
}

void PipelineTraceView::fold(bool)
{
    // The host frame hides the whole content and keeps the 26 px band;
    // nothing here folds separately.
    update();
}

int PipelineTraceView::foldedHeight() const
{
    return 0;
}

// ------------------------------------------------------------------ #
// Geometry
// ------------------------------------------------------------------ #
QRect PipelineTraceView::headerRect() const
{
    return QRect(0, 0, width(), kHeaderH);
}

QRect PipelineTraceView::tableRect() const
{
    return QRect(0, kHeaderH, width(), qMax(0, height() - kHeaderH));
}

int PipelineTraceView::columnCount() const
{
    return ColCount;
}

QRect PipelineTraceView::columnRect(int col) const
{
    if (col < 0 || col >= ColCount)
        return QRect();
    int fixed = 0;
    for (int i = 1; i < ColCount; ++i)
        fixed += kColW[i];
    const int nameW = qMax(60, width() - fixed);
    int x = 0;
    for (int i = 0; i < col; ++i)
        x += (i == 0 ? nameW : kColW[i]);
    const int w = (col == 0 ? nameW : kColW[col]);
    return QRect(x, 0, w, kHeaderH);
}

int PipelineTraceView::rowAt(const QPoint& p) const
{
    const QRect tr = tableRect();
    if (!tr.contains(p))
        return -1;
    const int k = (p.y() - tr.top()) / kRowH + m_scroll;
    const QVector<int> vis = visibleIndices();
    return (k >= 0 && k < vis.size()) ? k : -1;
}

// ------------------------------------------------------------------ #
// Painting
// ------------------------------------------------------------------ #
void PipelineTraceView::drawTriangle(QPainter& p, const QRectF& r, int dir,
                                     const QColor& c)
{
    // dir = -1 down, 0 up, +1 right.
    QPolygonF tri;
    if (dir > 0) {
        tri << QPointF(r.left(), r.top()) << QPointF(r.right(), r.center().y())
            << QPointF(r.left(), r.bottom());
    } else if (dir == 0) {
        tri << QPointF(r.left(), r.bottom())
            << QPointF(r.right(), r.bottom())
            << QPointF(r.center().x(), r.top());
    } else {
        tri << QPointF(r.left(), r.top())
            << QPointF(r.right(), r.top())
            << QPointF(r.center().x(), r.bottom());
    }
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawPolygon(tri);
    p.setBrush(Qt::NoBrush);
}

void PipelineTraceView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), Theme::Panel);
    p.setFont(Theme::uiFont(7));

    // ---- header row --------------------------------------------------
    const QRect hr = headerRect();
    p.fillRect(hr, Theme::Panel2);
    p.setPen(QPen(Theme::Border, 1));
    p.drawLine(hr.bottomLeft(), hr.bottomRight());
    for (int c = 0; c < ColCount; ++c) {
        const QString name = QString::fromLatin1(kColNames[c]);
        if (name.isEmpty())
            continue;
        const QRect cr = columnRect(c);
        p.setPen(Theme::TextDim);
        p.drawText(cr.adjusted(2, 0, -3, 0),
                   Qt::AlignLeft | Qt::AlignVCenter, name);
    }
    // Sort marker on the active column.
    auto sortKeyOf = [](int col) {
        switch (col) {
        case 0:
            return TraceSortKey::Name;
        case 2:
            return TraceSortKey::P50;
        case 3:
            return TraceSortKey::P95;
        case 4:
            return TraceSortKey::P99;
        case 5:
            return TraceSortKey::Max;
        case 6:
            return TraceSortKey::Fps;
        case 7:
            return TraceSortKey::Dropped;
        default:
            return TraceSortKey::Pipeline;   // not sortable
        }
    };
    for (int c = 0; c < ColCount; ++c) {
        if (sortKeyOf(c) == TraceSortKey::Pipeline || sortKeyOf(c) != m_sort)
            continue;
        const QRect cr = columnRect(c);
        const QRectF tri(cr.right() - 10, cr.top() + 6, 6, 6);
        drawTriangle(p, tri, m_asc ? 0 : -1, Theme::Text);
    }

    // ---- data rows ---------------------------------------------------
    const QRect tr = tableRect();
    if (tr.height() < kRowH)
        return;
    clampScroll();
    const QVector<int> vis = visibleIndices();
    QFontMetrics fm(p.font());
    const QColor dim = Theme::TextDim;

    for (int k = m_scroll; k < vis.size(); ++k) {
        const int y = tr.top() + (k - m_scroll) * kRowH;
        if (y + kRowH > tr.bottom() + 1)
            break;
        const auto& r = m_last.rows[vis[k]];

        if ((vis[k] & 1) != 0) {
            QColor alt = Theme::Panel2;
            alt.setAlpha(36);
            p.fillRect(QRect(0, y, width(), kRowH), alt);
        }

        // Name cell: indent + expander + label.
        const int nx = 2 + r.depth * kIndent;
        if (r.hasChildren) {
            const bool collapsed = m_collapsed.contains(r.id);
            drawTriangle(p, QRectF(nx, y + 5, 7, 7),
                         collapsed ? 1 : -1, Theme::TextDim);
        }
        const int labelX = nx + 10;
        const QRect nameCell = columnRect(0);
        const QString label = fm.elidedText(
            r.label, Qt::ElideRight,
            qMax(10, nameCell.right() - labelX - 4));
        p.setPen(Theme::Text);
        p.drawText(QRect(labelX, y, nameCell.right() - labelX - 2, kRowH),
                   Qt::AlignLeft | Qt::AlignVCenter, label);

        // Type glyph: "||" parallel branch, "~" queue wait, ">" flow.
        {
            const QRect cr = columnRect(ColType);
            p.setPen(dim);
            p.drawText(QRect(cr.left(), y, cr.width() - 1, kRowH),
                       Qt::AlignLeft | Qt::AlignVCenter, kindGlyph(r));
        }

        // Numeric columns.
        for (int c = ColP50; c <= ColFps; ++c) {
            const QRect cr = columnRect(c);
            p.setPen(r.stats.n > 0 ? Theme::Text : dim);
            p.drawText(QRect(cr.left() + 2, y, cr.width() - 6, kRowH),
                       Qt::AlignRight | Qt::AlignVCenter,
                       fmtStat(r.stats, c));
        }

        // Dropped.
        {
            const QRect cr = columnRect(ColDropped);
            p.setPen(r.stats.dropped > 0 ? Theme::FrameActive : dim);
            p.drawText(QRect(cr.left() + 2, y, cr.width() - 6, kRowH),
                       Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(r.stats.dropped));
        }

        // Health: tinted cell + dot, no word (compact width). The word
        // survives in exportTsv().
        {
            const QRect cr = columnRect(ColHealth);
            const QRect cell(cr.left(), y, cr.width(), kRowH - 1);
            if (r.health > 0) {
                QColor bg = healthColor(r.health);
                bg.setAlpha(r.health == 2 ? 70 : 50);
                p.fillRect(cell, bg);
            }
            const bool has = r.budgetMs > 0.0 && r.stats.n > 0;
            if (has) {
                p.setPen(Qt::NoPen);
                p.setBrush(healthColor(r.health));
                p.drawEllipse(QPointF(cell.center().x() + 1,
                                      y + kRowH / 2.0), 3.5, 3.5);
                p.setBrush(Qt::NoBrush);
            }
        }
    }

    // Scroll indicator (only when the list outgrows the viewport).
    if (vis.size() > viewportRows()) {
        const int vh = tr.height();
        const int barH = qMax(18, vh * viewportRows() / vis.size());
        const int yOf = tr.top()
            + int((vh - barH) * double(m_scroll)
                  / qMax(1, vis.size() - viewportRows()));
        QColor bar = Theme::TextDim;
        bar.setAlpha(120);
        p.fillRect(QRect(width() - 3, yOf, 2, barH), bar);
    }
}

// ------------------------------------------------------------------ #
// Interaction
// ------------------------------------------------------------------ #
void PipelineTraceView::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(e);
        return;
    }
    const QPoint pos = e->position().toPoint();

    // Column header: sort within the parent, click again = flip.
    if (headerRect().contains(pos)) {
        int hitCol = -1;
        for (int c = 0; c < ColCount; ++c)
            if (columnRect(c).contains(pos)) {
                hitCol = c;
                break;
            }
        TraceSortKey key = TraceSortKey::Pipeline;
        switch (hitCol) {
        case 0:
            key = TraceSortKey::Name;
            break;
        case 2:
            key = TraceSortKey::P50;
            break;
        case 3:
            key = TraceSortKey::P95;
            break;
        case 4:
            key = TraceSortKey::P99;
            break;
        case 5:
            key = TraceSortKey::Max;
            break;
        case 6:
            key = TraceSortKey::Fps;
            break;
        case 7:
            key = TraceSortKey::Dropped;
            break;
        default:
            break;
        }
        if (key != TraceSortKey::Pipeline) {
            setSort(key, key == m_sort ? !m_asc : true);
            e->accept();
        }
        return;
    }

    // Body: a click on the NAME cell of a parent row folds/unfolds it.
    const int visRow = rowAt(pos);
    const int rowIndex = visRow >= 0
                             ? visibleIndices().value(visRow, -1)
                             : -1;
    if (rowIndex >= 0) {
        const auto& r = m_last.rows[rowIndex];
        if (r.hasChildren && columnRect(0).contains(pos)) {
            setNodeCollapsed(r.id, !m_collapsed.contains(r.id));
            e->accept();
            return;
        }
    }

    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, pos));
}

void PipelineTraceView::mouseMoveEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this)) {
        const QPoint fp = mapTo(fr, e->position().toPoint());
        fr->forwardChromeMove(fp, e->buttons());
        if (!e->buttons())
            setCursor(fr->chromeCursorAt(fp));
    }
    QWidget::mouseMoveEvent(e);
}

void PipelineTraceView::mouseReleaseEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
}

void PipelineTraceView::wheelEvent(QWheelEvent* e)
{
    if (!tableRect().contains(e->position().toPoint())) {
        QWidget::wheelEvent(e);
        return;
    }
    const int steps = e->angleDelta().y() / 120;
    if (steps == 0)
        return;
    m_scroll -= steps * 3;
    clampScroll();
    update();
    e->accept();
}

void PipelineTraceView::leaveEvent(QEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

// ------------------------------------------------------------------ #
// Header extras: chips / badge / freeze / chrome forwarding
// ------------------------------------------------------------------ #
void PipelineTraceView::updateChips()
{
    for (int i = 0; i < m_chips.size(); ++i)
        m_chips[i]->setChecked(kWindows[i] == m_windowMs);
}

void PipelineTraceView::updateSyncBadge()
{
    if (!m_sync)
        return;
    const bool ok = m_last.validation.ok();
    const QColor c = ok ? Theme::Person : Theme::Alert;
    // Compact badge: the colour carries OK/ERR, the tooltip the counters.
    m_sync->setText(QStringLiteral("SYNC"));
    m_sync->setStyleSheet(
        QStringLiteral("QPushButton { background: transparent;"
                       " border: 1px solid %1; color: %1;"
                       " border-radius: 2px; padding: 0px 4px; }")
            .arg(c.name()));
    const ValidationSummary& v = m_last.validation;
    m_sync->setToolTip(
        QStringLiteral("non-monotonic %1, clock %2, accounting %3, "
                       "duplicates %4, orphans %5, overflow %6, e2e %7, "
                       "abandoned %8")
            .arg(v.nonMonotonic)
            .arg(v.clockSkew)
            .arg(v.accountingMismatch)
            .arg(v.duplicateSpans)
            .arg(v.orphanSpans)
            .arg(v.overflowSpans)
            .arg(v.e2eMismatch)
            .arg(v.abandonedFrames));
}

void PipelineTraceView::updateFreezeStyle()
{
    if (!m_freeze)
        return;
    // The checked face is the accent; the base style is the shared one.
    m_freeze->setStyleSheet(
        QStringLiteral(
            "QPushButton { background: %1; border: 1px solid %2; color: %3;"
            " border-radius: 2px; padding: 0px 4px; }"
            "QPushButton:hover { background: %4; }"
            "QPushButton:pressed { background: %5; }"
            "QPushButton:checked { background: %6; border-color: %6;"
            " color: %7; }")
            .arg(Theme::Panel2.name(), Theme::Border.name(), Theme::Text.name(),
                 Theme::Panel.name(), Theme::Bg.name(), Theme::Accent.name(),
                 Theme::Bg.name()));
}

void PipelineTraceView::showIssuesMenu()
{
    auto* menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const ValidationSummary& v = m_last.validation;
    const QStringList lines = {
        QStringLiteral("non-monotonic stamps: %1").arg(v.nonMonotonic),
        QStringLiteral("clock skew: %1").arg(v.clockSkew),
        QStringLiteral("accounting mismatch: %1").arg(v.accountingMismatch),
        QStringLiteral("duplicate spans: %1").arg(v.duplicateSpans),
        QStringLiteral("orphan spans: %1").arg(v.orphanSpans),
        QStringLiteral("span overflow: %1").arg(v.overflowSpans),
        QStringLiteral("e2e mismatch: %1").arg(v.e2eMismatch),
        QStringLiteral("abandoned frames: %1").arg(v.abandonedFrames)};
    for (const QString& s : lines) {
        auto* act = menu->addAction(s);
        act->setEnabled(false);
    }
    if (!v.issues.isEmpty()) {
        menu->addSeparator();
        const int n = qMin(12, int(v.issues.size()));
        for (int i = 0; i < n; ++i) {
            const TraceIssue& is = v.issues[i];
            auto* act = menu->addAction(
                QStringLiteral("bus %1 %2: %3")
                    .arg(is.busSequence)
                    .arg(is.kind, is.detail));
            act->setEnabled(false);
        }
    } else {
        menu->addSeparator();
        auto* act = menu->addAction(QStringLiteral("No issues"));
        act->setEnabled(false);
    }
    menu->exec(m_sync->mapToGlobal(QPoint(0, m_sync->height())));
}

// ------------------------------------------------------------------ #
// Export / persistence
// ------------------------------------------------------------------ #
QString PipelineTraceView::exportTsv() const
{
    QStringList out;
    // Exported headers spell out what the compact on-screen glyphs omit.
    out << QStringLiteral("Name\tType\tP50\tP95\tP99\tMax\tFPS\tDropped"
                          "\tHealth");
    const QVector<int> vis = visibleIndices();
    for (int k = 0; k < vis.size(); ++k) {
        const auto& r = m_last.rows[vis[k]];
        QStringList row;
        row << QString(r.depth * 2, QLatin1Char(' ')) + r.label;
        row << kindText(r);
        for (int c = ColP50; c <= ColFps; ++c)
            row << fmtStat(r.stats, c);
        row << QString::number(r.stats.dropped);
        row << healthText(r);
        out << row.join(QLatin1Char('\t'));
    }
    return out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void PipelineTraceView::saveState()
{
    if (m_persistKey.isEmpty())
        return;
    QSettings s;
    const QString base = QStringLiteral("trace/%1/").arg(m_persistKey);
    s.setValue(base + QStringLiteral("sort"), int(m_sort));
    s.setValue(base + QStringLiteral("asc"), m_asc);
    s.setValue(base + QStringLiteral("windowMs"), m_windowMs);
    QStringList col;
    for (TraceNodeId id : m_collapsed)
        col << QString::number(id);
    s.setValue(base + QStringLiteral("collapsed"), col);
}

void PipelineTraceView::loadState()
{
    if (m_persistKey.isEmpty())
        return;
    QSettings s;
    const QString base = QStringLiteral("trace/%1/").arg(m_persistKey);
    const int sort = s.value(base + QStringLiteral("sort"), 0).toInt();
    m_sort = (sort >= 0 && sort <= int(TraceSortKey::Dropped))
                 ? TraceSortKey(sort)
                 : TraceSortKey::Pipeline;
    m_asc = s.value(base + QStringLiteral("asc"), true).toBool();
    const qint64 win =
        s.value(base + QStringLiteral("windowMs"), qint64(10000)).toLongLong();
    m_windowMs = (win == 1000 || win == 10000 || win == 60000) ? win : 10000;
    m_collapsed.clear();
    for (const QString& id :
         s.value(base + QStringLiteral("collapsed")).toStringList()) {
        bool ok = false;
        const uint v = id.toUInt(&ok);
        if (ok && v != 0)
            m_collapsed.insert(v);
    }
    updateChips();
    updateFreezeStyle();
    refresh();
}

// ------------------------------------------------------------------ #
// Chrome claim over the header children (the log/status mechanism).
bool PipelineTraceView::eventFilter(QObject* o, QEvent* e)
{
    chromeFilter(o, e);
    return QWidget::eventFilter(o, e);
}

void PipelineTraceView::chromeFilter(QObject* o, QEvent* e)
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
