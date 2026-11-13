# Developer Notes

Hard-won lessons from the FLTK→Qt port. Read before working in `src/qt/` or touching the rendering chain. These are the *why* behind patterns that look surprising in isolation.

## 1. TU separation: glad vs Qt OpenGL on macOS

> *"TU"* = **translation unit**. C++ jargon for one `.cpp` file plus every header it `#include`s after the preprocessor runs — the chunk the compiler sees in a single invocation. Each `.cpp` is its own TU; the linker stitches them together at the end. Two TUs in the same binary can include different headers (that's why this whole pattern works); two `#include`s in the *same* TU can't.

The rendering chain (`gfcPlateManager`, `gfcSequence`, `gfcPlate`, `gfcFXManager`, `gfcLUTManager`, `gfcTextRenderer`, etc.) pulls in `glad/glad.h` for OpenGL function loading. Qt's `QOpenGLWidget` pulls in the system OpenGL headers. The two **refuse to share a translation unit on macOS** — both define the same GL prototypes with conflicting linkage, and the build fails with "OpenGL header already included, remove this include, glad already provides it" or symbol redefinition errors.

**Rule:**
- `src/qt/SequenceLoadBridge_qt.cpp` is the **only Qt-side TU** allowed to include the rendering-chain managers. Its header (`.h`) does NOT pull glad.
- All other `src/qt/*.cpp` files (`TrackStrip_qt.cpp`, `LoadWindowDialog_qt.cpp`, `MainWindow_qt.cpp`, `GlViewport_qt.cpp`, `PlateCard_qt.cpp`, `PlateManager_qt.cpp`, panels, etc.) route every rendering-chain access through `jefe::qt::*` bridge accessors in `SequenceLoadBridge_qt.h`.
- Never `#include "gfcSequence.h"` (or any other manager header) in a Qt UI TU. Add a bridge accessor instead.
- The exception is `gfcTextRenderer.h` — it also pulls system OpenGL, so it can't be included in Qt UI TUs either. When you need a function from it, forward-declare locally (see `GlViewport_qt.cpp`'s `void gfc_gl_set_suppressed(bool);` forward decl that was used before the text-suppress code was reverted).

If you find yourself reaching for a manager directly from Qt code, the answer is almost always "add a small bridge wrapper."

## 2. `updatePlatesFromGUI` vs `updateAllFromGUI`

`gfcPlateManager::updateAllFromGUI()` does two things:
1. Mirrors per-plate GUI state into each plate (gamma, exposure, BCS, LUT, showPreview, transforms, etc.).
2. **Also resets `framingMode` and `activeQuad`** from the plate-manager GUI's mirrored fields.

In the Qt build, the layout (framingMode) is driven by Cmd+1/2/3/4 directly through `jefe::qt::setFramingMode`, bypassing the plate-manager-GUI mirror. Same for active-quad (plate-card clicks and `setActivePlate`). The plate-manager-GUI's `layoutChoice_` etc. stay stale.

So calling `updateAllFromGUI` from a Qt-side path (e.g. dialog close, drag end) **clobbers the layout the user just set with Cmd+2** and resets it to whatever the stale GUI mirror happens to say.

**Use `updatePlatesFromGUI()` instead** — added specifically for the Qt build's update points. It does per-plate state propagation only, leaves layout/active-quad alone. See `setAllPlatesShowPreview()` in the bridge for the canonical use site.

## 3. Plate-card slot wiring: GUI write + `propagatePlateChanges`

`PlateCard_Qt` slots write to `gfcPlateGUI_Qt` (the Qt GUI mirror), but **`gfcPlate`'s own fields are mirrored from the GUI by `updateValuesFromGUI`, which the Qt build doesn't otherwise call** unless something explicitly triggers it.

Pattern for every plate-card slot that should affect rendering:

```cpp
connect(gammaSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
        this, [g](double v) {
    g->setGamma(v);                  // 1. write to GUI mirror
    jefe::qt::propagatePlateChanges();  // 2. propagate GUI → plate fields
});
```

Skipping step 2 = silent no-op: the spinbox moves but the plate doesn't change. This was the root cause of "most color-correction controls don't do anything" (PR #92).

LUT and Layer combos are exceptions — they route through `applyLUTToPlate` / `setLayerOnPlate` bridge functions that handle their own super-shader rebuild + propagation.

## 4. Plate state writers and the `showPreview` single-source rule

`gfcPlate::showPreview` used to be set by multiple writers (drop fast path, autoload, FLTK loadWindow callbacks). The Qt port consolidated this:

- The **only writer** is `GlViewport_Qt::setLoadWindowOpen(bool)`, which routes through `jefe::qt::setAllPlatesShowPreview(bool)` → loops `setPlateShowPreview` for plates 0..3 → `updatePlatesFromGUI()`.
- `LoadWindowDialog_Qt::showEvent` / `accept` / `reject` toggles the flag.
- Nothing else — not the fast-path drop, not the autoload — touches it.

If you find yourself wanting to write `showPreview` from a new path, **stop**. The whole point of the consolidation was eliminating the race between "preview frame arrived" and "loaded frame arrived." Find a different signaling mechanism.

## 5. macOS Qt drag-performance optimizations

Qt's `QOpenGLWidget` on macOS uses an internal FBO + composite, which adds a per-frame cost FLTK's native `Fl_Gl_Window` (NSOpenGLView-backed) doesn't pay. Combined with AppKit's accessibility cascade firing on every Qt widget value change, naïve viewport-drag handling gets noticeably laggy.

The pattern that gets you close to FLTK smoothness:

### a. `Qt::QueuedConnection` for slots that update widgets in response to viewport events

Direct connections run synchronously inside `mouseMoveEvent`. Queued connections post an event and let the handler return immediately. Qt's event loop coalesces and services them on the next iteration.

```cpp
connect(viewport_, &GlViewport_Qt::plateTransformChanged,
        plateManagerWidget_, &PlateManager_Qt::refreshPlateTransform,
        Qt::QueuedConnection);
```

### b. Targeted signals over broad signals

`plateStateChanged` walks all 4 plate cards + the FX param panel — too heavy for per-frame drag work. Use a narrower signal that only refreshes what actually changed:

- `plateTransformChanged(int plateIdx)` → just the dragged plate's zoom/panX/panY/rot spinboxes.
- `plateColorChanged(int plateIdx)` → just that plate's gamma/exposure/BCS spinboxes.

Each plate card has a matching cheap slot (`refreshTransformOnly`, `refreshColorOnly`).

### c. Cache-gated widget writes

Even with a targeted slot, calling `setValue` with an unchanged value still triggers AppKit accessibility events. Cache the last-shown value per field; skip the `setValue` entirely when it hasn't moved. See `PlateCard_qt.cpp::CachedState`.

### d. Throttle continuous emissions to ~60Hz

macOS mouse events arrive at the device polling rate (often 100Hz+). Use `QElapsedTimer` in `mouseMoveEvent` to gate emissions:

```cpp
constexpr qint64 kEmitIntervalMs = 16;
if (!dragEmitTimer_.isValid() || dragEmitTimer_.elapsed() >= kEmitIntervalMs) {
    emit plateTransformChanged(dragPlate_);
    dragEmitTimer_.restart();
}
```

Always emit the full `plateStateChanged` once on `mouseReleaseEvent` so the rest of the UI (FX panel, inactive plate cards) gets a final sync.

### e. Surface-format tweaks

In `main_qt.cpp`'s `QSurfaceFormat` setup:

```cpp
fmt.setSwapInterval(1);  // explicit vsync — Qt's macOS default was inconsistent
```

In `GlViewport_Qt` constructor:

```cpp
setUpdateBehavior(QOpenGLWidget::NoPartialUpdate);  // we full-redraw; skip the preserve-FBO copy
```

### f. Skip the playback tick when nothing's playing

The 60Hz playback timer's `makeCurrent` + `tickPlayback` + `doneCurrent` cycle is expensive on macOS. Gate it on `jefe::qt::needsPlaybackTick()` (true when `playbackManager.isPlaying()` OR any track has pending raw frames). Without this the app idles at ~12% CPU; with it, ~0.5%.

## 6. AppKit accessibility cascade — the invisible cost

On macOS, every Qt widget value/text/check change triggers `NSAccessibilityValueChangedNotification`. AppKit walks the responder chain and updates VoiceOver state regardless of whether VoiceOver is enabled. This is why even "cheap" `setValue` calls on hidden or unfocused widgets cost real time during drag.

The mitigations from Section 5 (especially caching, targeted slots, and queued connections) exist primarily to **reduce the number of widget writes**, not to make each write faster.

## 7. Pinch gesture wiring

`QPinchGesture` requires `grabGesture(Qt::PinchGesture)` in the widget constructor and a `event(QEvent*)` override that dispatches `QEvent::Gesture`. macOS trackpads, Magic Trackpads, and Windows precision touchpads all deliver pinch through this path.

Key points:
- `QPinchGesture::centerPoint()` returns **global screen coordinates**. Use `mapFromGlobal` to convert to widget-local before hit-testing.
- `scaleFactor()` is **incremental** per gesture event (1.0 = no change). Convert to an additive delta via `scaleFactor() - 1.0` when feeding into a delta-style accumulator.
- Capture the target plate on `GestureStarted` and reuse it through `GestureUpdated`; the center point drifts during pinch, but the user expects "the plate I started pinching."
- Clear the captured plate on `GestureFinished` / `GestureCanceled` so an interrupted pinch doesn't bleed into the next one.

See `GlViewport_qt.cpp::handlePinchGesture` for the canonical implementation.

## 8. CBArgs enum mismatch — `LOOPMODEONCE_ID` is not 0

`enum CBArgs` in `src/UIConstants.h` is a long flat enum that starts at `TARGETFPS_ID = 1` and continues. `LOOPMODEONCE_ID`, `LOOPMODELOOP_ID`, and `LOOPMODEBOUNCE_ID` end up at values 22 / 23 / 24, not 0 / 1 / 2.

When a Qt combo passes its index directly to `playbackManager.setPlaybackMode`, the switch inside `update()` matches against 22/23/24 — combo indices 0/1/2 don't match any case, the switch falls through, and playback freezes.

The bridge layer must translate at the boundary:

```cpp
// SequenceLoadBridge_qt.cpp
void setLoopMode(int comboIdx) {
    playbackManager.setPlaybackMode(comboIdxToLoopModeId(comboIdx));
}
int getLoopMode() {
    return loopModeIdToComboIdx(playbackManager.getPlaybackMode());
}
```

This pattern (translate at the bridge boundary, not at the call site) applies anywhere a Qt combo index meets a `CBArgs`-derived enum.

## 9. `findSequence` endNum initialization (gfcSequence.cpp)

A pre-existing FLTK-era bug surfaced in PR #91. When the user picks a frame in the middle of a sequence (e.g. `singlepart.0008.exr` with `0001..0008` on disk):

1. The down-walk from the picked frame finds 0001 → sets `startNum = 1`.
2. `endNum = startNum;` ← **bug**: now endNum is 1.
3. The up-walk starts at picked+1 (= 9), doesn't exist, exits.
4. `endNum` stays at 1 instead of 8. Range reported as (1, 1).

Fix: `endNum = atoi(num);` (the originally-picked frame number) so the up-walk has a sane starting point. The picked frame is on disk by definition — it's what triggered detection.

## 10. Plate-card debug pattern

When a plate-card control "doesn't do anything," the diagnostic is always: did we propagate to the plate, or did we just write to the GUI mirror?

1. Find the `connect` in `PlateCard_qt.cpp`. Check the slot body.
2. If it ends with bare `g->setX(v);` → bug. Add `jefe::qt::propagatePlateChanges();`.
3. If it routes through a bridge function (`applyLUTToPlate`, `setLayerOnPlate`, etc.) → the bridge function itself needs to handle the propagation (most do).

## 11. Plate-card layout: orientation-aware, fixed-size, content-swap

The plate card (`PlateCard_qt.cpp`) has **two internal layouts**, switched by `setVertical(bool)`:
- **wide-short** (horizontal dock / floating): two rows, labels-on-top.
- **narrow-tall** (vertical/side dock): four rows, ~200px wide.

**Swap mechanism — rebuild a content widget, don't recreate controls.** `rebuildContent()` builds a fresh `QWidget` (`nc`), re-flows the *existing* control widgets into it (adding a widget to `nc`'s layouts reparents it — members survive, signal connections persist), then swaps `nc` for the old `content_` and `deleteLater()`s the old one. Order matters: build `nc` fully (reparenting the controls out of the old content) **before** deleting the old content, or the deletion takes the controls with it. Caption `QLabel`s are created per-rebuild parented to `nc`, so they die with the old content — no orphans.

**The Plate Manager is orientation-driven, not width-driven** (`PlateManager_qt.cpp`). `MainWindow` wires `QDockWidget::dockLocationChanged` (left/right ⇒ vertical) and `topLevelChanged` (floating ⇒ horizontal) to `setOrientation`. Grid is 2×2 horizontal, 4×1 vertical. The panel **fixes its own cross-axis** to the packed cards (`setFixedSize` horizontal, `setFixedWidth` + free/scrolling height vertical).

Gotchas that cost real time here:
- **`QComboBox` sizes its width to its longest item.** Once LUTs autoloaded, the LUT combo's `sizeHint` ballooned and dragged the fixed-size card wide. Fix: give a "fill the leftover" combo `QSizePolicy::Ignored` so its sizeHint is ignored and it just takes the remaining row width (popup still shows full names).
- **Reading a widget's `sizeHint()` synchronously right after a content swap or during a dock move returns stale/near-zero values** → collapsed the vertical panel to a scrollbar, and produced a 0-size window on undock. Fix: measure **deferred** via `QTimer::singleShot(0, …)` after the tree settles, **and** clamp with safety floors so a transient bad read can never collapse the panel.
- **Don't `setMinimumSize` a card smaller than its packed contents.** A too-small floor lets the container squash fixed-width children into overlap. Let the layout's own `minimumSizeHint` govern; the scroll area then scrolls instead of clipping.
- **A docked panel can't be shorter than a taller dock-row neighbor.** QMainWindow leaves a shared row at the taller dock's size and just caps the shorter (fixed) one, padding it with empty space. `resizeDocks({dock}, {extent}, orientation)` pulls the shared row to the panel's size — the shrinkable neighbor (Timeline) follows. Removed the old `updatePlateMins` helper that forced a too-tall dock minimum.
- **Caption-as-click-target.** A `QLabel` doesn't consume mouse presses, so they propagate to `PlateCard_Qt::mousePressEvent` → `clicked()`. The "Track" caption carries the `track.label` objectName and is the plate-activation handle (it replaced the old plate-number label that `test_track.py` clicked).

## 12. AspectCropCombo: aspect and crop are orthogonal; the face is a button, not an editable combo

