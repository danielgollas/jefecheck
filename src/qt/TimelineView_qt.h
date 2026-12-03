// SPDX-License-Identifier: GPL-2.0-or-later
// The timeline's zoom and scroll, separate from In/Out. One view object maps frames to
// pixels for the ruler, the lanes and the range scroll bar, so they line up at every zoom.
//
// Cell model: frame f covers [xFromFrame(f), xFromFrame(f + 1)). The playhead and the In
// handle sit at a cell's left edge; the Out handle at the right edge of the Out cell.
// Bounds are the whole timeline [lo, hi]; zooming out stops at a fit of the bounds,
// zooming in stops at kMaxPxPerFrame. Painting through the view costs per pixel, never
// per frame.
#ifndef JEFECHECK_QT_TIMELINE_VIEW_H
#define JEFECHECK_QT_TIMELINE_VIEW_H

#include <QObject>
#include <QString>

#include <algorithm>

#include <vector>

class QWheelEvent;
class QNativeGestureEvent;

class TimelineView_Qt : public QObject {
    Q_OBJECT
public:
    static constexpr int kPad = 8;                  // same inset as the lanes' side margin
    static constexpr double kMaxPxPerFrame = 40.0;
    enum class Follow { Page, Centred };

    explicit TimelineView_Qt(QObject* parent = nullptr);

    void setBounds(int lo, int hi);   // whole timeline, lo..hi inclusive; refits if fitted, else clamps
    void setWidth(int px);            // widget width; refits if fitted, else keeps start/zoom and clamps
    int lo() const { return lo_; }
    int hi() const { return hi_; }
    int width() const { return width_; }
    double start() const { return start_; }
    double framesPerPx() const { return fpp_; }
    double visibleFrames() const { return usable() * fpp_; }
    bool isFitted() const { return fitted_; }

    double xFromFrame(double frame) const { return kPad + (frame - start_) / fpp_; }
    int frameFromX(double x) const;      // the cell under x, clamped [lo, hi]
    int boundaryFromX(double x) const;   // nearest cell edge, clamped [lo, hi + 1]

    void zoomAt(double factor, double anchorX);   // > 1 zooms in; the frame under anchorX stays put
    void scrollBy(double px);
    void setStart(double frame);
    void setSpan(double startFrame, double endFrame);   // show [startFrame, endFrame), clamped
    void fitAll();
    void fitRange(int first, int last);   // cells first..last fill the usable width
    bool ensureVisible(int frame, Follow mode);   // true if it moved
    void markUserMoved() { emit userMoved(); }

signals:
    void changed();
    void userMoved();   // a hand gesture (wheel, pinch, swipe, range bar) moved the view

private:
    double usable() const { return std::max(width_ - 2 * kPad, 1); }
    double fitFpp() const { return (hi_ - lo_ + 1) / usable(); }
    double minFpp() const { return std::min(1.0 / kMaxPxPerFrame, fitFpp()); }
    void clampAndNotify(double oldStart, double oldFpp);

    int lo_ = 1, hi_ = 1, width_ = 2 * kPad + 1;
    double start_ = 1.0, fpp_ = 1.0;
    bool fitted_ = true;
};

namespace jefe::timeline {
constexpr int kSnapPx = 6;
// The nearest target within kSnapPx of `frame` (by pixel distance at the view's zoom), or frame.
int snapFrame(const TimelineView_Qt& v, int frame, const std::vector<int>& targets, bool noSnap);
struct InOut { int in, out; };
InOut dragIn(InOut cur, int frame, int from, int to);
InOut dragOut(InOut cur, int frame, int from, int to);
InOut slideRange(InOut atPress, int deltaFrames, int from, int to);
bool applyWheel(TimelineView_Qt& v, const QWheelEvent& e);           // true = handled
bool applyPinch(TimelineView_Qt& v, const QNativeGestureEvent& e);   // true = handled
QString lengthText(int frames, double fps);   // "48 f · 00:00:02:00"
// Filmstrip: gfcSequence keeps a thumbnail for every thumbStride(n)-th frame (at most 2000).
int thumbStride(int numFrames);
int nextThumbIndex(int frameIndex, int stride);   // the first stored index >= frameIndex
int timelineSelfTest();   // --timeline-test: returns the fail count
}  // namespace jefe::timeline

#endif
