// SPDX-License-Identifier: GPL-2.0-or-later
// The timeline's range scroll bar, under the lanes: the whole timeline across its width, a
// thumb for the visible part, and In-Out as a thin accent line. Drag the thumb to scroll,
// drag either end to zoom, click beside it to page. 12 px tall, painted (density-exempt).
#ifndef JEFECHECK_QT_TIMELINE_RANGE_BAR_H
#define JEFECHECK_QT_TIMELINE_RANGE_BAR_H

#include <QWidget>

class TimelineView_Qt;

class TimelineRangeBar_Qt : public QWidget {
    Q_OBJECT
public:
    explicit TimelineRangeBar_Qt(TimelineView_Qt* view, QWidget* parent = nullptr);
    void setInOut(int in, int out);

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;

private:
    enum class Grab { None, Thumb, LeftEnd, RightEnd };
    double usable() const;
    double xOfFrame(double frame) const;    // bar x of a timeline frame position
    double framesPerBarPx() const;
    QRectF thumbRect() const;               // at least kMinThumb px wide
    Grab grabAt(double x) const;

    TimelineView_Qt* view_;
    int in_ = 1, out_ = 1;
    Grab grab_ = Grab::None;
    double pressX_ = 0, startAtPress_ = 0, endAtPress_ = 0;
};

#endif