`AspectCropCombo_Qt` folds the old aspect combo + crop button into one control. Two things worth knowing:
- **Aspect and crop are orthogonal in the renderer** (`gfcPlate::calculatePolySizesCropEtc`): a ratio with crop OFF *reshapes* the quad (anamorphic), with crop ON draws letterbox bars. Don't collapse them into one value — both must stay reachable.
- **It subclasses `QToolButton`, not an editable `QComboBox`, on purpose.** An editable combo only opens its popup when the drop-down *arrow* is clicked — a click on the line-edit body just places a cursor, so a center click (users, and Appium) never opened it. You also can't make one surface both "click to open" and "click to type". So the face is a plain button (text + optional painted icon) that opens a custom `Qt::Popup` frame; custom-ratio entry lives *inside* the popup.
- The "original" default is **displayed** as "source" (and as the frame's native ratio when known) while its **canonical value stays "original"** — kept via the popup list item's `Qt::UserRole`, so selection still sends the file-original sentinel to `aspectFromString`.

## 13. Playback FPS pacing (Qt tick + gfcPlaybackManager)

Getting steady-FPS playback in the Qt build took several layered fixes. All of these matter together — fixing one without the others regresses pacing:

- **Initialize `targetFPS` / `timePerFrame` in the `gfcPlaybackManager` constructor.** They were uninitialized. The Qt fps spinbox calls `setValue(24)` *before* its `valueChanged` is connected, so the engine never received a starting FPS, and a garbage (≈0) `timePerFrame` made the frame-advance check `intraFrameCount >= timePerFrame` true every tick → playback ran at the tick rate, not the target. Seed them (24fps) in the constructor; the spinbox still overrides live.
- **The playback timestep must come from a high-resolution clock.** `gfcTimer` is integer-millisecond (`gettimeofday` truncated to whole ms). That's tolerable at a 16ms tick but becomes the dominant noise source at a fine tick — a 4ms tick fed integer-ms deltas of 3/4/5ms (±12.5% plus a systematic floor undercount). `updateTimestep()` now reads `std::chrono::steady_clock` directly for sub-ms deltas. Don't route playback pacing through `gfcTimer`.
- **Fine, decoupled tick for tight pacing.** The Qt playback `QTimer` runs at 4ms with `Qt::PreciseTimer` (FLTK got the same effect from a near-continuous idle loop). To afford that rate, the per-tick work is split (`SequenceLoadBridge_qt`): `tickPlaybackTiming()` is the no-GL half (advance + animations) run every tick; the expensive `makeCurrent`/`generateTextures`/`doneCurrent` trio is gated on `hasPendingTextureUploads()` so it only runs when a decoded frame is actually waiting (~24×/s, not 250×/s). The timeline/status read-back is throttled to every 4th tick (~60Hz) via a counter, not run at the full tick rate.
- **The measured-FPS readout is a UX problem, not a timing problem.** Even with perfect pacing, the true cadence dithers ±0.1fps (intervals 37–47ms) from OS-timer/event-loop jitter, so any honest 2-decimal readout wobbles. The on-screen "fps:" overlay (`gfcPlate.cpp`) now: (1) reads `currentFPS` computed from a **frame-aligned EMA** of the inter-advance interval (α=0.05; the old `fpsCount/fpsTimerCount` window divided exactly-N-frames by a wall-time including a variable partial-frame remainder → ±0.5 error); (2) refreshes the *displayed* value at a slow fixed cadence (~2.5Hz) so it doesn't flicker; (3) applies a **deadband** — within 2% of target it reports the target exactly, so it sits steady at 24.0 and only shows a real number when playback genuinely can't keep up; (4) prints at **one decimal**. Discontinuities (first frame, resume-after-pause) are filtered from the EMA. When debugging this, log the *inter-advance interval* separately from the readout — the first tells you if playback is actually even, the second only tells you what the number-formatting does.

## 14. Track timeline widget (`TimelineTracks_Qt`)

The per-track rows under the scrubber are one **painted `QWidget`**, not four child widgets — Appium can address the `timeline.tracks` container but not individual lanes/bars (behavior is verified manually).

- **All sequence/track access goes through the bridge** (`jefe::qt::getTrackTimelineState` / `getTrackOffset` / `setTrackOffset` / `startLoadingTrackAt` / `getTrackHoldMode` / `setTrackHoldMode`). The widget must not include `gfcSequence.h`/`gfctrackmanager.h` (TU separation, §1). `getTrackTimelineState` returns frame values already in global-timeline coords (offset folded in).
- **Shares the scrubber's pixel↔frame mapping** via file-local `frameFromXMapped`/`xFromFrameMapped` in `TimelinePanel_qt.cpp`, so the rows line up vertically under the scrubber and the playhead.
- **Left-drag is reassigned to offset**, not scrubbing — dragging a row accumulates pixels and steps the track's frame offset ±1 per frame-width (mirrors FLTK `tracksBarCB`). Current-time scrubbing stays on `TimelineScrubber_Qt`. Alt-click loads from the clicked frame; right-click opens a `QMenu` (hold-frame toggle + "Set offset…"); file drop loads into the dropped row's track via `loadFileIntoPlate(path, track, …)`.
- **`refresh()` runs before `refreshFromPlayback`'s fast-path early-return**, because a track's loaded fill grows during decode even while the transport values (frame/range/playing) are unchanged. `refresh()` is itself cache-gated (compares the 4 `TrackTimelineState`s) so calling it every tick is cheap.
- **Loaded fill is contiguous**, anchored at the sequence range start, spanning `getLoadedFrameCount()` frames (matches the FLTK progress-bar model). Precise alt-click-load fill positioning is a deferred refinement.
- **`gfcSequence` ranges are 0-based, the timeline is 1-based.** `getRangeStart()`/`getRangeEnd()` return 0..(n-1) for an n-frame clip, but `from`/`to` and the playback limits are 1-based (`getEndLimit`/`getStartLimit` add `+1` to the sequence range; `to == getNumFrames()`). `getTrackTimelineState` adds `+1` so the bar lines up with the 1-based scrubber/playhead — without it the last frame's slice never fills.
- **The timeline view IS the `[in, out]` range, mapped to the full widget width.** The scrubber and the track rows both map `[in, out]` (not the total `[from, to]`) across the full width, so in/out act as the zoom: tick size = width ÷ (out − in + 1). `TimelineTracks_Qt::refresh()` reads `getInPoint()/getOutPoint()` for its `from_/to_`. The in/out spinboxes are un-clamped (max ~10M) so the view can zoom out past track length; loading sets `in=1, out=trackLength` (both load paths) so a fresh clip fills the width. Do **not** make `setOutPoint` grow the total `to` — that squishes the content into a sliver (an earlier attempt did this and was reverted).
- **Default playback mode is Loop** (`gfcPlaybackManager` ctor uses `LOOPMODELOOP_ID`). The Qt loop combo reflects it via `loopModeIdToComboIdx`.

## 15. Timeline frame thumbnails (filmstrip)

The track rows can render a filmstrip of decoded frames (toggle: `sett.showThumbnails`, default on; transport-bar 🎞 button `transport.thumbnails.toggle` + track right-click item, via `jefe::qt::get/setThumbnailsEnabled`).

- **Captured at decode, not by GL readback.** The live upload path is `gfcFrame::generateTexture(bool captureThumbnail)` (`gfcframe.cpp`). The decoder's CPU buffer (`gfcGLFrameInfo::dataPointer`, **BGRA**, 8- or 16-bit per `info.dataType`) is alive only between `getFrameInfo()` and `releaseMemory()` — the thumbnail is downsampled (nearest, BGRA→RGBA8) into a `GfcThumbnail` member there, before the buffer is freed. The thumbnail rides on the `gfcFrame` into `frames[indexNumber]`; `gfcSequence::getThumbnail(idx)` returns it. The old `gfcSequence::generateTexture(RawFrame*)` is dead code — don't use it.
- **Capture is opt-in + capped.** `gfcSequence::generateTextures` passes `captureThumbnail = sett.showThumbnails && (indexNumber % stride == 0)`, where `stride` caps storage at ~2000 thumbnails/sequence so long clips stay bounded.
- **Bridge:** `getTrackThumbnail(track, frameIndex)` copies the bytes out as `ThumbPixels` (RGBA8) — the widget wraps them as `QImage::Format_RGBA8888` and caches `QPixmap`s keyed `(track<<24)|frameIndex` (dropped on toggle flip and on per-track reload).
- **Layout = natural width, tick-aligned, skip-overlap** (`paintFilmstrip`): a thumbnail is always `stripH × frameAspect` (its natural ratio — never squeezed/cropped). Every frame of the track that has a thumbnail is drawn centered on its tick x, loaded or not: thumbnails outlive their textures when the cache unloads a frame, so the strip stays a map of the whole clip for navigating (cap: 2000 per track, about 37 MB at 96x48); any frame whose thumb would overlap the previous drawn one is skipped. Sparse → every frame, tick-aligned with gaps; dense → auto-samples and packs. There is no manual density threshold — "min width = natural ratio" IS the threshold. Frame aspect is probed from one decoded thumbnail (16:9 fallback until one exists).
- **Don't force the timeline taller than the Plate Manager.** They share the bottom dock row (`splitDockWidget(plateDock_, timelineDock_, Horizontal)`), so a tall min-height on the tracks widget makes the whole row (and thus the plate side) over-tall. Keep the floor modest (96); thumbnails scale to whatever lane height the row provides. An over-tall row once corrupted the saved dock state and hid the Plate Manager — `kSettingsState` was bumped to `_v2` to discard that.

## 16. LUT preview / inspector (`LUTPreview_qt`)

The LUT panel has an in-window preview: a QPainter 2D curve for 1D LUTs and an interactive `QOpenGLWidget` cube inspector for 3D LUTs. Hard-won bits:

- **All LUT sample data comes through the bridge** (`jefe::qt::getLutPreview` → `LutPreviewData` with a structured `cubeRGB` grid; `getLutSummaries` for the table). The widget never includes `trilerp.h`/glad (TU separation, §1). `getLUT(int)` returns a `CubeLUT` **by value** (copies the whole cube) — fine for one-shot snapshots on selection, not for per-frame use.
- **The cloud is its own `QOpenGLWidget`** using GL 2.1 immediate-mode + fixed-function (`glBegin`, `glFrustum`, `glRotatef`) — valid under the app's NoProfile 2.1 `QSurfaceFormat`, resolved against the system GL the widget's context uses, **not glad**. `QOpenGLFunctions` supplies the core subset (`glClear/glEnable/...`).
- **Set GL state every frame in `paintGL`, not in `initializeGL`.** The QPainter used for the R/G/B axis labels **disables `GL_DEPTH_TEST`** each frame, so enabling it once in `initializeGL` makes occlusion break from frame 2 (solid faces draw back-over-front). Wrap the raw GL in `beginNativePainting`/`endNativePainting`, and re-enable depth/clear/point-size at the top of every `paintGL`. Capture the GL matrices (`glGetFloatv`) for label projection *before* `endNativePainting`, draw the text *after*.
- **Dynamic frustum**: rebuild the projection each frame from the camera distance (`znear ≈ dist−2`, `zfar = dist+8`) so it never clips as you dolly — a fixed near/far in `resizeGL` clips.
- **`emit` is a Qt macro** — never name a local lambda `emit` (use `emitVert` etc.); it fails to compile with a cryptic "expected unqualified-id".
- **Adding a new Q_OBJECT header** (e.g. `LUTPreview_qt.h`) requires wiping `build_qt/jefecheck_autogen` before `cmake -B build_qt`, or AUTOMOC won't scan it → "undefined vtable" link errors.
- **Sortable table**: the LUT browser is a `QTreeWidget` (Name/Type/Size/Depth). Numeric columns sort via a `QTreeWidgetItem` subclass comparing an int stashed in a custom data role — plain display-text sort is lexical ("1024" < "16³").
- **Image-based (.tga) LUTs load via OIIO** now: `gfcReadImageRGB8` (in the OIIO loader) feeds `CubeLUT`'s `IMAGELUT2D` path; the shipped `UnitCube.tga` is a handy identity-cube sanity check. Only 64×64 image LUTs are wired (Nuke 448×448 reports unsupported).

## 17. Session save / restore

Wires the GUI-free `gfcSessionManager` into Qt via `jefe::qt::*`. Key points:

- **`loadSession` / `loadRecoverySession` must run with the viewport GL context current** — they decode preview frames (texture uploads). `MainWindow` wraps them in `makeCurrent`/`doneCurrent` (same rule as the LUT autoload).
- **`loadSession` restores params + a preview but does NOT kick the full decode.** After a successful load, call `jefe::qt::startLoadingAllTracks()` (= the Load window's "Load All") or the footage stays unloaded. This was the "had to open the load window then press Load All" bug.
- **Async refresh.** Sequences re-decode on the loader thread (frames arrive over the next ticks). `refreshAfterSessionLoad()` refreshes the not-per-tick widgets (plate cards, LUT panel, timeline, viewport) **immediately and again at 250/750ms**. (Status labels + timeline already refresh every tick.)
- **`writeRecoverySession` is unconditional** (not gated on `enableCrashRecoverySession`) — the `On launch` preference governs whether the recovery file is *consumed*, not whether it's written.
- **Clean-exit detection:** `QSettings("Session/cleanExit")` set `true` in `closeEvent`, cleared to `false` at startup — distinguishes a crash from a clean close for the recovery prompt.
- **Recent sessions** in `QSettings("Session/recent")` (cap 5; seeded into `sett` at startup, written back on close). **Recent playlists** (JEF-18) mirror this exactly in `QSettings("Playlist/recent")` (`sett.recentPlaylists`, cap `maxRecentPlaylists=5`): the push lives in the bridge (`loadPlaylistFile`/`savePlaylistFile` → `noteRecentPlaylist`, since playlists have no shared-core load hook the way sessions do in `gfcsessionmanager.cpp`), so the Playlist-panel Load button, drag-drop, and the new **File → Open Playlist… / Recent Playlists** all populate the list. The submenu (`rebuildRecentPlaylistsMenu`) rebuilds on the File menu's `aboutToShow` alongside the sessions one. **CC favorites** persist app-globally in `favorites.jcs` *and* embed in each `.jcs` (a `ccFavorites` node). View-menu only — no `Ctrl+1–5` shortcuts (clash with layout).
- **`updateAllFromGUI` caveat (§2):** `loadSession` ends with `updateAllFromGUI`, which can reset framing/active-quad; if a restored layout is wrong, re-apply framing post-load.

## 18. Image saving / render output (`gfcImageSaver` → OIIO)

*(Movie *input* links libav*; render/export described in §18–20 still uses only the FFmpeg CLI — see §38.)*

`getImageSaverInstance` was a stub that returned NULL and then dereferenced it (a guaranteed crash the moment the Render button ran — so that path had never actually executed). It now returns a concrete OIIO-backed `gfcImageSaverOIIO` (file-local in `gfcimagesaver.cpp`). Key points:

- **The render path is `gfcPlate::draw3DrectWithFX` with `forRender=true`** (driven by `gfcPlateManager::renderPlate` → `triggerSyncRender`). It allocates the saver, reads the FBO texture into the saver's buffer via `glGetTexImage(getGLFormat(), getGLPixelFormat())`, then calls `save()`. The save block sits **inside `if (theFrame.loaded)`** — an unloaded frame renders nothing.
- **Readback format:** always RGBA. LDR formats read `GL_UNSIGNED_BYTE`; EXR reads `GL_FLOAT` (OIIO converts float→half on write when `exrFormat==GFC_HALF`). The saver flips vertically (GL bottom-up → OIIO top-down) and strips alpha to RGB for JPEG/BMP; PNG/TIFF/TGA/EXR keep RGBA.
- **A current GL context is mandatory.** `renderPlate` issues GL calls outside `paintGL`, so callers must wrap it in `viewport->makeCurrent()/doneCurrent()` (same rule as session load, §17). `RenderDialog_Qt::onRenderClicked` does this via `MainWindow_Qt::viewport()`.
- **`gfcRenderParams`'s ctor now initialises its fields** (quality/compression/format) — they were uninitialised garbage, and `triggerSyncRender` doesn't set the quality knobs.
- **Output path needs a trailing separator:** `CreateRenderFilename` concatenates `path+prefix` directly; the bridge's `toCoreRenderParams` appends `/` because `QFileDialog::getExistingDirectory` omits it.
- **Stills don't render.** `loadFileIntoPlate` (Quick Load / `--open-file`) loads only a *preview* frame; the sequence frame-list the renderer reads (`getFrame(currentFrame)`, `getNumFrames()`) is populated only when `startLoadingSequence` fires — i.e. for multi-frame sequences (`getNumPreviewFrames() > 1`). Render/test with a real sequence, not a single image.
- **Headless verification:** `--render-test <dir>` (in `main_qt.cpp` → `MainWindow_Qt::runHeadlessRenderTest`) renders one frame of plate 0 in all six formats and `std::_Exit`s. It `_Exit`s deliberately to skip Qt's global teardown, which trips a **pre-existing trace trap in `gfcPlaybackGUI`'s destructor** on macOS (unrelated to saving; see plate-polish backlog). Verified: `multipart.0001.exr` → 877×876 JPEG/EXR(half)/TIFF/TGA/BMP/PNG.

## 19. Render dialog GL-context bug + video export

- **The render dialog must find the viewport via `parentWidget()`, not `window()`.** `RenderDialog_Qt` is a modal `QDialog`, so `window()` returns the dialog itself (a top-level window), not the `MainWindow`. The original `qobject_cast<MainWindow_Qt*>(window())` returned null → `makeCurrent()` skipped → the render ran on no/stale GL context → **black frames**. Walk `parentWidget()` up to `MainWindow_Qt`. (This had shipped black renders since image-saving landed; the headless `--render-test` missed it because it calls `viewport_->makeCurrent()` directly.)
- **Responsive/cancellable render:** one frame per `QTimer::singleShot(0)` step, GL on the main thread. A `QThread` is unsafe — the viewport's `QOpenGLWidget` context is thread-affine. The Render button doubles as Cancel.
- **Video export (`VideoEncoder_qt`):** shells out to the **FFmpeg CLI** via `QProcess` for *export* (not libav*; one codepath on all platforms). Since §38, libav* *is* linked, but only for reading movies — the encoder stays a CLI subprocess. Video formats are combo indices ≥ 6 (H.264/H.265/ProRes); they render a temp PNG sequence then encode. **Varying per-frame sizes** (e.g. the Beachball multipart EXRs) are normalised with a `scale=…:force_original_aspect_ratio=decrease,pad=…` filter to the first frame's even-rounded size — h264/h265 need even dims. Progress is parsed from ffmpeg's `frame=` stderr; cancel kills the process. ffmpeg resolution order: `$JEFECHECK_FFMPEG` → QSettings `Render/ffmpegPath` → bundled (`Contents/Resources/ffmpeg` on mac, next to the exe elsewhere) → system PATH.
- **ffmpeg bundling:** both release packaging *and* the CMake build pull a GPL static ffmpeg (`eugeneware/ffmpeg-static` `b6.1.1`) per platform into the bundled location, so a Finder-launched `.app` (minimal PATH) still finds it. `CMakeLists.txt` fetches it once at configure into the build tree and copies it into the bundle (`-DJEFECHECK_BUNDLE_FFMPEG=OFF` to skip, `-DJEFECHECK_FFMPEG_BIN=…` / `$JEFECHECK_FFMPEG_BIN` to use a local binary offline). `packaging/ffmpeg-NOTICE.txt` documents the GPL license. `create_macos_bundle.sh` accepts the binary from either `build/jefecheck` or the `.app` bundle.
- **Headless verification:** `--video-test <dir>` renders the in/out range to temp PNGs, encodes an H.264 mp4, `_Exit`s 0/2. Verified end-to-end (valid h264, 8 frames, real content) including bundled-ffmpeg resolution with a sanitised PATH.

## 20. Render dialog: resolution, file controls, 16-bit (float FBO)

- **Output resolution actually works now.** The renderer used to size the FBO to the source texture and ignore `renderParams.scale` (the old Scale spinbox was a no-op). `gfcRenderParams.outWidth/outHeight` (0 = source) now drive the `forRender` FBO size — `gfcPlate::draw3DrectWithFX` sizes the FBO to the target and the source quad is sampled across it (bilinear scale). Bonus: a fixed target gives **video a constant size** across frames of differing source dims. The dialog's Resolution row = a preset combo (Source/75/50/25%/Custom) + W×H spinners; presets recompute W×H from `jefe::qt::getRenderSourceSize(quadrant)` (→ `gfcPlate::getRenderSourceSize`), editing W/H flips to Custom. The spinners are the source of truth.
- **16-bit PNG/TIFF needs a float FBO.** The plate FBO is 8-bit (`GL_RGBA`), so a 16-bit container would otherwise carry only 8-bit precision (EXR readback was likewise 8-bit-limited). When a render requests 16-bit (PNG/TIFF) or EXR, `gfcPlate` (re)creates the FBO as `GL_RGBA16F_ARB` (`createFloatFBO` flag, `fboIsFloat` tracks the current format so it recreates when the request flips; on-screen / 8-bit renders keep the 8-bit FBO — no regression). The saver reads back `GL_FLOAT` and writes `UINT16`. Verified real precision via an 8-bit round-trip diff (16-bit values land *between* 8-bit steps). Real precision needs high-bit **source** (EXR/16-half — the default decode depth).
- **Per-format quality** is a `QStackedWidget` keyed on the format index (`updateQualityPage` maps all video formats to one page). Saver `applyFormatAttributes` sets the OIIO attributes; the EXR compression combo order **must** match `kExrComp` in `gfcimagesaver.cpp`. JPEG carries progressive + `jpeg:subsampling`; video carries bitrate-mode (CRF `-crf` vs target `-b:v`) + x264/x265 `-preset`.
- **Status link:** after a successful render the status label becomes a `QDesktopServices`-backed "Show in folder ↗" link (`lastOutputDir_`); reverts to plain text on the next render / cancel / error.

## 21. Color-pick subsystem (histogram + AOI dragging)

The in-viewport overlays (`gfcHistogramGLWindow`, AOI corners) are dragged via a GL color-pick pass, not Qt mouse hit-testing. FLTK wired this in `main.cpp`; the Qt port hadn't, so the overlays were undraggable until fixed. `initializeRenderingChain` now registers the pick subsystem (`pickManager.registerDrawee(&plateManager)` + `registerNotifee` + `registerPlatesAsPickNotifees`), and `GlViewport_Qt` press/move/release call `jefe::qt::viewportPickDown/Drag/Up` with the **GL context current** (the pick pass renders unique colors then `glReadPixels` the pixel under the cursor; coords are framebuffer pixels, bottom-left origin). A press that hits an overlay latches a drag and suppresses the plate pan; a press that hits nothing falls through to pan/active-plate (`gfcPlate::pickNotify` reports only the histogram + AOI corners, not the image frame). `update()` always fires after a pick so the transient selection render never reaches the screen.

## 22. Text renderer (`GfcTextRenderer`) implementation details

Custom renderer replacing FLTK's `gl_draw`/`gl_font` (fixes text squashing in multi-plate layouts). Singleton via `textRenderer()`; **FreeType** rasterizes hinted glyphs into a dynamically-sized `GL_ALPHA` atlas; all text draws in a **pixel-exact orthographic projection** via `gluProject` (1:1 texel-to-pixel regardless of plate projection); **two-pass shadow** (dark offset pass + foreground pass, configurable offset/color/blur); wrapper functions (`gfc_gl_font`, `gfc_gl_draw`, …) match FLTK signatures for minimal call-site changes. Files: `src/gfcTextRenderer.{h,cpp}`.

- Atlas baked at `fontSize * dpiScale` texels for Retina; `drawLine()` uses atlas pixel sizes directly (no dpiScale division) since rendering is in physical pixel space.
- `emitQuads()` snaps glyph positions to integer pixels; baseline and cursor snapped before glyph offsets applied.
- `GL_NEAREST` filter for pixel-perfect rendering; `GL_LINEAR` available via preferences.
- Hinting: `FT_LOAD_TARGET_LIGHT` (default, smooth diagonals) / `FT_LOAD_TARGET_NORMAL` / `FT_LOAD_FORCE_AUTOHINT`.
- Gamma correction (`powf(coverage, gamma)`) boosts semi-transparent edge pixels for a bolder look.
- `loadFont()`/`loadBoldFont()` invalidate all cached atlases so font changes take effect immediately.
- System fonts enumerated via FreeType from platform dirs. Font data kept in memory vectors; `FT_Library` is a static singleton; `FT_Face` created per `bakeAtlas()`.
- Before drawing text quads, disables the active shader program (`glGetHandleARB`/`glUseProgramObjectARB(0)`).

Text-rendering preferences (font path, size, color, opacity, shadow, hinting, filter, gamma) persist via XML (`gfcStructures.cpp` `saveSetting()`/`setWidgetFromNode()`); applied in `PreferencesCB` (`UICallbacks.cpp`).

## 23. Combined FX panel (`FXParamPanel_Qt`) + drag-to-reorder

The FX UI is a **single combined "effect controls" panel** for the active plate — `FXParamPanel_Qt` (`src/qt/FXParamPanel_qt.{h,cpp}`), hosted in `fxParamsDock_` (title "FX", **F3**, objectName `dock.fxparams` / menu `menu.panels.fxparams` — JEF-17 renamed the old "Dialogs" menu to "Panels"). The old separate FX browser (`FXStackPanel_Qt`, an available-list + stack-list + Add/Remove/Refresh) and its `fxDock_` (F2 "FX Stack") were **removed** — all FX autoload at startup, so there is no available/loaded-status browser to show. `LUTPanel_Qt` + `lutDock_` (F4) are untouched.

Layout, top → bottom:
- **"+ Add FX"** `QToolButton` (`fxparams.addfx.button`, `QToolButton::InstantPopup`) with a hierarchical `QMenu`. The menu is (re)built lazily on `aboutToShow` from `jefe::qt::getAvailableFXMenu()` → `vector<pair<int fxIndex, string menuName>>`. Each `menuName` is `"Category/Subcategory/Name"`; we split on `'/'`, walk/create submenus for all but the last segment, and hang the leaf `QAction` (carrying `fxIndex` via `setData`) under the last submenu. Triggering a leaf calls `setActivePlate(getActivePlate())` defensively, then `addFXToActivePlate(fxIndex)`, then `refresh()`.
- A **`QListWidget` of per-FX cards** (`fxparams.list`) in render order. Each card is a `QFrame` containing a header row (drag-handle glyph `☰`, `"N. <name>"`, an **active `QCheckBox`** `fxparams.fxN.active.check`, a **remove `QToolButton`** `fxparams.fxN.remove.button` `⌫`) followed by that FX's **inline params** — the same float `QDoubleSpinBox` / bool `QCheckBox` / choice `QComboBox` editors as before; **texture/cube/LUT/other slots stay read-only `QLabel`s**.

Wiring (all through `jefe::qt::*`, TU-safe per §1):
- active checkbox → `setFXActiveOnPlate(plate, fxIdx, on)`; remove → `removeFXFromPlate(plate, fxIdx)`; param edits → existing `setFXParamValueOnPlate(...)`.
- **Texture params** (`FX_GUI_TEXTURE`, e.g. the two inputs of a Comp/Add) are a `QComboBox` source picker with fixed options **Previous / Track A / Track B / Track C / Track D** — mirroring the FLTK `Fl_Choice` in `fxcontrolwindow.cpp`. The stored value is the option index; `gfcFX::bind()` maps `0 → previousTexID` (prior pass's FBO result), `1..4 → trackManager.getSequence(value-1)`. Wired exactly like the `Choice` combo (same `setFXParamValueOnPlate` + `viewportRepaintRequested`), and shares its fast-path value-update branch.
- **Cube / LUT params** (`FX_GUI_CUBE` = 3D LUT, `FX_GUI_LUT` = 1D LUT; e.g. the Color/3D LUT and Color/1D LUT FX) are a `QComboBox` LUT picker fed by `jefe::qt::getCubeLutChoices()` / `getLut1DChoices()` → `vector<pair<int globalLutIndex, string name>>` (from `lutManager.get3DLutNames()` / `get1DLutNames()`). **Key gotcha:** the combo DISPLAYS lut names but the stored param value is the **global lutManager index, not the list position** — `gfcFX::bind()` reads `getLUT(value).texture3D/.texture1D`. So each item carries its global index in `Qt::UserRole`; selection writes `itemData(v)`, and both the initial set and the fast-path update locate the item whose `itemData == value` (not `setCurrentIndex(value)`). Empty list (no LUTs loaded yet) renders a "(no 3D/1D LUTs loaded)" label instead of an empty combo; a later full rebuild picks them up. This matches the FLTK `Fl_Choice` that matched the current LUT by name.
- **Drag-to-reorder:** the list is `QAbstractItemView::InternalMove`. Editors inside the cards keep their own mouse events because spin/check/combo *accept* presses while the handle/empty card area (plain `QLabel`/`QFrame`) *ignore* them and the press propagates to the list viewport, which starts the drag. Reorder detection uses a `QListWidget` subclass `FXReorderList_Qt` that overrides `dropEvent`: it snapshots each item's stashed stack index (`Qt::UserRole`) **before** and **after** the base `dropEvent`, derives the single `(from, to)` move (compare first/last differing positions; up-move when `after[lo]==before[hi]`, else down-move), and emits `itemsReordered(from, to)`. The panel calls `moveFXOnPlate(plate, from, to)`. (We override `dropEvent` rather than listen to `rowsMoved` because `QListWidget` InternalMove drops don't reliably emit `rowsMoved` across Qt versions, and `setItemWidget` items get destroyed/recreated on the move anyway.)

**Repaint:** the panel emits `viewportRepaintRequested()` after every stack-changing edit (add/remove/reorder/active-toggle/param edit); MainWindow connects it to `viewport_->update()`. Necessary because the idle playback tick (`needsPlaybackTick()` gate) skips repaints when nothing is playing, so a stack mutation otherwise wouldn't show until the next viewport mouse-move. The bridge mutators already call `plateManager.setChanged()` (§3 FX equivalent).

**Refresh fast path preserved:** `refresh()` keeps the `lastActivePlate_`/`lastStack_` fingerprint + `rowCache_` from the old param panel — `plateStateChanged` fires per viewport mouse-move, so when the active plate and stack-name list are unchanged it walks `refreshValuesOnly()` (in-place editor value updates, signal-blocked) instead of tearing down + rebuilding the cards. The `refreshing_` reentrancy guard stops programmatic widget updates from firing bridge writes. Remove and reorder defer their rebuild via `QTimer::singleShot(0, …)` because the triggering widget lives inside the card being torn down.

## 24. QOpenGLWidget's default framebuffer is NOT 0 — FX/FBO "return to screen" binds

**Symptom:** with an FX active, the viewport renders **black — not even the text** — and in multiplate any *sibling* plate (even one with no FX) also goes black.

**Root cause:** `QOpenGLWidget` renders into its **own** framebuffer object (commonly id **1**), reachable via `defaultFramebufferObject()`. The FX/FBO code in `gfcPlate.cpp` was written for FLTK, where the window framebuffer was **0**, so it did `glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0)` to "return to screen". Under Qt that binds the real (unpresented) default framebuffer, so the FX plate's final composite — and **everything drawn after it in the frame** (sibling plates, text) — lands in a buffer Qt never shows. Single-plate *looked* okay only because nothing else draws after it that frame; the bug bites the moment a second plate draws.

**Fix:** publish Qt's default FBO into the rendering chain each frame and rebind *that* instead of `0`.
- `extern GLuint gScreenFBO;` (decl in `gfcPlate.h`, def in `gfcPlate.cpp`, init 0 = FLTK behavior).
- `GlViewport_Qt::paintGL()` calls `jefe::qt::setScreenFBO(defaultFramebufferObject())` **before** `onDraw()` (it can change on resize — refresh every paint).
- The three `glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0)` "return to screen" sites in `gfcPlate.cpp` (`createFBO` ×2, `draw3DrectWithFX` last pass) now bind `gScreenFBO`. These were the only bind-0 sites in the codebase.

**Diagnostic that nailed it:** a temporary probe in `paintGL` printing `defaultFramebufferObject()` + `GL_FRAMEBUFFER_BINDING` before/after `onDraw()` showed normal draws stay `1→1` but an FX draw goes `1→0` (left bound to 0).

**Verification gap this exposed (important):** the original `--fx-test` proved FX worked via the **`forRender` FBO-readback path**, which reads the result texture *before* the bind-to-screen and so never hits this bug. Any "FX renders" check **must exercise the on-screen path**. Headless coverage now does: `--fx-test` adds an on-screen `grabFramebuffer()` (forces `paintGL`) before/after; `--fx-multitest <image>` loads two plates side-by-side, adds an FX to plate 0 only, and asserts (a) the sibling plate stays non-black and unchanged (no leak) and (b) plate 0 visibly changes (FX applied on screen). Use a **bright, horizontally-asymmetric** test image — a dark one makes the flip's absolute pixel diff too small to assert on.

## 25. Playlist panel (`PlaylistPanel_Qt`) — card pattern, POD boundary, auto-advance, reorder

**Files:** `src/qt/PlaylistPanel_qt.{h,cpp}`, `src/qt/SequenceLoadBridge_qt.{h,cpp}`, `src/qt/MainWindow_qt.cpp`.

**Card pattern (mirrors FX panel §23).** `PlaylistPanel_Qt` hosts a `QListWidget` (`playlist.list`) whose items are `PlaylistItemCard` custom `QWidget` widgets set via `setItemWidget`. Each card shows a drag-handle glyph (affordance only — see reorder below), a name label (`playlist.card.<i>.name`), a chevron (`playlist.card.<i>.chevron`) that collapses/expands the per-track detail section, and a per-card remove button (`playlist.card.<i>.remove`). The card widget itself is `playlist.card.<i>`. Expanded detail rows are rebuilt from `jefe::qt::getPlaylistItemDetail(index)` — one row per loaded track showing filename (Compact vs Full-paths toggle), range, and scale. Cards connect `loadRequested` → `loadRow`, `removeRequested` → `removePlaylistItem` + `refreshList`, `toggleExpandRequested` → collapse the previously expanded card then expand the new one.

**`PlaylistTrackDetail` POD boundary.** The panel TU (`PlaylistPanel_qt.cpp`) does not include any rendering-chain manager headers. It reads per-item detail exclusively via `jefe::qt::getPlaylistItemDetail(int index)` → `std::vector<PlaylistTrackDetail>` (declared in `SequenceLoadBridge_qt.h`). `PlaylistTrackDetail` is a plain POD struct (filename, range, scale fields); the bridge TU (`SequenceLoadBridge_qt.cpp`) fills it from `playlistManager` + `trackManager` calls. This keeps the glad/QOpenGLWidget header-clash boundary (§1) intact.

**Auto-advance one-shot latch.** ONCE playback mode (`LOOPMODEONCE_ID`) clamps `currentFrame` at the end limit and leaves `isPlaying()` true — the engine never self-stops. Auto-advance is edge-detected in `tickPlaybackTiming()` (`SequenceLoadBridge_qt.cpp`): when current frame transitions from a non-end value to the end limit while playing ONCE-forward, the file-static `gPlaylistAdvanceLatch` is set to `true`. The latch is a one-shot: `consumePlaylistAdvanceSignal()` returns `true` and resets it atomically. `MainWindow_qt.cpp`'s idle tick calls `consumePlaylistAdvanceSignal()` and, if set and the playlist panel exists, delegates to `PlaylistPanel_Qt::advanceToNext()` which selects the next row and calls `loadPlaylistItemAndPlay`. The helper `playlistEffectiveEndLimit()` (anonymous namespace in `SequenceLoadBridge_qt.cpp`) mirrors the engine's private `gfcPlaybackManager::getEndLimit()` using only public accessors (`getLoopPriority`, `getFirstLastLoaded`, `getLastLastLoaded`, `getOutPoint`). **Maintenance note:** if the engine's end-limit boundary logic changes, `playlistEffectiveEndLimit()` must be updated to match. **Stills limitation:** auto-advance requires a frame transition into the end limit, so single-frame/still items do not auto-advance — a clip already clamped at its end (frame == end from the first tick) never triggers the edge-detect, and the latch is never set.

**Load path distinction.** `loadPlaylistItem(int index)` is the manual load path (double-click / Enter key / card `loadRequested` signal) — loads tracks without resuming playback. `loadPlaylistItemAndPlay(int index)` is the auto-advance path — loads tracks then calls `startPlayFwd()` to resume forward playback immediately. Never substitute one for the other.

**Reorder: DropOnly + buttons/keyboard; drag is affordance only.** The list's drag-drop mode is `QAbstractItemView::DropOnly` (not `InternalMove`) — in-list drag reorder is intentionally disabled because a `QListWidget` InternalMove would reorder the visual rows but not the backing `playlistManager` vector, silently diverging. Reorder is implemented via the ↑/↓ toolbar buttons and `Shift+↑` / `Shift+↓` keys, each calling `movePlaylistItemUp`/`movePlaylistItemDown` then `refreshList`. The drag-handle glyph on cards is a visual affordance. External file drops (Finder/Explorer → list) are accepted via a `QEvent::DragEnter` / `QEvent::DragMove` event-filter that calls `de->acceptProposedAction()` for URL payloads — necessary because `DropOnly`'s model rejects URL mime by default and would suppress the `Drop` event. Drop routing: a `.jpl` file calls `loadPlaylistFile` (replaces the whole list); a media drop on an existing card calls `appendTracksToPlaylistItem`; a media drop on an empty area calls `addPlaylistFiles`.

## 26. Remote-session runtime wiring (Qt / JEF-4)

**Files:** `src/qt/RemotePanel_qt.{h,cpp}`, `src/qt/SequenceLoadBridge_qt.{h,cpp}`, `src/qt/GlViewport_qt.cpp`, `src/qt/MainWindow_qt.{h,cpp}`, `src/main_qt.cpp`.

### Network pump — always-on, outside the playback gate

`MainWindow_Qt::playbackTimer_` fires every 4 ms (`Qt::PreciseTimer`). The timer lambda calls `jefe::qt::pumpNetwork()` **before** the `needsPlaybackTick()` gate, so RakNet sockets are serviced even when playback is idle:

```cpp
// MainWindow_qt.cpp ~308
if (jefe::qt::pumpNetwork() && remoteDialog_)
    remoteDialog_->refreshConnectionState();
const bool needsTick = jefe::qt::needsPlaybackTick();
```

`pumpNetwork()` (`SequenceLoadBridge_qt.cpp`) calls `networkManager.update()` and returns `true` when connection state, participant list, or chat log changed — that return value gates the cheap `refreshConnectionState()` call so the panel only repaints when something actually changed.

### TU-safe getters — the only path to network state

UI code (panel, overlay, dialog) never includes `gfcNetworkManager.h` directly; that header lives in the bridge TU. All state is read through four getters declared in `SequenceLoadBridge_qt.h`:

| Getter | Manager call |
|---|---|
| `jefe::qt::remoteStatusText()` | `networkManager.connectionStatusText()` |
| `jefe::qt::remoteParticipants()` | `networkManager.participantNames()` |
| `jefe::qt::remoteChatLog()` | `networkManager.chatLogLines()` |
| `jefe::qt::remoteErrors()` | `networkManager.drainErrors()` |

`drainErrors()` currently returns an empty vector — errors still surface via the RED status string returned by `connectionStatusText()`; a dedicated error queue is a later refinement. The old `*gui_qt` stub-class approach was removed in favour of these plain-function getters.

### Modeless Remote dialog — lazy-created, show/raise

`MainWindow_Qt` holds `RemoteDialog_Qt* remoteDialog_ = nullptr`. Both "File → Remote Session…" and "Dialogs → Remote Session…" share one closure:

```cpp
// MainWindow_qt.cpp ~472
if (!remoteDialog_) remoteDialog_ = new RemoteDialog_Qt(this);
remoteDialog_->show();
remoteDialog_->raise();
remoteDialog_->activateWindow();
remoteDialog_->refreshConnectionState();
```

`RemoteDialog_Qt` is a non-modal `QDialog`. It exposes **Start server** / **Connect** / **Disconnect** buttons, a status label, a participant list, an error label, and a chat-log text area — all refreshed via the TU-safe getters in `refreshConnectionState()`. The bridge functions `connectAsServer(RemoteServerParams)`, `connectAsClient(RemoteClientParams)`, and `disconnectRemote()` keep the button handlers free of manager includes.

### Chat + remote-pointer overlay in `GlViewport_Qt::paintGL`

After `onDraw()` the viewport calls:

```cpp
// GlViewport_qt.cpp ~123
jefe::qt::drawNetworkOverlay(int(width() * dpr), int(height() * dpr));
```

`drawNetworkOverlay` forwards to `networkManager.draw(w, h)`, which composites the chat-compose line and all remote-pointer cursors over the plates using the existing FLTK-era GL overlay code.

**Chat keyboard entry** (`GlViewport_Qt::keyPressEvent`, ~393):

1. If `remoteChatModeActive()` is true (composing), keystrokes route to `remoteChatAppend` / `remoteChatBackspace` / `remoteChatSubmit` (Enter) / `remoteChatCancel` (Esc); the handler returns early so plate shortcuts are suppressed.
2. If not composing and the user presses Return/Enter while `isRemoteConnected()`, `remoteChatBegin()` activates compose mode.

**Remote pointer broadcast** (`GlViewport_Qt::mouseMoveEvent`, ~239):

```cpp
jefe::qt::sendRemotePointer(xPx, yPx);
```

`sendRemotePointer` (bridge) drops unchanged positions and throttles to ~60Hz (16ms gate) so hover motion cannot flood the reliable-ordered channel shared with playback/CC/FX/chat messages.

### Automated two-process `--remote-test`

`--remote-test` (orchestrator/server, `main_qt.cpp`) and `--remote-test-peer <ip> <port>` (child/client) form a headless localhost harness. Port 60123 is used. The orchestrator:

1. Calls `jefe::qt::remoteTestServerSawPlay(port, settleMs=4000)` which hosts a server, pumps for up to 4 s, and returns `true` as soon as `isPlaying()` becomes true (the peer's mirrored play message arrived).
2. Spawns the peer via `QProcess` with `--remote-test-peer 127.0.0.1 60123`. The peer connects, calls `togglePlayFwd()` (sends a play/pause to the server), holds for 2 s, then exits.
3. Asserts `peak participants >= 1` and `mirrored_play == 1`; exits 0 on success, 2 on failure.

**Recorded test run (2026-07-03):**

```
$ ./build/jefecheck.app/Contents/MacOS/jefecheck --remote-test; echo "exit=$?"
No timer
Client Connected!
Connections = 1
Nickname added: jefe-remote-test
ColorAdded-2139062272
Sending 1 nicknames
sending jefe-remote-test
Got a LoadedFXHashes
Creating bitstream
Got 0 hashes
fxManager.getHashmap returned a hash map with 0 members
Client: Server requested we send 0 FXs...FXs sent
Server: Got a GFCNETID_REQUESTEDFXS
 parsing and loading 0 FXs
 parsing and loading 0 FXs
Got a LoadedLUTHashes
Creating bitstream
Got 0 hashes
lutManager.getHashmap returned a hash map with 0 members
Connections = 2
Nickname added: peer
ColorAdded-2139062272
Sending 2 nicknames
sending jefe-remote-test
sending peer
Client: Got GFCNETID_REQUESTLUTS
 0 LUTs Requested
Server: Got a GFCNETID_REQUESTEDLUTS
 parsing and loading 0 LUTs
Got a LoadedFXHashes
Creating bitstream
Got 0 hashes
fxManager.getHashmap returned a hash map with 0 members
 parsing and loading 0 LUTs
Server: Got a GFCNETID_REQUESTEDFXS
 parsing and loading 0 FXs
No timer
REMOTE-TEST: participants=2 mirrored_play=1
exit=0
```

### Manual two-instance verification recipe

The steps below require two GUI windows (performed by a human; `--remote-test` covers the connect + mirrored-play assertions automatically).

**Optional startup smoke-check (no human needed):** launch two instances backgrounded and confirm neither crashes before the kill:

```bash
./build/jefecheck.app/Contents/MacOS/jefecheck &
./build/jefecheck.app/Contents/MacOS/jefecheck &
sleep 2 && kill %1 %2
```

Both instances launched and terminated cleanly on 2026-07-03 (verified by the task-9 agent run). The full interactive steps were not performed by automation; they are for human verification:

1. Launch two instances. On macOS, double-clicking or `open build/jefecheck.app` a second time just re-activates the one running instance (LaunchServices single-instance behavior) — you get only one window. Force two separate processes with either:
   - `open -n build/jefecheck.app` (run twice — `-n` opens a new instance each time), or
   - `./build/jefecheck.app/Contents/MacOS/jefecheck &` (run the inner Mach-O binary directly, twice — this is what `--remote-test` does via QProcess).
2. **Instance A:** File → Remote Session… → fill in a server name and port (e.g. 60000) → **Start server**. Status should read "Hosting on port 60000".
3. **Instance B:** File → Remote Session… → fill in `127.0.0.1` and port 60000 → **Connect**. Status should read "Connected".
4. Confirm both participant lists show the peer's name; both status labels show connected/hosting.
5. Load the same media via the Playlist on both. On A, press Space to play/pause — confirm B mirrors the playback state. W-drag on the viewport to adjust gamma on A — confirm B reflects the change. Toggle an FX on A — confirm B shows the same FX active.
6. On A, press Return to enter chat mode, type a message, press Enter to send — confirm the message appears in B's viewport overlay and in both panels' chat-log area. **Note:** Entering chat mode requires the viewport to have keyboard focus (click the viewport first), since Return only enters chat mode when the GlViewport has focus.
7. Move the cursor around A's viewport — confirm B shows A's remote-pointer cursor composite over its plates.
8. On B, click **Disconnect** — confirm A's participant list shrinks to 1 (only itself). Reconnect via B's **Connect** button — confirm both participant lists grow to 2 again.

**Known limitation:** single-frame/still items do not trigger auto-advance in the Playlist (the latch requires a frame-number transition into the end limit — see §25).

## 27. Preferences window (Qt) — persistence + sections

**Files:** `src/qt/PreferencesWindow_qt.{h,cpp}`, `src/qt/qt_prefs_persist.{h,cpp}`, `src/qt/RenderBridge_qt.cpp`, `src/gfcimageloaderoiio.cpp`, `tests/ui/jefecheck/locators.py`. Spec/plan: `docs/superpowers/` (JEF-16).

**`qt_prefs_persist` is the single store.** `QSettings` (native format — `~/Library/Preferences/...plist` on macOS) is the *only* real preferences persistence in the Qt build. `loadPreferences()` reads every key into the global `sett` (gfcSettings) once at startup, after `sett`'s default constructor runs — a missing key just keeps the constructor default, so first-run behavior is unchanged. `writePreferences()` writes every `sett` field back to `QSettings` on Preferences → Done. Both functions are organized by section (Engine/Session/General/Formats/Search/Remote key prefixes) and each JEF-16 task appended its section's keys to both — see the "NOTE: later tasks append..." markers at the end of each function if a new section is ever added. **The legacy XML `saveSettings()`/`readSettings()` in `gfcStructures.cpp` are dead stubs** — grep confirms nothing in the Qt build calls them; do not resurrect that path when adding a new preference.

**Load / Done / Cancel model.** `PreferencesWindow_Qt`'s constructor snapshots the live `sett` into `sett_backup_` (`std::unique_ptr<gfcSettings>`) before building any page. Every page's widgets connect directly to lambdas that mutate `sett` *live*, as the user edits — this is deliberate, not an oversight: it lets other UI (e.g. the viewport background repainting when the color picker changes) reflect changes immediately without waiting for Done. The dialog's button box (`QDialogButtonBox::Save | Cancel`, Save relabeled "Done"):
- **Done** → `writeTextPrefs()` (Text/* keys) then `jefe::qt::writePreferences()` (everything else), then `accept()`.
- **Cancel** → `sett = *sett_backup_` (blunt full-struct revert of every live mutation made while the dialog was open) then `jefe::qt::applyTextPrefs()` (see below), then `reject()`. Nothing is written to `QSettings` on Cancel.

**Text prefs use deferred (Done-writes) persistence, not the live-mutation model.** `GfcTextRenderer` (§22) is a separate singleton, not a field of `sett`, so it can't ride the `sett_backup_` snapshot/revert. Instead: live edits on the Text page call `textRenderer()` setters directly (`setSize`, `setColor`, `setHintMode`, `setFilterNearest`, `setGamma`, `setShadow*`) for instant on-screen preview, but nothing is written to `QSettings` until Done, when `PreferencesWindow_Qt::writeTextPrefs()` writes the current widget values to the `Text/*` keys. If the user hits Cancel instead, `jefe::qt::applyTextPrefs()` re-reads the *last-saved* `Text/*` values (falling back to `GfcTextRenderer`'s constructor defaults on first run) and pushes them back into the renderer via the same setters — reverting whatever the user previewed live. `applyTextPrefs()` is also called once from `loadPreferences()` at startup.

**Checkerboard background.** General page: `bgColor` (float 0-1 gray) + `bgCheckerboard` (bool). Drawn in `RenderBridge_Qt::onDraw()` (`src/qt/RenderBridge_qt.cpp`): when `bgCheckerboard` is set, `drawCheckerboardBackground()` fills the whole framebuffer with an immediate-mode/glOrtho two-tone grid (~24 logical px cells, tones nudged ±0.06 off `bgColor` and clamped to `[0,1]`) instead of the flat `glClearColor(bgColor,...)` fill.

**EXR display-window + aspect wiring (`gfcimageloaderoiio.cpp`).** Two independent Formats toggles:
- `exrIgnoreDisplayWindow` — when clear (default), a data window smaller than the display window (OpenEXR overscan/crop — detected via `spec.full_width/full_height/full_x/full_y != spec.width/height/x/y`) is composited into a bitmap sized to the *display* window (`outW/outH = spec.full_width/full_height`), offset by `dispDX/dispDY = spec.x - spec.full_x` / `spec.y - spec.full_y`. Setting the toggle skips this and loads the data window 1:1, ignoring overscan.
- `exrIgnoreHeadersAspectRatio` — when clear (default), the loaded quad's `quadSizeX` is stretched by the header's `PixelAspectRatio` attribute (`par`) to correct non-square pixels. Setting the toggle leaves `quadSizeX` at the raw pixel width.
Both toggles are read directly off the global `sett` at load time (no caching), so they take effect on the next load — a preference change doesn't retroactively affect an already-loaded frame.

**Object-name scheme.** Every control in the redesigned dialog follows `preferences.<section>.<field>.<role>` (role = `button`/`check`/`combo`/`spin`/`edit`/`list`), e.g. `preferences.general.bgcolor.button`, `preferences.engine.balance.check`, `preferences.remote.chatfade.spin`. Dialog chrome uses `preferences.dialog` / `preferences.sidebar` / `preferences.pages` / `preferences.buttons` / `preferences.done.button` / `preferences.cancel.button`. `tests/ui/jefecheck/locators.py` mirrors every leaf as a `PREFS_<SECTION>_<FIELD>` (or `PREFERENCES_<CHROME>`) constant for Mac2/XCUITest lookups — as of JEF-16 Task 8 there are no stale pre-redesign names (`prefs.engine.*` camelCase, `prefs.session.startup`, etc.) left in either file; a full-repo grep for `prefs.engine.` / `prefs.session.` / `prefs.general.` / etc. returns only the current dotted-leaf names.

## 28. Menu / shortcut / on-screen-help cleanup (JEF-17)

The FLTK→Qt port left docks reachable from two menus (the newer View toggles *and* a legacy "Dialogs" F-key menu), with Remote/Render also duplicated into File, and the on-screen help overlay was stale FLTK text with no key binding. The cleanup (`MainWindow_qt.cpp` `buildMenuBar`/`buildDocks`, `gfcplatemanager.cpp`):

- **Menu bar is now File · View · Panels · Help.** The legacy **"Dialogs" menu is renamed "Panels"** (`menu.panels`) — deliberately *not* "Window", because macOS reserves the Window menu for Minimize/Zoom/window-list, which we don't provide; naming it "Window" would imply commands that aren't there. Verified at runtime there is exactly one such menu (no macOS auto-Window duplication).
- **Panels** is the single home for every dock: the five **dock `toggleViewAction()`s** (checkable, checkmark tracks visibility) with the FLTK F-keys reassigned there (`F2` Plate Manager, `F3` FX, `F4` LUTs; Timeline/Playlist keyless), plus **Remote Session… (`F5`)** and **Render… (`F6`)** launchers and **Hide Controls (`Ctrl+Alt+F`)**. Showing a dock also `raise()`s it (via `QAction::toggled`). The old duplicate Render/Remote entries were removed from **File**.
- **`panelsMenu_` is a stored member** populated in `buildDocks()` (after the docks exist), replacing the old fragile "find the View menu by title-string match" lookup.
- **View** is display + active-plate transforms: Fullscreen, Histogram, Status Bar, CC Favorites, then **Fit `F` / Flip `V` / Flop `M` / Text `T` / Reset Plate `Ctrl+R` / Reset CC `Shift+R`** — these were previously keyboard-only `QShortcut`s. Each is now a **View `QAction` that OWNS its shortcut** (`setShortcutContext(Qt::ApplicationShortcut)` so it still fires when a dock is floating). The **"all-plates" variants** (`Shift+F`, `Shift+V`, `Shift+M`, `Alt+T`, `Ctrl+Alt+R`, `Shift+Alt+R`) stay as standalone ctor `QShortcut`s (no menu entry). **Do not** also leave a `QShortcut` for a key a menu action owns — the duplicate binding is an "ambiguous shortcut" that misfires.
- **Bare `H` now toggles the on-screen help overlay** (`Help → Toggle On-Screen Help`, `menu.help.onscreen`, ApplicationShortcut). **Flop moved off `H` to `M`/`Shift+M`** to free it (flip/flop also have per-Plate-Manager-card toggle buttons, so the keys are a convenience, not the only path). Verified: typing `h` into a dialog text field does *not* trigger help (Qt's `ShortcutOverride` lets the focused editor claim printable keys).
- **The help overlay text** (`helpMessage`, `gfcplatemanager.cpp` ctor) was rewritten to match the real Qt bindings and must be kept in sync with `bindPlateAction`/`bindLayout` (MainWindow ctor), `GlViewport_Qt::keyPressEvent` (playback/in-out/track), and the viewport mouse handlers (pan/zoom/CC-drag/remote-pointer). The dead empty `gfcPlateManager::drawHelp()` stub is unused.
- **Locators**: `tests/ui/jefecheck/locators.py` gained `MENU_VIEW_FIT/FLIP/FLOP/TEXTMODE/RESETPLATE/RESETCC` and `MENU_PANELS_*`. On macOS these objectNames don't reach the AX tree (menu items show as `qt_itemFired:`), so tests drive menus by their **keyboard shortcut** — which is why accurate, non-colliding shortcuts matter.

## 29. Shared icon factory (`qticons`) — JEF-19

The app ships **no icon asset files** and uses no `.qrc` resources or `QStyle::standardIcon`; every icon is drawn with `QPainter`. JEF-19 promoted the pattern that lived privately in `PlateCard_qt.cpp` (`makeMirrorPixmap`/`makeMirrorIcon`/`makeIconToggle`) into a shared module, `src/qt/qticons.{h,cpp}` (`namespace jefe::qticons`):

- **`make(PaintFn, side=16)`** renders a glyph painter onto a **2×-DPR** transparent pixmap and returns a **dual-state** `QIcon`: light glyph `0xE0E0E0` for `QIcon::Off` (normal dark-theme button) and dark glyph `0x1A1A1A` for `QIcon::On` (the orange `:checked` background). Non-checkable buttons just use Off; checkable ones (play/pause, filmstrip) get the correct contrast when checked. This is the same fixed-dark-theme + orange-accent model as the original — **not** a system light/dark query.
- **`makeIconButton(parent, icon, tooltip, accessibleName, checkable, text)`** builds a compact `QPushButton`; a tooltip is mandatory (icon-only buttons are unusable without one). Icon-only → fixed 24×24; with `text` → icon+label with padding.
- **~21 named glyph getters** (`add`, `addFiles`, `remove`, `trash`, `up`, `down`, `chevron(bool)`, `dragHandle`, `rewind`, `stepBack`, `play`, `pause`, `stepForward`, `fastForward`, `filmstrip`, `refresh`, `folder`, `save`, `check`, `send`, `recent`), each a small painter routine in the `.cpp` anonymous namespace.

**Applied across (full sweep):** Playlist toolbar + per-card buttons (icon-only, the garbled-glyph fix), Timeline transport (`⏮|◀▶▶|⏭` + two-state play/pause + filmstrip toggle), FX `+ Add FX` / per-FX remove, LUT Apply/Refresh, and dialog `Browse…` / Prefs Add-Remove / Remote Send / TrackStrip Recent. **Left as text:** the plate `RGB/R/G/B` channel button (it's a *state label*), color swatches, combos, checkboxes, and `Done`/`Cancel`/`Render` primary buttons. Every touched button carries a tooltip. **All existing `objectName`s were preserved** (tests depend on them); the icon is set on the same widget.

New `.cpp` files are picked up by CMake's `file(GLOB src/qt/*.cpp)` — re-run `cmake -B build` after adding one so the glob re-evaluates.

## 30. Render output was missing colour correction + LUT (super-shader before read-back)

**Bug:** rendered stills/video dropped the plate's colour correction (gamma/exposure/BCS) and its LUT — the output looked like the raw source. FX-stack effects *did* appear.

**Root cause** (`gfcPlate::draw3DrectWithFX`): the FX stack is baked into `fboTexturev[activeFBO]` by the FX loop, but the **super-shader** (`startSuperShader()`/`stopSuperShader()`, which is where gamma/exposure/BCS **and the LUT** live) is only applied in the **on-screen LAST pass** (~line 1531), which draws to the screen. The `forRender` read-back (`glGetTexImage` on `fboTexturev[activeFBO]`, ~line 1437) happens **before** that pass, so it captures the FX result *without* the super-shader. FX survive because they're baked earlier.

**Fix:** at the top of the `if (forRender)` block, before the read-back, do a dedicated super-shader pass — ping-pong to the other FBO attachment, `startSuperShader()`, draw a full-`fboVP` quad sampling the FX result, `stopSuperShader()` — then the existing read-back reads that buffer (now FX + CC + LUT). Wrapped in `glPushAttrib(GL_ALL_ATTRIB_BITS)`; depth-test/blend off; float FBO preserved for 16-bit/EXR. `forceSingleBufferedFX` GPUs can't ping-pong (read==write), so they keep the old behaviour (a non-default fallback).

**Crop bars (JEF render setting):** a Render-dialog checkbox → `gfcRenderParams.bakeCropBars` (default off). When on + `cropOn`, the same block draws the aspect letterbox into the render by scaling the poly-space `cropBarTop/Bottom` rects by `fboVP/polySize` (opaque black — a letterbox is solid, unlike the semi-transparent on-screen preview). Pan/zoom and text/histogram overlays are deliberately NOT baked.

**Regression test:** `--cc-test <image>` (`runHeadlessCCTest`, wired in `main_qt.cpp`) has two stages:
1. **CC/LUT:** render a baseline PNG, apply `adjustPlateExposure`+`adjustPlateGamma`, render again, assert `meanAbsPixelDiff > 1`. Verified **FAIL (diff 0.0000)** with the fix disabled, **PASS (diff ~37.7)** with it.
2. **Crop bars:** `setPlateAspect(0, 0.5f)` + `setPlateCrop(0, true)` (new bridge → `gfcPlateManager::setAspect`/`setCrop`, which push straight to the plate members — the render doesn't re-read aspect/crop from the GUI mid-draw), then render with `bakeCropBars` off vs on and assert the top/bottom bands changed (`borderDiff ~70`) while the centre did not (`centreDiff 0`).

`--fx-test` still passes (no FX regression). `--cc-test` complements it — the FX test can't catch the super-shader bug because FX bake into the FBO earlier. **Note on aspect units:** the crop math treats `aspect` as *content-height ÷ width* (`polySizeX*aspect` = content height), so a value `< 1` letterboxes a square/landscape source; the "2.39:1"→2.39 preset strings are the *inverse* convention, so preset aspects produce off-frame bars on non-portrait sources — a pre-existing crop-feature quirk, orthogonal to this render fix.

## 31. Transport seam (JEF-22)

**Files:** `src/gfcTransport.h` (interface), `src/gfcRakNetTransport.{h,cpp}` (the only RakNet TU), `src/gfcnetworkclient.{h,cpp}`, `src/gfcnetworkserver.{h,cpp}`, `src/gfcNetworkManager.{h,cpp}`.

**Goal:** confine RakNet to one translation unit so a future transport (e.g. WebRTC/websocket for the web port, see `project_future_directions.md`) is a second implementation of `jefe::net::ITransport`, not a rewrite of client/server/manager.

**`ITransport` contract** (`gfcTransport.h`): host (`startHost`/`stopHost`) and client (`connect`/`disconnect`) roles, a poll-based `poll(TransportEvent&)` returning `false` when nothing's pending, `send(data,len,target,broadcastExcluding)`, `closePeer`, `connectionCount`. `PeerId` is `uint64_t` — `packPeerId(binaryAddress, port)` packs a RakNet `SystemAddress` as `binaryAddress<<16 | port`; `kInvalidPeerId = 0`. No RakNet type crosses the interface.

**Poll-based pump preserved.** `MainWindow_Qt::playbackTimer_`'s 4 ms tick (§26) still drives `Update()`/`poll()` on both client and server — the seam didn't touch pacing, only what sits behind `Packet* p = peer->Receive()` (now `transport_->poll(ev)`).

**RakNet confined to `gfcRakNetTransport.{h,cpp}`.** Every other network TU (`gfcnetworkclient.cpp`, `gfcnetworkserver.cpp`, `gfcNetworkManager.cpp`) holds only a `std::unique_ptr<jefe::net::ITransport> transport_` and is RakNet-symbol-free. Audit grep (RakPeerInterface/SystemAddress/RakNetworkFactory/MessageIdentifiers/etc.) comes back clean except literal debug-log strings (`printf("ID_CONNECTION_LOST\n")` etc. — preserved verbatim for output fidelity) and one commented-out dead `peer->Send(...)` block in `gfcnetworkclient.cpp` (kept, per Task 3, since it was already dead in legacy).

**`BitStream`/`StringCompressor` stay app-side until JEF-23.** The seam is Phase 1 (transport only); the wire format itself is still RakNet's `BitStream`, constructed directly in `gfcnetworkclient.cpp`/`gfcnetworkserver.cpp` from `ev.bytes`. A versioned, transport-agnostic serialization format is JEF-23 scope — don't conflate "no RakNet types in the client/server" with "no RakNet wire format" yet.

**`GFCNET_USER_PACKET_BASE = 91` tripwire** (`gfcNetworkStructures.h:44`): the app's `GFCNETID_*` enum starts at this value, which must equal RakNet's `ID_USER_PACKET_ENUM` for the transport to correctly distinguish system events from app packets in `poll()`. `gfcRakNetTransport.cpp:9` has a `static_assert(ID_USER_PACKET_ENUM == GFCNET_USER_PACKET_BASE, ...)` — if a future RakNet upgrade ever renumbers that enum, the build fails loudly instead of silently misrouting packets.

**The `GFCNETID_NEWPEERINSESSION` broadcast-except-target subtlety (`gfcnetworkserver.cpp:677`)**: it sends `(ev.peer, true)` — `broadcastExcluding=true` with a *real* target, not `kInvalidPeerId`. Per the `ITransport::send` contract this means "everyone except `ev.peer`" (the new client doesn't need its own nickname echoed back), not "everyone." Don't "simplify" this to a plain broadcast — it changes who gets a redundant packet, not just the addressing mechanism.

**`startFXSinc`-vs-others broadcast asymmetry (load-bearing).** `startFXSinc(peer, broadcast)` branches explicitly: `broadcast==true` sends with `kInvalidPeerId` (true "everyone"). `startLUTSinc`/`startStackSinc`/`startPlaylistMerge` do **not** branch — they pass `(peerId, broadcast)` straight through even when `broadcast==true`, which under the contract above means "broadcast except `peerId`." This asymmetry is preserved exactly from legacy (verified line-by-line in Task 4); it is not a bug to "fix" for consistency — each call site's `peerId` argument was already chosen assuming its specific semantics.

**Recorded losses.** `ID_MODIFIED_PACKET` (tampered-packet detection) is swallowed by `RakNetTransport::poll()` rather than surfaced as a distinct event — the client-side log line and the `gotMessages` flag it used to set are gone. Revisit in JEF-23 if tamper-detection logging is needed again; today a modified packet is silently dropped rather than logged.

**One-instance-per-role contract.** Both `gfcNetworkClient` and `gfcNetworkServer` assume a single `ITransport` instance for the process's lifetime in that role (mirrors legacy's single `RakPeerInterface*`); `gfcNetworkManager`'s `isServer` flag (`gfcNetworkManager.h:136`) is the one place that decides which role (if either) is active, and nothing constructs a second client or server concurrently. Don't add a second concurrent host/client without revisiting that invariant.

## 32. Versioned wire format (JEF-23)

**Files:** `src/gfcWire.h` (primitives, header-only), `src/gfcWireMessages.{h,cpp}` (message codecs + `--wire-test`), `src/gfcNetworkStructures.cpp` (`serializeFX/unserializeFX/serializeLUT/unserializeLUT` ported to `Writer&/Reader&`), `src/gfcRakNetTransport.cpp` (envelope), `src/gfcnetworkclient.cpp`, `src/gfcnetworkserver.cpp`.

**Frame layout:** `[u8 version=1][u16 msgType, little-endian][payload...]`. `msgType` reuses the existing `GFCNETID_*` enum values — no separate message-id space. `readFrameHeader` rejects any version byte != 1.

**`jefe::wire::Writer`/`Reader`:** bounds-checked, explicit little-endian (byte-wise shifts, never memcpy of a multi-byte value — the one sanctioned memcpy is float/double→same-width-uint bit-pattern conversion before the int is written byte-by-byte). Strings/bytes are u32-length-prefixed; `Writer::writeBytes` refuses (and sticky-fails `ok()`) a payload ≥ 4GB rather than truncate the prefix — message payloads here are nowhere near that, the guard just makes the failure mode a clean refusal. `Reader` failure is sticky: one out-of-bounds/truncated read (or `markBad()`, used by `readFrameHeader` on a version mismatch) latches `ok()==false` and all further reads short-circuit to `false` without touching the buffer — callers that check `ok()` once at the end can't accidentally misparse trailing bytes after a bad field. Send sites must check `w.ok()` before handing `data()/size()` to the transport.

**Envelope ownership is the transport's job, not the app's.** `RakNetTransport::send` prepends one byte (`GFCNET_USER_PACKET_BASE == 91`) so RakNet's `ID_USER_PACKET_ENUM` routing sees it as user data; `poll()` strips that one byte before handing `ev.bytes` (a self-contained frame) to the app. Frames are otherwise transport-agnostic — **a future `WebRtcTransport` (JEF-24) must NOT add an envelope byte of its own**; it hands `jefe::wire` frames to/from its channel as-is. Because frames are self-contained, the server's 12-label verbatim-forward group needs no reserialization — it forwards `ev.bytes` untouched, frame header included.

**Codec TU + tests.** `gfcWireMessages.{h,cpp}` holds `encodeX(Writer&, const T&)`/`decodeX(Reader&, T&) -> bool` for every struct-based message (play/pause, pointer, remote pointer, transformation/CC vectors, other-states, FX add/common/attrib, FX-stack message, layer-change, chat entry, playlist string/item/event) plus the FX/LUT serialize helpers moved into `gfcNetworkStructures.cpp`. `--wire-test` runs 106 assertions covering primitive round-trips (boundary values, truncated-buffer reads, version-mismatch rejection) and per-message round-trips, including golden little-endian byte comparisons for the frame header and a few primitives — a value silently flipping to big-endian on some future platform would fail those, not just the round-trip.

**Field order per message** (payload after the frame header; mirrors the legacy `BitStream` write/read pair in `gfcnetworkclient.cpp`/`gfcnetworkserver.cpp`; `i32`/`f32`/`bool`/`str` = `writeI32`/`writeF32`/`writeBool`/`writeString`; a vector is `u32` count then elements). Legacy `StringCompressor` strings became u32-prefixed `str`, and the explicit length fields legacy wrote before the FX-stack and playlist strings are dropped.

| Codec | Fields, in order |
|---|---|
| `PlayPause` | `bool play`, `i32 frame`, `i32 direction` |
| `PointerInfo` (client→server) | `i32 quadID`, `i32 x`, `i32 y`, `f32 scale` (no color, no nickname) |
| `RemotePointerInfo` (server broadcast) | the `PointerInfo` fields, then `str name`, `i32 color` |
| `Transformations` | vector of `f32 tX`, `tY`, `scale`, `rZ` |
| `ColorCorrections` | vector of `i32 quadID`, `str lutName`, `f32 gamma`, `exposure`, `brightness`, `contrast`, `saturation` |
| `OtherStates` | `i32 from`, `to`; `f32 targetFPS`; `i32 playbackMode`, `loopPriority`, `inPoint`, `outPoint`; `i32 layout`; plate vector of (`u8 track`, `i32 quadID`, `bool flip`, `flop`, `a`, `r`, `g`, `b`, `str aspect`, `bool crop`); track vector of (`i32 frameOffset`, `holdMode`, `holdFrame`) |
| `FXAdd` | `i32 quadID`, `str hash` |
| `FXCommon` | `i32 index`, `i32 quadID`, `i32 onOff`, `i32 upDown`, `bool reset`, `bool remove` |
| `FXAttrib` | `i32 index`, `i32 quadID`, `u8 attribType`, `i32 theInt`, `f32 theFloat`, then three strings in the order `lutOrCube`, `groupName`, `variableName` (`lutOrCube` comes first) |
| `FXStack` | `i32 quadID`, `str theStack` |
| `LayerChange` | `i32 quadID`, `str layerName` |
| `ChatEntry` | `u8 type`, `str time`, `str sender`, `str message`, `i32 color` |
| `PlaylistMessage` | `str thePlaylist` |
| `PlaylistItem` | `str` of `item.asString()` (XML) |
| `PlaylistEvent` | `i32 selectedItem` |

Encoders write payload fields only; the caller composes `beginFrame(w, GFCNETID_X); encodeX(w, …)`, and decoders assume the frame header is already consumed. A decoder that returns `false` leaves the output struct partially written, so discard it. `readString`/`readBytes` reject a length prefix larger than the bytes remaining before touching memory.

**Version-mismatch = sticky reader fail = silent drop.** There is no fallback parser for an unrecognized version byte; `readFrameHeader` returns `false` and the pump's `if (!readFrameHeader(...)) break;` just drops the packet. This is deliberate — the alternative (attempting to parse an unknown layout) risks misreading attacker- or corruption-supplied bytes as valid fields.

**Sanctioned wire break.** `StringCompressor`'s Huffman coding and RakNet's per-field max-length truncation are gone — strings are raw UTF-8 bytes with a u32 length prefix, no length cap. Old and new builds cannot talk to each other; this is intentional (see plan `2026-07-21-jef23-versioned-wire-format.md`), not a bug. Version starts at 1 precisely so a future break has somewhere to go.

**Load-bearing quirk — REQUESTEDFXS/REQUESTEDLUTS "requested count" loop.** The server's `GFCNETID_REQUESTEDFXS`/`GFCNETID_REQUESTEDLUTS` handlers read a `howMany` count, then loop `for (i=0;i<howMany;i++) { if (!unserializeFX(r)) break; }`. `howMany` is the *requested* count, not a promise the payload actually contains that many — the sender only serializes the items it actually had loaded, so running out of payload mid-loop before `howMany` iterations is a **normal** condition, not corruption. Do not "fix" this into a hard failure on early exhaustion; it's carried over verbatim from the legacy `BitStream` code and both FX and LUT handlers rely on the same semantics.

**Decode-failure policy.** A `decodeX` returning `false` (malformed/truncated frame) is handled by skipping that message silently — no partial application of a half-decoded struct, no crash, no user-visible error. This only fires on a genuinely corrupt or adversarial packet in normal operation; legitimate peers running the matching version never produce one.

**`serializeLUT` fopen guard (adjudicated KEEP).** Legacy crashed on an unreadable `theLUT->filename` (unchecked `fopen`). The ported version checks the `FILE*` and, on failure, logs (`printf("serializeLUT: could not open %s\n", ...)`) and emits an empty-but-well-formed payload instead of dereferencing null — a crash-to-graceful-degradation fix that was in scope for this port (not a "don't fix pre-existing bugs" violation) because it's purely defensive and doesn't change any success-path behavior or wire layout.

## 33. WebRTC transport (JEF-24)

**Files:** `src/gfcTransportFactory.{h,cpp}` (selection), `src/gfcSignaling.{h,cpp}` (WebSocket signaling stub), `src/gfcWebRtcTransport.{h,cpp}` (the `ITransport` impl), `src/main_qt.cpp` (`--remote-test-webrtc` harness), `src/qt/SequenceLoadBridge_qt.cpp` (test bridge). CMake `option(JEFECHECK_WEBRTC ON)` pulls libdatachannel v0.22.0 via FetchContent.

**Factory + `JEFECHECK_TRANSPORT`.** `jefe::net::makeTransport(kind = transportKindFromEnv())` returns a `RakNetTransport` or `WebRtcTransport`. `transportKindFromEnv()` reads env `JEFECHECK_TRANSPORT` — **case-sensitive exact `"webrtc"`** selects WebRTC; anything else (incl. unset, `"RakNet"`, `"WebRTC"`) is RakNet. RakNet is the default → zero regression. Both `gfcNetworkClient` and `gfcNetworkServer` build their `transport_` via the factory in their **constructors**.

**Env is read at static-init time — the harness re-execs.** `networkManager` is a global; its `client`/`server` members construct their transports during static initialization, **before `main()` runs**. So a `qputenv()` inside `main()` is too late for the host process (its transports are already RakNet). The `--remote-test-webrtc` orchestrator therefore `setenv("JEFECHECK_TRANSPORT","webrtc",1)` + `execv(argv[0], argv)` at the very top of `main()` (guarded on the var not already being `"webrtc"`, so it fires once): the fresh process image re-runs static init with the var set, so both client and server pick WebRTC. The spawned peer child already inherits the var at spawn (`QProcessEnvironment` + parent env), so it never re-execs. `#ifndef _WIN32` (execv/setenv are POSIX; the harness is dev/macOS-only).

**Star topology over data channels.** Client = **offerer**: `createDataChannel("jefe")` (reliable+ordered, RakNet RELIABLE_ORDERED parity) which triggers the offer; on channel open pushes `ConnectAccepted`. Host = **answerer**: never creates a channel, captures it via `pc->onDataChannel` and assigns a fresh `PeerId`. One `rtc::PeerConnection` + one `rtc::DataChannel` per client, mirroring the RakNet hub. Empty `iceServers` (LAN host candidates suffice; STUN/TURN is JEF-26).

**Callback → mutex-guarded queue → poll threading.** All libdatachannel / signaling callbacks fire on background threads; every one pushes a `TransportEvent` into a `std::mutex`-guarded `std::deque` that the existing 4 ms `poll()` drains, so the manager stays single-threaded. One mutex guards the peer maps AND the queue; `dc->send()` is done **outside** the lock (shared_ptrs copied out first).

**Synthetic PeerIds.** Monotonic `std::atomic` counter from 1 (`kInvalidPeerId==0`). Client keys its single host-peer under the fixed `kHostPeerId=1`. Safe because JEF-22 confirmed PeerId is opaque everywhere above the transport (RakNet's `ip<<16|port` packing was RakNet-specific and is not reproduced).

**No envelope byte.** Unlike `RakNetTransport` (§32, which prepends `GFCNET_USER_PACKET_BASE==91` for `ID_USER_PACKET_ENUM` routing), WebRTC frames are self-contained: `send()` transmits the `jefe::wire` frame verbatim, `poll()` delivers received bytes verbatim as `Data`.

**`send()` contract (RakNet parity).** `broadcastExcluding=false` → unicast to `target` only; `target==kInvalidPeerId` → **nobody** (never a broadcast). `broadcastExcluding=true` → everyone except `target`; `target==kInvalidPeerId` → everyone. Only `open` channels are addressed — a pre-open send silently drops (matches RakNet).

**Signaling stub schema.** `SignalingServer` wraps `rtc::WebSocketServer` on the host port; `SignalingClient` dials `ws://ip:port`. Flat-JSON `SignalMessage`: `{ "type":"offer"|"answer"|"candidate"|"hello", "sdp"/"candidate"/"mid":…, "peer":<int> }`, hand-rolled encoder/parser (no JSON dep), defensive (never throws). This LAN-only WebSocket rendezvous is a stub: **JEF-25 replaces it with the cloud coordinator**; NAT traversal (STUN/TURN) is JEF-26.

**Lifecycle segfault gotcha (spike-verified).** The process segfaults at exit if a `PeerConnection` is created without `rtc::Preload()` at startup and `rtc::Cleanup()` at shutdown. `WebRtcTransport` calls `rtc::Preload()` in its ctor and `rtc::Cleanup()` in its dtor (**after** all rtc objects are destroyed — `teardownAll()` then `d_.reset()` then `Cleanup()`); `rtc::InitLogger(LogLevel::Error)` runs once via `std::call_once`. Preload/Cleanup are refcounted, so two transports in one process (see loopback below) are fine.

**CMake.** `set(CMAKE_POLICY_VERSION_MINIMUM 3.5)` before the FetchContent block (old `plog` submodule vs CMake 4.x), `if(APPLE) set(OPENSSL_ROOT_DIR /opt/homebrew/opt/openssl@3)`, libdatachannel `v0.22.0 GIT_SHALLOW` with examples/tests/media OFF, `target_compile_definitions(jefecheck PRIVATE JEFECHECK_WEBRTC=1)`. When the option is OFF the transport TU compiles to a stub and the factory falls back to RakNet.

**`clientActive` connect/disconnect guard.** The client-session flag (mtx-protected) is set true in `connect()` **before** the async dial and flipped false in `disconnect()`/`teardownClient()`. The WS-thread callbacks (`onClientSignalingOpen` still constructing a pc/dc) check it under the lock and bail/drop their orphan if a `connect()`-then-immediate-`disconnect()` raced them, so a live pc/dc can't be published into an abandoned session.

**`--remote-test-webrtc` harness + the one-shot-play race.** Two-process LAN proof: orchestrator hosts, spawns `--remote-test-webrtc-peer <ip> <port>`, asserts `participants>=1 && mirrored_play==1`, exits 0/2. The host mirrors playback through its **own loopback client** (`gfcNetworkManager::startServer` connects a 127.0.0.1 client to the host's own server; the peer's play is *forwarded* to that loopback, which applies it, and `isPlaying()` reads the shared `playbackManager`). Two subtleties WebRTC exposes that RakNet's instant connect hid: (1) the peer's play is **one-shot** (sent once inside `togglePlayFwd`), so the peer must wait until it is fully connected before toggling — `remoteTestPeerConnect`'s `connectTimeoutMs` is bumped to 9 s for the WebRTC path (a toggle before the channel opens would be dropped and never re-sent); (2) a WebRTC loopback can open its channel **later** than a fast remote peer, so if the peer played first the forward would reach 0 channels and be lost — the orchestrator is **split-phase** (`remoteTestServerStart` brings the loopback fully up — its nickname registered == channel open both ways — **before** the peer is even spawned, then `remoteTestServerSettleForPlay` waits for the mirror). Budgets: loopback-await 10 s, settle 10 s, peer hold 6 s. Data flows over a **DTLS-encrypted SCTP data channel** (structural — libdatachannel mandates DTLS). Set `JEFECHECK_REMOTE_TEST_DEBUG=1` for gated state-transition tracing (`[webrtc:host|client] …` signaling/offer/answer/pc-state/datachannel-open) and to forward the child's stdio.

**Carried-over JEF-24 hardening TODOs (from the JEF-23 review).** The wire layer is bounds-safe for *shape*, but these remain: ~~**path traversal** in `unserializeFX`/`unserializeLUT`~~ **RESOLVED in JEF-28 (§35)** — both now reduce every peer-supplied filename to its `std::filesystem::path(...).filename()` basename before touching disk; **wire-index validation** (received quad/track/FX indices are trusted, not range-checked against the local managers) — still open; **envelope/frame-id check** (no per-peer replay/spoof guard on message type vs sender role) — still open; **`ftell` guard** in the LUT/DPX read paths (a negative/failed `ftell` isn't checked before use) — still open. None of the remaining items matter on a trusted LAN (this ticket's scope); all must be closed before the JEF-25 cloud coordinator ever carries a session across the public internet.

**Two more internet-exposure gaps specific to `WebRtcTransport` (from the JEF-24 whole-branch review — also BLOCK internet exposure).** (1) **Session password is dropped:** `WebRtcTransport::startHost`/`connect` ignore the `password` param — `maxClients` is the only join gate, so any peer that reaches the signaling port joins unauthenticated (RakNet enforced the password). JEF-25 must enforce it in the signaling handshake. (2) **Signaling WebSocket binds to the wildcard address (0.0.0.0), unauthenticated** — required for LAN reachability, but it's an open rendezvous on all interfaces. Data channels are DTLS-encrypted end-to-end, but signaling itself is not gated; JEF-25's coordinator must add auth (and ideally bind-scope) before this crosses the public internet.

**Unverified.** The Ubuntu/MinGW CI legs for the libdatachannel FetchContent build were not runnable on this macOS host — the reviewer/controller must confirm them green.

## 34. Cloud coordinator client (JEF-27)

**Files:** `src/gfcCoordinatorSignaling.{h,cpp}` (JEF-25 signaling client + envelope codec), `src/gfcWebRtcTransport.{h,cpp}` (coordinator mode host/joiner), `src/gfcTransportFactory.{h,cpp}` (`TransportConfig` selection), `src/gfcNetworkStructures.h` (params fields), `src/gfcnetworkserver.*`/`gfcnetworkclient.cpp` (plumbing), `src/qt/RemotePanel_qt.{h,cpp}` (Cloud UI), `src/qt/SequenceLoadBridge_qt.{h,cpp}` (off-thread connect + getters), `src/gfcTestCoordinator.{h,cpp}` + `src/main_qt.cpp` (`--coord-test*`). Builds on JEF-24 (§33): coordinator mode reuses ALL the PeerConnection/DataChannel/event-queue/PeerId machinery — only the signaling backend + config plumbing are new.

**Coordinator protocol (the CONTRACT).** The client speaks the JEF-25 rendezvous protocol as JSON over one `rtc::WebSocket` (ws://host:port or wss://host). Canonical source: `~/projects/jefecheck-coordinator` (`docs/coordinator-protocol.md` + `src/protocol.ts`) — the C++ must match it verbatim; do NOT invent fields. Client→coord messages are tagged by `action`, coord→client by `type`:
- **Client→coord:** `{"action":"create-session"}` (host) · `{"action":"join-session","code":<str>}` (joiner) · `{"action":"signal","to":<connId>,"payload":<obj>}` · `{"action":"leave"}`.
- **Coord→client:** `{"type":"session-created","code","token","iceServers?"}` (host) · `{"type":"roster","peers":[connId…],"iceServers?"}` (joiner; `peers` EXCLUDES self) · `{"type":"peer-joined","peerId"}` · `{"type":"peer-left","peerId"}` · `{"type":"signal","from":<connId>,"payload":<obj>}` · `{"type":"error","code","message"}`.
- The signal `payload` is OPAQUE to the coordinator and nests the JEF-24 `SignalMessage` (§33) as a JSON object (`encodeSignalEnvelope` reuses `encodeSignal`; inbound re-parsed via `parseSignal`). Every peer id (`peerId`/`signal.to`/`signal.from`/roster entries) is a connection-id **string** (`connId`) — hence `std::string` everywhere. The envelope codec (`encodeCreateSession`/`encodeJoinSession`/`encodeSignalEnvelope`/`encodeLeave` + `parseServerMsg`) is pure/unit-testable; `parseServerMsg` is defensive (never throws) and captures `iceServers` as an opaque raw-JSON array substring. Round-trip gate: `--coord-signal-test` (54 checks + a bounded loopback against a scripted `rtc::WebSocketServer`).

- **Optional extras (all omitted from the wire when empty or default, so an anonymous client's bytes are identical to the base protocol):** `create-session` may add `authToken` (access JWT) and the host's `SessionPolicy` — `requireKnock:false` (default true), `password` (default none), `idleTimeoutMinutes` (default 0 = never), `maxParticipants` (default 0 = unlimited). `join-session` may add `displayName` and `authToken`. Host admission: `{"action":"admit"|"deny","joinerId":<connId>}` (coordinator rejects it from anyone but the host). Coordinator→client lobby messages: `join-request` (to the host; carries `joinerId`, `displayName`, and `email` only when `verified`; `parseJoinRequest` returns false for any other type) and `join-pending` (to the joiner, parked in the lobby; the only signal separating "waiting for a human" from "coordinator slow").

**Test-double coordinator guarantees (`gfcTestCoordinator.*`).** Peer ids are connection-id strings `"c1"`, `"c2"`, … (`"c" + nextId`). **Ordering:** on `join-session` it sends `peer-joined` to the host BEFORE the joiner's `roster` (`peers:[host]`), and so always before the joiner's first relayed `signal`; the client drops signals from an unknown connId, so the host must see `peer-joined` first (libdatachannel delivers per-socket messages in order). It returns a dummy public STUN `iceServers` entry on both `session-created` and `roster` to exercise the `iceServers` plumbing (harmless on localhost). **Send-worker rule:** libdatachannel gives each client socket its own receive thread, and `ws->send()` on socket A from socket B's receive callback is NOT reliably delivered (only the first such message arrives; cross-socket relays are dropped). So every outbound message is queued to ONE dedicated worker thread (`sendTo` → `sendLoop`), and `stop()` stops the worker before tearing down sockets. `rtc::Preload()/Cleanup()` are called internally (refcounted, nests with the host transport's).

**Three transport modes + selection.** `jefe::net::makeTransport` picks between (1) **RakNet** (default, zero-regression), (2) **JEF-24 LAN WebRTC stub** (`SignalingServer`/`Client` on the host port, `JEFECHECK_TRANSPORT=webrtc`), (3) **cloud coordinator** (this ticket). Selection widened to `makeTransport(TransportConfig{kind, coordinatorUrl, coordinatorMode, sessionCode, password})` (old `makeTransport(kind)` still works). A non-empty `coordinatorUrl` implies `coordinatorMode` and forces `TransportKind::WebRtc`; env `JEFECHECK_COORDINATOR_URL` / `JEFECHECK_SESSION_CODE` seed the config when unset. `gfcServerParams`/`gfcConnectionParams` gained `coordinatorMode`/`coordinatorUrl`/`sessionCode` (additive — RakNet + LAN WebRTC construction unchanged); `startServer`/`startConnection` thread them through to `WebRtcTransport::configureCoordinator(url, sessionCode, password)` **before** `startHost`/`connect`. In coordinator mode `startHost` create-session's (host = answerer; each `peer-joined` → a new answerer PeerConnection), `connect` join-session's by code (joiner = offerer; on roster/peer-joined builds the offerer PeerConnection). Coordinator `connId`s map to transport `PeerId`s via `coordToPeer`.

**iceServers (JEF-26 TURN) consumption.** The coordinator's optional `iceServers` (STUN/TURN with `urls`/`username?`/`credential?`) arrive as an opaque raw-JSON substring on `session-created`/`roster`, are stashed in `coordIceServersJson`, and fed into `rtc::Configuration` at BOTH PeerConnection build sites via `makeConfig()` (`parseIceServers`). Empty list ⇒ the JEF-24 LAN host-candidates-only behavior, unchanged. `--coord-test` returns a dummy STUN list to prove the plumbing without exercising a real relay.

**Session-code UX (Qt).** `RemoteDialog_Qt` (`RemotePanel_qt`) gets a third **Cloud** segment (Host / Cloud / Join): a shared coordinator-URL field (defaults to `JEFECHECK_COORDINATOR_URL`), "Create session" (on success shows the assigned **code** in a copy-able banner) and "Join by code". The two bridge entry points `jefe::qt::connectAsCloudHost(RemoteCloudHostParams)` / `connectAsCloudClient(RemoteCloudJoinParams)` funnel into `gfcNetworkManager::startServer`/`startConnection` with coordinator params; `jefe::qt::remoteSessionCode()` surfaces the code. **The cloud connect runs OFF the UI thread** (it blocks ~5s waiting for the coordinator) and sets `gCloudConnectInFlight` — a global atomic that **gates ALL GUI-thread manager reads** (`remoteSessionCode`/`remoteErrors`/participant/status getters AND `drawNetworkOverlay`) so the worker thread owns `networkManager` exclusively during bring-up; every gated getter returns empty/false while it is set. Object names follow the dotted-leaf locator scheme.

**Reconnect / backoff + the rendezvous-only-post-connect principle (design spec §5).** The coordinator is a rendezvous needed for **JOIN and RECONNECT only**. Once peers hold a P2P DataChannel, a coordinator drop must NOT kill the established session — the P2P PeerConnections live in `WebRtcTransport` and continue independently. `CoordinatorSignaling` owns ONLY the coordinator WebSocket: on an UNEXPECTED `onClosed` (no deliberate `close()`/`leave()`) it runs a bounded exponential-backoff reconnect loop on its own thread (1s/2s/4s… capped 30s, `kMaxReconnectAttempts=6`, then `onError("reconnect-failed",…)`), re-dialing the same URL. Thread-safety: an `intentionalClose` atomic (set by `close()`/`leave()` BEFORE the mtx-guarded thread move, re-checked in `scheduleReconnect()` under the same lock) means a deliberate close cancels/skips reconnect and no loop is ever orphaned; a `condition_variable` wakes a sleeping loop immediately on close; `reconnectStatus()` exposes the state as one of `"idle"`, `"connecting"`, `"connected"`, `"reconnecting"`, `"failed"`, `"closed"` (a successful open sets `"connected"` and resets the attempt counter; `"failed"` once `kMaxReconnectAttempts` is spent). **The transport deliberately does NOT wire `coord->onClosed`** — audit: coordinator-drop never reaches the PeerConnection teardown (`teardownServer`/`teardownClient`/`dc->onClosed` are the only teardown paths), so P2P survives. **Phase-1 limitation:** on reconnect success the signaling channel is restored but session MEMBERSHIP is **not** resumed (the protocol has no resume/re-announce), so reconnect deliberately does NOT re-fire `onOpen` (which would create a NEW session with a fresh code / re-join) — it restores the socket for future signal relay and logs. *Verification:* `--coord-test` establishes the P2P session and asserts `mirrored_play==1`; killing the test coordinator afterward leaves the mirrored session intact (the reconnect loop merely retries the WS in the background, bounded, never touching the PCs).

**`--coord-test` two-process E2E + the co-located-coordinator libdatachannel bug.** The test-double coordinator (`jefe::net::TestCoordinator`, a `rtc::WebSocketServer` implementing the JEF-25 contract, field-matched to the coordinator repo) MUST run in its **own process** (`--coord-test-server`, which prints `COORD-URL=ws://127.0.0.1:<port>/`): libdatachannel misroutes/drops inbound messages when a `WebSocketServer` and multiple client `rtc::WebSocket`s (the host's coordinator socket + its loopback client's) share one process. The `--coord-test` orchestrator spawns that server process, brings the host up in coordinator mode (create-session → code), spawns `--coord-test-peer <coordUrl> <code>` (joins by code), and asserts `participants>=1 && mirrored_play==1` (exit 0/2). Reuses the JEF-24 `--remote-test-webrtc` re-exec (`JEFECHECK_TRANSPORT=webrtc` before static init) + split-phase loopback pattern, swapping ip/port for coordinatorUrl + code. **Escape hatch:** set `JEFECHECK_COORDINATOR_URL` (+ `JEFECHECK_SESSION_CODE`) to run the real client against the actual Node coordinator instead of the test double.

**Still-open items.** (1) **Real cloud deploy is the operator's step (JEF-25/26)** — verified locally only; no live wss:// endpoint is provisioned here. (2) **Password is NOT enforced** — the phase-1 coordinator gates by code/token, not a password field; `configureCoordinator` carries `password` but the protocol has no slot for it, so **the session code IS the gate** (residual: anyone with the code joins; document, don't fake enforcement). (3) The **co-located-coordinator libdatachannel bug** (above) is worked around by process isolation, not fixed — it mirrors real deployment (remote coordinator) so it isn't a blocker. (4) The JEF-24 internet-exposure hardening TODOs (§33: wire-index validation, replay/spoof guard, unauthenticated signaling — path traversal was closed in JEF-28, §35) STILL BLOCK public-internet exposure and must be closed before any session crosses it.

**Desktop sign-in (`src/auth/`, `RemotePanel_qt.cpp`).** Google sign-in for hosting; the access JWT goes out as `authToken` on `create-session`/`join-session`.
- **PKCE flow (`gfcOAuthPkce.*`, pure string/crypto, `--pkce-test`; RFC 8252):** (1) `generatePkce()` makes a random verifier and its S256 challenge, (2) `generateState()` makes an anti-injection nonce, (3) `buildAuthUrl()` is opened in the SYSTEM browser (Google blocks embedded webviews, and an embedded one could read the password), (4) the browser redirects to `http://127.0.0.1:<port>/?code=…&state=…`, (5) `parseRedirect()` accepts only an exact `state` match plus a present code (never throws), (6) the code is exchanged with the verifier. The code travels over plain loopback HTTP and lands in browser history, so a stolen code must be useless without the verifier, which never leaves the process and never appears in a URL. Randomness is `QRandomGenerator::system()` (OS CSPRNG), never `global()`. The RFC 7636 Appendix B vector is pinned in the self-test.
- **Loopback listener (`gfcLoopbackServer.*`, `--loopback-test`):** bound to `QHostAddress::LocalHost` (never Any), port 0 (OS-assigned, nothing to squat), reads at most `kMaxRequestBytes` = 8192, serves exactly one request, then closes, with a hard timeout (`start(expectedState, timeoutMs)`, default 120 000 ms = 2 min, which sign-in uses). It always serves a page, the same one whether or not `state` matched. Anything local can connect, so PKCE plus the `state` check is the protection, not the listener's privacy.
- **Exchange (`gfcAuthSession.*`, `--auth-test` against a local HTTP stub):** requests POST to `<httpBase>/auth/exchange` with `google_id_token` and `<httpBase>/auth/refresh` with `refresh_token` (request bodies are snake_case). **Responses are camelCase:** `{ accessToken, refreshToken, user }`. Reading snake_case makes a successful sign-in look like a rejected one, so the stub in `--auth-test` must use the coordinator's real field names. A rejected or reused refresh token is cleared and reported once, with no retry (the coordinator rotates refresh tokens and treats reuse as a compromise signal), and the caller decides whether to open a browser.
- **Token storage (`gfcTokenStore*`):** only the refresh token is persisted (access token stays in memory), keyed by coordinator URL (the file name is the SHA-256 of the account string, so no path traversal). Backends: macOS Keychain, Windows Credential Manager, Linux a 0600 file under `$XDG_CONFIG_HOME` (no libsecret, so headless/CI works; the weaker backend).
- **Google client secret sourcing (`googleClientSecret()` in `RemotePanel_qt.cpp`):** Google requires a `client_secret` even for a Desktop client ("client_secret is missing" otherwise); it is not confidential and PKCE is the real protection, but it stays out of the public repo. Order: build define `-DJEFECHECK_GOOGLE_CLIENT_SECRET`, then env `JEFECHECK_GOOGLE_CLIENT_SECRET`, then `~/.config/jefecheck/google_client.json` (Google's downloaded credentials file; reads `client_secret` under `installed`, else `web`). A Finder/Dock launch gets the login environment, not a terminal's, so an `export` does not reach the app; the file is the source that survives. Empty means sign-in unavailable.
- **`httpBase` (`RemoteDialog_Qt::authSession()`):** the HTTP API base is NOT derived from the WebSocket URL on AWS: an API Gateway WebSocket API and an HTTP API are separate resources, and the WebSocket endpoint answers POSTs with 426. Order: env `JEFECHECK_HTTP_API_BASE`, then `QSettings` `Remote/httpApiBase`, then (only for a non-`execute-api` URL, i.e. self-hosted, where one process serves both) the WebSocket URL with `ws(s)://` swapped to `http(s)://`. A raw `execute-api` WebSocket URL with no companion setting leaves `httpBase` empty so `AuthSession` fails fast instead of posting credentials to the wrong endpoint.

## 35. P2P asset transfer (JEF-28)

**Files:** `src/gfcStructures.{h,cpp}` (`jefe::contentHash*`), `src/gfcfx.cpp`, `src/trilerp.cpp` (FX/LUT hashing call sites), `src/gfcNetworkStructures.cpp` (`unserializeFX`/`unserializeLUT` basename sanitization), `src/main_qt.cpp` (`sett.receivedPath` assignment, `--asset-test`/`--asset-test-webrtc` harnesses), `src/gfcTransport.h` (`Channel` enum), `src/gfcRakNetTransport.{h,cpp}`, `src/gfcWebRtcTransport.{h,cpp}` (assets channel + chunking), `src/gfcnetworkclient.cpp`/`gfcnetworkserver.cpp` (Assets-channel send sites), `src/qt/offscreen_gl_qt.cpp` (headless GL bring-up for `--asset-test`).

**Scope correction up front.** This ticket HARDENS the existing sync state machine (§31/§32), it did not rebuild it. The late-join host→joiner LUT/FX push (`startFXSinc`/`startLUTSinc`/MISSINGFXS/MISSINGLUTS/REQUESTEDFXS/REQUESTEDLUTS, §31) already existed and was already correct — `--asset-test` is the first thing to actually VERIFY it end-to-end with a real fixture LUT+FX and a real late-joining peer (RakNet transport, headless offscreen GL so the joiner's loaders can create real GL objects — see `offscreen_gl_qt.cpp`). Everything below is either a genuine bug fix underneath that machinery or new QoS/transport plumbing carrying the same messages.

**Portable content digest (`jefe::contentHash*`, `gfcStructures.h`).** `GetMD5Hash` (still used elsewhere) is `std::hash` over a *string* — implementation-defined per build/platform, and for LUTs it hashed *parsed sample values*, not file bytes; for FX it hashed metadata only (name/params), never the GLSL source. Both are wrong for cross-peer dedup: two peers on different compilers/platforms could compute different digests for byte-identical files, and two FX with identical metadata but different shader code collided. Fix: `jefe::contentHash(data,len)` is a fixed FNV-1a 64-bit over raw bytes (not cryptographic — dedup only), rendered as 16 hex chars; `contentHashFile(path)` streams a file through it in 64KB chunks (never materializes the whole file); `contentHashFiles(paths)` feeds several files' bytes through one running hash in order. LUT loading (`trilerp.cpp`, all three `CubeLUT::load` cube/1D-cases) now hashes the raw `.cube`/`.1dlut` bytes via `contentHashFile`. FX loading (`gfcfx.cpp`) now hashes `{ .jfx, .vert, .frag }` bytes concatenated via `contentHashFiles` — this is the fix that closes the metadata-only collision, since the digest now covers the actual shader source. Both call sites fall back to the old `GetMD5Hash` only if the content hash comes back empty (file unreadable at hash time) — a defensive fallback, not the normal path.

**`sett.receivedPath` (`main_qt.cpp`).** Was declared in `gfcSettings` but never assigned in the Qt build, so `unserializeFX`/`unserializeLUT` wrote received assets into the process's CWD. Now set once at startup to `getApplicationDataPath()+"received/"` (created via `std::filesystem::create_directories`), after `setMacExecutablePath` primes `getApplicationDataPath()` on macOS and before any `--remote-test`/`--coord-test`/`--asset-test` dispatch.

**Path-traversal fix (`gfcNetworkStructures.cpp`) — resolves the §32/§33 open TODO.** `unserializeFX`/`unserializeLUT` write files whose *names* are peer-supplied over the wire. Previously the raw name (with any `../../` or absolute path a hostile peer chose to send) was concatenated onto `receivedPath` and opened for write — a peer could escape the intended directory. Fix: every filename is reduced to `std::filesystem::path(name).filename().string()` before use — `filename()` strips all directory components and `..` segments (`"../../evil"` → `"evil"`, `"/etc/passwd"` → `"passwd"`). If sanitizing any required filename yields an empty string, the function logs and returns `false` (no write, no partial FX). §33's "carried-over JEF-24 hardening TODOs" and §34's "still-open items" list have been updated to mark path traversal RESOLVED — wire-index validation, the replay/spoof guard, and unauthenticated signaling remain open and still block public-internet exposure.

**Dedicated "assets" QoS lane.** `ITransport::send` gained a defaulted `Channel channel = Channel::State` parameter (`gfcTransport.h`) — every pre-existing call site is source-compatible and unchanged behavior. `Channel::Assets` exists so a large LUT/FX transfer can't head-of-line-block live state/chat/pointer/play/CC traffic sharing the same reliable-ordered stream. Only the four bulk-body send sites use it: server-side `MISSINGFXS`/`MISSINGLUTS` responses (`gfcnetworkserver.cpp`) and client-side `REQUESTEDFXS`/`REQUESTEDLUTS` responses (`gfcnetworkclient.cpp`) — i.e. the messages that actually carry serialized FX/LUT bodies. All handshake/sync-signaling messages (the `howMany`/hash-list requests, `FXSINCCOMPLETE`, etc.) stay on `Channel::State` — no reordering risk between "here's what I'm missing" and "here it is."
- **RakNet:** `Channel::Assets` maps to RakNet ordering channel 1 (`gfcRakNetTransport.cpp`); `Channel::State` stays channel 0. Receive-side channel tagging is best-effort — RakNet doesn't cheaply return which ordering channel a packet arrived on, so `TransportEvent.channel` is left `State` for all RakNet events. Harmless: dispatch is by `GFCNETID` regardless of channel.
- **WebRTC:** the offerer opens a SECOND `rtc::DataChannel` per peer, `"assets"` (reliable/ordered, alongside the existing `"jefe"` = State channel). The answerer's `onDataChannel` branches on `dc->label()`. `PeerConnected`/`ConnectAccepted` still fire only on the State channel opening; the assets channel opens silently in the background. `send(..., Channel::Assets)` routes to the peer's `assetsDc`.

**Chunking + backpressure (WebRTC assets channel only, `gfcWebRtcTransport.cpp`).** SCTP data channels have a per-message limit (only 64KB guaranteed unless the peer advertises a larger `max-message-size`), and the sync layer hands the transport whole serialized LUT/FX bodies in one `send()` call — those can be multi-MB. So `Channel::Assets` sends are split at the transport level into ordered chunks; the sync layer stays oblivious, and the receive side reassembles into one `Data(Channel::Assets)` event. This framing is assets-channel-only transport framing — it is NOT the app's `jefe::wire` frame format (§32) and never carries the RakNet envelope byte; the reassembled payload IS the `jefe::wire` frame verbatim.
- **Chunk header** (24 bytes, little-endian, prepended to every assets-channel wire frame — single-chunk messages use `chunkCount==1` so the receive path is uniform): byte 0 `'A'`, byte 1 `'C'`, byte 2 version (1), byte 3 flags (reserved 0), bytes 4–7 `messageId` (u32, per-peer monotonic from 1), 8–11 `chunkIndex` (u32, 0-based), 12–15 `chunkCount` (u32, 1 = unchunked), 16–19 `offset` (u32, this chunk's byte offset in the reassembled payload), 20–23 `totalLen` (u32, full payload length), then the payload slice from byte 24. The `"jefe"` State channel carries small messages and is never chunked. libdatachannel's local default message limit is 256KB, but only 64KB is guaranteed unless the peer advertises a larger `max-message-size` in its SDP, and an over-limit `send()` fails. `offset` makes reassembly independent of the sender's chunk size, so a sender can clamp chunk size to the peer's negotiated `max-message-size` without a wire renegotiation.
- **Thresholds:** 60KB payload per chunk (frame stays under the 64KB guaranteed limit), 1MB high-water mark (TX pauses `dc->send()` once `bufferedAmount()` reaches it), resumes via `onBufferedAmountLow` once SCTP drains below a 256KB low threshold, 128MB reassembly cap on the RX side (anti-abuse — a `totalLen` above this is rejected outright to bound memory).
- **TX queue** is per-peer (`assetTxQueue`, `assetTxMsgId`), drained by `drainAssetQueue` with `assetTxDraining` serializing the app thread (`send()`) against the rtc callback thread (`onBufferedAmountLow`) so ordered chunks stay strictly in order; `dc->send()` itself runs outside the peer-map mutex (shared_ptr copied out first — same pattern as the rest of the WebRTC transport, §33).
- **RX reassembly** is keyed by `(peer, messageId)` — since SCTP is reliable+ordered, at most one message is in flight per peer at a time; `assetRxLastComplete` rejects stale/duplicate chunks. Guards: header too short, bad magic/version, `count==0`, `idx>=count`, an absurd `chunkCount` relative to `totalLen`, or a chunk slice (`offset+payLen`) that would run past `totalLen` are all rejected without touching the reassembly buffer — malformed/hostile input can't crash the receiver or corrupt another message's buffer.

**Harnesses.** `--asset-test` (RakNet, Task 2): orchestrator loads a fixture LUT+FX, hosts, spawns `--asset-test-peer` which joins late and must receive+hot-load both via the existing late-join push; asserts `lut=1 fx=1`. `--asset-test-webrtc` (Task 4): the WebRTC variant, drives a multi-MB `.cube` LUT specifically to exercise chunking (41 chunks at the 2.46MB fixture used in review) and asserts both delivery AND a post-transfer content-hash match (`hashmatch=1`) between host and joiner — proving reassembly reproduces the exact bytes, not just "some data arrived."

**Still-open / future.** Media-file transfer (the actual video/image sequences, as opposed to LUT/FX sidecar assets) is out of scope — future work. Resume-after-drop is not implemented — a dropped assets-channel transfer restarts from scratch on reconnect, there is no partial-resume protocol. The reassembly cap is per connected peer (~256MB worst case per in-flight message — the 128MB `totalLen` buffer plus the up-to-128MB per-chunk-received tracking vector), so memory scales with peer count on a busy host — acceptable on a trusted LAN (this ticket's scope) but worth revisiting (and tightening the per-message bound) before internet-facing hardening. The backpressure pause branch (`bufferedAmount >= kAssetHighWater`) is exercised by the 2.46MB fixture but not stress-tested against a slow/lossy link — loopback never gets close to real-world congestion. `getApplicationDataPath()/received/` may land under a read-only app-bundle `Resources` directory in a hardened/signed install (macOS Gatekeeper, etc.) — a packaging follow-up to point it at a proper per-user writable location (e.g. Application Support) before shipping a signed release.

## 36. Session-health stats (JEF-30)

**Files:** `src/gfcTransport.h` (`PeerStats`, `ITransport::peerStats()`), `src/gfcWebRtcTransport.{h,cpp}`, `src/gfcRakNetTransport.{h,cpp}`, `src/gfcnetworkclient.h`/`gfcnetworkserver.h` (per-role forwarding), `src/gfcnetworkmanager.{h,cpp}` (`peerStats()`/`peerNickname()`), `src/qt/SequenceLoadBridge_qt.{h,cpp}` (`RemotePeerStat`, `jefe::qt::remotePeerStats()`), `src/qt/RemotePanel_qt.{h,cpp}` (dialog indicator), `src/main_qt.cpp` (`--stats-test`). Read-only observability layered on top of §33's WebRTC transport and §26's remote dialog — no wire-format or transport-behavior change.

**`PeerStats` seam.** `struct jefe::net::PeerStats { PeerId peer; long rttMs=-1; uint64_t bytesSent=0, bytesReceived=0; enum class Path{Unknown,Direct,Relay} path; bool connected=false; }` and a defaulted `virtual std::vector<PeerStats> ITransport::peerStats() { return {}; }` — only WebRTC/RakNet override it.

**libdatachannel read (`WebRtcTransport::peerStats()`).** Same two-phase lock discipline as `send()`/`drainAssetQueue` (§33/§35): under `Impl::mtx`, copy each peer's `{PeerId, pc shared_ptr, open}` into a local snapshot, release the lock, THEN query libdatachannel — `pc->rtt()` (`nullopt`→`-1`), `pc->bytesSent()/bytesReceived()`, `pc->getSelectedCandidatePair(&local,&remote)` → classify by the **remote** candidate's `type()`: `Relayed`→`Path::Relay`, `Host`/`ServerReflexive`/`PeerReflexive`→`Path::Direct`, else `Unknown`. `connected` = the STATE ("jefe") channel's `open` flag (same liveness source as `connectionCount()`). Every libdatachannel call is `try/catch(...)`-wrapped and degrades to the field's default — best-effort, never throws out of `peerStats()`.

**RakNet degradation.** No WebRTC-style stats exist, so `RakNetTransport::peerStats()` enumerates connected systems via `GetConnectionList` (null-buffer count query, then a sized fetch clamped to the returned capacity — a peer connecting between the two calls can't overrun the buffer) and emits one basic entry per peer: `connected=true, path=Unknown, rttMs=-1, bytes=0`.

**Forwarding.** `gfcNetworkManager::peerStats()` forwards to the **active** transport — `isServer ? server.peerStats() : client.peerStats()` (empty when not `connected`): a host's stats are the server transport's view of every joined peer (including its own loopback client, §26/§33); a joiner's are the client transport's single peer (the host). `gfcNetworkServer`/`gfcNetworkClient` each expose a thin inline `peerStats()` forwarding to `transport_`; the server also adds `nicknameForPeer(PeerId)` (looks up `nickNameAddressMap` — server role only).

**Bridge getter (`jefe::qt::remotePeerStats()`).** TU-safe per §1 (lives in `SequenceLoadBridge_qt.cpp`, not the Qt/GL dialog TU) and honors `gCloudConnectInFlight` exactly like the sibling getters (`remoteParticipants`/`remoteStatusText`/etc., §34) — returns empty during a cloud connect. Maps each `PeerStats` to a UI-friendly `RemotePeerStat{name, rttMs, kbps, bytes, path, connected}`: `name` resolves the nickname via `peerNickname()` when known, else `"peer <id>"`; `bytes` is the running `bytesSent+bytesReceived` total (kbps math lives in the dialog, not the bridge — `kbps` is left `0.0` here); `path` maps `Direct`→`"direct"`, `Relay`→`"relay"`, else `"n/a"`.

**Dialog indicator (`RemotePanel_qt`).** Driven by the existing `refreshConnectionState()` tick (§26). Row *widgets* rebuild only when the participant count changes (matching the dialog's existing incremental-refresh discipline); the health fields inside each row (dot/rtt/kbps/path) are updated in place every tick via cheap `QLabel::setText`/`setStyleSheet` — no relayout churn. kbps is derived from a per-peer (keyed by display name) byte-delta sample: `dtSec = duration<double>(now-lastTs)`, only recomputed once `dtSec >= 0.15` (avoids noisy ~60Hz-tick division and a too-short interval), a negative delta (counter reset on reconnect) clamps to 0 rather than going negative. Samples (`peerHealthSamples_`) are cleared wholesale on every disconnect transition so a later reconnect starts clean. Colors: dot/path green (`direct`) / amber (`relay (TURN)`) / gray (`n/a`/no-stats); RTT green `<100ms`, amber `>=100ms`, gray if unknown (`rttMs<0`). A participant with no matching `RemotePeerStat` (RakNet, pre-connect, or the joiner-side host-nickname gap below) renders a plain gray row — `"connected"` or blank — never a fabricated number. Object names: `remote.health.{participantRow,dot,name,rtt,kbps,path}` (dotted-leaf scheme, per `tests/ui/jefecheck/locators.py`; reused per row like the existing `chat_*` widgets, not unique per participant — this dialog has no per-row automated locator today).

**`--stats-test` harness.** Reuses the §33 two-process WebRTC harness (`--remote-test-webrtc`'s re-exec + split-phase loopback pattern): host + its own loopback client come up first (`remoteTestServerStart`), then a second peer is spawned (`--remote-test-webrtc-peer` child role) for real cross-process traffic and a second candidate pair, then `remoteTestServerSettleForPlay` lets the peer's play toggle flow. A bounded retry loop (≤4s, `pumpNetwork()` each iteration) polls `remotePeerStats()` until a peer shows `connected && bytes>0 && path∈{direct,relay}` — rtt is deliberately NOT required (localhost rtt is frequently `0`/`nullopt`→`-1`). Prints `STATS-TEST: peers=N rtt=<ms> bytes=<n> path=<direct|relay|unknown>`, exits 0 iff a real-stats peer was observed. Observed deterministic output: `peers=2 rtt=1-2 bytes=677 path=direct`.

**Cloud half (separate repo, not detailed here).** CloudWatch dashboard + alarms for the coordinator (signaling Lambda `Invocations`/`Errors`/`Duration`/`Throttles`, API Gateway WS connect/message counts, DynamoDB consumed-capacity/throttling, coturn EC2 `NetworkIn`/`NetworkOut` as the TURN bandwidth/credit-metering signal, plus an `ActiveSessions` custom-metric namespace documented as a contract the coordinator Lambda would emit) live in `~/projects/jefecheck-coordinator` on `feature/coordinator`, `tofu validate`-clean, deploy deferred (same honest boundary as JEF-25/26, §34) — see that repo, not this file, for detail.

**Known limitations.** (1) **Joiner-side host row has no stats.** `peerNickname()`/name resolution is server-role only (`nicknameForPeer` reads `nickNameAddressMap`, which only the server populates); on the client side `RemotePeerStat::name` falls back to `"peer <id>"`, which never matches `remoteParticipants()`'s resolved name, so the dialog's name-keyed lookup misses and the host's row renders as a plain gray "connected" line with no RTT/kbps/path — a display gap, not a bug, flagged as follow-up work (client-role nickname resolution wasn't scoped to T1/T2). (2) **Per-peer kbps sample isn't pruned on a single-peer leave** in a multi-peer session — `peerHealthSamples_` is keyed by name and only cleared wholesale on full disconnect; a departed peer's stale entry just sits unused (bounded by session peer-count cardinality, not a leak). (3) **localhost rtt is often `0`/`nullopt`→`-1`** — `--stats-test` deliberately does not gate on rtt for this reason; a same-host loopback test is not representative of real network RTT.

## 37. Review summary export and review package (JEF-39)

**Specs:** `docs/superpowers/specs/2026-09-14-review-summary-export-design.md`, `docs/superpowers/specs/2026-09-14-review-package-design.md`.

**Summary export** (File → **Export Review Summary…**, `MainWindow_Qt::exportReviewSummary`). Writes every session media's latest review as media → round → frame → notes, as **PDF** (`ReviewSummaryPdf_qt`), **TXT** or **CSV** (`gfcReviewSummary`, pure data). PDF thumbnails render through the real plate pipeline (`renderSummaryThumbnails`) with **only that round's notes** published to the plate. The export changes live state to do this, so it snapshots and restores **Recent Sessions, the playlist selection, the frame/in/out points and playback** — and in a remote session it sends nothing to peers. Headless: `--export-summary <out>`, `--summary-test <image>`.

**Review package** (File → **Export Review Package…** / **Open Review Package…**; `src/qt/ReviewPackage_qt.{h,cpp}` is QtCore only, app actions arrive as `OpenServices` callbacks; `ReviewPackageDialog_Qt` steps the `Exporter` on `QTimer::singleShot(0)`). A `.jcreview` is an uncompressed **ustar** archive (`gfcTarArchive`), entries in this order: `manifest.json`, `session.jcs`, `notes/NNN.jnotes`, `luts/<file>`, `media/NNN/<frames>`. The manifest (`format` `jefecheck-review-package`, `version` 1) records per media its `originalPath` (normalised pattern), `packagedPath`, `fp1:` **fingerprint** (`gfcMediaFingerprint`: size, channels, frame count and sampled pixels of first/middle/last frame), first-frame size, bare frame names and notes entry; plus `mediaIncluded` and LUT name → entry. Only LUTs outside the install paths are packaged. With media, the session's paths are rewritten to `media/NNN/…` (`gfcSessionPaths`). The exporter forces the `.jcreview` suffix (dialog), refuses an output path equal to a source, and refuses unsafe, over-long (ustar prefix/name split) or oversize entries **before** writing `<out>.partial`; the partial is renamed at the end (pre-delete only on Windows).

**Entry names are untrusted.** `gfcTar::isSafeName` rejects `/`-rooted, `\`, `:` (Windows drive `C:/…` and NTFS streams — `dir / "C:/x"` discards `dir`), root-named and `.`/`..`/empty segments; `ensureExtracted` also checks each destination is inside the cache by path components.

**Relink order** per media (`resolveMedia`): packaged copy (every frame present) → original path → **a cheap file-name match under Preferences → Search Paths** (`findByName`: first sequence whose normalised pattern's file name and frame count match the manifest, case-insensitive, no pixels read; always runs, whether or not "use search paths" is ticked) → **a fingerprint search under the same roots** (`findByFingerprint`), only when `sett.relinkByFingerprint` is on *and* the media carries a fingerprint → interactive Locate (mismatch prompt skipped outright when there's nothing to compare against — the fingerprint step was disabled, or the media never had one). `findByName` and `findByFingerprint` share one `SequenceSearch`, so each root is still walked at most once per open regardless of how many media reach either step. `relinkByFingerprint` defaults **off**: the name match handles moved-but-not-renamed media for free; export mirrors this — `gatherPackageInput` only computes and stores a fingerprint when the preference is on, but an already-stored one is always packaged. `--relink-test` covers both modes.

**One documented exception to "`ReviewPackage_qt.cpp` is QtCore only".** Its self-test writes real image files for the fingerprint fixtures, so the file includes `<OpenImageIO/imageio.h>` directly. That is safe — the §1 rule exists because glad and `QOpenGLWidget` cannot share a translation unit, and OIIO is neither (it already arrives transitively via `gfcMediaFingerprint`). Keep the include confined to the self-test fixtures; nothing in the exporter or opener may depend on it.

**The package cache** is `<AppDataLocation>/packages/<sha1>`, or `<config-dir>/packages` with `--config-dir`; the id hashes the package's absolute path, size, mtime and manifest bytes. It is reused when it has `.complete` **and** every manifest-named file; otherwise it is repaired in place (marker removed first, rewritten only when complete) so a reviewer's own sidecars beside extracted media survive. It is **never evicted**, and notes added to packaged media live there — they are not shared across copies of the package.

**Notes union-merge** (`gfcNoteMerge::mergeInto`): by id, nothing local is removed or changed. Revisions the local sidecar lacks are appended; notes a shared revision lacks are appended, even into a locked revision; an existing id is kept as is; the local fingerprint is set only if empty. Nothing is written (and no reload happens) when the merge adds nothing. A corrupt **primary** sidecar is reported, never bypassed via the fallback location. LUTs and notes are only touched after the rewritten session is written and verified. A packaged LUT whose name is already loaded counts as loaded only when the loaded source has identical bytes (`loadLUTFileReportingConflict`); otherwise it is listed as not loaded. Export and open leave Recent Sessions unchanged (`RecentSessionsGuard`).

**BOM handling lives in `src/gfcUtf8.h`** (`skipUtf8Bom`). `XMLNode::writeToFile` writes a UTF-8 BOM and `parseFile` skips it, but xmlParser's `parseString` does not — any saved `.jcs`/`.jnotes` read into a string goes through it (`gfcSessionPaths` `parseRoot`, `gfcNoteStore::fromXmlString`).

**Flags:** `--export-package <out> [--no-media]`, `--open-package <file>` (keeps running), `--package-test <image>`, `--relink-test <image>`, `--package-dialog-test <image>`. `--notes-test` runs the pure suites: NOTE-MODEL, NOTE-STORE, NOTE-OVERLAY, NOTE-STAMP, NOTE-SUMMARY, NOTE-SUMMARY-PDF, NOTE-SHA1, NOTE-TAR, NOTE-FINGERPRINT, NOTE-SESSIONPATHS, NOTE-MERGE, NOTE-PACKAGE, NOTE-PACKAGE-OPEN. Give every GL test a fresh `--config-dir` (it also isolates the package cache).

## 38. Movie loading and audio

*(Spec: `docs/superpowers/specs/2026-10-31-video-file-loading-design.md`.)* `.mov`/`.mp4`/`.mxf` (ProRes 422/HQ/4444/XQ, H.264, H.265, DNxHR) load as one track entry that behaves like a sequence (range, trims, scale, hold, offsets, filmstrip, notes keyed by timeline frame 1…n). Decoded in memory only; no extraction, no temp files.

**Reader (`src/gfcMovieReader.{h,cpp}`).** The only TU that includes libav* (pimpl `Impl`), so the header is include-safe in glad TUs (§1). `probe()` returns stream facts without keeping the file open (cached by path+size+mtime, 16 entries, failures not cached); `readFrame(i)` decodes forward for sequential reads and seeks to the preceding keyframe otherwise; frames are zero-copy planes owned by a `shared_ptr` over the decoder frame. `gfcImageLoaderMovie` adapts a frame to the loader interface; `gfcFrame::loadFrame` picks `GFCLOADER_MOVIE` by extension (`gfcIsMovieFile`) before any image-loader choice.

**Three readers per movie track: picture, forced loads, sound.** The loader's reader (`movieReader_`) and the forced-load reader (`forcedReader_`: renders, Export Review Summary thumbnails, evicted frames; lazily opened, same mutex, dropped whenever `movieReader_` changes) both run with sound off. Sound is decoded independently of picture (rolling-cache spec ruling 8): `initializeSequence` opens an **audio-only** reader (`gfcMovieReader::setAudioOnly`: no video decoder, every other stream discarded at the demuxer; `readAudioUntil`, `seekAudio`), which also decides whether the track gets a clip (undecodable sound = no clip). `startLoading` starts a low-priority audio thread (`audioThreadMain`) that fills the clip's trim range in 1 s blocks: forward from the start, or from a jump target (`trackManager.retargetAudio`, called from `setCurrentFrame` and the timeline/typed-frame jumps, never from the tick or `setRenderFrame`) when that is not covered and lies behind or more than 2 s ahead of the read position; then a backfill pass from the start for holes; holes the source cannot fill are stepped over. `stopLoading` (so `clearSequence`, re-init and the destructor) cancels and joins it with no lock held; a block is decoded outside `audioMutex_`, which is taken only to write it. AUDIO-HOLES pins this; AUDIO-FORCED-LOAD pins that forced loads leave the loader's reader alone. Stamp Notes opens a reader of its own. After a timestamp gap the reader reports the frame's real index (asking for a missing frame yields the next one), so later sequential reads are not shifted.

**Numbering bypass.** `gfcSequence` never parses digits in a movie's name: `shot_v003.mov` is not frame 3 and `a_001.mov`/`a_002.mov` are never joined. A movie is exactly one `sequencesIn` entry whose frame count comes from `probe()`. Relinking goes through `findFileInSearchPaths` like sequences.

**Colour: GPU conversion at upload.** Planes upload as-is and a YUV→RGB pass runs **once at upload** into the resident RGBA (or `RGBA16F` when the track depth is 16-bit) texture. Everything downstream — super-shader, FX inputs, thumbnails, render read-back — therefore sees ordinary RGB and is untouched. Matrix (709/601/2020) and range (video/full) are taken in precedence **frame tags → `codecpar` → untagged = Rec.709 video range**; code values are shown straight (no transfer-function handling); chroma siting is honoured so chroma does not shift half a pixel; odd sizes use `ceil(w/2)` chroma planes. **The Preferences decode filter does not apply to movies:** scaling happens in the same GPU pass at upload, single-pass bilinear, which aliases below ~50% scale (the OIIO resize filters are not involved). Two CPU paths exist. `gfcYuvConvertToRGBA8` / `gfcYuvConvertToRGBAF` (`gfcYuvConverter.cpp`) are the CPU twin of the GPU pass (same matrix/range/siting maths, nearest luma, bilinear chroma): filmstrip thumbnails, the upload fallback, and Stamp Notes on movies (`jefe::qt::decodeMovieFrameRGB`, float, so the stamped EXR carries what a 16-bit track shows; MOVIE-STAMP checks it against the RGBA16F texture). `gfcMovieReader::convertToBGRA` (swscale, bicubic, default chroma siting — **not** the GPU maths) is the colour path for layouts the GPU pass does not take (semi-planar, packed, big-endian) and for 4-bit/S3TC tracks, and a decode cross-check in tests.

**Rational rate.** The player holds the exact rate beside the float (`gfcPlaybackManager::setTargetRate(num, den)` / `getTargetRate`; `rationalFromFPS` snaps NTSC rates to n*1000/1001). Loading a movie sets it (most recent wins); a session restore keeps the saved rate (`setKeepRateOnLoad`). Other tracks still play one source frame per timeline frame. VFR files are treated as constant at the stream's average rate with a status note. Source timecode display does not reuse `updateTimeCode`'s `(int)targetFPS` rounding; drop-frame shows as drop-frame.

**Audio engine (`src/gfcAudioEngine.*`, `gfcAudioClip.*`).** Each movie's audio is decoded/resampled by libswresample to 48 kHz stereo float into a `gfcAudioClip`; frame *i* starts at `floor(i*48000*rateDen/rateNum)` (exact in int64). Only one audio stream per file is read (`av_find_best_stream`), so camera MXF that stores each channel as its own mono stream (ARRI: 2–4) plays its first channel only. All unmuted tracks sum-and-clamp through one sink; mute is per track and saved in the session. Rules:
- The audio **clock leads only at native rate, forward**, in ONCE/LOOP and BOUNCE forward passes: the picture follows `leaderFrame()` and drops frames rather than let sound stutter.
- **Off-rate** playback and **step/scrub** play each displayed frame's own slice at normal pitch (cut when faster, silence-padded when slower, never time-stretched) with 3 ms fades; a late slice during a fast scrub is dropped, not queued.
- **Reverse is silent. Hold modes never repeat audio.** Offsets, trims and loop apply to sound as to picture. Renders seek silently.
- The waveform strip under each lane comes from a background-computed peak summary and dims when muted. Its version (what makes the timeline copy the whole peaks vector) moves on the first block after a reset, at most once per second of audio after that, and once when a fill pass ends (`gfcAudioPeaks::publish`). Blocks land at their absolute bins (`accumulateAt`).
- **The clip is hole-tolerant**: chunk slots (null = never written) plus an exact map of written ranges; `writeAt` anywhere, `covers`, `firstHoleFrom`; holes read as silence. `gfcAppendAudioAt` writes a block only into holes (a re-decode after a seek never replaces good sound), never before the seek point (the reader pre-rolls 4096 samples so the decoder warm-up is dropped) nor past the range's last sample, so a bad timestamp cannot fill memory.
- Failure to open a decoder or a device never blocks: playback keeps FPS pacing and steps stay silent.

**Audio output (`src/qt/AudioOutput_qt.cpp`, the only Qt Multimedia TU).** `QAudioSink` in pull mode (`start(QIODevice*)`, the Qt 6.4 API, not the 6.11 callback API) on the default device, fed by `audioEngine.renderFor(this, …)`.
- **Format fallback (decision):** 48000 Hz / 2 ch / `Float`; else 48000 / 2 / `Int16` (converted in `readData`); else the device's `preferredFormat()` — its rate through a linear resampler from the engine's 48 kHz, its channel count through a stereo map (mono = (L+R)/2, extra channels silent), its sample type converted.
- **Buffer:** 40 ms (`setBufferSize(rate*0.04*bytesPerFrame)`, 15360 bytes for 48 kHz stereo float). Measured on an M3 MacBook Air (built-in speakers): step-slice latency to "device processed" 38–44 ms, so Qt Multimedia stays; the escape hatch, if a platform exceeds 60 ms, is a miniaudio-backed `gfcAudioOutput` behind the same `AudioOutput_qt.h`.
- **Threading:** the sink, the pull `QIODevice` and a 2 ms clock-poll timer live on a dedicated `jefe-audio` `QThread`, so GUI stalls do not starve the device and opening never blocks the GUI (`open()` returns at once; `isOpen()` turns true when the sink has started). `playedSamples()` (from `processedUSecs()`) and `isOpen()` read atomics only, because the engine calls `playedSamples()` under its mutex.
- **Device changes:** `QMediaDevices::audioOutputsChanged` (on the GUI thread, handled on the audio thread) follows the default device; samples the old sink held count as played so the engine's clock stays aligned. With no device the output stays closed, `canLead()` is false and playback keeps FPS pacing (§13).
- **Lifetime:** `initializeRenderingChain()` creates and installs it; `beginBridgeShutdown()` (aboutToQuit) and an `atexit` hook (headless paths that `exit()`) stop the thread before globals tear down. `gfcSequence`'s destructor skips `audioEngine` once `gfcAudioEngineAlive()` is false.

**Playback integration (`gfcplaybackmanager.cpp`).** Forward play asks the engine to lead (`audioTryLead`); while it leads, `update()` shows `leaderFrame()` and keeps the engine's loop limits current (they move while tracks load). It falls back to FPS pacing when the engine can no longer lead (rate changed, all native tracks muted, device lost) and re-acquires on the next forward frame. In pacing mode every forward frame plays its slice; pause/reverse stop sound; a paused seek/step/scrub plays one slice; a seek while leading restarts the walk at the new frame. Renders (`gfcPlateManager::renderPlate`) move the playhead with `setRenderFrame(i)` (no sound, no cache retarget, no network message) and restore it afterwards (§40). Self-tests: AUDIO-PLAYBACK (fake device), AUDIO-DEVICE (real default device, quiet tone; skipped without one).

**Hardware decoding** (Preferences → General → *Hardware decoding*: Auto / Off, `sett.hardwareDecoding`, QSettings `Engine/hardwareDecoding`, default Auto; applied to `gfcMovieReader::setHardwareDecodingAllowed` on load and on Done, so it reaches movies opened afterwards). `open()` and `probe()` always decode frame 0 in software for the stream facts. The first `readFrame()` then swaps in the platform's hardware decoder (`kHardwareTypes`: VideoToolbox; D3D11VA then DXVA2; VAAPI then CUDA) when `avcodec_get_hw_config` lists one for the codec and the file has no alpha (VideoToolbox decodes ProRes 4444 to P416, dropping it). Devices are made once per process; one that fails is not retried. Hardware frames are **mapped** (`av_hwframe_map`, read-only: on VideoToolbox the decoder's own CVPixelBuffer, no copy), else copied (`av_hwframe_transfer_data`). They arrive as two planes with Cb/Cr interleaved (NV12, P010, P210, P416): `gfcMovieFrame::chromaInterleaved`, `bitDepth` counting the MSB padding (P010 is 16), uploaded as an RG (or luminance-alpha) texture and read as `.rg` by the conversion shader; the CPU twin reads the pairs. Any failure (no hardware frame, a decode error, a frame of another size) reopens the threaded software decoder for the rest of that open file, seeks and decodes the frame again. `info().hardwareDecoder` names the decoder after the first read; the loader's metadata carries it as `Decoder`. Hardware decoders are single-threaded (`thread_count = 1`). Apple's ProRes decoder and FFmpeg's differ by at most one code per plane (MOVIE-HARDWARE checks it); H.264 is bit-exact.

**Self-tests.** `--video-load-test [media-dir]` runs every movie suite headless against an offscreen GL context (`jefe::qt::setupOffscreenTestGL()`), generating media with the ffmpeg CLI into a temp dir (kept with `JEFE_KEEP_TEST_MEDIA=1`); it uses a fake audio device, never a real one, and sets `sett.maximumFramesInQueue = 100000` while waiting on the loader (0 does **not** mean unlimited). Output is `NAME: pass=N fail=N`, exit 0/2. `--audio-device-test` opens the real default device with a quiet tone (hardware-dependent, skipped without a device, deliberately outside `--video-load-test`). `--video-colour-test <dir>` renders generated SMPTE bars through the real pipeline and checks code values; `--video-perf-test <movie>` measures decode+upload throughput.

**YUV code-value maths (`gfcYuvConverter.cpp`, shared by the shader and the CPU path).** Codes c = texel × codeScale; B = bit depth, M = 2^B − 1. Video range: y = (cY − 16·2^(B−8)) / (219·2^(B−8)), cb = (cCb − 128·2^(B−8)) / (224·2^(B−8)); full range: y = cY / M, cb = (cCb − 2^(B−1)) / M. Then R = y + 2(1−Kr)·cr, G = y − 2(1−Kb)Kb/Kg·cb − 2(1−Kr)Kr/Kg·cr, B = y + 2(1−Kb)·cb. Planes upload as single-channel `GL_R8`/`GL_R16` (ARB_texture_rg) where available, which on the Metal GL layer measured ~10.7 against ~14.3 ms GPU time per 4K ProRes 4444 frame for `GL_LUMINANCE16`; luminance otherwise.

**Test tolerances.** MOVIE-STAMP allows one half-float step plus the GPU sampler's precision where it blends two chroma samples: Apple's sampler filters 16-bit single-channel textures at about half-float precision, so up to two fp16 steps at 0.5 (2^−11 each) through the largest matrix coefficient (Rec.709 B = y + 1.8556·cb), about 0.0018; measured ~0.001 at 4:2:2 bar edges (one 10-bit code), while 4:4:4 and co-sited samples differ only by the half-float step. In `--video-colour-test` the 16-bit grey ramp must keep ≥ 75 % of the decoded reference's distinct levels: 8-bit storage behind the 16F FBO measured 97 of ~199. The colour-test truth is the 8-bit RGB the bars were made from, because a 16-bit truth from swscale is itself off by ~0.4 code.

**API floors.** Qt 6.4 (`QAudioSink::start(QIODevice*)`, not the 6.11 callback API) and FFmpeg 6.1 (libavcodec 60, Ubuntu 24.04) through 8.0 (libavcodec 62, Homebrew): use `avcodec_send_packet`/`receive_frame`, `AVChannelLayout`, `swr_alloc_set_opts2`, `avcodec_free_context`, `frame->flags & AV_FRAME_FLAG_KEY`, `frame->duration`, `codecpar->coded_side_data`; never the APIs removed in 8.0 (`avcodec_close`, `AVFrame::key_frame`/`pkt_duration`/`pkt_pos`/`interlaced_frame`, `AVStream::side_data`, `ticks_per_frame`, `reordered_opaque`).

**Measured performance** (M3 MacBook Air, `--video-perf-test`, synthetic 4096×2160 ProRes 4444 12-bit, 96 frames, 16-bit track, no hardware decode; **real footage has not been measured yet**):

| Clip | Decoder alone | Decode + upload | Decode + upload with IOSurface upload (2026-11) | Playback once loaded |
|---|---|---|---|---|
| clean testsrc2, 465 Mb/s | 65–68 fps | 24.5–26.5 fps | 60.2–63.4 fps (forward 82, backward fill 60–67) | 24 fps |
| noise, ~1.03 Gb/s (realistic 4444 bitrate) | 30–37 fps | 12.9–17.4 fps | 12.4–13.9 fps (forward 14.9–17.7, backward fill 16.0–18.2) | 24 fps |

The 2026-11 column is the rolling-cache branch with intra-only codecs on slice threads (§40): the whole 96-frame load as the test reports it, and in brackets the loader's per-frame read rate for frames 1–48 (forward) and for the backward near-behind fill (95→72). On the same, busy, day the pre-cache base (746a598) measured 11.8–13.2 fps (noise) and 52.4–55.0 fps (clean); the decoder alone, reading sequentially, 16.3–16.4 fps (noise, slice threads) against 19.8–21.1 fps with frame threads, and 116–127 fps (clean) either way.

At ~1 Gb/s the decoder alone clears 24 fps, so decode is not the ceiling; the shortfall appears when the upload path runs alongside it. The GUI thread uploads one frame per track per tick (`gfcSequence::generateTextures`, `src/gfcSequence.cpp`), and each upload pushes the full GL state (`glPushAttrib(GL_ALL_ATTRIB_BITS)`) and copies three (or four) planes from client memory before the conversion pass (`gfcYuvConvertToTexture`). Task-6 instrumentation put that GUI-side work at ~7 ms per frame, but the loader's decode slowed from 27 ms to 43 ms per frame as resident 4K RGBA16F textures accumulated (~6.8 GB for 96 frames), so the upload path and its memory traffic, not decode, look like the limit. Hardware decode alone would therefore not close the gap. Likely levers, none tried yet: persistent plane textures fed by PBO (or Apple client-storage) uploads instead of per-frame client copies; dropping the full attribute push for the few states the pass touches; more than one upload per tick when the queue is deep; 8-bit tracks for 4K (half the texture memory); and hwaccel through the seam above to free CPU for the rest. Heavier synthetic clips (2.5–3.7 Gb/s) are bound by the decoder and the disk as well.

**Real footage with hardware decoding** (2026-11-07, same machine, 16-bit track, `--video-perf-test`, two runs each; the test stops when the memory budget is full, after 60–130 frames, so the ramp-up is included):

| Clip | Software: decode + upload (decoder alone) | VideoToolbox: decode + upload (decoder alone) |
|---|---|---|
| ARRI 4480×3096 ProRes 4444 12-bit .mov, ~1.8 Gb/s, internal SSD | 8.6–16.6 fps (12.6–16.1) | 21.6–32.4 fps (29–49) |
| ARRI 3072×2880 ProRes 4444 .mxf, USB SSD | 17.9–22.1 fps (21.5–30.1) | 29.3–37.6 fps (102–129) |
| ARRI ProRes 4444 XQ .mxf, USB SSD | 15.2–18.4 fps (21.6–23.8) | 28.6–32.7 fps (61.5–62) |

With hardware decoding the loader thread was split between waiting on VideoToolbox and blocking in `read()` (a sample of the MXF load: 47 and 40 of 89 samples), and the GUI thread's largest cost is the client-memory copy inside `glTexSubImage2D` (27 of 89). So `readFrame()` now asks the OS to read the next 128 MiB in the background (`F_RDADVISE` on macOS, `POSIX_FADV_WILLNEED` on Linux, on a second descriptor of the file, topped up when half is used): the 3072×2880 MXF then loads at 43–49 fps (decoder alone 132–138), the XQ MXF at 30–32 fps (decoder alone 86–89), and a sample shows the loader in `read()` for 7 of 89 samples and idle for half, waiting on the GUI thread's uploads. Next lever: bind VideoToolbox's IOSurface planes as textures instead of copying them (`CGLTexImageIOSurface2D`, one per plane).

**Licensing.** JefeCheck is now "GPL v2 or later" so a stock GPLv3 FFmpeg can be linked; packaged builds use a `--enable-version3` FFmpeg, so distributed binaries are effectively GPLv3. Project-own sources carry `// SPDX-License-Identifier: GPL-2.0-or-later`, added by `scripts/add_spdx_headers.sh` (`--check` lists files without it) over `src/gfc*`, `src/qt/*`, `src/auth/*`, `src/ui/*`, `main_qt.cpp`, `macos_bundle_path.mm`, `trilerp.*` (`.cpp`/`.h`/`.mm` only). Vendored code (RakNet, xmlParser, Rijndael, DS_*, GLAD, CLI11, `third_party/`) keeps its own terms and is never stamped. `THIRD_PARTY_LICENSES` lists FFmpeg and Qt Multimedia as linked and RakNet as "v2 or later" (`src/RakPeer.cpp:12-15`).

## 39. Frame upload on macOS: native formats and IOSurface

**Half mode keeps HDR.** `GFC_16HALF` (the default bit depth) reads `HALF` from OIIO and uploads `GL_RGBA`/`GL_HALF_FLOAT_ARB` into `GL_RGBA16F_ARB`. It used to read `UINT16`, which clipped every value above 1.0. `GFC_16BPC` stores **RGBA** order (`GL_RGBA`/`GL_UNSIGNED_SHORT` into `GL_RGBA16`); 8-bit stays BGRA. Apple's GL runs on Metal and converts any non-native layout (16-bit BGRA, integer data into a float texture) on the CPU, on the GL thread. Keep upload formats Metal-native.

**IOSurface zero-copy** (`src/gfcIOSurface.h`, `gfcIOSurface_mac.cpp`, stubs in `gfcIOSurface_stub.cpp` off Apple):
- The decode thread copies the finished bitmap into an IOSurface (`gfcImageLoaderOIIO::copyToSurface`, 8-bit/16-bit/half only). `gfcGLFrameInfo::ioSurface` carries it to the GL thread.
- **One copy per queued frame.** The hand-off runs in `gfcImageLoader::prepareUpload()`, which `gfcFrame::loadFrame` calls on the decode thread; once the pixels are in a surface or staging buffer the loader makes the filmstrip thumbnail (`gfcMakeThumbnail`, into `gfcGLFrameInfo::thumbnailRGBA`) and frees its bitmap, so `getPixelPointer()` is null. Code that loads a loader directly to read pixels (Stamp Notes, `ImageLoadBridge_qt`) never calls `prepareUpload` and keeps them. If a context refuses to bind a surface, `generateTexture` uploads from the surface's memory (`gfcSurface::lockForReading`, `GL_UNPACK_ROW_LENGTH` = its pitch).
- `gfcFrame::generateTexture` binds it with `CGLTexImageIOSurface2D` on the rectangle target, falling back to `glTexImage2D` if the driver refuses. GL-thread cost per UHD frame drops from about 4–6 ms (22–26 ms before the native-format fix) to 0.1 ms.
- **The texture does not retain the surface.** `gfcFrame::ioSurface` holds a reference, released in `deleteTexture()` after `glDeleteTextures`. It is a raw handle copied along with `textureID`, under the same rules.
- `gfcSurface::release` returns the last reference to a pool (keyed by size and pixel format, 512 MiB cap). `create` reuses a pooled surface only when `IOSurfaceIsInUse` is false. Pooled surfaces unused for 2 s are freed (`gfcSurface::trimIdle`, see *Idle trim* below).
- **`glGetTexImage` returns nothing for IOSurface textures.** Use `gfcSurface::readBack`, which draws into a float FBO. The histogram does (`gfcPlate::getHistogramFromTexture`, `surfaceBacked` when `gfcFrame::ioSurface` is set).
- **Free a frame's texture only through `gfcFrame::deleteTexture()`.** It pools or deletes the name, releases the surface and forgets both; a bare `glDeleteTextures` leaks the surface and leaves a name the pool may later take from a live frame. `cleanForcedLoad`, `forceLoad` (which now frees the previous forced frame first), `freeFrames` and the rolling cache's eviction (`gfcSequence::evictFrame`, called from `gfcTrackManager::generateTextures` for each drained victim, §40) all go through it, so an unloaded frame's texture and surface go back to the pools. Pool bytes (staging buffers, pooled textures, pooled IOSurfaces) count against the cache's byte budget, and a victim drain trims the pools when they hold more than one timeline frame.
- `gfcIOSurface_mac.cpp` must not include glad: it uses Apple's GL headers, built with `GL_SILENCE_DEPRECATION`.
- Switches: `JEFECHECK_NO_IOSURFACE=1` (upload path), `JEFECHECK_NO_IOSURFACE_POOL=1` (no reuse).

**Staging buffers and texture pool** (`src/gfcUploadPool.{h,cpp}`, every platform; the path for Windows/Linux and for macOS with IOSurface off):
- If no IOSurface was made, the decode thread copies the frame into a mapped pixel-unpack buffer (`gfcUpload::acquire`, `gfcImageLoaderOIIO::copyToStaging`). `generateTexture` then calls `gfcUpload::upload`, which fills the texture from that buffer (`glTexImage2D`/`glTexSubImage2D` with a null offset), so the GL thread does no CPU copy.
- **Two levels, chosen on the first `service()`:**
  - *persistent* (`ARB_buffer_storage` + sync): buffers are mapped once for life, and a fence per upload says when one can be reused;
  - *classic* (GL 2.1): the GL thread unmaps a buffer to upload from it, then orphans it with `glBufferData(NULL)` and maps it again right away.
- **Growth:** the pool grows on the GL thread from the decode thread's misses, capped at 512 MiB. The first frames of a new size take the old path.
- **Never leave `GL_PIXEL_UNPACK_BUFFER` bound.** Every other upload passes a client pointer.
- **Tickets, not buffers.** `acquire` returns a `gfcUpload::Ticket`, good for one `upload` or `abandon`. A buffer goes back to the pool and out to the next decode thread, and `gfcGLFrameInfo` is copied by value, so a stale copy used to free (or upload from) a buffer another thread had since acquired. A spent ticket matches nothing.
- **Returning buffers:** the loader's `releaseMemory` returns a buffer that was never uploaded (`abandon`); `stopLoading` reaches it through `releaseMemory` on queued frames.
- **Texture pool:** `gfcFrame::deleteTexture` gives uncompressed rectangle textures back to a pool (512 MiB). `generateTexture` takes one of the same size and format and refills it with `glTexSubImage2D`.
  - `deleteTexture` now resets `textureID` to `defaultTexture`, so a second call can't pool the same name twice.
  - IOSurface textures, S3TC textures, movie (YUV-converted) textures and failed uploads are never pooled. `textureW/H` is 0 for them.
- **Idle trim:** the main timer asks `jefe::qt::uploadPoolsNeedTrim()` (at most once a second, true while any pool holds memory) and then calls `trimUploadPools()` with the GL context current, which frees staging buffers, pooled textures and pooled IOSurfaces unused for 2 s. Pools therefore hold memory only while frames flow; an idle player keeps none. The caps stay 512 MiB per pool.
- **Switches:** `JEFECHECK_NO_PBO=1`, `JEFECHECK_NO_TEXTURE_POOL=1`, and `JEFECHECK_FORCE_CLASSIC_PBO=1` (tests the classic level on a driver that has persistent mapping).
- **Testing status:** macOS GL 2.1 only reaches *classic*. The *persistent* level passes on Mesa llvmpipe (GL 4.5 compat); it has not run on a real Windows/Linux GPU yet.
- **Mesa bench:** `scripts/mesa_upload_bench.sh <jefecheck>` runs the bench under Xvfb on llvmpipe at the persistent, classic and off levels, and fails if any run doesn't pass or picks the wrong level. CI runs it in `.github/workflows/mesa-bench.yml`. It checks correctness only; llvmpipe renders on the CPU, so its timings mean nothing. Locally: an `ubuntu:24.04` container with `--platform linux/amd64` (vendored RakNet's `FileList.cpp` includes the x86-only `sys/io.h`, so ARM Linux doesn't build).

**Bench:** `--upload-bench <dir>` (`jefe::qt::runUploadBench`) runs `gfcSurface::selfTest` (known pixels per layout, drawn and compared), then loads every file at 8-bit, 16-bit and half. It times decode and upload with `glFinish`, reports the IOSurface and pool counts, and fails if half-float textures don't exceed 1.0, any depth's texture or thumbnail colours differ from 8-bit (catches an R/B swap), a handed-off frame still holds its CPU copy, a stale staging ticket can release a buffer someone else holds, or an idle trim leaves memory in a pool. Benchmark a **Release** build: an empty `CMAKE_BUILD_TYPE` is 5–10× slower.

**Headless render tests and the Load Window:** with a fresh `--config-dir`, the Load Window opens at startup. Its empty track-A filename box clears the `--open-file` preview when the window loses focus (`TrackStrip_Qt::onFilenameChanged` fires on focus-out), so `--render-test` then writes nothing, depending on what else has focus. To avoid it, seed the config with `[%General]` / `openLoadWindowAtStartup=0`. QSettings writes a group named `General` as `[%General]`; a plain `[General]` section means top-level keys.

## 40. Rolling frame cache

*(Spec: `docs/superpowers/specs/2026-11-01-rolling-frame-cache-design.md`; its "Review rulings" are binding.)* A track no longer loads front to back until memory is full and then stops. Each track has a per-frame state table, and one coordinator decides which timeline frames are in memory: frames load ahead of the playhead and frames behind it are unloaded to make room, so a clip of any length plays to the end and any frame can be reached. Movies and image sequences both go through it.

**Two pieces, split on purpose.**
- `gfcFrameTable` (`src/gfcFrameTable.{h,cpp}`, one per `gfcSequence`, `frameTable()`) holds each source frame's state: `Unloaded → Decoding` (bytes reserved) `→ Resident` (texture bytes) `→ Evicting → Unloaded`, plus `Failed` (not retried until the table resets; *settled*: `framePending()` is false for it, so the pre-play buffer and the Show-every-frame hold treat it as ready and the plate shows black without "Loading" — counting it as pending froze Show every frame on a corrupt frame, CACHE-FAILED). It also holds the pins and the on-screen frame. `residentCount()`, `version()` and `onScreen()` are lock-free; everything else takes the table's own leaf lock. It replaced the old contiguous `loadedFrames` run, so the loaded set may have holes.
- `gfcFrameCache` (`src/gfcFrameCache.{h,cpp}`, the global `frameCache`) is the coordinator: the transport (playhead, direction, loop mode, limits, fps), the byte budget, the priority order, the victims. It works in **timeline frames** and maps each one to a track's source frame through the track's offset and trim, so every track holds the same timeline frames (an A/B compare never has one side loaded and the other not).
- Both headers are plain C++ (no glad, Qt or libav), so any TU may include them (§1). The coordinator never touches GL: it names victims and the GL thread frees them. That keeps the GL-thread rule of §39 in one place (`gfcTrackManager::generateTextures`) and lets the policy be unit-tested without a context (CACHE-POLICY).

**Priority.** Distances are steps along the real playback walk (`gfcPlaybackManager::advanceFrame` under the transport's mode, limits and direction, so LOOP wraps and BOUNCE turns): `a` = steps from the playhead forward to the frame, `b` = steps from the frame forward to the playhead; a frame is *ahead* when `a <= b`. With `N` = frames between the limits:
- `K = max(4, round(fps))`, capped at `N` — just behind (a quick step back stays instant);
- `M = max(4, ceil(0.25 × fps))` (6 at 24 fps) — always admitted: the playhead and `M−1` ahead, even over the limit (ruling R1, matching the pre-play buffer);
- `W = max(1, budget / costPerTimelineFrame)`; `window = max(W − 1 − B, M−1)`, capped at `N`, with `B` = the near-behind frames the walk has (at most `K`; none at a ONCE start). The playhead, the window and the near-behind frames fit the budget together, so after playing past the budget and pausing a step back is still loaded (CACHE-BEHIND; spec unload order "just behind last", overriding ledger ruling R4). With `window = W` the window took the whole budget and evicted the near-behind frames as it advanced.

| Frame | Score |
|---|---|
| pinned, or on screen | never a victim (`INT_MAX`) |
| ahead, `a <= window` | `3N + (N − a)` |
| behind, `b <= K` | `2N + (K − b)` |
| ahead, `a > window` (leftovers of an earlier jump) | `N + (N − a)` |
| behind, `b > K`, but the window reaches it round a loop | `N + (N − a)` |
| behind, `b > K` | `N − b` |
| the playhead outside the limits: its frame and the next `k < M` in the play direction (still outside) | `3N + max(0, N − k)`, always admitted |
| any other footage frame (outside the limits, never reached) | `0` |

The bands do not overlap. The limits come from the loop priority (with *shortest track* they end at the shorter track's last frame; when the tracks' ranges do not overlap at all, an offset having moved one past the others, Shortest has no stretch to loop and `effectiveLoopPriority()` uses Longest instead, CACHE-EVERYFRAME) while the scrubber reaches `[in, out]`, so the playhead can sit outside them; its own frame must still load on every track that has footage there (CACHE-LIMITS). Frames that are neither window, near-behind nor loop candidates — ahead past the window, far behind, the score-0 band — are **Fill**: tried last and admitted only into free room (victim ceiling `INT_MIN`), never evicting, so a clip that fits loads entirely (ONCE mid-clip included) and a paused player still settles (ruling 3). A loader's scan (`nextJob` → `scan`) tries, in order: the track's pinned Unloaded frames; the playhead's run when the playhead is outside the limits (`playheadRunStep`); ahead frames by `a` up to the window (`aheadOrder`); near-behind frames by `b` up to `K` (`behindOrder`); then behind frames past `K` that the window still reaches going forward round a loop, by `a` (`forwardOrder`; without this pass a LOOP clip longer than 2K never fully loads); then Fill: ahead past the window by `a`, far behind by `b`, then the footage outside the limits nearest the playhead (play direction first). Candidates come in falling score order, so the first refusal ends the scan; do not reorder the passes. The one exception is inside Fill: after its first refusal the scan still tries *finishes* (timeline frames another track holds), because this track's next fill frame may need more room than a finish, and stopping there left tracks holding different frames (CACHE-TRACKS); a refused finish unloads the other copies as everywhere else. The walk is computed once per transport change and shared by all loaders.

**Budget.** `budget = L − max(systemUsed − cacheBytes, otherFloor)`, at most `L`, with `L = memoryLimitPercent% × totalRAM` (`budgetLocked`), so the owner's rule "load while the whole machine is under the limit" becomes a byte figure. `otherFloor` is `systemUsed − cacheBytes` from the sample taken with the least cache (below 10 % of `L`) since the last clip load or clear: where the system figure does not see the cache (GPU memory; MEMORY-MEASURE reports `gl_visible=no` on the M3 Air) `systemUsed − cacheBytes` falls as the cache grows, and without the floor the budget grew with it, without bound. With it the cache stays within `L − other` whether the system sees it or not (CACHE-POLICY, fake memory source). The floor is also capped at every new `systemUsed` sample (other processes can never use more than the whole figure), so when an app that was running at clip load quits, the budget grows back without a reload: fully where the system misses the cache, and to within the cache size at the moment the app quit where it sees it. System figures come from `gfcMemoryManager::usedBytes()/totalBytes()` (macOS active + wired + compressor, Linux `/proc/meminfo`, Windows `GlobalMemoryStatusEx`), sampled at most every 100 ms; macOS rate-limits `host_statistics64`, so a sample can be stale for a moment. Until a valid sample exists the budget is 0 (only the minimum ahead and pins load). `cacheBytes` = every table's resident + reserved bytes, plus the idle staging buffers and pooled textures (`gfcUpload::stats()`: `stagingBytes − stagingHeldBytes`, because a buffer held by a decoded frame waiting for upload is that frame's memory and already counted by its Decoding reservation) and the pooled IOSurfaces (`gfcSurface::poolStats()`): pool bytes count, so a 4K/1080p mix can't cascade evictions. `memoryLimitPercent` is read at each admission, so a changed preference takes effect at the next load; lowering it unloads nothing by itself.

**Admission (decode thread) and victims (GL thread).**
- Admission is checked only when a loader is about to start a frame, never per tick or on a timer. It is per timeline frame: a track's frame fits when the cache can also take the other tracks' Unloaded frames at that timeline frame (`timelineNeedLocked`).
- **Finishing a timeline frame** that another track already holds (Resident or Decoding, `timelineHeldElsewhereLocked`): it was admitted with this track's bytes counted, but other admissions or pool growth may have used the room since, and a plain refusal left the tracks holding different sets (CACHE-TRACKS on Linux: A=29, B=30). So a finish inside the ahead window is always admitted; a finish takes victims only from *lower bands* (`victimCeiling`), never a same-band frame another track still has to finish; and a finish refused outside the window unloads the other tracks' copies (`dropPartialLocked`). A timeline frame is therefore held on every track or on none. CACHE-POLICY's "finish", "drop" and "four" blocks (four tracks, pools grown by 3.5 frames) pin it.
- Over budget, a candidate is admitted only if it can evict strictly lower-scored timeline frames (all tracks together, lowest first) — *never evict a frame to load a less useful one*, so a paused player or a loop that fits settles with zero churn. Each admission frees at most one timeline frame's worth (ruling R11, "swap one for one"): under outside memory pressure the cache stays where it is rather than shrinking. An always-admitted frame (pinned, or `a < M`) loads even when nothing lower is left. Overshoot is at most one frame per track per admission (loaders admitting at once), plus whatever the pools grew by since the admission; finishes inside the window can add up to about one timeline frame more, because the window is sized from budget / cost per timeline frame so every track's window frames fit together.
- Victims go `Resident → Evicting` (bytes released at once) and wait in a list. `gfcTrackManager::generateTextures` checks the lock-free `hasVictims()`, drains them before the uploads, frees each one that is **still** `Evicting` through `gfcSequence::evictFrame` → `gfcFrame::deleteTexture()` (back to the pools, §39), and trims the pools when they hold more than one timeline frame. A victim that a draw has since put on screen is put back (`setResidentFromEvicting`, `evictionCancelled()`). Evicting keeps the frame's thumbnail and `savedParams`.
- A decoded frame stays `Decoding` while it waits in the raw queue; the GL thread commits it at upload with the lock-free `commitUploaded` (Decoding → Resident in one table step). Failed decodes commit on the loader thread (`commit`: stale or cancelled → Unloaded, otherwise Failed, ruling R2). The first upload corrects the track's per-frame estimate (`setTrackFrameBytes`).
- The loaders stay one thread per track, each with its own reader; they loop on `nextJob(track, job, 100 ms)`, which waits in 10 ms slices and rescans on a wake-up (`wakeSeq_`), a table version change or every 100 ms (a lock-free notify can be missed, hence the slices), and never exit while the track is loaded. `loadingCanceled` still means "stop for good".

**Moving the window: `retarget`, `advance`, `setTransport`.**
- `retarget(frame)` — a jump: new generation, wakes the loaders, lock-free. Called by `gfcPlaybackManager::setCurrentFrame` (keys, timeline drags and clicks, remote `setPlayPauseInfo`, playlist, load-from-here) and the two GUI frame setters (`updateTimelineValueFromGUI`, `updateCurrentFrameValueFromGUI`). Each of those also calls `trackManager.retargetAudio`. A jump never goes through `startLoading`: no thread join, no texture clear, no audio reset, no crash-session write, no network LOAD message.
- `advance(frame, direction)` — a playback step: atomic stores and a notify, no lock, no generation bump. Called from the tick (`update()`'s `cacheFollow`, also carrying a BOUNCE turn) and from `audioStop` when stopping on the heard frame moves the playhead.
- `setTransport(...)` — direction, mode, limits, fps; takes the mutex. Sent by `cacheSyncTransport`, which is **change-gated** (it sends only when one of those moved, never because the playhead did), from the direction/mode/in/out/from/to/loop-priority/fps/rate setters and play-fwd/rev; `cacheResendTransport` (forced) on every load via `gfcTrackManager::syncCacheTransport`, `cacheRefreshTransport` (gated) on an offset change.
- Renders use `setRenderFrame` (playhead and timecode only: no retarget, no sound, no network, no timeline write) and `renderPlate` restores the playhead afterwards, so **after a Render the playhead is back where it was**. Renders force-load each frame on demand (`forceLoad`, the forced-load reader for movies) and leave the cache's states, pins and Keep-time state alone (CACHE-RENDER). The review-summary export likewise loads its frames on demand: it waits only for each track's frame list, not for residency.
- **Load-from-here is a jump.** Alt+click on the timeline or a track row calls `startLoadingAllAt` / `startLoadingSequenceAt`, which on a loaded track just `setCurrentFrame` there (an empty track still starts a load at that frame). Alt+I (`setInPointAndLoad`) now only sets the in point, and the bridge's `restartTrackLoadAtFrame` only reports whether the frame can be rendered. Neither writes the crash session any more.
- Hold mode 1 pins the held frame and hold mode 2 pins both trim edges (the table is the single pin store).

**What a plate shows** (`gfcSequence::getFrame` → `displayFrame`). A loaded frame is shown and recorded as `lastDrawnIndex_` / `lastDrawnGeneration_` and `frameTable().setOnScreen(i)` (the on-screen pin, never a victim). An unloaded frame while playing under Keep time shows the last drawn frame if it is from the current generation; otherwise the plate is black and `gfcPlate::drawLoadingLabel` writes "Loading" (never in a render). Forced loads never touch the pin or the Keep-time state. All of it is atomics per draw.

**Rolling cache off** (`sett.rollingCache`, QSettings `Engine/rollingCache`, default on; the circular-arrow toggle in the Timeline transport row, written straight to QSettings when clicked). Off, `gfcPlaybackManager::cacheSyncTransport` sends the cache a fixed walk instead of the playhead: playhead = `fillAnchor_`, forward, ONCE, limits `[anchor, end of the longest track]`. The cache's own rules then fill front to back from the anchor until the budget is full (a farther frame never outranks a nearer resident one), and frames before the anchor go first when room is needed. `cacheRetarget`/`cacheAdvance` are no-ops while it is off, so seeks and play never move the load. `setRollingCache(false)` anchors at the in point; `loadFromHere(frame)` (Alt-click on the scrubber via `jefe::qt::loadAllFromFrame`, Alt-click on a track lane, Alt+I through `setInPointAndLoad`) moves the anchor and the playhead and retargets. Playback limits: under Shortest/Longest `fillLimits()` measures each track's resident run that starts at the anchor (or the track's first frame, if later) instead of the trim ranges, so Loop/Bounce/Once act over what is loaded; Timeline keeps in/out. CACHE-FILL covers it.

**When loading can't keep up** (`sett.lagPolicy`: 0 Automatic, 1 Keep time, 2 Show every frame; `gfcPlaybackManager::keepTime()` = 1, or 0 and `trackManager.anyTrackHasAudio()`, lock-free).
- *Keep time:* only here does the audio engine lead. The picture shows `leaderFrame()`, holding the last loaded frame when the due one is missing. While playing under Keep time — **whichever clock leads** (the engine, or FPS pacing in reverse, with every track muted, at a rate the sound can't follow, or on silent footage set to Keep time) — the coordinator's **latency-lead skip** (`setLeadSkip`, `leadSkip_`) passes over ahead frames the playhead will reach before a job could finish: `lead = min(window − 1, ceil(latency × fps) + 1)`, along the direction-aware walk. The tick keeps it equal to `keepTime()` past the pre-play wait (a bool mirror, no work when unchanged); it is off paused, stopped, buffering and under Show every frame. Tied to the engine leading, reverse Keep time showed 18 % of the frames it loaded (CACHE-KEEPTIME reverse, now ~0.8). `latency` is an EMA (alpha 0.2) of job issue → upload (`noteIssued` in `scan`, a per-track ring of 8 issue times read lock-free by `commitUploaded`; `jobLatencySeconds()`), reset on a clip load or clear and on a `retarget` while the skip is off (a jump while paused), so one stretch's latency does not carry into the next; a seek while Keep time plays keeps it. Skipped frames stay candidates and load later. In LOOP mode far-behind frames the window reaches round the loop are late candidates, so they fill on later passes.
- **Pre-play buffer:** on play start and on a seek while playing, `beginBuffering()` waits until the next `prePlayFrames()` = `ceil(0.25 s × fps)` frames are resident (or Failed), at most `kPrePlayMaxWait` 0.5 s, silent and with the lead skip off; it does not wait when they are already in.
- *Show every frame:* the engine leads while playback keeps up, so the sound plays continuously (each shown frame used to play its own faded 1/24 s slice, which dipped 24 times a second even at full speed). `audioTryLead` starts the lead only once the next `prePlayFrames()` are resident; the tick follows `leaderFrame()` one frame at a time and stops the lead (the picture stays on the frame shown) when the leader would skip a frame or reach one still loading. Pacing then holds on a non-resident frame (`fpsHeld_`; a Failed frame does not hold), each frame it shows plays its own slice, and the lead restarts once the buffer is back. The lead skip stays off. CACHE-EVERYFRAME checks the output has no dip inside a beep. The FPS readout counts a held interval (up to 5 s) as one slow frame, so it shows the drop, and drops the first interval after a pause or play start (`fpsResumed_`), so the pause is not counted.
- *Dropped frames:* the overlay's `fps:` line reads `measured / target  dropped: N` (`fpsReadout()` in `gfcPlate.cpp`). `droppedFrames_` counts, under Keep time only, the frames an engine-led advance passed over (`moved − 1`) plus a frame the playhead lands on that is still pending (`timelineFrameResident` false; the plate holds the last frame). Starting play from stopped (`startPlayFwd`/`startPlayRev`) resets it; a direction change while playing does not. CACHE-KEEPTIME checks it against the frames passed and not shown (54 of 54 in the 80 ms run) and that play resets it; CACHE-EVERYFRAME checks it stays 0.
- Long-GOP movies: `gfcMovieReader::readFrame` decodes onward instead of seeking for a forward skip of up to 12 frames (`kDecodeOnward`), because a skip-ahead pattern would otherwise seek back to the keyframe for every job. MOVIE-READER checks the decoded-on frames against a fresh seek on H.264 and HEVC.
- Intra-only codecs (ProRes, DNx; `AV_CODEC_PROP_INTRA_ONLY`) still seek, and the seek is cheap because their decoder runs with **slice threads only** (`Impl::openDecoder`) — when the decoder has `AV_CODEC_CAP_SLICE_THREADS`; one without keeps frame threads rather than decoding on one thread. The seek lands on the frame (every frame is an index entry), and the next packet returns it. With frame threads a flushed decoder held back about one packet per thread (9 here) before it returned anything, so every backward or skipping read decoded ~9 frames: the near-behind fill ran at 2.3 fps against 20 forward. MOVIE-READER reads a ProRes clip backwards and asserts at most 2 packets per read (`videoPacketsSent()`); with frame threads it sees 9. The cost: sequential ProRes decode on its own is about 20 % slower (16 vs 20 fps on the noise clip), which the loading pipeline mostly hides.

**Sound is independent of picture** (§38, ruling 8): an audio-only reader on its own thread fills a hole-tolerant clip over the trim range, jump target first, then backfills, so unloaded picture never means missing sound. The audio-only open discards every non-audio stream before `avformat_find_stream_info`, so opening a 4K movie for its sound costs about a millisecond. A mid-file read error is logged and skipped one block on (the next read seeks past it; the pass back from the start retries it once), instead of being taken for the end of the file and leaving the rest silent until a jump (AUDIO-HOLES, `setTestAudioReadErrorRange`). The audio thread runs at utility QoS on macOS (`pthread_set_qos_class_self_np`); **on Linux and Windows it runs at normal priority** (a per-thread `setpriority` would be Linux-only semantics; it was left out).

**Timeline.** Each track lane draws its resident frames as buffer-bar segments (`jefe::qt::getTrackLoadedSegments`, 1-based, offset folded in), refetched only when the table's `loadedVersion` or the offset moves; the green segments therefore move with the playhead.

**No per-tick work.** The 4 ms tick may only do atomic loads/stores and a notify for the cache: `advance`, `hasVictims`, `keepTime`, `setOnScreen`, `generation`, `commitUploaded`. Nothing in the tick walks a table or takes the coordinator mutex. Two bounded exceptions: while the pre-play buffer waits (≤ 0.5 s) the tick checks `timelineFramesResident` over `prePlayFrames()` frames, and under Show every frame one `timelineFrameResident(next)` runs on each tick that would advance. Keep it that way (§5–6, §13).

**Quit.** Loader threads never exit on their own and each movie track has an audio thread, so `main` wires `QCoreApplication::aboutToQuit` to `jefe::qt::shutdownTracks()` → `gfcTrackManager::shutdown()`: `gfcSequence::beginShutdown()` (no load or audio thread starts after it), `frameCache.shutdown()` (every `nextJob` returns false at once; `setTrackGeometry` no longer lifts it), then `stopLoadingAll()` joins each loader and its audio thread. It runs after `closeEvent` (recovery session, prefs), before static teardown; `~gfcSequence` also stops its threads first. A real quit also crashed in `~gfcPlaybackManager`, which deletes its Qt GUI through `gfcPlaybackGUI`: that destructor was not virtual, and clang emits an abstract class's complete-object destructor as a trap. It is virtual now. `--quit-after <ms>` closes the window and quits as a user would; with `--config-dir` (on macOS the recovery session goes to the build's bundle Resources) it is the launch → load → quit check (exit 0). CACHE-SHUTDOWN runs last in `--cache-test`, since the tracks stay shut down.

**Self-tests: `--cache-test`.** Headless, offscreen GL, media made with the ffmpeg CLI (it also generates the `--video-load-test` media, which needs libx265 and libvpx-vp9). Without `--config-dir` it points QSettings at a per-pid temporary directory and removes it on exit, so CACHE-PREFS never writes the user's preferences. Suites: MEMORY-MEASURE, FRAME-STATE, CACHE-POLICY, CACHE-BUDGET, CACHE-SETTLE, CACHE-LEAKS, CACHE-HOLD, CACHE-RETARGET, CACHE-DIRECTION, CACHE-TRACKS, CACHE-PREFS, CACHE-DISPLAY, CACHE-RENDER, AUDIO-HOLES, CACHE-KEEPTIME, CACHE-EVERYFRAME, CACHE-LIMITS, CACHE-BEHIND, CACHE-FAILED, CACHE-SHUTDOWN (last). `JEFE_CACHE_SUITES=CACHE-POLICY,CACHE-LIMITS` runs only the named suites (a shortcut while working; the full run is the gate). Injection points:
- `frameCache.setTestBudget(bytes)` (−1 restores the derived budget); by hand, `JEFECHECK_CACHE_BUDGET_MB=<n>` sets it at startup (`initializeRenderingChain`);
- `gfcSequence::setTestDecodeDelayMs(ms)` (a slow decoder) and `setTestAudioBlockDelayMs(ms)` (a slow audio fill);
- `frameCache.setTestPooledBytes(bytes)` (`size_t(-1)` restores the pools' real figure);
- `frameCache.setTestSystemMemory(used(cacheBytes), total)`, a fake system memory source sampled on every budget computation (an empty function restores the real one);
- `gfcSequence::setTestAudioReadErrorRange(from, to)`: audio reads starting in that sample range fail like a mid-file read error.
Suites that wait on the loader set `sett.maximumFramesInQueue = 100000` and restore it. `--summary-test <image>` (needs an image argument) evicts every frame before its PDF export to prove on-demand loading.

**Measured 4K rate with this branch** (M3 MacBook Air 16 GB, 2026-11-02, `--video-perf-test`, the §38 clips, 96 frames, 16-bit track, machine otherwise busy, so about ±20 %; forward and backward rates are the loader's per-frame read times):

| Clip | Whole 96-frame load | Forward (frames 1–48) | Backward near-behind fill (95→72) | Base before the cache (746a598) |
|---|---|---|---|---|
| noise, ~1 Gb/s | 12.4–13.9 fps | 14.9–17.7 fps | 16.0–18.2 fps | 11.8–13.2 fps |
| clean testsrc2 | 60.2–63.4 fps | ~82 fps | 60–67 fps | 52.4–55.0 fps |

Before slice-only threading the same branch measured 5.3–5.7 / 26.4–28.8 fps for the whole load, with the backward fill at 2.3 / 12.2 fps (each read a decoder-flushing seek). In LOOP mode a clip parked at frame 1 loads 1–48 forward, then the 24 near-behind frames round the loop (96 → 72) nearest first, then 49–71; the backward fill now runs at the forward rate.

**Keep time at 24 fps** skips about `1 − loadFps/24` of frames on a first pass over unloaded footage: with the noise clip's 12.4–17.7 fps that is roughly **26–48 %** (about a third at the forward rate), in line with the spec's 30–45 % expectation; the clean clip loads faster than real time and skips none, and a pass over resident frames skips none. A lead skip on ProRes is now a cheap seek. The share has not been measured in playback (headless can't show it).

**Linux (Docker).** Image `jefecheck-u2404d` (arm64 on Apple silicon; build tree `/Volumes/Archive/jefecheck-builds/linux-rcu`, configured with `CMAKE_CXX_FLAGS=-idirafter /shim`, shim at `/Volumes/Archive/jefecheck-builds/linux-shim`):
- Build: `docker run --rm --platform linux/arm64 -v <worktree>:/src:ro -v /Volumes/Archive/jefecheck-builds/linux-rcu:/build -v /Volumes/Archive/jefecheck-builds/linux-shim:/shim:ro jefecheck-u2404d bash -c "cmake -S /src -B /build -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS='-idirafter /shim' && cmake --build /build -j8"`
- Suites (as uid 501, the bundled static ffmpeg next to the binary is found first): `docker run --rm --platform linux/arm64 -u 501:20 -e HOME=/tmp/w/home -e QT_QPA_PLATFORM=xcb -v <worktree>:/src:ro -v /Volumes/Archive/jefecheck-builds/linux-rcu:/build:ro -v /Volumes/Archive/jefecheck-builds/linux-rcu-out:/out jefecheck-u2404d bash -c "mkdir -p /tmp/w/home && cd /tmp/w && ln -sfn /src/src/FX FX && ln -sfn /src/src/fonts fonts && for t in --video-load-test --cache-test --notes-test; do timeout 900 xvfb-run -a -s '-screen 0 1920x1080x24' /build/jefecheck \$t > /out/\$t.log 2>&1; echo \$t exit=\$?; done"`, then `grep -h 'fail=' /Volumes/Archive/jefecheck-builds/linux-rcu-out/*.log | grep -v 'fail=0'` must print nothing.
- The image's architecture follows the host it was built on: arm64 on this Apple-silicon Mac (where `--platform linux/amd64` fails with "pull access denied"), amd64 on an x86 host, so use `--platform linux/amd64` there. The shim supplies what vendored RakNet needs on ARM.

## See also

- `CLAUDE.md` — project conventions, build setup, platform-specific gotchas.
- `docs/superpowers/specs/` — design specs for major features (Qt load window, etc.).
