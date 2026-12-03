// SPDX-License-Identifier: GPL-2.0-or-later
// Timeline + transport dock content. Top row is the transport bar
// (rewind / step-back / play-pause / step-fwd / fast-fwd / loop mode /
// frame counter / in / out / FPS). Below it the ruler (TimelineScrubber_Qt) and the
// track lanes, both mapped through one zoomable TimelineView_Qt owned by the panel.
//
// Widgets push edits into gfcPlaybackManager (via the bridge) and a
// refreshFromState() slot pulls back the manager's current values so
// playback advances tracked by the QTimer tick are visible. Using the
// usual Qt signal-block dance to avoid feedback loops between a setter
// and a programmatic widget update.
#ifndef JEFECHECK_QT_TIMELINE_PANEL_H
#define JEFECHECK_QT_TIMELINE_PANEL_H

#include <QWidget>
#include <QHash>
#include <QPixmap>

#include <array>
#include <vector>

#include "SequenceLoadBridge_qt.h"   // jefe::qt::TrackTimelineState
#include "TimelineView_qt.h"

class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPaintEvent;
class QMouseEvent;
class QContextMenuEvent;
class QDragEnterEvent;
class QDropEvent;
class QPushButton;
class QSpinBox;
class QResizeEvent;
class QWheelEvent;
class TimelineRangeBar_Qt;

class TimelineScrubber_Qt : public QWidget {
    Q_OBJECT
public:
    explicit TimelineScrubber_Qt(TimelineView_Qt* view, QWidget* parent = nullptr);

    TimelineView_Qt* view() const { return view_; }
    void setInOut(int in, int out);
    void setCurrentFrame(int frame);

    // What a press at `pos` would grab. Alt-click (load from here) is checked before this.
    // A handle is within 5 px of its line and beats Slide; Slide is Cmd/Ctrl strictly
    // between the handles; anything else seeks.
    enum class Hit { InHandle, OutHandle, Slide, Seek };
    Hit hitTest(QPointF pos, Qt::KeyboardModifiers mods) const;

signals:
    // Emitted on click or drag inside the scrubber. The frame is the cell under the
    // pointer, clamped to the view bounds (so outside In-Out too); the panel seeks to it.
    void seek(int frame);
    void loadFrom(int frame);   // Alt/Option-click: load every track from this frame
    void inOutDragged(int in, int out);   // a handle drag or a slide; the panel applies it
    void contextAction(int which, int frame);   // 0 Set In Here, 1 Set Out Here, 2 Reset In and Out

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    bool event(QEvent* e) override;

private:
    void updateCursor(QPointF pos, Qt::KeyboardModifiers mods);

    TimelineView_Qt* view_;
    bool loadFromClick_ = false;   // an Alt-click press: the drag after it does not scrub
    // The gesture the current press started, and In/Out, the bounds and snap targets at the press.
    Hit drag_ = Hit::Seek;
    bool pressed_ = false;
    double pressX_ = 0;
    int pressIn_ = 1, pressOut_ = 1, pressFrom_ = 1, pressTo_ = 1;
    std::vector<int> snapTargets_;

    int in_ = 1;
    int out_ = 1;
    int current_ = 1;
};

class TimelineTracks_Qt : public QWidget {
    Q_OBJECT
public:
    // With no view (a standalone test widget) it makes its own, fitted to [from, to].
    explicit TimelineTracks_Qt(TimelineView_Qt* view = nullptr, QWidget* parent = nullptr);
    TimelineView_Qt* view() const { return view_; }
    void setInOut(int in, int out);

    // Pull global range, current frame, and the 4 per-track states from
    // the bridge; cache-compare and repaint only on change. Driven from
    // TimelinePanel_Qt::refreshFromPlayback. Cheap when idle.
    void refresh();
    int firstThumbnailDrawn(int track) const { return firstThumbDrawn_[track]; }

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dropEvent(QDropEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    bool event(QEvent* e) override;

private:
    TimelineView_Qt* view_;
    bool ownsView_ = false;
    int in_ = 1;
    int out_ = 1;
    int laneTopY(int track) const;   // y of lane `track`'s top edge
    int laneHeight() const;          // per-lane height
    int trackAtY(int y) const;       // which lane (0..3) contains y
    QPixmap thumbPixmap(int track, int frameIndex);   // fetch+cache
    void paintFilmstrip(QPainter& p, int track, int laneY, int laneH,
                        const jefe::qt::TrackTimelineState& s);
    // Thin waveform strip (peak per pixel column) inside `strip`; dim when muted.
    void paintWaveform(QPainter& p, int track, const QRect& strip,
                       const jefe::qt::TrackTimelineState& s);
    // Speaker toggle rect (right of the track letter); empty when the track has no audio.
    QRect speakerRect(int track, const jefe::qt::TrackTimelineState& s) const;
    int labelX(const jefe::qt::TrackTimelineState& s) const;   // lane label x, pinned in view
    void paintLaneLabel(QPainter& p, const QFontMetrics& fm, int track, int x, int baseline,
                        int maxRight, const jefe::qt::TrackTimelineState& s) const;

    // Cached peak summaries; refetched only when audioPeaksVersion changes.
    std::array<jefe::qt::WaveformPeaks, 4> waves_{};

    int current_ = 1;
    std::array<jefe::qt::TrackTimelineState, 4> states_{};
    // Loaded runs per track (1-based inclusive timeline frames), refetched only
    // when a track's loadedVersion or offset moves.
    std::vector<std::pair<int, int>> segments_[4];

    std::array<int, 4> firstThumbDrawn_{{-1, -1, -1, -1}};   // per paint, for the test hook

    // Cached thumbnail pixmaps, keyed by (track << 24) | frameIndex.
    QHash<int, QPixmap> thumbCache_;
    bool lastThumbsEnabled_ = true;

    // Drag-to-offset state. Left-drag accumulates dx (vs dragPrevX_);
    // each whole-frame worth of motion steps the dragged track's offset
    // by +/-1. dragTrack_ == -1 means no gesture in progress.
    int    dragTrack_ = -1;
    double dragAccumPx_ = 0.0;
    int    dragPrevX_ = 0;
};

class TimelinePanel_Qt : public QWidget {
    Q_OBJECT
public:
    explicit TimelinePanel_Qt(QWidget* parent = nullptr);

