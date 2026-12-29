#include "models/DetectionsView.h"
#include "theme/Theme.h"
#include "workspace/WorkspaceWindow.h"

#include <QMouseEvent>
#include <QPainter>

namespace evision {
namespace {

constexpr int kPadX = 12;

WorkspaceWindow* hostFrame(QWidget* w)
{
    for (QWidget* p = w->parentWidget(); p; p = p->parentWidget())
        if (auto* fr = qobject_cast<WorkspaceWindow*>(p))
            return fr;
    return nullptr;
}

// ReID verdict marker after the Object ID: the glyph the video overlay
// uses too (✓ matched, ? uncertain refusal, "new" first sight).
QString reIdMark(const QString& state)
{
    if (state == QLatin1String("matched"))
        return QStringLiteral(" ✓");
    if (state == QLatin1String("uncertain"))
        return QStringLiteral(" ?");
    if (state == QLatin1String("new"))
        return QStringLiteral(" new");
    return QString();
}

QColor reIdTone(const QString& state)
{
    if (state == QLatin1String("matched"))
        return QColor(Theme::Person);
    if (state == QLatin1String("uncertain"))
        return QColor(Theme::FrameActive);
    return QColor(Theme::TextDim);
}

} // namespace

DetectionsView::DetectionsView(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("evisionDetectionsView"));
    setMinimumSize(380, 200);
    setMouseTracking(true);
}

bool DetectionsView::isTargetRow(const Row& r) const
{
    // Identity-first, mirroring VideoView's target match: the persistent
    // Object ID wins; a row whose Object ID is still unassigned answers
    // to the track id it was picked on.
    if (m_targetReIdId > 0)
        return r.objectId == m_targetReIdId
               || (r.objectId == 0 && m_targetTrackId >= 0
                   && r.id == m_targetTrackId);
    return m_targetTrackId >= 0 && r.id == m_targetTrackId;
}

void DetectionsView::setDetections(const QVector<Row>& rows)
{
    const int before = m_rows.size();
    m_rows = rows;
    // Keep the TARGET on the same semantic row: rows are per-frame
    // detections, so matching is by identity. A target WITH an Object
    // ID is NOT dropped when its track disappears for a moment — the
    // person may come back under a new track id; it is re-applied on
    // the next frame that carries the same Object ID.
    bool found = false;
    for (Row& r : m_rows) {
        r.target = isTargetRow(r);
        found = found || r.target;
    }
    if (!found && m_targetReIdId <= 0)
        clearTarget();
    if (before != m_rows.size())
        emit countChanged(m_rows.size());
    update();
}

int DetectionsView::targetId() const
{
    for (const Row& r : m_rows)
        if (r.target)
            return r.id;
    return m_targetTrackId;
}

void DetectionsView::setTarget(int reIdId, int trackId)
{
    m_targetReIdId = reIdId > 0 ? reIdId : 0;
    m_targetTrackId = trackId >= 0 ? trackId : -1;
    for (Row& r : m_rows)
        r.target = isTargetRow(r);
    update();
}

void DetectionsView::clearTarget()
{
    m_targetReIdId = 0;
    m_targetTrackId = -1;
    for (Row& r : m_rows)
        r.target = false;
}

QRect DetectionsView::headerRect() const
{
    return QRect(0, 0, width(), kHeaderH);
}

QRect DetectionsView::rowRect(int index) const
{
    if (index < 0 || index >= m_rows.size())
        return {};
    return QRect(0, kHeaderH + index * kRowH, width(), kRowH);
}

int DetectionsView::rowAt(const QPoint& pos) const
{
    const int top = kHeaderH;
    if (pos.y() < top)
        return -1;
    const int i = (pos.y() - top) / kRowH;
    return i >= 0 && i < m_rows.size() ? i : -1;
}

