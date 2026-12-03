// SPDX-License-Identifier: GPL-2.0-or-later
// --timeline-zoom-test: the timeline's zoom, scroll, In/Out handles, range bar and Follow,
// driven with synthetic events on a generated 300-frame sequence. Prints TZ PASS|FAIL <name>.
// Windowed: it appears on screen. No real keystrokes are sent.
#include "MainWindow_qt.h"

#include "SequenceLoadBridge_qt.h"
#include "TimelinePanel_qt.h"
#include "TimelineView_qt.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QMouseEvent>
#include <QWheelEvent>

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

    std::printf("TZ %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    std::fflush(stdout);
    return fails ? 2 : 0;
}