    // The two painted widgets that take Player-scope shortcuts (transport keys).
    TimelineScrubber_Qt* scrubber() const { return scrubber_; }
    TimelineTracks_Qt* tracks() const { return tracks_; }
    // The one zoom/scroll state the ruler, the lanes and the range bar map through.
    TimelineView_Qt* view() const { return view_; }
    // Click focus for the scrubber and tracks, so Player keys reach them, only while the dock
    // floats. Docked they take none: the viewport keeps focus through a scrub, and with it the
    // W/E/Q/D/S hold drags, Return-to-chat and Escape.
    void setTakesKeyFocus(bool on);

    // Zoom keys and buttons. None of these turn Follow off: they are deliberate jumps, not
    // scrolling around (only wheel, pinch, swipe and the range bar do).
    void zoomStep(double factor);   // around the playhead when it is in view, else the centre
    void zoomToFit();
    void zoomToInOut();
    void showPlayhead();            // scroll the playhead into view and turn Follow back on
    // Follow: while playing, keep the playhead in view (Page or Centred). persist writes
    // QSettings Timeline/follow; a hand scroll turns it off for the session only.
    bool follow() const { return follow_; }
    void setFollow(bool on, bool persist);
    TimelineView_Qt::Follow followMode() const { return followMode_; }
    void setFollowMode(TimelineView_Qt::Follow mode, bool persist);   // persist: Timeline/followMode

public slots:
    // Pulls current frame, in/out, range, FPS, loop mode, playing state
    // from gfcPlaybackManager and pushes them into the widgets. Driven
    // from MainWindow_Qt's QTimer tick so the playhead advances during
    // playback. Cheap; signal-blocked so it doesn't loop back into the
    // setters.
    void refreshFromPlayback();

private:
    TimelineView_Qt* view_ = nullptr;
    TimelineScrubber_Qt* scrubber_ = nullptr;
    TimelineTracks_Qt* tracks_ = nullptr;
    TimelineRangeBar_Qt* rangeBar_ = nullptr;
    QPushButton* rewBtn_ = nullptr;
    QPushButton* stepBackBtn_ = nullptr;
    QPushButton* playBtn_ = nullptr;
    QPushButton* stepFwdBtn_ = nullptr;
    QPushButton* ffwdBtn_ = nullptr;
    QComboBox* loopMode_ = nullptr;
    QSpinBox* frameSpin_ = nullptr;
    QSpinBox* inSpin_ = nullptr;
    QSpinBox* outSpin_ = nullptr;
    QLabel* inOutLength_ = nullptr;   // "48 f · 00:00:02:00"
    QDoubleSpinBox* fpsSpin_ = nullptr;
    QPushButton* thumbsBtn_ = nullptr;
    QPushButton* rollingCache_ = nullptr;   // rolling cache on/off (circular-arrow toggle)
    QPushButton* zoomFitBtn_ = nullptr;
    QPushButton* zoomInOutBtn_ = nullptr;
    QPushButton* playheadBtn_ = nullptr;
    QPushButton* followBtn_ = nullptr;
    bool follow_ = true;
    TimelineView_Qt::Follow followMode_ = TimelineView_Qt::Follow::Page;

    // Last-seen playback values; refreshFromPlayback compares against
    // these and skips widget setters when nothing changed. Without this
    // the 60Hz tick fires setValue/setText/setRange unconditionally and
    // each one cascades through QAccessible/AppKit even when the value
    // is identical, dominating idle CPU sampling.
    int   lastFrom_     = -1;
    int   lastTo_       = -1;
    int   lastCur_      = -1;
    int   lastIn_       = -1;
    int   lastOut_      = -1;
    int   lastLoop_     = -1;
    float lastFps_      = -1.0f;
    bool  lastPlaying_  = false;
    bool  lastCacheValid_ = false;
};

#endif
