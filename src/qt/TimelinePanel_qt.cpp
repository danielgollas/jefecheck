// SPDX-License-Identifier: GPL-2.0-or-later
#include "TimelinePanel_qt.h"
#include "TimelineView_qt.h"
#include "TimelineRangeBar_qt.h"
#include "SequenceLoadBridge_qt.h"
#include "qticons.h"
#include "FlowLayout_qt.h"
#include "UiMetrics_qt.h"
#include "Shortcuts_qt.h"

#include <QComboBox>
#include <QContextMenuEvent>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QFontMetrics>
#include <QImage>
#include <QKeySequence>
#include <QInputDialog>
#include <QLabel>
#include <QActionGroup>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QNativeGestureEvent>
#include <QResizeEvent>
#include <QWheelEvent>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <QFontMetrics>
#include <QIcon>

namespace {
// Horizontal padding inside the lane area: the transport row's side margin, so frame
// 1 of the view, the lane labels and the first transport button share one left edge.
constexpr int kScrubberPad = TimelineView_Qt::kPad;
// Lane labels sit this far inside the start of their bar (or the lane, when empty).
constexpr int kLabelInset = 4;

// Baseline that centres one line of text vertically in [top, top + h).
int centredBaseline(const QFontMetrics& fm, int top, int h) {
    return top + (h + fm.ascent() - fm.descent()) / 2;
}

// Pixel x of a frame's cell edge through the view, kept in a range QPainter/int handle
// safely when the view is zoomed far into a long timeline.
int xOf(const TimelineView_Qt* v, double frame, int width) {
    const double x = std::floor(v->xFromFrame(frame));
    return int(std::clamp(x, -10000.0, double(width) + 10000.0));
}

const QColor kAccent(0xd4, 0x77, 0x1e);

// Dim everything outside [in, out] across `r`; on the ruler also draw the two handles.
void paintInOutBand(QPainter& p, const TimelineView_Qt* v, const QRect& r, int in, int out, bool handles) {
    const int w = r.width();
    const int xi = xOf(v, in, w), xo = xOf(v, out + 1.0, w);
    const QColor dim(0, 0, 0, 110);
    if (xi > r.left()) p.fillRect(QRect(r.left(), r.top(), xi - r.left(), r.height()), dim);
    if (xo < r.right()) p.fillRect(QRect(xo, r.top(), r.right() - xo + 1, r.height()), dim);
    if (!handles) return;
    const int b = r.bottom();
    p.fillRect(QRect(xi - 1, r.top(), 2, r.height()), kAccent);
    p.fillRect(QRect(xi, b - 7, 6, 8), kAccent);        // In tab points into the band
    p.fillRect(QRect(xo - 1, r.top(), 2, r.height()), kAccent);
    p.fillRect(QRect(xo - 6, b - 7, 6, 8), kAccent);    // Out tab points into the band
}

// Wheel and pinch over the ruler, lanes or range bar: the same zoom and scroll everywhere.
bool viewWheel(TimelineView_Qt* v, QWheelEvent* e) {
    if (!jefe::timeline::applyWheel(*v, *e)) return false;
    e->accept();
    return true;
}

bool viewPinch(TimelineView_Qt* v, QEvent* e) {
    return e->type() == QEvent::NativeGesture
        && jefe::timeline::applyPinch(*v, *static_cast<QNativeGestureEvent*>(e));
}
}  // namespace

// ---- TimelineScrubber_Qt ----

TimelineScrubber_Qt::TimelineScrubber_Qt(TimelineView_Qt* view, QWidget* parent)
    : QWidget(parent), view_(view) {
    setMinimumHeight(22);
    setMaximumHeight(28);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);   // the cursor shows what a press would grab
    setCursor(Qt::PointingHandCursor);
    setObjectName("timeline.scrubber");
    // No focus while docked (the viewport keeps it); TimelinePanel_Qt::setTakesKeyFocus.
    setFocusPolicy(Qt::NoFocus);
    setAccessibleName("Timeline scrubber");
#ifdef Q_OS_MACOS
    const QString slideKey = "Cmd";
#else
    const QString slideKey = "Ctrl";
#endif
    setToolTip(QString("Click to jump · Drag a handle's tab (lower half) to move In or Out (Shift: no snapping) · "
                       "%1-drag between them to slide both · Alt-click to load every track from "
                       "this frame · Right-click to set In or Out here").arg(slideKey));
    connect(view_, &TimelineView_Qt::changed, this, qOverload<>(&QWidget::update));
}

void TimelineScrubber_Qt::setInOut(int in, int out) {
    if (in == in_ && out == out_) return;
    in_ = in;
    out_ = out;
    update();
}

void TimelineScrubber_Qt::setCurrentFrame(int frame) {
    if (frame == current_) return;
    current_ = frame;
    update();
}

void TimelineScrubber_Qt::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    view_->setWidth(width());
}

void TimelineScrubber_Qt::wheelEvent(QWheelEvent* e) {
    if (!viewWheel(view_, e)) QWidget::wheelEvent(e);
}

bool TimelineScrubber_Qt::event(QEvent* e) {
    if (viewPinch(view_, e)) return true;
    return QWidget::event(e);
}

void TimelineScrubber_Qt::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const QRect r = rect();
    p.fillRect(r, QColor(28, 28, 28));

    // Frame ruler across the visible part of the view. Labels sit at multiples of the
    // smallest "nice" step that keeps them a label-width apart; minor ticks split each step
    // where it divides evenly. Work is per visible label, never per frame.
    const QFontMetrics fm = fontMetrics();
    const double pxPerFrame = 1.0 / view_->framesPerPx();
    const int firstVis = view_->frameFromX(TimelineView_Qt::kPad);
    const int lastVis = view_->frameFromX(width() - TimelineView_Qt::kPad);
    const int labelGap = fm.horizontalAdvance(QString::number(view_->hi())) + 16;
    static constexpr int kSteps[] = {1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000,
                                     2500, 5000, 10000, 25000, 50000, 100000, 250000, 1000000,
                                     2500000, 5000000, 10000000};
    int step = kSteps[std::size(kSteps) - 1];
    for (int st : kSteps) {
        if (st * pxPerFrame >= labelGap) { step = st; break; }
    }
    const int minor = step % 5 == 0 ? step / 5 : (step % 2 == 0 ? step / 2 : 0);
    const int bottom = r.height();
    auto firstMultiple = [](int f, int m) { return f <= 0 ? f - f % m : ((f + m - 1) / m) * m; };
    if (minor > 0 && minor * pxPerFrame >= 4) {
        p.setPen(QColor(72, 72, 72));
        for (int f = firstMultiple(firstVis, minor); f <= lastVis; f += minor) {
            const int x = xOf(view_, f, width());
            p.drawLine(x, bottom - 4, x, bottom - 1);
        }
    }
    const int labelBase = fm.ascent() + 2;
    for (int f = firstMultiple(firstVis, step); f <= lastVis; f += step) {
        const int x = xOf(view_, f, width());
        p.setPen(QColor(112, 112, 112));
        p.drawLine(x, bottom - 8, x, bottom - 1);
        const QString label = QString::number(f);
        // Keep the last label inside the widget.
        const int lx = std::min(x + 3, width() - fm.horizontalAdvance(label) - 2);
        p.setPen(QColor(160, 160, 160));
        p.drawText(lx, labelBase, label);
    }

    // In-Out: the outside dimmed, an accent handle at In (left edge of the In cell) and at
    // Out (right edge of the Out cell), so the band covers exactly the frames that play.
    paintInOutBand(p, view_, r, in_, out_, /*handles*/ true);

    // Playhead: the accent line with a small head at the top, at its cell's left edge.
    const int x_cur = xOf(view_, current_, width());
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0xd4, 0x77, 0x1e));
    const QPointF head[3] = {QPointF(x_cur - 5, 0), QPointF(x_cur + 5, 0), QPointF(x_cur, 6)};
    p.drawPolygon(head, 3);
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(QPen(QColor(0xd4, 0x77, 0x1e), 2));
    p.drawLine(x_cur, 0, x_cur, r.height());
}

