// SPDX-License-Identifier: GPL-2.0-or-later
// --timeline-zoom-test: the timeline's zoom, scroll, In/Out handles, range bar and Follow,
// driven with synthetic events on a generated 300-frame sequence. Prints TZ PASS|FAIL <name>.
// Windowed: it appears on screen. No real keystrokes are sent.
#include "MainWindow_qt.h"

#include "SequenceLoadBridge_qt.h"
#include "Shortcuts_qt.h"
#include "TimelinePanel_qt.h"
#include "TimelineView_qt.h"

#include <QAction>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QWheelEvent>

#include <cmath>
#include <cstdio>

namespace {

void settleFor(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

void sendWheel(QWidget* w, QPointF pos, QPoint angle, Qt::KeyboardModifiers mods, QPoint pixel = {}) {
    QWheelEvent e(pos, w->mapToGlobal(pos), pixel, angle, Qt::NoButton, mods,
                  pixel.isNull() ? Qt::NoScrollPhase : Qt::ScrollUpdate, false);
    QCoreApplication::sendEvent(w, &e);
}

void sendMouse(QWidget* w, QEvent::Type type, QPointF pos, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    const Qt::MouseButtons held = type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent e(type, pos, w->mapToGlobal(pos), Qt::LeftButton, held, mods);
    QCoreApplication::sendEvent(w, &e);
}

// Press at a, move in steps to b, release at b.
void drag(QWidget* w, QPointF a, QPointF b, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    sendMouse(w, QEvent::MouseButtonPress, a, mods);
    for (int i = 1; i <= 4; ++i) sendMouse(w, QEvent::MouseMove, a + (b - a) * (i / 4.0), mods);
    sendMouse(w, QEvent::MouseButtonRelease, b, mods);
}

}  // namespace

int MainWindow_Qt::runHeadlessTimelineZoomTest() {
    int fails = 0;
    auto check = [&](const char* name, bool ok, const QString& detail = {}) {
        if (ok) std::printf("TZ PASS %s\n", name);
        else { ++fails; std::printf("TZ FAIL %s: %s\n", name, qPrintable(detail)); }
        std::fflush(stdout);
    };

    // 300 small PNGs, frame number in the colour.
    const QString dir = QDir::tempPath() + "/jefecheck_tz";
    QDir().mkpath(dir);
    for (int i = 1; i <= 300; ++i) {
        const QString p = QString("%1/tz.%2.png").arg(dir).arg(i, 4, 10, QChar('0'));
        if (QFile::exists(p)) continue;
        QImage img(64, 36, QImage::Format_RGB32);
        img.fill(QColor(i % 256, (i * 7) % 256, (i * 13) % 256));
        img.save(p);
    }
    jefe::qt::loadFileIntoPlate((dir + "/tz.0001.png").toStdString(), 0, true, 1.0f);
    {
        QElapsedTimer t; t.start();
        while (jefe::qt::getToFrame() != 300 && t.elapsed() < 10000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    }
    if (jefe::qt::getToFrame() != 300) {
        std::printf("TZ FAIL load: to=%d\n", jefe::qt::getToFrame());
        return 2;
    }
    settleFor(300);

    TimelinePanel_Qt* panel = timelinePanelWidget_;
    TimelineView_Qt* v = panel->view();
    QWidget* scrub = panel->scrubber();
    QWidget* tracks = panel->tracks();
    auto state = [&] {
        return QString("start=%1 fpp=%2 fitted=%3 lo=%4 hi=%5 w=%6").arg(v->start()).arg(v->framesPerPx())
            .arg(v->isFitted()).arg(v->lo()).arg(v->hi()).arg(v->width());
    };
    auto refresh = [&] { panel->refreshFromPlayback(); QCoreApplication::processEvents(); };

    refresh();
    check("load-fits", v->isFitted() && v->lo() == 1 && v->hi() == 300, state());
    check("lanes-line-up", panel->scrubber()->view() == v && panel->tracks()->view() == v
                           && scrub->width() == tracks->width() && v->width() == scrub->width(),
          QString("scrub w=%1 tracks w=%2 ").arg(scrub->width()).arg(tracks->width()) + state());

    const int in0 = jefe::qt::getInPoint(), out0 = jefe::qt::getOutPoint();
    const int cur0 = jefe::qt::getCurrentFrame();
    const bool playing0 = jefe::qt::isPlaying();
    {
        const int fa = v->frameFromX(200);
        const double fpp = v->framesPerPx();
        sendWheel(scrub, QPointF(200, 10), QPoint(0, 120), Qt::NoModifier);
        check("wheel-zooms-at-pointer", v->frameFromX(200) == fa && v->framesPerPx() < fpp, state());
    }
    {
        const double s = v->start(), fpp = v->framesPerPx();
        sendWheel(tracks, QPointF(200, 20), QPoint(0, -120), Qt::ShiftModifier);
        check("shift-wheel-scrolls", v->start() > s && v->framesPerPx() == fpp, state());
    }
    refresh();
    check("zoom-leaves-transport", jefe::qt::getInPoint() == in0 && jefe::qt::getOutPoint() == out0
                                   && jefe::qt::getCurrentFrame() == cur0 && jefe::qt::isPlaying() == playing0,
          QString("in %1/%2 out %3/%4 cur %5/%6").arg(jefe::qt::getInPoint()).arg(in0)
              .arg(jefe::qt::getOutPoint()).arg(out0).arg(jefe::qt::getCurrentFrame()).arg(cur0));

    // A click outside In-Out seeks there.
    jefe::qt::setOutPoint(200);
    v->fitAll();
    refresh();
    {
        const double x = v->xFromFrame(250) + 0.5 / v->framesPerPx();   // middle of cell 250
        sendMouse(scrub, QEvent::MouseButtonPress, QPointF(x, 10));
        sendMouse(scrub, QEvent::MouseButtonRelease, QPointF(x, 10));
        refresh();
        check("click-outside-inout-seeks", jefe::qt::getCurrentFrame() == 250,
              QString("cur=%1 ").arg(jefe::qt::getCurrentFrame()) + state());
    }

    // ---- In/Out band and handles ----
    using Hit = TimelineScrubber_Qt::Hit;
    TimelineScrubber_Qt* ruler = panel->scrubber();
    jefe::qt::setInPoint(1);
    jefe::qt::setOutPoint(200);
    jefe::qt::seekToFrame(150);
    refresh();
    const int perPx4 = std::max((v->width() - 2 * TimelineView_Qt::kPad) / 4, 2);
    v->fitRange(100, 100 + perPx4 - 1);   // about 4 px per frame
    refresh();
    auto xEdge = [&](int f) { return v->xFromFrame(f); };
    const double xOut = xEdge(201);
    const double xMid = xEdge(140) + 0.5 / v->framesPerPx();
    // Handles grab in the ruler's lower half (their tabs); the upper half always scrubs, so the
    // playhead can be dragged even when it sits on In or Out (frame 1 right after a load).
    const double yTab = ruler->height() - 4, yTop = 4;
    check("hit-handle-beats-slide", ruler->hitTest({xOut, yTab}, Qt::ControlModifier) == Hit::OutHandle,
          QString("xOut=%1 ").arg(xOut) + state());
    check("hit-slide", ruler->hitTest({xMid, yTab}, Qt::ControlModifier) == Hit::Slide
                       && ruler->hitTest({xMid, yTab}, Qt::NoModifier) == Hit::Seek);
    check("hit-top-half-seeks", ruler->hitTest({xOut, yTop}, Qt::NoModifier) == Hit::Seek
                                && ruler->hitTest({xEdge(1), yTop}, Qt::NoModifier) == Hit::Seek);

    drag(ruler, {xOut, yTab}, {xEdge(152), yTab});
    refresh();
    check("drag-out-snaps-playhead", jefe::qt::getOutPoint() == 150,
          QString("out=%1 ppf=%2").arg(jefe::qt::getOutPoint()).arg(1.0 / v->framesPerPx()));
    drag(ruler, {xEdge(151), yTab}, {xEdge(152), yTab}, Qt::ShiftModifier);
    refresh();
    check("drag-out-shift-no-snap", jefe::qt::getOutPoint() == 151, QString("out=%1").arg(jefe::qt::getOutPoint()));

    {
        const int inB = jefe::qt::getInPoint(), outB = jefe::qt::getOutPoint();
        const int len = outB - inB;
        const double xa = xEdge(130) + 0.5 / v->framesPerPx();
        const int delta = v->frameFromX(xa + 40) - v->frameFromX(xa);
        drag(ruler, {xa, 10}, {xa + 40, 10}, Qt::ControlModifier);
        refresh();
        check("ctrl-drag-slides", jefe::qt::getOutPoint() - jefe::qt::getInPoint() == len
                                  && jefe::qt::getInPoint() == inB + delta,
              QString("in %1->%2 out %3->%4 delta=%5").arg(inB).arg(jefe::qt::getInPoint()).arg(outB)
                  .arg(jefe::qt::getOutPoint()).arg(delta));
    }
    {
        const int inB = jefe::qt::getInPoint(), outB = jefe::qt::getOutPoint();
        const double xa = xEdge(120) + 0.5 / v->framesPerPx();
        const int fa = v->frameFromX(xa);
        sendMouse(ruler, QEvent::MouseButtonPress, {xa, 10});
        sendMouse(ruler, QEvent::MouseButtonRelease, {xa, 10});
        refresh();
        check("plain-drag-seeks", jefe::qt::getCurrentFrame() == fa && jefe::qt::getInPoint() == inB
                                  && jefe::qt::getOutPoint() == outB,
              QString("cur=%1 want %2").arg(jefe::qt::getCurrentFrame()).arg(fa));
    }
    {
        auto* label = panel->findChild<QLabel*>("transport.inout.length.label");
        const QString want = jefe::timeline::lengthText(jefe::qt::getOutPoint() - jefe::qt::getInPoint() + 1,
                                                        jefe::qt::getTargetFPS());
        check("length-label", label && label->text() == want,
              QString("label='%1' want '%2'").arg(label ? label->text() : "missing", want));
    }

    // ---- Range scroll bar ----
    QWidget* bar = panel->findChild<QWidget*>("timeline.rangebar");
    check("rangebar-exists", bar != nullptr && bar->height() == 12,
          QString("h=%1").arg(bar ? bar->height() : -1));
    if (bar) {
        const double barUsable = bar->width() - 2 * TimelineView_Qt::kPad;
        const double total = v->hi() - v->lo() + 1;
        auto barX = [&](double frame) { return TimelineView_Qt::kPad + (frame - v->lo()) * barUsable / total; };
        v->fitAll();
        v->zoomAt(4.0, v->width() / 2.0);
        {
            const double s = v->start();
            const double mid = barX(v->start() + v->visibleFrames() / 2);
            drag(bar, {mid, 6}, {mid + 50, 6});
            const double want = 50 * total / barUsable;
            check("rangebar-drag-scrolls", std::abs((v->start() - s) - want) <= 1.0,
                  QString("moved %1 want %2").arg(v->start() - s).arg(want));
        }
        {
            const double left = v->start(), vis = v->visibleFrames();
            const double rightEdge = barX(v->start() + vis) - 1;
            drag(bar, {rightEdge, 6}, {rightEdge - 30, 6});
            check("rangebar-end-zooms", v->visibleFrames() < vis && std::abs(v->start() - left) < 1e-6,
                  QString("vis %1->%2 start %3->%4").arg(vis).arg(v->visibleFrames()).arg(left).arg(v->start()));
        }
        {
            v->setStart(v->lo());
            const double s = v->start(), vis = v->visibleFrames();
            const double x = barX(v->start() + vis) + 20;
            sendMouse(bar, QEvent::MouseButtonPress, {x, 6});
            sendMouse(bar, QEvent::MouseButtonRelease, {x, 6});
            check("rangebar-page", std::abs(v->start() - std::min(s + vis, v->hi() + 1 - vis)) < 1e-6,
                  QString("start %1->%2 vis %3").arg(s).arg(v->start()).arg(vis));
        }
    }

    // ---- Zoom keys, buttons and Follow ----
    auto& reg = jefe::shortcuts::Registry::instance();
    auto runCmd = [&reg](const char* id) { if (QAction* a = reg.action(id)) a->trigger(); };
    {
        v->fitAll();
        jefe::qt::seekToFrame(120);
        refresh();
        const double fpp = v->framesPerPx();
        const double xCur = v->xFromFrame(120);
        runCmd("timeline.zoom-in");
        check("key-zoom-in", std::abs(v->framesPerPx() - fpp / 1.5) < 1e-9 && std::abs(v->xFromFrame(120) - xCur) < 1e-6,
              QString("fpp %1->%2 x %3->%4").arg(fpp).arg(v->framesPerPx()).arg(xCur).arg(v->xFromFrame(120)));
        runCmd("timeline.zoom-out");
        check("key-zoom-out", std::abs(v->framesPerPx() - fpp) < 1e-9, state());
    }
    runCmd("timeline.zoom-in");
    runCmd("timeline.zoom-fit");
    check("key-fit", v->isFitted(), state());
    {
        jefe::qt::setInPoint(50);
        jefe::qt::setOutPoint(90);
        refresh();
        runCmd("timeline.zoom-inout");
        const double xi = v->xFromFrame(50), xo = v->xFromFrame(91);
        check("key-inout", std::abs(xi - TimelineView_Qt::kPad) <= 1 && std::abs(xo - (v->width() - TimelineView_Qt::kPad)) <= 1,
              QString("x(in)=%1 x(out+1)=%2 w=%3").arg(xi).arg(xo).arg(v->width()));
    }
    {
        QStringList missing;
        for (const char* n : {"timeline.zoom.fit.button", "timeline.zoom.inout.button",
                              "timeline.zoom.playhead.button", "timeline.follow.button"})
            if (!panel->findChild<QPushButton*>(n)) missing << n;
        check("buttons-exist", missing.isEmpty(), missing.join(", "));
    }
    {
        // Scroll the playhead out of view by hand (turns Follow off), then the Playhead button.
        jefe::qt::seekToFrame(280);
        refresh();
        sendWheel(tracks, QPointF(100, 20), QPoint(0, -120), Qt::ShiftModifier);   // a hand scroll
        v->setStart(v->lo());
        const bool offAfterWheel = !panel->follow();
        auto* b = panel->findChild<QPushButton*>("timeline.zoom.playhead.button");
        if (b) b->click();
        const double end = v->start() + v->visibleFrames();
        check("playhead-button-follows", offAfterWheel && panel->follow() && 280 >= v->start() && 281 <= end + 1e-6,
              QString("offAfterWheel=%1 follow=%2 ").arg(offAfterWheel).arg(panel->follow()) + state());
    }

    // ---- Follow during playback ----
    auto stopPlaying = [&] { if (jefe::qt::isPlaying()) jefe::qt::togglePlayFwd(); settleFor(100); };
    {
        jefe::qt::setInPoint(1);
        jefe::qt::setOutPoint(300);
        panel->setFollowMode(TimelineView_Qt::Follow::Page, /*persist*/ false);
        panel->setFollow(true, /*persist*/ false);
        refresh();
        v->fitRange(1, 40);
        jefe::qt::seekToFrame(1);
        jefe::qt::setLoopMode(1);
        refresh();
        jefe::qt::togglePlayFwd();
        QElapsedTimer t; t.start();
        while (v->start() <= 1 && t.elapsed() < 4000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        const double s = v->start();
        check("follow-pages", s >= 41 && s <= 43 && panel->follow(),
              QString("start=%1 cur=%2 follow=%3 playing=%4").arg(s).arg(jefe::qt::getCurrentFrame())
                  .arg(panel->follow()).arg(jefe::qt::isPlaying()));
        stopPlaying();
    }
    {
        const QVariant saved = QSettings().value("Timeline/follow");
        panel->setFollow(true, false);
        jefe::qt::togglePlayFwd();
        settleFor(200);
        sendWheel(tracks, QPointF(100, 20), QPoint(0, -120), Qt::ShiftModifier);
        const double s = v->start();
        settleFor(500);
        check("follow-off-by-wheel", !panel->follow() && QSettings().value("Timeline/follow") == saved
                                     && v->start() == s,
              QString("follow=%1 start %2->%3").arg(panel->follow()).arg(s).arg(v->start()));
        stopPlaying();
    }
    refresh();
    // No bridge getter exposes the cache's retarget count, so In, Out and the playback state stand in.
    check("zoom-leaves-cache", jefe::qt::getInPoint() == 1 && jefe::qt::getOutPoint() == 300 && !jefe::qt::isPlaying(),
          QString("in=%1 out=%2").arg(jefe::qt::getInPoint()).arg(jefe::qt::getOutPoint()));

    std::printf("TZ %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    std::fflush(stdout);
    return fails ? 2 : 0;
}