void DetectionsView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), Theme::Bg);

    // No own title band: the host frame's 26 px band paints [title]
    // and the –/× buttons (unified chrome).

    // Column layout: ID | Class | Conf | Tracking | Object | Sim | Status.
    const int w = width() - 2 * kPadX;
    const int idW = int(w * 0.10);
    const int classW = int(w * 0.23);
    const int confW = int(w * 0.11);
    const int trackW = int(w * 0.15);
    const int objW = int(w * 0.13);
    const int simW = int(w * 0.11);
    const int cols[7] = {kPadX,
                         kPadX + idW,
                         kPadX + idW + classW,
                         kPadX + idW + classW + confW,
                         kPadX + idW + classW + confW + trackW,
                         kPadX + idW + classW + confW + trackW + objW,
                         kPadX + idW + classW + confW + trackW + objW + simW};
    const int widths[7] = {idW, classW, confW, trackW, objW, simW,
                           w - idW - classW - confW - trackW - objW - simW};

    // Header band: Panel ground, dim small caps.
    const QRect head = headerRect();
    p.fillRect(head, Theme::Panel);
    p.setPen(QPen(Theme::Border, 1));
    p.drawLine(0, head.bottom(), width(), head.bottom());
    const char* heads[7] = {"ID", "Class", "Conf", "Tracking", "Object", "Sim",
                            "Status"};
    p.setFont(Theme::uiFont(8));
    for (int c = 0; c < 7; ++c) {
        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(cols[c], head.top(), widths[c], head.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QString::fromLatin1(heads[c]));
    }

    for (int i = 0; i < m_rows.size(); ++i) {
        const Row& r = m_rows[i];
        const QRect row = rowRect(i);
        if (row.top() >= height())
            break;
        if (i == m_hoverRow && !r.target)
            p.fillRect(row, Theme::Panel);
        if (r.target) {
            // Selected row: an Accent-tinted wash.
            QColor sel(Theme::Accent);
            sel.setAlpha(70);
            p.fillRect(row, sel);
        }
        p.setPen(QPen(Theme::Border, 1));
        p.drawLine(kPadX, row.bottom(), width() - kPadX, row.bottom());

        // ID: three-digit, the mockup's "042" face.
        p.setFont(Theme::dataFont(9));
        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(cols[0], row.top(), widths[0], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("%1").arg(r.id, 3, 10, QLatin1Char('0')));

        p.setFont(Theme::uiFont(9));
        p.setPen(QColor(Theme::Text));
        p.drawText(QRect(cols[1], row.top(), widths[1], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, r.className);

        p.setPen(QColor(Theme::Text));
        p.drawText(QRect(cols[2], row.top(), widths[2], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QString::number(r.confidence, 'f', 2));

        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(cols[3], row.top(), widths[3], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   r.tracking.isEmpty() ? QStringLiteral("—")
                                        : r.tracking);

        // The persistent ReID Object ID + its verdict mark — DISTINCT
        // from the tracking id in the previous column.
        p.setFont(Theme::dataFont(9));
        const QRect objCell(cols[4], row.top(), widths[4], row.height());
        if (r.objectId > 0) {
            const QString idText = QStringLiteral("%1").arg(
                r.objectId, 3, 10, QLatin1Char('0'));
            p.setPen(reIdTone(r.reIdState));
            p.drawText(objCell, Qt::AlignVCenter | Qt::AlignLeft,
                       idText + reIdMark(r.reIdState));
        }
        p.setFont(Theme::uiFont(9));
        p.setPen(QColor(Theme::Text));
        p.drawText(QRect(cols[5], row.top(), widths[5], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   r.objectId > 0 ? QString::number(r.similarity, 'f', 2)
                                  : QStringLiteral("—"));

        // Status: a blue "Target ◆" pill on the target row, "—" otherwise.
        const QRect statusCell(cols[6], row.top(), widths[6], row.height());
        if (r.target) {
            const QFont f = Theme::uiFont(8);
            p.setFont(f);
            const QFontMetrics fm(f);
            const QString text = QStringLiteral("Target ◆");
            const int pw = fm.horizontalAdvance(text) + 14;
            const int ph = 18;
            const QRect pill(statusCell.left(),
                             statusCell.center().y() - ph / 2,
                             qMin(pw, statusCell.width()), ph);
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(Theme::Accent));
            p.drawRoundedRect(QRectF(pill).adjusted(0.5, 0.5, -0.5, -0.5),
                              9, 9);
            p.setPen(QColor(Theme::Bg));
            p.drawText(pill, Qt::AlignCenter, text);
        } else {
            p.setPen(QColor(Theme::TextDim));
            p.drawText(statusCell, Qt::AlignVCenter | Qt::AlignLeft,
                       QStringLiteral("—"));
        }
    }

    // Empty state: the consumer is off / no detections in the last frame.
    if (m_rows.isEmpty()) {
        const int top = kHeaderH;
        p.setFont(Theme::uiFont(9));
        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(0, top, width(), height() - top), Qt::AlignCenter,
                   QStringLiteral("No detections"));
    }
}

void DetectionsView::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) {
        if (auto* fr = hostFrame(this))
            fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
        return;
    }
    const QPoint pos = e->position().toPoint();
    const int i = rowAt(pos);
    if (i >= 0) {
        const Row picked = m_rows[i];
        if (m_rows[i].target) {
            clearTarget();
            update();
            emit targetChanged(-1, 0);
        } else {
            setTarget(picked.objectId, picked.id);
            emit targetChanged(picked.id, m_targetReIdId);
        }
        return;
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
}

void DetectionsView::mouseMoveEvent(QMouseEvent* e)
{
    const QPoint pos = e->position().toPoint();
    const int i = rowAt(pos);
    if (i != m_hoverRow) {
        m_hoverRow = i;
        update();
    }
    if (auto* fr = hostFrame(this))
        fr->forwardChromeMove(mapTo(fr, pos), e->buttons());
    QWidget::mouseMoveEvent(e);
}

void DetectionsView::mouseReleaseEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
    QWidget::mouseReleaseEvent(e);
}

void DetectionsView::leaveEvent(QEvent* e)
{
    m_hoverRow = -1;
    update();
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

} // namespace evision