TimelineScrubber_Qt::Hit TimelineScrubber_Qt::hitTest(QPointF pos, Qt::KeyboardModifiers mods) const {
    constexpr double kHandlePx = 5.0;
    const double x = pos.x();
    const double xi = view_->xFromFrame(in_), xo = view_->xFromFrame(out_ + 1.0);
    const double di = std::abs(x - xi), dout = std::abs(x - xo);
    // Handles grab only in the lower half, where their tabs are: the upper half always scrubs,
    // so the playhead stays draggable when it sits on In or Out (frame 1 after a load).
    const bool tabZone = pos.y() >= height() / 2.0;
    const bool nearIn = tabZone && di <= kHandlePx, nearOut = tabZone && dout <= kHandlePx;
    if (nearIn && nearOut) {
        if (di != dout) return di < dout ? Hit::InHandle : Hit::OutHandle;
        return x > xi ? Hit::OutHandle : Hit::InHandle;
    }
    if (nearIn) return Hit::InHandle;
    if (nearOut) return Hit::OutHandle;
    if ((mods & Qt::ControlModifier) && x > xi && x < xo) return Hit::Slide;
    return Hit::Seek;
}

void TimelineScrubber_Qt::updateCursor(QPointF pos, Qt::KeyboardModifiers mods) {
    Qt::CursorShape want = Qt::PointingHandCursor;
    switch (hitTest(pos, mods)) {
    case Hit::InHandle: case Hit::OutHandle: want = Qt::SizeHorCursor; break;
    case Hit::Slide: want = Qt::SizeAllCursor; break;
    case Hit::Seek: break;
    }
    if (cursor().shape() != want) setCursor(want);
}

void TimelineScrubber_Qt::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    pressed_ = true;
    if (e->modifiers() & Qt::AltModifier) {
        loadFromClick_ = true;   // the drag that follows must not scrub
        drag_ = Hit::Seek;
        emit loadFrom(view_->frameFromX(e->position().x()));
        return;
    }
    loadFromClick_ = false;
    drag_ = hitTest(e->position(), e->modifiers());
    pressX_ = e->position().x();
    pressIn_ = in_;
    pressOut_ = out_;
    pressFrom_ = jefe::qt::getFromFrame();
    pressTo_ = std::max(jefe::qt::getToFrame(), pressFrom_);
    // Handles snap to the playhead and to each track's first and last frame.
    snapTargets_ = {jefe::qt::getCurrentFrame()};
    for (int i = 0; i < 4; ++i) {
        const auto st = jefe::qt::getTrackTimelineState(i);
        if (!st.present) continue;
        snapTargets_.push_back(st.rangeStart);
        snapTargets_.push_back(st.rangeEnd);
    }
    if (drag_ == Hit::Seek) emit seek(view_->frameFromX(pressX_));
}

void TimelineScrubber_Qt::mouseMoveEvent(QMouseEvent* e) {
    const double x = e->position().x();
    if (!(e->buttons() & Qt::LeftButton) || !pressed_) {
        // Hover: the modifier state comes from the system, since the ruler has no key focus.
        updateCursor(e->position(), QGuiApplication::queryKeyboardModifiers());
        return;
    }
    if (loadFromClick_) return;
    namespace tl = jefe::timeline;
    const tl::InOut atPress{pressIn_, pressOut_};
    const bool noSnap = e->modifiers() & Qt::ShiftModifier;
    tl::InOut next = atPress;
    switch (drag_) {
    case Hit::Seek:
        emit seek(view_->frameFromX(x));
        return;
    case Hit::InHandle:
        next = tl::dragIn(atPress, tl::snapFrame(*view_, view_->boundaryFromX(x), snapTargets_, noSnap),
                          pressFrom_, pressTo_);
        break;
    case Hit::OutHandle:
        next = tl::dragOut(atPress, tl::snapFrame(*view_, view_->boundaryFromX(x) - 1, snapTargets_, noSnap),
                           pressFrom_, pressTo_);
        break;
    case Hit::Slide:
        next = tl::slideRange(atPress, view_->frameFromX(x) - view_->frameFromX(pressX_), pressFrom_, pressTo_);
        break;
    }
    if (next.in != in_ || next.out != out_) {
        setInOut(next.in, next.out);
        emit inOutDragged(next.in, next.out);
    }
}

void TimelineScrubber_Qt::mouseReleaseEvent(QMouseEvent* e) {
    pressed_ = false;
    drag_ = Hit::Seek;
    loadFromClick_ = false;
    updateCursor(e->position(), e->modifiers());
}

void TimelineScrubber_Qt::contextMenuEvent(QContextMenuEvent* e) {
    const int frame = view_->frameFromX(e->pos().x());
    QMenu menu(this);
    QAction* setIn = menu.addAction(QString("Set In Here (%1)").arg(frame));
    QAction* setOut = menu.addAction(QString("Set Out Here (%1)").arg(frame));
    menu.addSeparator();
    QAction* reset = menu.addAction("Reset In and Out");
    QAction* chosen = menu.exec(e->globalPos());
    if (chosen == setIn) emit contextAction(0, frame);
    else if (chosen == setOut) emit contextAction(1, frame);
    else if (chosen == reset) emit contextAction(2, frame);
}

// ---- TimelineTracks_Qt ----

TimelineTracks_Qt::TimelineTracks_Qt(TimelineView_Qt* view, QWidget* parent)
    : QWidget(parent), view_(view) {
    if (!view_) { view_ = new TimelineView_Qt(this); ownsView_ = true; }
    connect(view_, &TimelineView_Qt::changed, this, qOverload<>(&QWidget::update));
    // Modest floor: the timeline shares the bottom dock row with the Plate Manager,
    // so a taller floor would make it taller than the plate cards.
    setMinimumHeight(96);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setObjectName("timeline.tracks");
    setFocusPolicy(Qt::NoFocus);   // see TimelinePanel_Qt::setTakesKeyFocus
    setAccessibleName("Timeline tracks");
    setAcceptDrops(true);
    // Horizontal drag offsets a loaded track; the cursor says so only over one
    // (mouseMoveEvent tracks hover to switch it).
    setMouseTracking(true);
    setToolTip("Drag a track to offset it. Alt-click to load from that frame. "
               "Right-click for options. Drop a file on a lane to load it");
}

