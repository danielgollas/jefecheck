// SPDX-License-Identifier: GPL-2.0-or-later
#include "TimelineRangeBar_qt.h"
#include "TimelineView_qt.h"
#include "UiMetrics_qt.h"

#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>

namespace {
constexpr int kPad = TimelineView_Qt::kPad;
constexpr double kMinThumb = 16.0;   // both ends stay grabbable when zoomed far in
constexpr double kEndZone = 4.0;     // px inside each thumb edge that resize instead of scroll
const QColor kAccent(0xd4, 0x77, 0x1e);
}  // namespace

TimelineRangeBar_Qt::TimelineRangeBar_Qt(TimelineView_Qt* view, QWidget* parent)
    : QWidget(parent), view_(view) {
    setObjectName("timeline.rangebar");
    setAccessibleName("Timeline scroll bar");
    setToolTip("Drag to scroll · Drag an end to zoom · Click beside the thumb to page");
    setMinimumHeight(12);
    setMaximumHeight(12);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setProperty(jefe::qt::ui::kDensityExemptProperty, true);
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);
    connect(view_, &TimelineView_Qt::changed, this, qOverload<>(&QWidget::update));
}

void TimelineRangeBar_Qt::setInOut(int in, int out) {
    if (in == in_ && out == out_) return;
    in_ = in;
    out_ = out;
    update();
}

double TimelineRangeBar_Qt::usable() const { return std::max(width() - 2 * kPad, 1); }

double TimelineRangeBar_Qt::framesPerBarPx() const {
    return (view_->hi() - view_->lo() + 1) / usable();
}

double TimelineRangeBar_Qt::xOfFrame(double frame) const {
    return kPad + (frame - view_->lo()) / framesPerBarPx();
}

QRectF TimelineRangeBar_Qt::thumbRect() const {
    double x0 = xOfFrame(view_->start());
    double x1 = xOfFrame(view_->start() + view_->visibleFrames());
    if (x1 - x0 < kMinThumb) {
        const double c = (x0 + x1) / 2;
        x0 = std::clamp(c - kMinThumb / 2, double(kPad), std::max(double(kPad), width() - kPad - kMinThumb));
        x1 = x0 + kMinThumb;
    }
    return QRectF(x0, 1, x1 - x0, height() - 2);
}

TimelineRangeBar_Qt::Grab TimelineRangeBar_Qt::grabAt(double x) const {
    const QRectF t = thumbRect();
    if (x < t.left() || x > t.right()) return Grab::None;
    if (view_->isFitted()) return Grab::Thumb;   // nothing to resize when it fills the bar
    if (x <= t.left() + kEndZone) return Grab::LeftEnd;
    if (x >= t.right() - kEndZone) return Grab::RightEnd;
    return Grab::Thumb;
}

void TimelineRangeBar_Qt::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(24, 24, 24));
    const QRectF track(kPad, 1, usable(), height() - 2);
    p.fillRect(track, QColor(36, 36, 36));
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(96, 96, 96));
    p.drawRoundedRect(thumbRect(), 3, 3);
    p.setRenderHint(QPainter::Antialiasing, false);
    // In-Out along the bottom, so you can see where the range is while zoomed in.
    const double xi = xOfFrame(in_), xo = xOfFrame(out_ + 1.0);
    p.fillRect(QRectF(xi, height() - 3, std::max(xo - xi, 1.0), 2), kAccent);
}

void TimelineRangeBar_Qt::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    const double x = e->position().x();
    grab_ = grabAt(x);
    pressX_ = x;
    startAtPress_ = view_->start();
    endAtPress_ = view_->start() + view_->visibleFrames();
    if (grab_ == Grab::None) {
        // Page toward the click.
        const double vis = view_->visibleFrames();
        const double s0 = view_->start();
        view_->setStart(x < thumbRect().left() ? view_->start() - vis : view_->start() + vis);
        if (view_->start() != s0) view_->markUserMoved();
    }
}

void TimelineRangeBar_Qt::mouseMoveEvent(QMouseEvent* e) {
    const double x = e->position().x();
    if (!(e->buttons() & Qt::LeftButton) || grab_ == Grab::None) {
        const Grab g = grabAt(x);
        const Qt::CursorShape want = (g == Grab::LeftEnd || g == Grab::RightEnd) ? Qt::SizeHorCursor
                                                                                   : Qt::ArrowCursor;
        if (cursor().shape() != want) setCursor(want);
        return;
    }
    const double dFrames = (x - pressX_) * framesPerBarPx();
    const double s0 = view_->start(), z0 = view_->framesPerPx();
    switch (grab_) {
    case Grab::Thumb: view_->setStart(startAtPress_ + dFrames); break;
    case Grab::LeftEnd: view_->setSpan(std::min(startAtPress_ + dFrames, endAtPress_ - 1), endAtPress_); break;
    case Grab::RightEnd: view_->setSpan(startAtPress_, std::max(endAtPress_ + dFrames, startAtPress_ + 1)); break;
    case Grab::None: break;
    }
    if (view_->start() != s0 || view_->framesPerPx() != z0) view_->markUserMoved();   // a real hand move
}

void TimelineRangeBar_Qt::mouseReleaseEvent(QMouseEvent*) {
    grab_ = Grab::None;
}

void TimelineRangeBar_Qt::wheelEvent(QWheelEvent* e) {
    if (jefe::timeline::applyWheel(*view_, *e)) e->accept();
    else QWidget::wheelEvent(e);
}
