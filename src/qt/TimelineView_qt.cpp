// SPDX-License-Identifier: GPL-2.0-or-later
#include "TimelineView_qt.h"

#include <QNativeGestureEvent>
#include <QWheelEvent>

#include <cmath>

TimelineView_Qt::TimelineView_Qt(QObject* parent) : QObject(parent) {}

// Cell edges carry float error at large frame numbers; nudge so an exact edge lands in its cell.
static constexpr double kEdgeEps = 1e-6;

int TimelineView_Qt::frameFromX(double x) const {
    const double f = std::floor(start_ + (x - kPad) * fpp_ + kEdgeEps);
    return int(std::clamp(f, double(lo_), double(hi_)));
}

int TimelineView_Qt::boundaryFromX(double x) const {
    const double f = std::round(start_ + (x - kPad) * fpp_);
    return int(std::clamp(f, double(lo_), double(hi_) + 1));
}

void TimelineView_Qt::clampAndNotify(double oldStart, double oldFpp) {
    fpp_ = std::clamp(fpp_, minFpp(), fitFpp());
    const double maxStart = std::max(double(lo_), hi_ + 1 - visibleFrames());
    start_ = std::clamp(start_, double(lo_), maxStart);
    // Landing back on the whole timeline (zoomed all the way out) is a fit: resizes and Out
    // changes keep refitting it, the way they do after fitAll().
    if (fpp_ >= fitFpp() * (1 - 1e-9) && start_ <= lo_) fitted_ = true;
    if (start_ != oldStart || fpp_ != oldFpp) emit changed();
}

void TimelineView_Qt::setBounds(int lo, int hi) {
    hi = std::max(hi, lo);
    if (lo == lo_ && hi == hi_) return;
    const double s = start_, z = fpp_;
    lo_ = lo; hi_ = hi;
    if (fitted_) { start_ = lo_; fpp_ = fitFpp(); }
    clampAndNotify(s, z);
}

void TimelineView_Qt::setWidth(int px) {
    px = std::max(px, 2 * kPad + 1);
    if (px == width_) return;
    const double s = start_, z = fpp_;
    width_ = px;
    if (fitted_) { start_ = lo_; fpp_ = fitFpp(); }
    clampAndNotify(s, z);
}

void TimelineView_Qt::zoomAt(double factor, double anchorX) {
    if (!(factor > 0)) return;
    const double s = start_, z = fpp_;
    const double rel = anchorX - kPad;
    const double anchorFrame = start_ + rel * fpp_;
    fpp_ = std::clamp(fpp_ / factor, minFpp(), fitFpp());
    start_ = anchorFrame - rel * fpp_;
    fitted_ = false;
    clampAndNotify(s, z);
}

void TimelineView_Qt::scrollBy(double px) {
    const double s = start_, z = fpp_;
    start_ += px * fpp_;
    fitted_ = false;
    clampAndNotify(s, z);
}

void TimelineView_Qt::setStart(double frame) {
    const double s = start_, z = fpp_;
    start_ = frame;
    fitted_ = false;
    clampAndNotify(s, z);
}

void TimelineView_Qt::setSpan(double startFrame, double endFrame) {
    if (endFrame < startFrame) std::swap(startFrame, endFrame);
    const double s = start_, z = fpp_;
    fpp_ = std::clamp((endFrame - startFrame) / usable(), minFpp(), fitFpp());
    start_ = startFrame;
    fitted_ = false;
    clampAndNotify(s, z);
}

void TimelineView_Qt::fitAll() {
    const double s = start_, z = fpp_;
    start_ = lo_;
    fpp_ = fitFpp();
    fitted_ = true;
    clampAndNotify(s, z);
}

void TimelineView_Qt::fitRange(int first, int last) {
    if (last < first) std::swap(first, last);
    first = std::clamp(first, lo_, hi_);
    last = std::clamp(last, lo_, hi_);
    const double s = start_, z = fpp_;
    fpp_ = (last - first + 1) / usable();
    start_ = first;
    fitted_ = (first == lo_ && last == hi_);
    clampAndNotify(s, z);
}

