# Timeline Zoom, Scroll and In/Out Handles Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give the Qt timeline its own zoom and scroll, separate from In/Out. In–Out becomes a dimmed-outside band with draggable handles on the ruler. Add wheel, pinch, key, button and scroll-bar zoom, and Follow during playback.

**Architecture:**
- A plain view-state object (`TimelineView_Qt`: first visible frame plus frames per pixel) replaces the file-local `frameFromXMapped`/`xFromFrameMapped`.
- `TimelinePanel_Qt` owns the one view. The scrubber/ruler, the lanes and a new range scroll bar all map through it.
- Pure helpers in the same file do snapping, In/Out drag clamping, wheel/pinch → zoom, and length text. A headless `--timeline-test` covers them.

**Tech Stack:** C++20, Qt 6 Widgets (6.4 floor), CMake.

**Spec:** `docs/superpowers/specs/2026-11-29-timeline-zoom-inout-design.md` (approved 2026-12-01)

## Global Constraints

- Qt 6.4 (Ubuntu 24.04) is the floor. No Qt 6.5+ calls without a guard.
- TU rules (developer_notes §1): the timeline only uses `jefe::qt::*` accessors (`getFromFrame`, `getToFrame`, `get/setInPoint`, `get/setOutPoint`, `seekToFrame`, `getCurrentFrame`, `isPlaying`, `getTargetFPS`, `getTrackTimelineState`). No new bridge calls.
- Density: 13 px text, 24 px controls, 4/8/12 spacing (`UiMetrics_qt.h`). No `setFixedHeight` on controls. Painted widgets set `jefe::qt::ui::kDensityExemptProperty`. `--ui-density-test` must pass.
- Painting stays proportional to width in pixels, never to frame count. Ten million frames must cost the same as a hundred.
- One mapping drives ruler and lanes. They must line up at every zoom.
- Zoom and scroll never change In, Out, the playhead, playback or what loads.
- Zoom clamps: zooming out stops at the whole timeline `[getFromFrame(), max(getToFrame(), getOutPoint())]`. Zooming in stops at 40 px per frame.
- Wheel ×1.25 per notch (angle 120), scaled by angle delta. Keys `=`/`-` ×1.5. Snap within 6 px. Shift disables snapping.
- QSettings keys `Timeline/follow` (bool, default true) and `Timeline/followMode` (`"page"` | `"centred"`, default `"page"`). Only the Follow button and its menu write them.
- objectNames:
  - `timeline.rangebar`
  - `timeline.zoom.fit.button`
  - `timeline.zoom.inout.button`
  - `timeline.zoom.playhead.button`
  - `timeline.follow.button`
  - `transport.inout.length.label`
- Builds go in `/Volumes/Archive/jefecheck-builds/timeline-zoom`. After a branch switch: `cmake -S . -B $B` then `rm $B/jefecheck_autogen/timestamp`.
- Windowed tests appear on the owner's screen. Run `--timeline-zoom-test` once per task that adds to it, with the watchdog `perl -e 'alarm 240; exec @ARGV' $J …`. Never send real keystrokes.
- Bash commands contain no newlines.

`$B=/Volumes/Archive/jefecheck-builds/timeline-zoom`, `$J=$B/jefecheck.app/Contents/MacOS/jefecheck`.

## Review Focus

1. **A single-frame track, or a clip shorter than the widget at 40 px/frame.** The fit is wider than 40 px/frame, so zoom-in must be a no-op, not a jump or a division by zero. Test: `fit-short-clip` in Task 1.
2. **An Out past `to`.** The view bounds include it. Dragging Out pulls it inside `[from, to]`. Sliding a range longer than the timeline keeps its length and doesn't move. Tests: `drag-out-past-to`, `slide-too-long` in Task 1.
3. **A Cmd-drag that starts on a handle.** The handle wins over the slide, and a plain press between the handles still seeks. Test: `hit-handle-beats-slide` in Task 3.
4. **Follow while the user scrolls during playback.** A wheel scroll must not be undone on the next tick: Follow turns off for the session, and QSettings is unchanged. Test: `follow-off-by-wheel` in Task 6.
5. **A load or reload while zoomed.** A new `to` refits the view. An Out change alone doesn't refit unless the view was fitted. Tests: `bounds-refit-when-fitted`, `bounds-keep-zoom` in Task 1, `load-fits` in Task 6.

---

## File Structure