int TimelineTracks_Qt::laneHeight() const {
    return std::max(height() / 4, 16);
}

int TimelineTracks_Qt::laneTopY(int track) const {
    return track * laneHeight();
}

void TimelineTracks_Qt::setInOut(int in, int out) {
    if (in == in_ && out == out_) return;
    in_ = in;
    out_ = out;
    update();
}

void TimelineTracks_Qt::resizeEvent(QResizeEvent* e) {
    QWidget::resizeEvent(e);
    view_->setWidth(width());
}

void TimelineTracks_Qt::wheelEvent(QWheelEvent* e) {
    if (!viewWheel(view_, e)) QWidget::wheelEvent(e);
}

bool TimelineTracks_Qt::event(QEvent* e) {
    if (viewPinch(view_, e)) return true;
    return QWidget::event(e);
}

void TimelineTracks_Qt::refresh() {
    // The panel owns the view (bounds, zoom); a standalone widget fits its own to the timeline.
    if (ownsView_) {
        view_->setWidth(width());
        view_->setBounds(jefe::qt::getFromFrame(), std::max(jefe::qt::getToFrame(), jefe::qt::getOutPoint()));
        view_->fitAll();
    }
    const int cur  = jefe::qt::getCurrentFrame();

    std::array<jefe::qt::TrackTimelineState, 4> next{};
    for (int i = 0; i < 4; ++i) next[i] = jefe::qt::getTrackTimelineState(i);

    // Thumbnails toggle: drop the pixmap cache and re-flow lane height
    // when it flips (taller lanes show the filmstrip legibly).
    const bool thumbsEnabled = jefe::qt::getThumbnailsEnabled();
    const bool toggleChanged = (thumbsEnabled != lastThumbsEnabled_);
    if (toggleChanged) {
        thumbCache_.clear();
        lastThumbsEnabled_ = thumbsEnabled;
    }

    // Drop cached pixmaps for any track whose sequence changed (reload /
    // unload) so stale thumbnails don't linger.
    for (int i = 0; i < 4; ++i) {
        if (states_[i].numFrames != next[i].numFrames
            || states_[i].label != next[i].label) {
            waves_[i] = jefe::qt::WaveformPeaks{};   // new media: drop its old peaks
            const int lo = i << 24, hi = (i << 24) | 0x00FFFFFF;
            for (auto it = thumbCache_.begin(); it != thumbCache_.end(); ) {
                if (it.key() >= lo && it.key() <= hi) it = thumbCache_.erase(it);
                else ++it;
            }
        }
    }

    // Cache-compare: skip the repaint when nothing a row draws has
    // changed (matches the AppKit-cascade-avoidance pattern elsewhere).
    bool changed = toggleChanged || cur != current_;
    for (int i = 0; i < 4 && !changed; ++i) {
        const auto& a = states_[i];
        const auto& b = next[i];
        changed = a.present != b.present || a.rangeStart != b.rangeStart
               || a.rangeEnd != b.rangeEnd || a.loadedVersion != b.loadedVersion
               || a.offset != b.offset || a.label != b.label
               || a.hasAudio != b.hasAudio || a.muted != b.muted
               || a.audioPeaksVersion != b.audioPeaksVersion;
    }
    if (!changed) return;

    // The peaks copy is a whole-vector snapshot: take it only when the version moved.
    for (int i = 0; i < 4; ++i) {
        if (!next[i].hasAudio) waves_[i] = jefe::qt::WaveformPeaks{};
        else if (!waves_[i].present || waves_[i].version != next[i].audioPeaksVersion)
            waves_[i] = jefe::qt::getTrackWaveform(i);
    }

    // The segment list is a whole-vector snapshot: take it only when the loaded
    // set (or the offset that shifts it) moved.
    for (int i = 0; i < 4; ++i) {
        if (!next[i].present) segments_[i].clear();
        else if (states_[i].loadedVersion != next[i].loadedVersion || states_[i].offset != next[i].offset
                 || !states_[i].present)
            segments_[i] = jefe::qt::getTrackLoadedSegments(i);
    }

    current_ = cur; states_ = next;
    update();
}

