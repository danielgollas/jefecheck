// SPDX-License-Identifier: GPL-2.0-or-later
// --timeline-test: the timeline view's zoom/scroll/fit/follow maths and the In/Out drag
// helpers, with no window. Prints TIMELINE-TEST PASS|FAIL <name> per check.
#include "TimelineView_qt.h"

#include <QWheelEvent>

#include <cmath>
#include <cstdio>

namespace jefe::timeline {

int timelineSelfTest() {
    int fails = 0;
    auto check = [&](const char* name, bool ok, const QString& detail = {}) {
        if (ok) std::printf("TIMELINE-TEST PASS %s\n", name);
        else { ++fails; std::printf("TIMELINE-TEST FAIL %s: %s\n", name, qPrintable(detail)); }
    };
    auto near = [](double a, double b) { return std::abs(a - b) < 1e-6 * std::max(1.0, std::abs(b)); };
    auto state = [](const TimelineView_Qt& v) {
        return QString("start=%1 fpp=%2 fitted=%3").arg(v.start(), 0, 'g', 12)
            .arg(v.framesPerPx(), 0, 'g', 12).arg(v.isFitted());
    };
    using F = TimelineView_Qt::Follow;

    TimelineView_Qt v;
    v.setWidth(616);   // usable 600
    v.setBounds(1, 300);
    v.fitAll();
    check("fit", v.start() == 1 && near(v.framesPerPx(), 0.5) && v.isFitted(), state(v));
    check("x-of-lo-is-pad", near(v.xFromFrame(1), 8) && near(v.xFromFrame(301), 608),
          QString("x(1)=%1 x(301)=%2").arg(v.xFromFrame(1)).arg(v.xFromFrame(301)));

    const int f0 = v.frameFromX(308);
    v.zoomAt(4.0, 308);
    check("zoom-anchor", v.frameFromX(308) == f0 && !v.isFitted() && near(v.framesPerPx(), 0.125),
          QString("f0=%1 now=%2 ").arg(f0).arg(v.frameFromX(308)) + state(v));
    for (int i = 0; i < 40; ++i) v.zoomAt(2.0, 308);
    check("clamp-in", near(1.0 / v.framesPerPx(), 40.0), state(v));
    for (int i = 0; i < 40; ++i) v.zoomAt(0.5, 308);
    check("clamp-out", near(v.framesPerPx(), 0.5) && v.start() == 1, state(v));

    v.setBounds(1, 3); v.fitAll(); v.zoomAt(2.0, 308);
    check("fit-short-clip", near(v.framesPerPx(), 3.0 / 600) && v.start() == 1, state(v));
    v.setBounds(1, 1); v.fitAll(); v.zoomAt(2.0, 308);
    check("fit-single-frame", near(v.framesPerPx(), 1.0 / 600) && v.frameFromX(608) == 1, state(v));

    v.setBounds(1, 300); v.fitRange(101, 160);
    check("fit-inout", near(v.xFromFrame(101), 8) && near(v.xFromFrame(161), 608) && !v.isFitted(), state(v));
    v.fitRange(1, 300);
    check("fitrange-all-is-fitted", v.isFitted(), state(v));

    // Round trip at five zooms, including 10 million frames.
    bool rt = true; QString rtDetail;
    for (int hi : {300, 10'000'000}) {
        for (double z : {1.0, 3.0, 17.0, 250.0, 1e5}) {
            v.setBounds(1, hi); v.fitAll(); v.zoomAt(z, 308);
            for (double x : {8.0, 300.0, 607.0}) {
                const int f = v.frameFromX(x);
                if (v.frameFromX(v.xFromFrame(f)) != f) {
                    rt = false;
                    rtDetail = QString("hi=%1 z=%2 f=%3 back=%4").arg(hi).arg(z).arg(f)
                                   .arg(v.frameFromX(v.xFromFrame(f)));
                }
            }
        }
    }
    check("roundtrip", rt, rtDetail);

    v.setBounds(1, 300);
    v.fitRange(1, 60);
    check("page", v.ensureVisible(70, F::Page) && v.start() == 70, state(v));
    check("page-noop", !v.ensureVisible(75, F::Page) && v.start() == 70, state(v));
    check("centred", v.ensureVisible(100, F::Centred) && near(v.start(), 100.5 - 30), state(v));

    v.fitAll(); v.setWidth(916);
    check("resize-keeps-fit", v.isFitted() && near(v.framesPerPx(), 0.5 * 600 / 900), state(v));
    v.fitRange(1, 60);
    double s = v.start(), z = v.framesPerPx();
    v.setWidth(616);
    check("resize-keeps-zoom", v.start() == s && v.framesPerPx() == z, state(v));

    v.fitAll(); v.setBounds(1, 400);
    check("bounds-refit-when-fitted", v.isFitted() && v.hi() == 400 && near(v.framesPerPx(), 400.0 / 600), state(v));
    v.fitRange(1, 60); z = v.framesPerPx(); v.setBounds(1, 500);
    check("bounds-keep-zoom", v.framesPerPx() == z && !v.isFitted(), state(v));

    // Snapping: at fit (2 px/frame), frame 103 is 6 px from 100.
    v.setBounds(1, 300); v.fitAll();
    check("snap", snapFrame(v, 103, {100}, false) == 100 && snapFrame(v, 104, {100}, false) == 104
                  && snapFrame(v, 98, {50, 100}, false) == 100);
    check("snap-shift", snapFrame(v, 101, {100}, true) == 101);

    check("in-not-past-out", dragIn({10, 20}, 25, 1, 300).in == 20 && dragOut({10, 20}, 5, 1, 300).out == 10);
    check("drag-clamps", dragIn({10, 20}, -5, 1, 300).in == 1 && dragOut({10, 20}, 999, 1, 300).out == 300);
    check("drag-out-past-to", dragOut({10, 450}, 460, 1, 300).out == 300 && dragIn({10, 450}, 12, 1, 300).out == 450
                              && dragIn({10, 450}, 12, 1, 300).in == 12);
    check("slide", slideRange({10, 20}, 5, 1, 300).in == 15 && slideRange({10, 20}, 5, 1, 300).out == 25
                   && slideRange({10, 20}, 999, 1, 300).out == 300 && slideRange({10, 20}, -999, 1, 300).in == 1);
    check("slide-too-long", slideRange({1, 450}, 5, 1, 300).in == 1 && slideRange({1, 450}, 5, 1, 300).out == 450);

    check("length-text", lengthText(48, 24.0) == QString::fromUtf8("48 f · 00:00:02:00")
                         && lengthText(1, 23.976) == QString::fromUtf8("1 f · 00:00:00:01")
                         && lengthText(90000, 30.0) == QString::fromUtf8("90000 f · 00:50:00:00"),
          lengthText(48, 24.0) + " | " + lengthText(1, 23.976) + " | " + lengthText(90000, 30.0));

    // Wheel.
    int userMoves = 0;
    QObject::connect(&v, &TimelineView_Qt::userMoved, [&] { ++userMoves; });
    v.setBounds(1, 300); v.fitAll();
    {
        const int fa = v.frameFromX(308);
        const double fpp = v.framesPerPx();
        QWheelEvent e(QPointF(308, 10), QPointF(308, 10), QPoint(), QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
        const bool handled = applyWheel(v, e);
        check("wheel-zoom", handled && near(v.framesPerPx(), fpp / 1.25) && v.frameFromX(308) == fa, state(v));
    }
    {
        v.zoomAt(4.0, 308);
        const double s0 = v.start(), fpp = v.framesPerPx();
        QWheelEvent e(QPointF(308, 10), QPointF(308, 10), QPoint(), QPoint(0, -120), Qt::NoButton,
                      Qt::ShiftModifier, Qt::NoScrollPhase, false);
        applyWheel(v, e);
        check("wheel-shift-scrolls", v.start() > s0 && v.framesPerPx() == fpp && near(v.start() - s0, 48 * fpp),
              state(v));
    }
    {
        const double s0 = v.start(), fpp = v.framesPerPx();
        QWheelEvent e(QPointF(308, 10), QPointF(308, 10), QPoint(-30, 0), QPoint(-90, 0), Qt::NoButton,
                      Qt::NoModifier, Qt::ScrollUpdate, false);
        applyWheel(v, e);
        check("wheel-horizontal-scrolls", near(v.start() - s0, 30 * fpp) && v.framesPerPx() == fpp, state(v));
    }
    check("wheel-marks-user", userMoves == 3, QString("userMoved=%1").arg(userMoves));

    // changed() only on a real change.
    int changes = 0;
    QObject::connect(&v, &TimelineView_Qt::changed, [&] { ++changes; });
    v.fitAll(); changes = 0;
    v.fitAll(); v.setBounds(1, 300); v.setWidth(616);
    check("changed-only-on-change", changes == 0, QString("changed=%1").arg(changes));

    // A gesture that lands back on the fit stays fitted (resize and Out changes keep refitting),
    // and a wheel that changes nothing is not a hand move (Follow stays on).
    v.fitAll(); v.zoomAt(0.5, 308);
    check("zoom-out-at-fit-stays-fitted", v.isFitted(), state(v));
    v.zoomAt(2.0, 100); v.zoomAt(0.5, 100);
    check("zoom-roundtrip-refits", v.isFitted(), state(v));
    {
        const int before = userMoves;
        QWheelEvent e(QPointF(308, 10), QPointF(308, 10), QPoint(), QPoint(0, -120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
        applyWheel(v, e);
        check("noop-wheel-no-usermove", userMoves == before && v.isFitted(), state(v));
    }

    // Long clips store a thumbnail every Nth frame (gfcSequence: at most 2000 per sequence).
    check("thumb-stride", thumbStride(300) == 1 && thumbStride(2000) == 1 && thumbStride(2001) == 2
                          && thumbStride(10'000'000) == 5000);
    check("next-thumb", nextThumbIndex(0, 5) == 0 && nextThumbIndex(1, 5) == 5 && nextThumbIndex(5, 5) == 5
                        && nextThumbIndex(7, 1) == 7);

    std::printf("TIMELINE-TEST %s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}

}  // namespace jefe::timeline