- **Create** `src/qt/TimelineView_qt.h/.cpp`: `TimelineView_Qt` (view state, mapping, zoom/scroll/fit/follow), plus namespace `jefe::timeline` pure helpers (`snapFrame`, `dragIn`, `dragOut`, `slideRange`, `applyWheel`, `applyPinch`, `lengthText`).
- **Create** `src/qt/TimelineSelfTest_qt.cpp`: `int jefe::timeline::timelineSelfTest()` for `--timeline-test`.
- **Create** `src/qt/TimelineRangeBar_qt.h/.cpp`: `TimelineRangeBar_Qt`, the scroll bar.
- **Modify** `src/qt/TimelinePanel_qt.h/.cpp`:
  - scrubber and lanes map through the view;
  - band, handles, menu and length label;
  - wheel and pinch;
  - zoom buttons and Follow.
- **Modify** `src/qt/qticons.h/.cpp`: four icons.
- **Modify** `src/qt/MainWindow_qt.cpp/.h`: `bindRun` for the four zoom commands, and `runHeadlessTimelineZoomTest()`.
- **Modify** `src/main_qt.cpp`: `--timeline-test` (headless, after QApplication, like `--shortcuts-test`) and `--timeline-zoom-test` (windowed, like `--ui-density-test`).
- **Modify** `src/qt/ShortcutsSelfTest_qt.cpp`, `src/qt/ShortcutHelpText_qt.cpp`: the zoom keys are bound now.
- **Modify** `CMakeLists.txt`: the new sources, in the same list as `TimelinePanel_qt.cpp`.
- **Modify** `developer_notes.md` §14, `docs/manual.md` "Timeline and Track Controls".

---

### Task 1: View state and pure helpers, with `--timeline-test`

**Files:**
- Create: `src/qt/TimelineView_qt.h`, `src/qt/TimelineView_qt.cpp`, `src/qt/TimelineSelfTest_qt.cpp`
- Modify: `CMakeLists.txt`, `src/main_qt.cpp` (flag next to `hasShortcutsTest`, dispatched next to it)

**Interfaces — Produces:**

```cpp
class TimelineView_Qt : public QObject {
    Q_OBJECT
public:
    static constexpr int kPad = 8;                  // same inset as kScrubberPad
    static constexpr double kMaxPxPerFrame = 40.0;
    enum class Follow { Page, Centred };
    explicit TimelineView_Qt(QObject* parent = nullptr);
    void setBounds(int lo, int hi);       // whole timeline, frames lo..hi inclusive; refits if fitted, else clamps
    void setWidth(int px);                // widget width; refits if fitted, else keeps start/zoom and clamps
    int lo() const; int hi() const; int width() const;
    double start() const;                 // first visible frame (fractional)
    double framesPerPx() const;
    double visibleFrames() const;         // usable width * framesPerPx
    bool isFitted() const;
    double xFromFrame(double frame) const;   // left edge of frame's cell: kPad + (frame - start) / framesPerPx
    int frameFromX(double x) const;          // cell under x: floor(start + (x - kPad) * framesPerPx + 1e-9), clamped [lo, hi]
    int boundaryFromX(double x) const;       // nearest cell edge: lround(start + (x - kPad) * framesPerPx), clamped [lo, hi + 1]
    void zoomAt(double factor, double anchorX);  // factor > 1 zooms in; the frame under anchorX stays put
    void scrollBy(double px);
    void setStart(double frame);
    void setSpan(double startFrame, double endFrame);  // shows [startFrame, endFrame), clamped (range bar ends)
    void fitAll();
    void fitRange(int first, int last);   // cells first..last fill the usable width; fitInOut = fitRange(in, out)
    bool ensureVisible(int frame, Follow mode);  // true if it moved
    void markUserMoved();                 // emits userMoved(); input handlers call it
signals:
    void changed();
    void userMoved();
};

namespace jefe::timeline {
constexpr int kSnapPx = 6;
int snapFrame(const TimelineView_Qt& v, int frame, const std::vector<int>& targets, bool noSnap);
struct InOut { int in, out; };
InOut dragIn(InOut cur, int frame, int from, int to);     // in = clamp(frame, from, min(cur.out, to)); out unchanged
InOut dragOut(InOut cur, int frame, int from, int to);    // out = clamp(frame, max(cur.in, from), to); in unchanged
InOut slideRange(InOut atPress, int deltaFrames, int from, int to);  // keeps out - in; in clamped to [from, max(from, to - len)]
bool applyWheel(TimelineView_Qt& v, const QWheelEvent& e);           // true = handled; calls markUserMoved
bool applyPinch(TimelineView_Qt& v, const QNativeGestureEvent& e);   // ZoomNativeGesture: zoomAt(1 + value(), x)
QString lengthText(int frames, double fps);   // "48 f · 00:00:02:00", non-drop, nominal rate lround(fps) (min 1)
}
```