namespace {
// One lane label: elided to the room left in the lane, light text with a thin dark outline (no
// box), so it reads over thumbnails, the grey bar and the loaded fill without hiding them.
void drawLaneLabel(QPainter& p, const QFontMetrics& fm, int x, int baseline, int maxRight,
                   const QString& text) {
    const int room = maxRight - x - 2 * kLabelInset;
    if (room < fm.horizontalAdvance(QChar('M'))) return;
    const QString shown = fm.elidedText(text, Qt::ElideMiddle, room);
    QPainterPath path;
    path.addText(x + kLabelInset, baseline, p.font(), shown);
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.strokePath(path, QPen(QColor(0, 0, 0, 200), 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.fillPath(path, QColor(235, 235, 235));
    p.restore();
}

// The file name, and the offset when there is one.
QString laneName(const jefe::qt::TrackTimelineState& s) {
    QString t = QString::fromStdString(s.label);
    if (s.offset != 0) t += QString("  offset %1%2").arg(s.offset > 0 ? "+" : "").arg(s.offset);
    return t;
}
}  // namespace

// "A  name" as one label, or, when the track has sound, the letter, the speaker
// (painted elsewhere at speakerRect, which sits right after the letter) and the name.
void TimelineTracks_Qt::paintLaneLabel(QPainter& p, const QFontMetrics& fm, int track, int x,
                                       int baseline, int maxRight,
                                       const jefe::qt::TrackTimelineState& s) const {
    const QChar letter('A' + track);
    const QRect spk = speakerRect(track, s);
    if (!spk.isValid()) {
        drawLaneLabel(p, fm, x, baseline, maxRight, QString("%1  %2").arg(letter).arg(laneName(s)));
        return;
    }
    drawLaneLabel(p, fm, x, baseline, maxRight, QString(letter));
    drawLaneLabel(p, fm, spk.right() + 3, baseline, maxRight, laneName(s));
}

void TimelineTracks_Qt::paintEvent(QPaintEvent*) {
    QPainter p(this);
    const QRect r = rect();
    p.fillRect(r, QColor(28, 28, 28));
    firstThumbDrawn_.fill(-1);
    const QFontMetrics fm = fontMetrics();
    const int maxRight = width() - kScrubberPad;

    bool anyPresent = false;
    for (const auto& s : states_) anyPresent = anyPresent || s.present;

    const int lh = laneHeight();
    for (int i = 0; i < 4; ++i) {
        const int y = laneTopY(i);
        const QRect lane(0, y, r.width(), lh - 2);
        p.fillRect(lane, i % 2 ? QColor(36, 36, 36) : QColor(32, 32, 32));

        const auto& s = states_[i];
        const QChar letter('A' + i);

        if (!s.present) {
            // Empty lane: the track letter. With nothing loaded at all, lane A also says
            // how to load (painted and elided, so it never forces the panel wide).
            p.setPen(QColor(140, 140, 140));
            const int base = centredBaseline(fm, y, lh - 2);
            p.drawText(kScrubberPad + kLabelInset, base, QString(letter));
            if (!anyPresent && i == 0) {
                const int hx = kScrubberPad + kLabelInset + fm.horizontalAdvance(letter) + 12;
                const QString hint = QString("Drop a file on a lane to load it, or press %1")
                    .arg(QKeySequence(Qt::CTRL | Qt::Key_L).toString(QKeySequence::NativeText));
                p.drawText(hx, base, fm.elidedText(hint, Qt::ElideRight, std::max(maxRight - hx, 0)));
            }
            continue;
        }

        const int xStart = xOf(view_, s.rangeStart, width());
        const int xLabel = labelX(s);

        if (jefe::qt::getThumbnailsEnabled()) {
            // Filmstrip: thumbnails + thin loaded bar, the label over the strip's top.
            paintFilmstrip(p, i, y, lh, s);
            paintLaneLabel(p, fm, i, xLabel, y + 2 + fm.ascent() + 1, maxRight, s);
        } else {
            // Sequence bar across [rangeStart, rangeEnd] in dark gray.
            const int xEnd   = xOf(view_, s.rangeEnd + 1, width());
            const int barTop = y + 3;
            const int barH   = lh - 8;
            const QRect bar(xStart, barTop, std::max(xEnd - xStart, 1), barH);
            p.fillRect(bar, QColor(85, 85, 85));

            // Loaded frames: light desaturated green, one rectangle per resident run (a buffer bar).
            for (const auto& seg : segments_[i]) {
                const int xL0 = xOf(view_, seg.first, width());
                const int xL1 = xOf(view_, seg.second + 1, width());
                p.fillRect(QRect(xL0, barTop, std::max(xL1 - xL0, 1), barH), QColor(150, 185, 150));
            }

            // Label (track letter + file name, and the offset when there is one).
            paintLaneLabel(p, fm, i, xLabel, centredBaseline(fm, barTop, barH), maxRight, s);
            if (s.hasAudio && lh >= 24)
                paintWaveform(p, i, QRect(xStart, y + lh - 2 - 8 - 3, std::max(xEnd - xStart, 1), 8), s);
        }
    }

    // Speaker toggles last, so they sit over the filmstrip.
    for (int i = 0; i < 4; ++i) {
        const QRect spk = speakerRect(i, states_[i]);
        if (!spk.isValid()) continue;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(20, 20, 20, 170));
        p.drawRoundedRect(spk.adjusted(-2, -1, 2, 1), 3, 3);
        const QIcon ic = states_[i].muted ? jefe::qticons::speakerMuted() : jefe::qticons::speaker();
        ic.paint(&p, spk, Qt::AlignCenter, QIcon::Normal, QIcon::Off);
    }

    paintInOutBand(p, view_, r, in_, out_, /*handles*/ false);

    // Read-only playhead across all lanes (alignment with the scrubber;
    // not draggable — drag is reassigned to offset).
    const int xCur = xOf(view_, current_, width());
    p.setPen(QPen(QColor(0xd4, 0x77, 0x1e), 1));
    p.drawLine(xCur, 0, xCur, r.height());
}

int TimelineTracks_Qt::labelX(const jefe::qt::TrackTimelineState& s) const {
    // Pinned to the left of the visible part of the bar, so it never scrolls off.
    return std::max(xOf(view_, s.rangeStart, width()), kScrubberPad);
}

QRect TimelineTracks_Qt::speakerRect(int track, const jefe::qt::TrackTimelineState& s) const {
    if (!s.present || !s.hasAudio) return QRect();
    const int xStart = labelX(s);
    const int lh = laneHeight();
    const QFontMetrics fm(font());
    const int x = xStart + 4 + fm.horizontalAdvance(QChar('A' + track)) + 6;
    const int y = laneTopY(track) + (jefe::qt::getThumbnailsEnabled() ? 1 : std::max(lh / 2 - 9, 1));
    return QRect(x, y, 14, 14);
}

void TimelineTracks_Qt::paintWaveform(QPainter& p, int track, const QRect& strip,
                                      const jefe::qt::TrackTimelineState& s) {
    p.fillRect(strip, QColor(20, 20, 20));
    const auto& w = waves_[track];
    if (!w.present || w.peaks.empty() || w.rateNum <= 0) return;
    QColor c(150, 185, 150);
    if (s.muted) c.setAlphaF(0.35);
    const double start = view_->start(), fpp = view_->framesPerPx();
    const int x0 = std::max(strip.left(), kScrubberPad);
    const int x1 = std::min(strip.right(), width() - kScrubberPad);
    // timeline frame -> movie sample: movie frame = frame - 1 - offset; 48 kHz.
    const double samplesPerFrame = 48000.0 * w.rateDen / w.rateNum;
    auto binAt = [&](double px) {
        const double frame = start + (px - kScrubberPad) * fpp;
        const double sample = (frame - 1 - s.offset) * samplesPerFrame;
        return (sample - double(w.firstSample)) * w.binsPerSecond / 48000.0;
    };
    p.setPen(c);
    const int mid = strip.center().y();
    for (int x = x0; x <= x1; ++x) {
        const double b0 = binAt(x), b1 = binAt(x + 1);
        if (b1 <= 0) continue;
        const int i0 = std::max(int(std::floor(b0)), 0);
        const int i1 = std::min(std::max(int(std::ceil(b1)) - 1, i0), int(w.peaks.size()) - 1);
        if (i0 > i1) continue;
        float pk = 0.f;
        for (int i = i0; i <= i1; ++i) pk = std::max(pk, w.peaks[size_t(i)]);
        const int h = pk > 0.002f ? std::clamp(int(pk * strip.height() + 0.5f), 1, strip.height()) : 0;
        if (h > 0) p.drawLine(x, mid - h / 2, x, mid - h / 2 + h - 1);
    }
}

int TimelineTracks_Qt::trackAtY(int y) const {
    const int t = y / std::max(laneHeight(), 1);
    return std::clamp(t, 0, 3);
}

QPixmap TimelineTracks_Qt::thumbPixmap(int track, int frameIndex) {
    const int key = (track << 24) | (frameIndex & 0x00FFFFFF);
    auto it = thumbCache_.find(key);
    if (it != thumbCache_.end()) return it.value();
    jefe::qt::ThumbPixels t = jefe::qt::getTrackThumbnail(track, frameIndex);
    QPixmap pm;
    if (t.present) {
        // QImage wraps the temporary buffer; copy() forces a deep copy so
        // the vector can go away.
        QImage img(t.rgba.data(), t.w, t.h, t.w * 4, QImage::Format_RGBA8888);
        pm = QPixmap::fromImage(img.copy());
        thumbCache_.insert(key, pm);   // only cache real thumbs
    }
    return pm;
}

void TimelineTracks_Qt::paintFilmstrip(QPainter& p, int track, int laneY,
                                       int laneH,
                                       const jefe::qt::TrackTimelineState& s) {
    // Lane splits into a thumbnail strip (top) and a thin loaded bar.
    const int barH = 4;
    const int gap = 1;
    const int stripTop = laneY + 2;
    const int waveH = s.hasAudio ? 8 : 0;   // waveform strip above the loaded bar
    const int stripH = laneH - barH - 4 - waveH;
    if (stripH < 6) return;  // lane too short; nothing legible to draw

    // A thumbnail is always its natural width (stripH x frame aspect), never
    // squeezed or cropped. Probe one decoded thumbnail; fall back to 16:9.
    double aspect = 16.0 / 9.0;
    {
        QPixmap probe = thumbPixmap(track, s.firstLoadedFrame - s.rangeStart);
        if (probe.isNull()) probe = thumbPixmap(track, 0);   // nothing resident: try the first frame
        if (!probe.isNull() && probe.height() > 0)
            aspect = (double)probe.width() / probe.height();
    }
    const int naturalW = std::max((int)(stripH * aspect + 0.5), 2);

    // Walk the whole visible track, not just the loaded frames: a thumbnail
    // outlives its frame's texture, so the strip stays a map of the clip.
    // Only the visible frames, and the loop jumps over frames a drawn thumbnail covers, so
    // the work follows the pixels, not the frame count.
    // Long clips keep a thumbnail only every `stride` frames, so the walk visits those frames.
    const int stride = jefe::timeline::thumbStride(s.numFrames);
    auto storedFrom = [&](int f) {   // the first frame >= f that has a thumbnail slot
        return s.rangeStart + jefe::timeline::nextThumbIndex(f - s.rangeStart, stride);
    };
    const int firstVis = storedFrom(std::max(s.rangeStart, view_->frameFromX(kScrubberPad)));
    const int lastVis  = std::min(s.rangeEnd, view_->frameFromX(width() - kScrubberPad));
    const double rightLimit = width() - kScrubberPad - naturalW;
    double lastRight = -1e9;
    for (int f = firstVis; f <= lastVis; ) {
        const double cx = view_->xFromFrame(f + 0.5);   // the cell's centre
        double x = cx - naturalW / 2.0;
        if (x < lastRight + gap) {                    // overlaps prev → jump past it
            f = storedFrom(std::max(f + 1, view_->frameFromX(lastRight + gap + naturalW / 2.0)));
            continue;
        }
        const int frameIndex = f - s.rangeStart;
        const QPixmap pm = frameIndex >= 0 ? thumbPixmap(track, frameIndex) : QPixmap();
        if (pm.isNull()) {                            // not decoded yet: try a pixel further on
            f = storedFrom(std::max(f + 1, view_->frameFromX(cx + 1)));
            continue;
        }
        x = std::clamp(x, (double)kScrubberPad, std::max((double)kScrubberPad, rightLimit));
        // Target matches the source aspect, so this fills exactly — no pad/crop.
        const QPixmap scaled = pm.scaled(naturalW, stripH, Qt::IgnoreAspectRatio,
                                         Qt::SmoothTransformation);
        p.drawPixmap((int)(x + 0.5), stripTop, scaled);
        if (firstThumbDrawn_[track] < 0) firstThumbDrawn_[track] = frameIndex;
        lastRight = x + naturalW;
        f = storedFrom(f + 1);
    }

    if (s.hasAudio) {
        const int xA = xOf(view_, s.rangeStart, width());
        const int xB = xOf(view_, s.rangeEnd + 1, width());
        paintWaveform(p, track, QRect(xA, laneY + laneH - barH - 1 - waveH, std::max(xB - xA, 1), waveH), s);
    }

    // Thin loaded bar beneath the strip.
    for (const auto& seg : segments_[track]) {
        const int xL0 = xOf(view_, seg.first, width());
        const int xL1 = xOf(view_, seg.second + 1, width());
        p.fillRect(QRect(xL0, laneY + laneH - barH - 1, std::max(xL1 - xL0, 1), barH),
                   QColor(150, 185, 150));
    }
}

void TimelineTracks_Qt::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return;
    const int track = trackAtY((int)e->position().y());

