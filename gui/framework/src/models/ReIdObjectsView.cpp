#include "models/ReIdObjectsView.h"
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

} // namespace

ReIdObjectsView::ReIdObjectsView(QWidget* parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("evisionReIdObjectsView"));
    setMinimumSize(320, 160);
    setMouseTracking(true);
}

void ReIdObjectsView::setObjects(const QVector<Row>& rows)
{
    const int before = m_rows.size();
    m_rows = rows;
    if (before != m_rows.size())
        emit countChanged(m_rows.size());
    update();
}

void ReIdObjectsView::setGalleryInfo(bool mig, const QString& modeLine,
                                     const QString& statsLine)
{
    if (m_mig == mig && m_info1 == modeLine && m_info2 == statsLine)
        return;
    m_mig = mig;
    m_info1 = modeLine;
    m_info2 = statsLine;
    update();
}

QRect ReIdObjectsView::headerRect() const
{
    return QRect(0, 0, width(), kHeaderH);
}

QRect ReIdObjectsView::rowRect(int index) const
{
    if (index < 0 || index >= m_rows.size())
        return {};
    return QRect(0, kHeaderH + index * kRowH, width(), kRowH);
}

void ReIdObjectsView::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), Theme::Bg);

    // No own title band: the host frame's 26 px band paints [title]
    // and the –/× buttons (unified chrome).

    // Column layout. EMA: Object | Obs | Sim | Track | Status.
    // MultiImage adds Prot (prototypes held) and Q (mean admission
    // quality) — the two quantities that only exist in that mode.
    static const double fEma[5] = {0.20, 0.13, 0.16, 0.16, 0.35};
    static const double fMig[7] = {0.16, 0.09, 0.10, 0.11,
                                   0.13, 0.13, 0.28};
    const int ncols = m_mig ? 7 : 5;
    const double* frac = m_mig ? fMig : fEma;
    const char* heads[7] = {"Object", "Obs", "Prot", "Q",
                            "Sim", "Track", "Status"};
    const char* headsEma[5] = {"Object", "Obs", "Sim", "Track", "Status"};

    const int w = width() - 2 * kPadX;
    int cols[7] = {0};
    int widths[7] = {0};
    int x = kPadX;
    for (int c = 0; c < ncols; ++c) {
        cols[c] = x;
        widths[c] = c + 1 == ncols ? (width() - kPadX - x)
                                   : int(w * frac[c]);
        x += widths[c];
    }

    const QRect head = headerRect();
    p.fillRect(head, Theme::Panel);
    p.setPen(QPen(Theme::Border, 1));
    p.drawLine(0, head.bottom(), width(), head.bottom());
    p.setFont(Theme::uiFont(8));
    for (int c = 0; c < ncols; ++c) {
        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(cols[c], head.top(), widths[c], head.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QString::fromLatin1(m_mig ? heads[c] : headsEma[c]));
    }

    const int bodyBottom = height() - kFooterH;
    for (int i = 0; i < m_rows.size(); ++i) {
        const Row& r = m_rows[i];
        const QRect row = rowRect(i);
        if (row.top() >= bodyBottom)
            break;
        if (r.uncertain) {
            // Uncertain origin: a faint amber wash — a "do not trust this
            // identity too far" read, not an error state.
            QColor wash(Theme::FrameActive);
            wash.setAlpha(28);
            p.fillRect(row, wash);
        }
        p.setPen(QPen(Theme::Border, 1));
        p.drawLine(kPadX, row.bottom(), width() - kPadX, row.bottom());

        p.setFont(Theme::dataFont(9));
        p.setPen(QColor(Theme::Text));
        p.drawText(QRect(cols[0], row.top(), widths[0], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QStringLiteral("%1").arg(r.objectId, 3, 10,
                                            QLatin1Char('0')));

        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(cols[1], row.top(), widths[1], row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QString::number(r.observations));

        int simCol = 2;
        if (m_mig) {
            p.setPen(QColor(Theme::TextDim));
            p.drawText(QRect(cols[2], row.top(), widths[2], row.height()),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       QString::number(r.prototypes));
            p.setPen(QColor(Theme::TextDim));
            p.drawText(QRect(cols[3], row.top(), widths[3], row.height()),
                       Qt::AlignVCenter | Qt::AlignLeft,
                       QString::number(r.meanQuality, 'f', 2));
            simCol = 4;
        }

        p.setPen(QColor(Theme::Text));
        p.drawText(QRect(cols[simCol], row.top(), widths[simCol],
                         row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   QString::number(r.similarity, 'f', 2));

        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(cols[simCol + 1], row.top(), widths[simCol + 1],
                         row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   r.trackId > 0 ? QString::number(r.trackId)
                                 : QStringLiteral("—"));

        p.setPen(QColor(r.uncertain ? Theme::FrameActive : Theme::TextDim));
        p.drawText(QRect(cols[simCol + 2], row.top(), widths[simCol + 2],
                         row.height()),
                   Qt::AlignVCenter | Qt::AlignLeft,
                   r.uncertain ? QStringLiteral("uncertain")
                               : QStringLiteral("—"));
    }

    if (m_rows.isEmpty()) {
        const int top = kHeaderH;
        p.setFont(Theme::uiFont(9));
        p.setPen(QColor(Theme::TextDim));
        p.drawText(QRect(0, top, width(), bodyBottom - top),
                   Qt::AlignCenter, QStringLiteral("No observations"));
    }

    // Footer: the selected gallery mode and the registry counters. The
    // experimental mode must be visible, not buried in the settings.
    const QRect foot(0, bodyBottom, width(), kFooterH);
    p.fillRect(foot, Theme::Panel);
    p.setPen(QPen(Theme::Border, 1));
    p.drawLine(0, foot.top(), width(), foot.top());
    p.setFont(Theme::uiFont(7));
    p.setPen(QColor(Theme::TextDim));
    if (!m_info1.isEmpty())
        p.drawText(QRect(kPadX, foot.top() + 1, width() - 2 * kPadX, 14),
                   Qt::AlignVCenter | Qt::AlignLeft, m_info1);
    if (!m_info2.isEmpty())
        p.drawText(QRect(kPadX, foot.top() + 15, width() - 2 * kPadX, 14),
                   Qt::AlignVCenter | Qt::AlignLeft, m_info2);
}

void ReIdObjectsView::mousePressEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromePress(mapTo(fr, e->position().toPoint()));
}

void ReIdObjectsView::mouseMoveEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeMove(mapTo(fr, e->position().toPoint()), e->buttons());
    QWidget::mouseMoveEvent(e);
}

void ReIdObjectsView::mouseReleaseEvent(QMouseEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeRelease(mapTo(fr, e->position().toPoint()));
    QWidget::mouseReleaseEvent(e);
}

void ReIdObjectsView::leaveEvent(QEvent* e)
{
    if (auto* fr = hostFrame(this))
        fr->forwardChromeLeave();
    QWidget::leaveEvent(e);
}

} // namespace evision