**Rules the tests pin:**
- `usable = max(width - 2*kPad, 1)`. Fit: `start = lo`, `framesPerPx = (hi - lo + 1) / usable`.
- The zoom range is `[min(1/kMaxPxPerFrame, fitFpp), fitFpp]`, so a clip whose fit is wider than 40 px/frame can't zoom in.
- `start` clamps to `[lo, max(lo, hi + 1 - visibleFrames())]`.
- `isFitted` is true after `fitAll`, and after `fitRange(lo, hi)`. Every other mutation clears it.
- `changed()` fires only when `start` or `framesPerPx` actually changes.
- `ensureVisible`:
  - Page: if the frame's cell is outside the view, `setStart(frame)`.
  - Centred: `setStart(frame + 0.5 - visibleFrames()/2)` on every call; returns true if it moved.
- `applyWheel`:
  - Shift held, or `|angleDelta().x()| > |angleDelta().y()|` with no Alt: scroll. Use `scrollBy(-pixelDelta().x())` when pixelDelta is non-null (trackpad). Otherwise `scrollBy(-(dx ? dx : dy) / 120.0 * 48)`.
  - Otherwise (plain or Alt): zoom with `zoomAt(pow(1.25, d / 120.0), e.position().x())`, where `d = dy ? dy : dx`. Alt can swap the axis on some platforms.

- [ ] **Step 1: Write the failing test** in `src/qt/TimelineSelfTest_qt.cpp`.
  - Each check prints `TIMELINE-TEST PASS <name>` or `TIMELINE-TEST FAIL <name>: <detail>`. The function returns the fail count.
  - Unless a check says otherwise: `lo=1, hi=300, width=616` (usable 600), so fit is 0.5 frames/px.

```cpp
check("fit", v.start() == 1 && near(v.framesPerPx(), 0.5) && v.isFitted());
check("x-of-lo-is-pad", near(v.xFromFrame(1), 8) && near(v.xFromFrame(301), 608));
const int f0 = v.frameFromX(308);  v.zoomAt(4.0, 308);    // the frame under the anchor stays put
check("zoom-anchor", v.frameFromX(308) == f0 && !v.isFitted());
for (int i = 0; i < 40; ++i) v.zoomAt(2.0, 308);
check("clamp-in", near(1.0 / v.framesPerPx(), 40.0));
for (int i = 0; i < 40; ++i) v.zoomAt(0.5, 308);
check("clamp-out", near(v.framesPerPx(), 0.5) && v.start() == 1);
v.setBounds(1, 3); v.fitAll(); v.zoomAt(2.0, 308);
check("fit-short-clip", near(v.framesPerPx(), 3.0 / 600));  // fit is 200 px/frame; zoom-in is a no-op
v.setBounds(1, 300); v.fitRange(101, 160);
check("fit-inout", near(v.xFromFrame(101), 8) && near(v.xFromFrame(161), 608));
// round trip at five zooms, including 10M frames
for (int hi : {300, 10'000'000}) for (double z : {1.0, 3.0, 17.0, 250.0, 1e5}) { /* fitAll, zoomAt(z, 308) */
    for (int f : {v.frameFromX(8), v.frameFromX(300), v.frameFromX(607)})
        check("roundtrip", v.frameFromX(v.xFromFrame(f)) == f); }
v.fitRange(1, 60);  check("page", v.ensureVisible(70, Follow::Page) && v.start() == 70);
check("page-noop", !v.ensureVisible(75, Follow::Page));
check("centred", v.ensureVisible(100, Follow::Centred) && near(v.start(), 100.5 - 30));
v.fitAll(); v.setWidth(916);  check("resize-keeps-fit", v.isFitted() && near(v.framesPerPx(), 0.5 * 600 / 900));
v.fitRange(1, 60); double s = v.start(), z = v.framesPerPx(); v.setWidth(616);
check("resize-keeps-zoom", v.start() == s && v.framesPerPx() == z);
v.fitAll(); v.setBounds(1, 400);  check("bounds-refit-when-fitted", v.isFitted() && v.hi() == 400);
v.fitRange(1, 60); z = v.framesPerPx(); v.setBounds(1, 500);  check("bounds-keep-zoom", v.framesPerPx() == z);
// snapping: at fit (2 px/frame), frame 103 is 6 px from 100
check("snap", snapFrame(v, 103, {100}, false) == 100 && snapFrame(v, 104, {100}, false) == 104);
check("snap-shift", snapFrame(v, 101, {100}, true) == 101);
check("in-not-past-out", dragIn({10, 20}, 25, 1, 300).in == 20 && dragOut({10, 20}, 5, 1, 300).out == 10);
check("drag-clamps", dragIn({10, 20}, -5, 1, 300).in == 1 && dragOut({10, 20}, 999, 1, 300).out == 300);
check("drag-out-past-to", dragOut({10, 450}, 460, 1, 300).out == 300 && dragIn({10, 450}, 12, 1, 300).out == 450);
check("slide", slideRange({10, 20}, 5, 1, 300).in == 15 && slideRange({10, 20}, 5, 1, 300).out == 25
            && slideRange({10, 20}, 999, 1, 300).out == 300 && slideRange({10, 20}, -999, 1, 300).in == 1);
check("slide-too-long", slideRange({1, 450}, 5, 1, 300).in == 1 && slideRange({1, 450}, 5, 1, 300).out == 450);
check("length-text", lengthText(48, 24.0) == "48 f · 00:00:02:00" && lengthText(1, 23.976) == "1 f · 00:00:00:01"
                   && lengthText(90000, 30.0) == "90000 f · 00:50:00:00");
// wheel: QWheelEvent(pos, globalPos, pixelDelta, angleDelta, buttons, modifiers, phase, inverted)
check("wheel-zoom", /* angle (0,120) at x=308 → framesPerPx divided by 1.25, frame at 308 unchanged */);
check("wheel-shift-scrolls", /* Shift + angle (0,-120) when zoomed → start increases, framesPerPx unchanged */);
check("wheel-horizontal-scrolls", /* pixelDelta (-30,0), angle (-90,0) → start grows by 30 * framesPerPx */);
check("wheel-marks-user", /* QSignalSpy-free: connect userMoved to a counter; counter == 3 after the three wheels */);
```