bool TimelineView_Qt::ensureVisible(int frame, Follow mode) {
    const double s = start_, z = fpp_;
    const bool wasFitted = fitted_;
    if (mode == Follow::Centred) {
        start_ = frame + 0.5 - visibleFrames() / 2;
    } else {
        const bool inView = frame >= start_ - kEdgeEps && frame + 1 <= start_ + visibleFrames() + kEdgeEps;
        if (inView) return false;
        start_ = frame;
    }
    fitted_ = false;
    clampAndNotify(s, z);
    const bool moved = start_ != s || fpp_ != z;
    if (!moved) fitted_ = wasFitted;
    return moved;
}

namespace jefe::timeline {

int snapFrame(const TimelineView_Qt& v, int frame, const std::vector<int>& targets, bool noSnap) {
    if (noSnap) return frame;
    int best = frame;
    double bestPx = kSnapPx + 1e-9;
    for (int t : targets) {
        const double px = std::abs(t - frame) / v.framesPerPx();
        if (px <= bestPx) {
            if (px < bestPx || best == frame) best = t;
            bestPx = px;
        }
    }
    return best;
}

InOut dragIn(InOut cur, int frame, int from, int to) {
    const int hi = std::max(std::min(cur.out, to), from);
    return {std::clamp(frame, from, hi), cur.out};
}

InOut dragOut(InOut cur, int frame, int from, int to) {
    const int lo = std::min(std::max(cur.in, from), to);
    return {cur.in, std::clamp(frame, lo, to)};
}

InOut slideRange(InOut atPress, int deltaFrames, int from, int to) {
    const int len = atPress.out - atPress.in;
    const int in = std::clamp(atPress.in + deltaFrames, from, std::max(from, to - len));
    if (len > to - from) return atPress;   // longer than the timeline: nowhere to slide
    return {in, in + len};
}

bool applyWheel(TimelineView_Qt& v, const QWheelEvent& e) {
    const QPoint a = e.angleDelta();
    const QPoint p = e.pixelDelta();
    if (a.isNull() && p.isNull()) return false;
    const bool alt = e.modifiers() & Qt::AltModifier;
    const bool shift = e.modifiers() & Qt::ShiftModifier;
    const bool horizontal = std::abs(a.x()) > std::abs(a.y());
    const double s0 = v.start(), z0 = v.framesPerPx();
    if (shift || (horizontal && !alt)) {
        if (!p.isNull()) v.scrollBy(-(p.x() ? p.x() : p.y()));
        else v.scrollBy(-(a.x() ? a.x() : a.y()) / 120.0 * 48);
    } else {
        const int d = a.y() ? a.y() : a.x();
        if (d == 0) return false;
        v.zoomAt(std::pow(1.25, d / 120.0), e.position().x());
    }
    // Only a wheel that moved the view counts as a hand move (turns Follow off).
    if (v.start() != s0 || v.framesPerPx() != z0) v.markUserMoved();
    return true;
}

bool applyPinch(TimelineView_Qt& v, const QNativeGestureEvent& e) {
    if (e.gestureType() != Qt::ZoomNativeGesture) return false;
    const double s0 = v.start(), z0 = v.framesPerPx();
    v.zoomAt(1.0 + e.value(), e.position().x());
    if (v.start() != s0 || v.framesPerPx() != z0) v.markUserMoved();
    return true;
}

int thumbStride(int numFrames) {
    constexpr int kMaxThumbs = 2000;   // gfcSequence::generateTextures
    return numFrames > kMaxThumbs ? (numFrames + kMaxThumbs - 1) / kMaxThumbs : 1;
}

int nextThumbIndex(int frameIndex, int stride) {
    stride = std::max(stride, 1);
    return ((std::max(frameIndex, 0) + stride - 1) / stride) * stride;
}

QString lengthText(int frames, double fps) {
    const int rate = std::max(1, int(std::lround(fps)));
    const long long n = std::max(frames, 0);
    const long long ff = n % rate, secs = n / rate;
    return QString::fromUtf8("%1 f · %2:%3:%4:%5").arg(frames)
        .arg(secs / 3600, 2, 10, QChar('0')).arg((secs / 60) % 60, 2, 10, QChar('0'))
        .arg(secs % 60, 2, 10, QChar('0')).arg(ff, 2, 10, QChar('0'));
}

}  // namespace jefe::timeline