    // The speaker toggle is hit-tested first: it must not start an offset drag.
    {
        const QRect spk = speakerRect(track, states_[track]);
        if (spk.isValid() && spk.adjusted(-2, -1, 2, 1).contains(e->position().toPoint())) {
            jefe::qt::setTrackMuted(track, !states_[track].muted);
            refresh();
            return;
        }
    }

    if (e->modifiers() & Qt::AltModifier) {
        // Alt+click: load the track's sequence from the clicked frame on.
        const int frame = view_->frameFromX(e->position().x());
        jefe::qt::startLoadingTrackAt(track, frame);
        return;
    }

    // Begin a drag-to-offset gesture on this track.
    dragTrack_ = track;
    dragAccumPx_ = 0.0;
    dragPrevX_ = (int)e->position().x();
}

void TimelineTracks_Qt::mouseMoveEvent(QMouseEvent* e) {
    if (dragTrack_ < 0 || !(e->buttons() & Qt::LeftButton)) {
        // Hover: the offset cursor only over a loaded track.
        const bool loaded = states_[trackAtY((int)e->position().y())].present;
        const Qt::CursorShape want = loaded ? Qt::SizeHorCursor : Qt::ArrowCursor;
        if (cursor().shape() != want) setCursor(want);
        return;
    }
    const int x = (int)e->position().x();
    dragAccumPx_ += (x - dragPrevX_);
    dragPrevX_ = x;

    const double frameW = 1.0 / view_->framesPerPx();   // one frame of offset per cell width
    while (dragAccumPx_ >= frameW || dragAccumPx_ <= -frameW) {
        const int step = dragAccumPx_ > 0 ? 1 : -1;
        jefe::qt::setTrackOffset(dragTrack_,
                                 jefe::qt::getTrackOffset(dragTrack_) + step);
        dragAccumPx_ -= step * frameW;
    }
    refresh();
}

void TimelineTracks_Qt::mouseReleaseEvent(QMouseEvent* e) {
    Q_UNUSED(e);
    dragTrack_ = -1;
    dragAccumPx_ = 0.0;
}

void TimelineTracks_Qt::contextMenuEvent(QContextMenuEvent* e) {
    const int track = trackAtY(e->y());
    QMenu menu(this);

    QAction* hold = menu.addAction("Hold last frame");
    hold->setCheckable(true);
    hold->setChecked(jefe::qt::getTrackHoldMode(track));

    QAction* setOff = menu.addAction("Set offset…");

    QAction* mute = nullptr;
    if (states_[track].hasAudio) {
        mute = menu.addAction("Mute audio");
        mute->setCheckable(true);
        mute->setChecked(states_[track].muted);
    }

    menu.addSeparator();
    QAction* thumbs = menu.addAction("Show frame thumbnails");
    thumbs->setCheckable(true);
    thumbs->setChecked(jefe::qt::getThumbnailsEnabled());

    QAction* chosen = menu.exec(e->globalPos());
    if (chosen == hold) {
        jefe::qt::setTrackHoldMode(track, hold->isChecked());
        refresh();
    } else if (mute && chosen == mute) {
        jefe::qt::setTrackMuted(track, mute->isChecked());
        refresh();
    } else if (chosen == thumbs) {
        jefe::qt::setThumbnailsEnabled(thumbs->isChecked());
        refresh();
    } else if (chosen == setOff) {
        bool ok = false;
        const int cur = jefe::qt::getTrackOffset(track);
        const int v = QInputDialog::getInt(this, "Track offset",
                          QString("Offset for track %1 (frames):")
                              .arg(QChar('A' + track)),
                          cur, -100000, 100000, 1, &ok);
        if (ok) {
            jefe::qt::setTrackOffset(track, v);
            refresh();
        }
    }
}