- [ ] **Step 2: Run it and confirm it fails to build** (`TimelineView_Qt` doesn't exist yet).
  - Wire `--timeline-test` in `main_qt.cpp`: `hasTimelineTest`, dispatched right after `hasShortcutsTest`, `std::_Exit(fails == 0 ? 0 : 2)`.
  - Add both new `.cpp` files to `CMakeLists.txt` beside `TimelinePanel_qt.cpp`.
  - Run: `cmake --build $B -j8`. Expected: compile errors for `TimelineView_qt.h`.

- [ ] **Step 3: Implement** `TimelineView_qt.h/.cpp` to the interfaces and rules above. Store `start` and `framesPerPx` as doubles. Every mutator ends in one private `clampAndNotify(oldStart, oldFpp)`.

- [ ] **Step 4: Run the test.** `$J --timeline-test`. Expected: every line PASS, exit 0.

- [ ] **Step 5: Commit**: `git add src/qt/TimelineView_qt.* src/qt/TimelineSelfTest_qt.cpp src/main_qt.cpp CMakeLists.txt && git commit -m "Timeline view state: zoom, scroll, fit and follow maths, with --timeline-test"`

---

### Task 2: Ruler and lanes draw through the view; wheel and pinch zoom

**Files:**
- Modify: `src/qt/TimelinePanel_qt.h/.cpp`, `src/qt/MainWindow_qt.h/.cpp` (`runHeadlessTimelineZoomTest`), `src/main_qt.cpp` (`--timeline-zoom-test`)

**Interfaces:**
- Consumes: Task 1's `TimelineView_Qt` and `jefe::timeline::applyWheel/applyPinch`.
- Produces:
  - `TimelinePanel_Qt::view() const -> TimelineView_Qt*`.
  - `TimelineScrubber_Qt(TimelineView_Qt* view, QWidget* parent)` and `TimelineTracks_Qt(TimelineView_Qt* view, QWidget* parent)`. Both repaint on `view->changed()`, and both call `view->setWidth(width())` in `resizeEvent`.
  - `int MainWindow_Qt::runHeadlessTimelineZoomTest()`. Later tasks add checks to it.

What changes:
- **Delete `frameFromXMapped`/`xFromFrameMapped`.** Every caller uses the view: x of frame `f` is `int(view->xFromFrame(f))`, and frame at x is `view->frameFromX(x)`.
  - A track bar spans `[x(rangeStart), x(rangeEnd + 1))`, and a loaded segment spans `[x(first), x(second + 1))`.
  - The playhead sits at `x(current)`, a cell's left edge (spec).
- **The panel sets the bounds.** In `refreshFromPlayback`:
  - `view_->setBounds(from, std::max(to, out))` every pass. `setBounds` is cheap and notifies only on a change.
  - When `from` or `to` changed since the last pass (a load), call `view_->fitAll()`.
  - `scrubber_->setRange` is gone. The scrubber reads in, out and current from the panel as before (`setInOut(in, out)` replaces `setRange`).
- **The tracks stop reading In/Out as the view.** `TimelineTracks_Qt::refresh()` keeps `current_` and the states, and drops `from_`/`to_`.
- **Clip painting to the visible range:**
  - The filmstrip loop runs over `firstVis = max(rangeStart, view->frameFromX(kPad))` to `lastVis = min(rangeEnd, view->frameFromX(width() - kPad))`, so its cost stays proportional to pixels.
  - The waveform's `binAt(px)` uses `view->start() + (px - kPad) * view->framesPerPx()`.
  - The ruler steps from the first visible multiple of `step` to the last visible frame.
  - Ruler step choice: `labelGap / pxPerFrame` frames between labels, using the same `kSteps` table.
- **Lane labels** pin at `max(x(rangeStart), kPad)`, and the speaker rect follows the same x.
- **The offset drag step** is `1 / view->framesPerPx()` px per frame (replaces `pxPerFrame()`).
- **Wheel and pinch:**
  - `wheelEvent` on both widgets calls `jefe::timeline::applyWheel(*view_, *e)` and accepts if it was handled.
  - `event()` on both handles `QEvent::NativeGesture` through `applyPinch`, which works on Qt 6.4.
- **Frame spin box:** range `[from, max(to, out)]`. It changes when from, to or out changes.
- **Seeking:** the scrubber's `seek`/`loadFrom` emit `view->frameFromX(x)`. That is already clamped to the bounds, so clicks outside In–Out seek there.

- [ ] **Step 1: Write the failing windowed test** `runHeadlessTimelineZoomTest()` in `MainWindow_qt.cpp`.
  - **Setup:** write 300 PNGs of 64×36 (`QImage::fill`, frame number in the colour) to `QDir::tempPath()+"/jefecheck_tz/tz.0001.png"` … `tz.0300.png`. Then `jefe::qt::loadFileIntoPlate(first, 0, true, 1.0f)`, and process events until `getToFrame() == 300`. After 10 s, fail with `TZ FAIL load: to=<n>`.
  - **Checks**, printed as `TZ PASS|FAIL <name>`; returns 0 or 2:

```cpp
auto* v = timelinePanelWidget_->view();
check("load-fits", v->isFitted() && v->lo() == 1 && v->hi() == 300);
// sendEvent a QWheelEvent angle (0,120) at scrubber x=200
check("wheel-zooms-at-pointer", frame under x=200 unchanged && framesPerPx smaller);
// Shift + angle (0,-120) on the tracks widget
check("shift-wheel-scrolls", start larger && framesPerPx unchanged);
check("lanes-line-up", scrubber->view() == tracks->view());   // one mapping
check("zoom-leaves-transport", getInPoint(), getOutPoint(), getCurrentFrame(), isPlaying() all as before the wheels);
// press at scrubber x where frame 250 lies (In=1, Out=300 → set Out to 200 first via setOutPoint)
check("click-outside-inout-seeks", getCurrentFrame() == 250);
```

- [ ] **Step 2: Run it and confirm it fails.** Wire `--timeline-zoom-test` like `--ui-density-test` (3000 ms singleShot). Run `perl -e 'alarm 240; exec @ARGV' $J --timeline-zoom-test`. Expected: build fails (`view()` doesn't exist).
- [ ] **Step 3: Implement** the changes above.
- [ ] **Step 4: Run the tests.**
  - `$J --timeline-zoom-test` (once): all `TZ PASS`, exit 0.
  - `$J --timeline-test`: still passes.
  - `$J --platemanager-test`: still passes (it measures the Timeline's height and minimum width).
- [ ] **Step 5: Commit**: `git commit -am "Timeline ruler and lanes map through one zoomable view; wheel and pinch zoom"`, adding the new files.

---

### Task 3: In/Out band and handles on the ruler

**Files:** Modify `src/qt/TimelinePanel_qt.h/.cpp`, `src/qt/MainWindow_qt.cpp` (more TZ checks)

**Interfaces:**
- Consumes: `jefe::timeline::snapFrame`, `dragIn`, `dragOut`, `slideRange`, `kSnapPx`, `TimelineView_Qt::boundaryFromX`, `xFromFrame`.
- Produces: scrubber signals `inOutDragged(int in, int out)` and `contextAction(int which, int frame)` (`which`: 0 Set In Here, 1 Set Out Here, 2 Reset). The panel applies them with `setInPoint`/`setOutPoint`. Also `TimelineScrubber_Qt::hitTest(QPointF, Qt::KeyboardModifiers) -> enum class Hit { InHandle, OutHandle, Slide, Seek }`.

Behaviour:
- **Band:**
  - The In handle is at `x(in)`. The Out handle is at `x(out + 1)`, so the band covers exactly the played cells. This is a builder call under "exact look of the handles".
  - Each handle is a 2 px accent line (`#d4771e`) with a 6×8 tab at the ruler's bottom.
  - Outside the band, a `QColor(0, 0, 0, 110)` fill covers the ruler and the lanes. The lanes read `in`/`out` from the panel through `setInOut`.
- **Hit test:**
  - A handle is within 5 px of its x. When both are in range, the nearer one wins; on a tie, Out wins if the pointer is right of In.
  - Handles beat Slide. `Slide` = `Qt::ControlModifier` (Qt maps Cmd to Ctrl on macOS) with x strictly between the handles. Everything else is `Seek`.
  - Alt-click (load from here) is checked before everything, as today.
- **Dragging:**
  - In: `dragIn(cur, snapFrame(v, v.boundaryFromX(x), targets, shift), from, to)`.
  - Out: `dragOut(cur, snapFrame(v, v.boundaryFromX(x) - 1, targets, shift), from, to)`.
  - Slide: `slideRange(atPress, frameFromX(x) - frameFromX(pressX), from, to)`. No snapping.
  - Snap targets: the current frame, plus `rangeStart` and `rangeEnd` of every present track. The panel passes them with `setSnapTargets(std::vector<int>)` on each refresh where states changed.
- **Cursor and tooltip:**
  - With mouse tracking on: `SizeHorCursor` over a handle; `Qt::SizeAllCursor` over the band while Ctrl is held. Watch `keyPress`/`keyRelease` for Ctrl only while hovering, otherwise check `QGuiApplication::queryKeyboardModifiers()` on move. Elsewhere `PointingHandCursor`.
  - Tooltip: `"Click to jump · Drag a handle to move In or Out (Shift: no snapping) · %1-drag between them to slide both · Alt-click to load every track from this frame"`, where `%1` is `"Cmd"` on macOS and `"Ctrl"` elsewhere.
- **Context menu** (`contextMenuEvent`): "Set In Here", "Set Out Here", "Reset In and Out". Here = `frameFromX(x)`. Reset sets `[from, to]`, like `inout.clear-both`.
- **Length label** `transport.inout.length.label`:
  - A caption label (`timelineCaption` property) after the Out pair, in the same group.
  - Text: `lengthText(out - in + 1, getTargetFPS())`. It updates when in, out or fps changes.

- [ ] **Step 1: Add the failing TZ checks:**

```cpp
// Out = 200, playhead seeked to 150; zoom so 2+ px/frame
check("hit-handle-beats-slide", scrubber->hitTest({xOut, 10}, Qt::ControlModifier) == Hit::OutHandle);
check("hit-slide", scrubber->hitTest({xMid, 10}, Qt::ControlModifier) == Hit::Slide
                && scrubber->hitTest({xMid, 10}, Qt::NoModifier) == Hit::Seek);
// press on Out handle, move to x(152) (within 6 px of playhead boundary 151), release
check("drag-out-snaps-playhead", getOutPoint() == 150);
// same with Shift held
check("drag-out-shift-no-snap", getOutPoint() == 151 /* boundary 152 - 1 */);
// Ctrl-press mid-band, move +40 px
check("ctrl-drag-slides", getOutPoint() - getInPoint() == lenBefore && getInPoint() == inBefore + 40 * fpp-frames);
// plain press mid-band
check("plain-drag-seeks", getCurrentFrame() == frameAtPress && in/out unchanged);
check("length-label", label->text() == jefe::timeline::lengthText(getOutPoint() - getInPoint() + 1, getTargetFPS()));
```

- [ ] **Step 2: Run and confirm the new checks fail.** `perl -e 'alarm 240; exec @ARGV' $J --timeline-zoom-test`. Expected: build errors (`hitTest` is missing).
- [ ] **Step 3: Implement** the behaviour above.
- [ ] **Step 4: Run the tests.** `$J --timeline-zoom-test` (once): all PASS.
- [ ] **Step 5: Commit**: `git commit -am "In/Out band with snapping handles, Cmd/Ctrl-drag slide, ruler menu and length label"`

---

### Task 4: Range scroll bar

**Files:**
- Create: `src/qt/TimelineRangeBar_qt.h/.cpp`
- Modify: `CMakeLists.txt`, `src/qt/TimelinePanel_qt.cpp` (add it under the tracks), `src/qt/MainWindow_qt.cpp` (TZ checks)

**Interfaces:**
- Consumes: `TimelineView_Qt` (`lo`, `hi`, `start`, `visibleFrames`, `setStart`, `setSpan`, `markUserMoved`, `changed`).
- Produces: `TimelineRangeBar_Qt(TimelineView_Qt* view, QWidget* parent)`, `void setInOut(int in, int out)`, objectName `timeline.rangebar`.

Behaviour:
- **Size:** `setMinimumHeight(12)`, `setMaximumHeight(12)`, `kDensityExemptProperty` set. It spans the same `[kPad, width - kPad]` as the lanes and maps the whole timeline `[lo, hi + 1)` across it.
- **Thumb:** `[visible start, start + visibleFrames)`, drawn at least 16 px wide so both ends stay grabbable. End zones are 4 px inside each thumb edge.
- **In–Out:** a 2 px accent line along the bottom, across `[in, out + 1)`.
- **Mouse:**
  - Dragging the middle: `setStart(startAtPress + dxPx * totalFrames / barUsable)`.
  - Dragging an end: `setSpan` with the other edge fixed.
  - Clicking the track: `setStart(start ± visibleFrames)` toward the click.
  - Every gesture calls `markUserMoved()`.
  - Over the bar, the wheel goes through `applyWheel` like the lanes.

- [ ] **Step 1: Add the failing TZ checks:**
  - `rangebar-exists`: `findChild<QWidget*>("timeline.rangebar")`.
  - `rangebar-drag-scrolls`: zoom ×4, drag the thumb middle +50 px; `start` grows by `50 * 300 / barUsable` (±1).
  - `rangebar-end-zooms`: drag the right end −30 px; `visibleFrames` shrinks and the left edge is unchanged.
  - `rangebar-page`: click right of the thumb; `start` grows by the old `visibleFrames` (clamped).
- [ ] **Step 2: Run** `$J --timeline-zoom-test` and confirm the new checks fail.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `$J --timeline-zoom-test` (all PASS) and `$J --ui-density-test` (passes).
- [ ] **Step 5: Commit**: `git add src/qt/TimelineRangeBar_qt.* && git commit -am "Timeline range scroll bar: drag to scroll, drag ends to zoom, click to page"`

---

### Task 5: Zoom keys, buttons and Follow

**Files:** Modify `src/qt/TimelinePanel_qt.h/.cpp`, `src/qt/qticons.h/.cpp`, `src/qt/MainWindow_qt.cpp`, `src/qt/ShortcutsSelfTest_qt.cpp`, `src/qt/ShortcutHelpText_qt.cpp`

**Interfaces — Produces** (public on `TimelinePanel_Qt`):

```cpp
void zoomStep(double factor);   // around the playhead's x when it is in view, else the centre
void zoomToFit();               // view_->fitAll()
void zoomToInOut();             // view_->fitRange(in, out)
void showPlayhead();            // ensureVisible(cur, Page), then setFollow(true, /*persist*/false)
bool follow() const;
void setFollow(bool on, bool persist);   // persist = write QSettings Timeline/follow
TimelineView_Qt::Follow followMode() const;
```

- **Icons** in `jefe::qticons` (16 px, dual-state like the others):
  - `zoomFit()`: `|←→|`.
  - `zoomInOut()`: brackets `[ ]` around a short bar.
  - `playhead()`: the playhead triangle over a line.
  - `follow()`: the playhead with an arrow to the right. It's checkable, accent when on.
- **Buttons:** a new group `{fit, inOut, playhead, follow}` at `kGapTight`, after the FPS pair, made with `makeButton`. Tooltips:
  - `tooltipWithKey("Zoom to fit the whole timeline", "timeline.zoom-fit")`
  - `tooltipWithKey("Zoom to In / Out", "timeline.zoom-inout")`
  - `"Scroll to the playhead and follow it"`
  - `"Follow the playhead while playing. Right-click: Page or Centred"`
- **Follow:**
  - **Startup:** read `Timeline/follow` (default true) and `Timeline/followMode` (default `"page"`).
  - **Button:** toggling calls `setFollow(on, true)`. Its right-click menu holds two exclusive checkable actions, "Page" and "Centred", and writes `Timeline/followMode`.
  - **User moves:** `view_->userMoved` → `setFollow(false, false)`. The button unchecks under a `QSignalBlocker`.
  - **Playback:** in `refreshFromPlayback`, when playing, Follow is on and `cur` changed, call `view_->ensureVisible(cur, followMode())`. That doesn't emit `userMoved`.
  - **Ruling:** keys and the Fit and In–Out buttons don't turn Follow off. Only wheel, pinch, swipe and the range bar do. They're deliberate view jumps, not scrolling. If this is wrong, it's one line in each handler.
- **Keys:** in `MainWindow_Qt`, next to the other `reg.bindRun` calls:
  - `timeline.zoom-in` → `zoomStep(1.5)`
  - `timeline.zoom-out` → `zoomStep(1 / 1.5)`
  - `timeline.zoom-fit` → `zoomToFit()`
  - `timeline.zoom-inout` → `zoomToInOut()`
- **Shortcuts test:**
  - `testReserved` keeps its check that `registerAllCommands` leaves the four with no `run`, since MainWindow binds them. Rename the failure text to `"%1 bound in the registry (MainWindow binds it)"`.
  - Remove the four from `notInOverlay` in `testHelpText`.
- **Help overlay:** in `ShortcutHelpText_qt.cpp` PLAYBACK, after "Clear In and Out", add the row `{"Timeline Zoom In / Out", {"timeline.zoom-in", "timeline.zoom-out"}, {{"timeline.zoom-fit", "fit"}, {"timeline.zoom-inout", "In / Out"}}}`.

- [ ] **Step 1: Add the failing TZ checks:**
  - `key-zoom-in`: `registry.runCommand("timeline.zoom-in")`. `framesPerPx` is divided by 1.5, and the playhead's x is unchanged when it was in view.
  - `key-fit`: `runCommand("timeline.zoom-fit")`, then `isFitted()`.
  - `key-inout`: `runCommand("timeline.zoom-inout")`. `x(in) == kPad` and `x(out + 1) == width - kPad`, ±1.
  - `buttons-exist`: the four objectNames.
  - `playhead-button-follows`: scroll the playhead out of view, click `timeline.zoom.playhead.button`. The playhead is in view and `follow()` is true.
- [ ] **Step 2: Run** `$J --timeline-zoom-test` and `$J --shortcuts-test`. Expected: TZ fails to build; the shortcuts help check passes until the overlay row lands.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** `$J --timeline-zoom-test` (once), `$J --shortcuts-test` and `$J --ui-density-test`. All pass.
- [ ] **Step 5: Commit**: `git commit -am "Timeline zoom keys, Fit / In-Out / Playhead buttons and Follow"`

---

### Task 6: Follow during playback, full windowed gate, docs

**Files:** Modify `src/qt/MainWindow_qt.cpp` (TZ checks), `developer_notes.md` §14, `docs/manual.md`

- [ ] **Step 1: Add the failing TZ checks:**
  - `follow-pages`: Follow on, Page, `fitRange(1, 40)`, seek 1, Loop mode, `togglePlayFwd()`. Process events up to 4 s, until `start() > 1`. Then `start()` is within 1 frame of where the playhead crossed, and `follow()` is still true. Stop playback.
  - `follow-off-by-wheel`: start playing again, send one Shift+wheel. `follow()` is false, and `QSettings().value("Timeline/follow")` is unchanged. `start()` doesn't snap back over the next 500 ms. Stop playback.
  - `zoom-leaves-cache`: after all the zooming, `getInPoint`/`getOutPoint` equal what the test set last, and so does the frame cache retarget count. If the bridge has no getter for it, In/Out/playhead equality is the check; note that in the commit message.
- [ ] **Step 2: Run** `$J --timeline-zoom-test` and confirm the new checks fail (or that `follow-pages` exposes a real bug).
- [ ] **Step 3: Fix what fails.** Then edit the docs:
  - `developer_notes.md` §14: replace the "timeline view IS the [in, out] range" bullet and the "Shares the scrubber's pixel↔frame mapping" bullet. The new bullets cover: `TimelineView_Qt` (bounds `[from, max(to, out)]`, cell model, clamps, fit-on-load, resize rule); the band and handles (Out handle at the right edge of the Out cell, snap targets, Cmd/Ctrl slide); the range bar; Follow and its QSettings keys; `--timeline-test` and `--timeline-zoom-test`.
  - `docs/manual.md` "Timeline and Track Controls": add paragraphs on zooming (wheel/pinch/keys/buttons/scroll bar), the In and Out handles (drag, snap, Shift, Cmd/Ctrl-drag to slide, right-click menu, length readout), and Follow.
- [ ] **Step 4: Run the gate, once:**
  - `$J --timeline-test`
  - `perl -e 'alarm 240; exec @ARGV' $J --timeline-zoom-test`
  - `$J --shortcuts-test`
  - `perl -e 'alarm 240; exec @ARGV' $J --ui-density-test`
  - `perl -e 'alarm 240; exec @ARGV' $J --platemanager-test`
  - `perl -e 'alarm 240; exec @ARGV' $J --test`

  All exit 0. Known failures: `shortcuts-page-test return-in-search-goes-to-list` fails on the baseline too. Timing checks in `--cache-test` fail under load.
- [ ] **Step 5: Commit**: `git commit -am "Follow during playback; developer notes and manual for timeline zoom and In/Out handles"`