void TimelineTracks_Qt::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void TimelineTracks_Qt::dropEvent(QDropEvent* e) {
    if (!e->mimeData()->hasUrls()) return;
    const int track = trackAtY((int)e->position().y());
    const QList<QUrl> urls = e->mimeData()->urls();
    if (urls.isEmpty()) return;
    const QString path = urls.first().toLocalFile();
    if (path.isEmpty()) return;
    // Reuse the standard load path, targeting this row's sequence.
    jefe::qt::loadFileIntoPlate(path.toStdString(), track, true, 1.0f);
    e->acceptProposedAction();
    refresh();
}

// ---- TimelinePanel_Qt ----

void TimelinePanel_Qt::setTakesKeyFocus(bool on) {
    const Qt::FocusPolicy p = on ? Qt::ClickFocus : Qt::NoFocus;
    scrubber_->setFocusPolicy(p);
    tracks_->setFocusPolicy(p);
}

TimelinePanel_Qt::TimelinePanel_Qt(QWidget* parent) : QWidget(parent) {
    setObjectName("timeline.panel");
    setAccessibleName("Timeline and transport");
    view_ = new TimelineView_Qt(this);

    namespace ui = jefe::qt::ui;
    // Wrapping row: four groups that flow onto extra lines in a narrow dock.
    // The host keeps its minimum height at the wrapped height, so a short dock keeps every line.
    auto* transportHost = new QWidget(this);
    transportHost->setObjectName("transport.host");
    // Groups kGapGroup apart (a label and its field are kGapTight, pairs kGap), side
    // margins kGap to share the lanes' left edge.
    auto* transport = new FlowLayout_Qt(transportHost, 0, ui::kGapGroup, ui::kGapTight);
    transport->setContentsMargins(ui::kGap, ui::kGapTight, ui::kGap, ui::kGapTight);
    ui::keepMinHeightForWidth(transportHost);

    auto makeButton = [this](const QIcon& icon, const QString& tip,
                              const QString& objectName,
                              const QString& accessibleName) {
        auto* b = new QPushButton(this);   // icon transport buttons
        b->setIcon(icon);
        b->setToolTip(tip);
        b->setObjectName(objectName);
        b->setAccessibleName(accessibleName);
        ui::makeIconButton(b);
        return b;
    };

    auto makeSmallLabel = [this](const QString& text) {
        auto* l = new QLabel(text, this);
        l->setProperty("timelineCaption", true);  // muted caption colour (theme)
        return l;
    };

    // Width comes from sizeHint, which covers the widest value of the range; the
    // floor keeps 5-digit frames fitting when a short sequence narrows the range.
    auto makeSpin = [this](int minVal, int maxVal,
                            const QString& objectName,
                            const QString& accessibleName) {
        auto* s = new QSpinBox(this);
        s->setRange(minVal, maxVal);
        s->setAlignment(Qt::AlignRight);
        s->setButtonSymbols(QAbstractSpinBox::NoButtons);
        s->ensurePolished();
        s->setMinimumWidth(s->sizeHint().width());
        s->setObjectName(objectName);
        s->setAccessibleName(accessibleName);
        return s;
    };

    // A label and its control as one unit, so a pair never splits across rows.
    auto makePair = [this, &makeSmallLabel](const QString& text, QWidget* field) {
        auto* w = new QWidget(this);
        auto* h = new QHBoxLayout(w);
        ui::applyRowMetrics(h, ui::kGapTight);
        h->addWidget(makeSmallLabel(text));
        h->addWidget(field);
        return w;
    };

    // A group of widgets laid out on one line.
    auto makeGroup = [this](const QList<QWidget*>& items, int spacing) {
        auto* w = new QWidget(this);
        auto* h = new QHBoxLayout(w);
        ui::applyRowMetrics(h, spacing);
        for (QWidget* i : items) h->addWidget(i);
        return w;
    };

    rewBtn_      = makeButton(jefe::qticons::rewind(), "Rewind to start (Home)",
                              "transport.rewind.button", "Rewind to start");
    stepBackBtn_ = makeButton(jefe::qticons::stepBack(), "Step back one frame (Left)",
                              "transport.stepback.button", "Step back");
    playBtn_     = makeButton(jefe::qticons::play(), "Play / Pause (Space)",
                              "transport.play.button", "Play / Pause");
    stepFwdBtn_  = makeButton(jefe::qticons::stepForward(), "Step forward one frame (Right)",
                              "transport.stepforward.button", "Step forward");
    ffwdBtn_     = makeButton(jefe::qticons::fastForward(), "Fast forward to end (End)",
                              "transport.fastforward.button", "Fast forward");

    transport->addWidget(makeGroup({rewBtn_, stepBackBtn_, playBtn_, stepFwdBtn_, ffwdBtn_},
                                   ui::kGapTight));

    loopMode_ = new QComboBox(this);
    loopMode_->addItems({"Once", "Loop", "Bounce"});   // sized by sizeHint to the widest item
    loopMode_->setObjectName("transport.loop.combo");
    loopMode_->setAccessibleName("Loop mode");
    loopMode_->setToolTip("At the out point: stop (Once), wrap to the in point (Loop) or reverse (Bounce)");
    transport->addWidget(loopMode_);

    frameSpin_ = makeSpin(1, 99999,
                          "transport.frame.spin", "Current frame");
    inSpin_ = makeSpin(1, 99999,
                       "transport.in.spin", "In point");
    outSpin_ = makeSpin(1, 99999,
                        "transport.out.spin", "Out point");
    frameSpin_->setToolTip("Current frame");
    inSpin_->setToolTip("In point: the first frame played");
    outSpin_->setToolTip("Out point: the last frame played");
    inOutLength_ = makeSmallLabel(QString());
    inOutLength_->setObjectName("transport.inout.length.label");
    inOutLength_->setAccessibleName("In to Out length");
    inOutLength_->setToolTip("Length of In to Out: frames and timecode");
    transport->addWidget(makeGroup({makePair("Frame", frameSpin_), makePair("In", inSpin_),
                                    makePair("Out", outSpin_)}, ui::kGap));
    // Its own flow item right after Out, so a narrow dock wraps it instead of clipping the group.
    transport->addWidget(inOutLength_);

    fpsSpin_ = new QDoubleSpinBox(this);
    fpsSpin_->setRange(1.0, 120.0);
    fpsSpin_->setDecimals(3);
    fpsSpin_->setValue(24.0);
    fpsSpin_->setAlignment(Qt::AlignRight);
    fpsSpin_->setButtonSymbols(QAbstractSpinBox::NoButtons);
    fpsSpin_->setObjectName("transport.fps.spin");
    fpsSpin_->setAccessibleName("Target FPS");
    fpsSpin_->setToolTip("Playback rate, in frames per second");

    thumbsBtn_ = new QPushButton(this);   // filmstrip icon
    thumbsBtn_->setIcon(jefe::qticons::filmstrip());
    thumbsBtn_->setCheckable(true);
    thumbsBtn_->setChecked(jefe::qt::getThumbnailsEnabled());
    thumbsBtn_->setToolTip("Show frame thumbnails on the timeline");
    thumbsBtn_->setObjectName("transport.thumbnails.toggle");
    thumbsBtn_->setAccessibleName("Show frame thumbnails");
    ui::makeIconButton(thumbsBtn_);
    // The rate, then the thumbnails view toggle on its own: it is a view option, not part of the rate.
    transport->addWidget(makePair("FPS", fpsSpin_));

    // View: zoom to fit, zoom to In-Out, show the playhead, follow it while playing.
    using jefe::shortcuts::tooltipWithKey;
    zoomFitBtn_ = makeButton(jefe::qticons::zoomFit(),
                             tooltipWithKey("Zoom to fit the whole timeline", "timeline.zoom-fit"),
                             "timeline.zoom.fit.button", "Zoom to fit");
    zoomInOutBtn_ = makeButton(jefe::qticons::zoomInOut(),
                               tooltipWithKey("Zoom to In / Out", "timeline.zoom-inout"),
                               "timeline.zoom.inout.button", "Zoom to In / Out");
    playheadBtn_ = makeButton(jefe::qticons::playhead(), "Scroll to the playhead and follow it",
                              "timeline.zoom.playhead.button", "Show playhead");
    followBtn_ = makeButton(jefe::qticons::follow(),
                            "Follow the playhead while playing. Right-click: Page or Centred",
                            "timeline.follow.button", "Follow playhead");
    followBtn_->setCheckable(true);
    {
        QSettings st;
        follow_ = st.value("Timeline/follow", true).toBool();
        followMode_ = st.value("Timeline/followMode", "page").toString() == "centred"
            ? TimelineView_Qt::Follow::Centred : TimelineView_Qt::Follow::Page;
    }
    followBtn_->setChecked(follow_);
    followBtn_->setContextMenuPolicy(Qt::CustomContextMenu);
    transport->addWidget(makeGroup({zoomFitBtn_, zoomInOutBtn_, playheadBtn_, followBtn_}, ui::kGapTight));
    connect(zoomFitBtn_, &QPushButton::clicked, this, [this] { zoomToFit(); });
    connect(zoomInOutBtn_, &QPushButton::clicked, this, [this] { zoomToInOut(); });
    connect(playheadBtn_, &QPushButton::clicked, this, [this] { showPlayhead(); });
    connect(followBtn_, &QPushButton::toggled, this, [this](bool on) { setFollow(on, true); });
    connect(followBtn_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QMenu menu(this);
        auto* group = new QActionGroup(&menu);
        QAction* page = menu.addAction("Page");
        QAction* centred = menu.addAction("Centred");
        for (QAction* a : {page, centred}) { a->setCheckable(true); group->addAction(a); }
        (followMode_ == TimelineView_Qt::Follow::Centred ? centred : page)->setChecked(true);
        QAction* chosen = menu.exec(followBtn_->mapToGlobal(pos));
        if (!chosen) return;
        setFollowMode(chosen == centred ? TimelineView_Qt::Follow::Centred : TimelineView_Qt::Follow::Page, true);
    });
    // Rebinding a key in Preferences updates the two key-carrying tooltips.
    connect(&jefe::shortcuts::Registry::instance(), &jefe::shortcuts::Registry::changed, this, [this] {
        zoomFitBtn_->setToolTip(jefe::shortcuts::tooltipWithKey("Zoom to fit the whole timeline", "timeline.zoom-fit"));
        zoomInOutBtn_->setToolTip(jefe::shortcuts::tooltipWithKey("Zoom to In / Out", "timeline.zoom-inout"));
    });
    // A hand scroll or zoom (wheel, pinch, swipe, range bar) turns Follow off for the session.
    connect(view_, &TimelineView_Qt::userMoved, this, [this] { setFollow(false, false); });

    transport->addWidget(thumbsBtn_);
    connect(thumbsBtn_, &QPushButton::toggled, this, [this](bool on) {
        jefe::qt::setThumbnailsEnabled(on);
        if (tracks_) tracks_->refresh();
    });

    rollingCache_ = new QPushButton(this);   // circular arrow: frames roll through memory
    rollingCache_->setIcon(jefe::qticons::refresh());
    rollingCache_->setCheckable(true);
    rollingCache_->setChecked(jefe::qt::getRollingCache());
    rollingCache_->setToolTip(
        "Rolling cache\n"
        "On: frames load around the playhead and unload behind it, so long clips play end to end.\n"
        "Off: every track loads from the in point until memory is full and keeps it; playback "
        "follows the loop mode over what is loaded. Alt-click the timeline (or Alt+I) to load from another frame.");
    rollingCache_->setObjectName("transport.rollingcache.toggle");
    rollingCache_->setAccessibleName("Rolling cache");
    ui::makeIconButton(rollingCache_);
    transport->addWidget(rollingCache_);
    connect(rollingCache_, &QPushButton::toggled, this, [](bool on) {
        jefe::qt::setRollingCache(on);
        QSettings().setValue("Engine/rollingCache", on);
    });

    scrubber_ = new TimelineScrubber_Qt(view_, this);
    tracks_   = new TimelineTracks_Qt(view_, this);
    rangeBar_ = new TimelineRangeBar_Qt(view_, this);

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(transportHost);
    outer->addWidget(scrubber_);
    outer->addWidget(tracks_, /*stretch*/ 1);
    outer->addWidget(rangeBar_);

    setMinimumWidth(360);

    // ---- Wire widgets → playbackManager via the bridge ----
    connect(rewBtn_,      &QPushButton::clicked, this, []() { jefe::qt::rewindPlayback(); });
    connect(ffwdBtn_,     &QPushButton::clicked, this, []() { jefe::qt::fastFwdPlayback(); });
    connect(playBtn_,     &QPushButton::clicked, this, []() { jefe::qt::togglePlayFwd(); });
    connect(stepBackBtn_, &QPushButton::clicked, this, []() {
        // Stepping while playing pauses (per gfcPlaybackManager); the
        // refresh tick will pick up the new state on the next pulse.
        jefe::qt::stepFrame(-1);
    });
    connect(stepFwdBtn_,  &QPushButton::clicked, this, []() {
        jefe::qt::stepFrame(+1);
    });

    connect(loopMode_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [](int idx) { jefe::qt::setLoopMode(idx); });

    connect(frameSpin_, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [](int v) { jefe::qt::seekToFrame(v); });
    connect(inSpin_,    QOverload<int>::of(&QSpinBox::valueChanged),
            this, [](int v) { jefe::qt::setInPoint(v); });
    connect(outSpin_,   QOverload<int>::of(&QSpinBox::valueChanged),
            this, [](int v) { jefe::qt::setOutPoint(v); });

    connect(fpsSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [](double v) { jefe::qt::setTargetFPS((float)v); });

    connect(scrubber_, &TimelineScrubber_Qt::seek,
            this, [](int v) { jefe::qt::seekToFrame(v); });
    connect(scrubber_, &TimelineScrubber_Qt::loadFrom,
            this, [](int v) { jefe::qt::loadAllFromFrame(v); });
    connect(scrubber_, &TimelineScrubber_Qt::inOutDragged, this, [this](int in, int out) {
        // Setting one point past the other drags it along, so move the leading one first.
        if (in > jefe::qt::getInPoint()) { jefe::qt::setOutPoint(out); jefe::qt::setInPoint(in); }
        else { jefe::qt::setInPoint(in); jefe::qt::setOutPoint(out); }
        refreshFromPlayback();
    });
    connect(scrubber_, &TimelineScrubber_Qt::contextAction, this, [this](int which, int frame) {
        if (which == 0) jefe::qt::setInPoint(frame);
        else if (which == 1) jefe::qt::setOutPoint(frame);
        else { jefe::qt::setInPoint(jefe::qt::getFromFrame()); jefe::qt::setOutPoint(jefe::qt::getToFrame()); }
        refreshFromPlayback();
    });

    refreshFromPlayback();
}

void TimelinePanel_Qt::refreshFromPlayback() {
    // Track rows update independently of the transport values (the loaded fill
    // grows during decode); refresh() is cache-gated.
    tracks_->refresh();

    // Keep the thumbnails toggle in sync if changed elsewhere (e.g. the track
    // right-click menu); signal-blocked so it doesn't re-enter.
    if (thumbsBtn_) {
        const bool on = jefe::qt::getThumbnailsEnabled();
        if (thumbsBtn_->isChecked() != on) {
            const QSignalBlocker b(thumbsBtn_);
            thumbsBtn_->setChecked(on);
        }
    }

    const int from = jefe::qt::getFromFrame();
    const int to   = jefe::qt::getToFrame();
    const int cur  = jefe::qt::getCurrentFrame();
    const int in   = jefe::qt::getInPoint();
    const int out  = jefe::qt::getOutPoint();
    const int loop = jefe::qt::getLoopMode();
    const float fps = jefe::qt::getTargetFPS();
    const bool playing = jefe::qt::isPlaying();

    // Fast-path: nothing changed since the last tick, so every setter below
    // would be a no-op that still walks QAccessible / AppKit. Skip the pass.
    if (lastCacheValid_
        && from == lastFrom_ && to == lastTo_ && cur == lastCur_
        && in == lastIn_ && out == lastOut_ && loop == lastLoop_
        && fps == lastFps_ && playing == lastPlaying_) {
        return;
    }

    {
        const QSignalBlocker bFrame(frameSpin_);
        const QSignalBlocker bIn(inSpin_);
        const QSignalBlocker bOut(outSpin_);
        const QSignalBlocker bFps(fpsSpin_);
        const QSignalBlocker bLoop(loopMode_);

        // The current frame can sit anywhere on the timeline, outside In-Out too, so its
        // spin covers the view bounds [from, max(to, out)]. Re-set ranges only on a change:
        // setRange fires AX notifications.
        constexpr int kRangeMax = 9999999;
        if (from != lastFrom_ || to != lastTo_ || out != lastOut_) {
            frameSpin_->setRange(std::max(from, 1), std::max({to, out, 1}));
            inSpin_->setRange(1, kRangeMax);
            outSpin_->setRange(1, kRangeMax);
        }

        if (cur != lastCur_) frameSpin_->setValue(cur);
        if (in != lastIn_)   inSpin_->setValue(in);
        if (out != lastOut_) outSpin_->setValue(out);
        if (fps > 0.0f && fps != lastFps_) fpsSpin_->setValue(fps);
        if (loop != lastLoop_ && loop >= 0 && loop < loopMode_->count()) {
            loopMode_->setCurrentIndex(loop);
        }
    }

    // The view spans the whole timeline, including an Out past `to`. A load (from or to
    // moved) refits; anything else keeps the zoom (setBounds refits only a fitted view).
    view_->setBounds(from, std::max(to, out));
    if (from != lastFrom_ || to != lastTo_) view_->fitAll();
    if (in != lastIn_ || out != lastOut_) {
        scrubber_->setInOut(in, out);
        tracks_->setInOut(in, out);
        rangeBar_->setInOut(in, out);
    }
    if (in != lastIn_ || out != lastOut_ || fps != lastFps_)
        inOutLength_->setText(jefe::timeline::lengthText(out - in + 1, fps));
    if (cur != lastCur_) scrubber_->setCurrentFrame(cur);
    // Follow: the view turns a page (or recentres) when the playhead leaves it.
    if (playing && follow_ && cur != lastCur_) view_->ensureVisible(cur, followMode_);
    if (playing != lastPlaying_)
        playBtn_->setIcon(playing ? jefe::qticons::pause() : jefe::qticons::play());

    lastFrom_ = from; lastTo_ = to; lastCur_ = cur;
    lastIn_ = in; lastOut_ = out; lastLoop_ = loop;
    lastFps_ = fps; lastPlaying_ = playing;
    lastCacheValid_ = true;
}

void TimelinePanel_Qt::zoomStep(double factor) {
    const double xCur = view_->xFromFrame(jefe::qt::getCurrentFrame());
    const bool inView = xCur >= TimelineView_Qt::kPad && xCur <= view_->width() - TimelineView_Qt::kPad;
    view_->zoomAt(factor, inView ? xCur : view_->width() / 2.0);
}

void TimelinePanel_Qt::zoomToFit() { view_->fitAll(); }

void TimelinePanel_Qt::zoomToInOut() { view_->fitRange(jefe::qt::getInPoint(), jefe::qt::getOutPoint()); }

void TimelinePanel_Qt::showPlayhead() {
    view_->ensureVisible(jefe::qt::getCurrentFrame(), TimelineView_Qt::Follow::Page);
    setFollow(true, false);
}

void TimelinePanel_Qt::setFollowMode(TimelineView_Qt::Follow mode, bool persist) {
    followMode_ = mode;
    if (persist)
        QSettings().setValue("Timeline/followMode", mode == TimelineView_Qt::Follow::Centred ? "centred" : "page");
}

void TimelinePanel_Qt::setFollow(bool on, bool persist) {
    follow_ = on;
    if (followBtn_ && followBtn_->isChecked() != on) {
        const QSignalBlocker b(followBtn_);
        followBtn_->setChecked(on);
    }
    if (persist) QSettings().setValue("Timeline/follow", on);
}

namespace jefe { namespace qt {
int timelineFirstThumbnailDrawn(int track) {
    if (track < 0 || track > 3) return -1;
    TimelineTracks_Qt w;
    w.resize(2400, 400);
    w.refresh();
    QImage img(w.size(), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::black);
    w.render(&img);
    return w.firstThumbnailDrawn(track);
}
}}  // namespace jefe::qt
