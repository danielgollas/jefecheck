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

## 11. Plate-card layout: shape-driven, fixed-size, content-swap

The plate card (`PlateCard_qt.cpp`) has **two internal layouts**, switched by `setVertical(bool)`:
- **wide-short** (top/bottom dock): two 24 px rows. Row 1: Track (captioned; the caption is the `track.label` click target) · [Layer · Aspect · Chan] · [Transform · Flip · Flop], the bracketed groups `kGapTight` apart inside and `kGap` between; Layer, Aspect and Chan have no caption (tooltips/accessible names carry them). Row 2: Gamma · Exp · Color · LUT (fills the rest), captions beside fields. Card margins `kGapTight` left/right (the dense-list exception, as on playlist cards), `kGap` top/bottom. Height budget: 2 x 24 + 4 + 2 x 8 + 2 (frame) = **70 px**. **Width budget: two cards beside the Timeline at 1280**, i.e. `(1280 − (Timeline min 360 + kGap) − 2 x kGapTight grid margins − kGap) / 2` = **448 px**; measured 446. `--platemanager-test` CARD width computes and asserts that limit and prints the row's per-control widths (`card parts:`) so a regression shows what grew.
  - Zoom/X/Y/Rot live in a per-card popup opened by the Transform button (`plate.<i>.transform.button`, face shows the zoom, e.g. "1.00×", sized for "10.00×"; the face is rewritten only when its text changes), Con/Bri/Sat in one opened by the Color button (`plate.<i>.color.button`). Both come from `makePopupButton`: a `Qt::Popup` `QFrame` parented to the card, so the spins keep their `plate.<i>.*.spin` names and stay `findChild`-able, modelled on `AspectCropCombo_Qt` (Hide stamps a 150 ms reopen guard). Popup faces carry no ▾, like the Aspect face. `rebuildContent` hides both popups first (a popup open across a swap would show controls that just moved into the card), and parks both buttons on the card in the narrow-tall form (left in the old content they would be deleted with it). The narrow-tall form keeps every spin in the card and hides both buttons.
  - Width trims that got it under 448, in order: Con/Bri/Sat into the Color popup; no captions on Layer/Aspect/Chan; Layer combo 80 px wide-short (92 narrow-tall); the tight groups; no ▾ on popup faces; `kGapTight` side margins. Things that did **not** work on macOS: a Track combo narrower than its 61 px sizeHint (the native arrow box eats the letter), a Layer combo under 80 (clips "Main"), and a `QToolButton` for RGB (its sizeHint is no narrower than the push button's, and the density checker holds buttons to their sizeHint).
- **narrow-tall** (vertical/side dock): four rows, labels-on-top.

**No stylesheet on the card.** The theme sizes the controls (§41). The captions are a QSS rule on the `plateCaption` property, in the theme's muted text colour `#a0a0a0` (offscreen: `#888`, still 4.5:1; darker greys fail contrast, the dashed border carries the offscreen state); the active plate's orange border is `PlateCard_Qt[active="true"]` (`setActiveHighlight` sets the property and re-polishes only when it changes, so the per-event `refreshAllCards` stays cheap); `setOffscreen` sets `offscreen` (dashed border, dimmed captions). The old content widget is hidden before its `deleteLater()`: in a headless run (no return to the event loop) it otherwise lingered and painted over the new content.

**Swap mechanism — rebuild a content widget, don't recreate controls.** `rebuildContent()` builds a fresh `QWidget` (`nc`), re-flows the *existing* control widgets into it (adding a widget to `nc`'s layouts reparents it — members survive, signal connections persist), then swaps `nc` for the old `content_` and `deleteLater()`s the old one. Order matters: build `nc` fully (reparenting the controls out of the old content) **before** deleting the old content, or the deletion takes the controls with it. Caption `QLabel`s are created per-rebuild parented to `nc`, so they die with the old content — no orphans.

**The Plate Manager is shape-driven** (`PlateManager_qt.cpp`, arrangement model in `src/gfcPlateLayout.{h,cpp}`). `MainWindow` maps the dock edge to `setDockShape`: `dockLocationChanged` left/right ⇒ `Column`, top/bottom ⇒ `Row`; `topLevelChanged` floating ⇒ `Floating` (a floating dock also reports `NoDockWidgetArea`, which the location handler ignores; re-docking into the same area doesn't always emit `dockLocationChanged`, so `topLevelChanged(false)` re-reads the area). Which cards show comes from the mode (Active / Visible / All, `QSettings "PlateManager/mode"`), the framing mode and the active plate, through `jefe::platelayout::arrange`. **There is no header row.** The mode is three exclusive checkable `QAction`s owned by the panel (`modeActions()`, objectNames `menu.view.platemanager.active|visible|all`), shown in View > Plate Manager Shows (`menu.view.platemanager`) and in the panel's context menu (`buildContextMenu`; `contextMenuEvent` skips spin boxes, combos and buttons); `setMode` checks the matching action, so the menus follow every path. The mini-map is in a **custom title bar** (`PlateDockTitleBar_Qt`, `platemanager.titlebar`, set with `setTitleBarWidget`): close and float buttons (`platemanager.close|float`, painted from the style's `SP_TitleBarCloseButton`/`SP_TitleBarNormalButton` at `PM_SmallIconSize` + `PM_DockWidgetTitleBarButtonMargin`, the metrics QDockWidget uses for its own), the centred title, the map at the right with a `kGap` before the next dock's buttons, and on macOS the 1 px #bfbfbf separator the native title draws. The bar's height is the native title height computed the way `QDockWidgetLayout::titleHeight` does (taller of button + 2 and the dock font + 2 x `PM_DockWidgetTitleMargin`; 22 px on macOS), and the map shrinks to fit it (about 44x24 scaled, never below 36x20; 37x20 on macOS). TITLEBAR layout compares where the Plate Manager's and the Timeline's content start (±1 px). It uses plain layouts and spacing, no container widgets: the theme paints every `QWidget`'s background, which showed as lighter boxes behind the buttons and map. Presses on the title are ignored and propagate to the QDockWidget, which drags/undocks it, moves it when floating (a custom title bar makes the floating window frameless) and floats/re-docks on double-click; `--platemanager-test` TITLEBAR drag sends those events and checks each. Cards are wide-short in `Row`, narrow-tall in `Column` and `Floating`. The panel **fixes its own extent** to the packed cards and overrides `sizeHint()` to return it.
- **Row:** columns that fit = `rowMaxCols(budget, cardW, kGap)`, 1–4; when the shown cards don't all fit, `arrange` balances the wrap with `balancedRowCols(n, fit)` = `ceil(n / ceil(n / fit))` (4 cards that fit 3 go 2+2, never 3+1). The budget is `MainWindow_Qt::plateRowBudget()`: the window width, less the Timeline's minimum width + `kGap` when the Timeline is docked in the same area with an overlapping vertical extent (side by side). Use the Timeline panel's *effective* minimum, `max(minimumWidth(), minimumSizeHint().width())`: its `setMinimumWidth(360)` exceeds the layout hint (~250), and the hint alone let two cards claim width the Timeline couldn't give up, which forced the window wider. `updatePlateRowBudget()` feeds it, deferred a tick, from `resizeEvent`, both docks' location/float changes and the Timeline's visibility. A row shows **at most two card rows** (`kMaxRowRows`); more scroll (bar always on, its width added to the extent) and the active card is scrolled into view. At 1280 with the Timeline beside it two cards fit per row, so 2x2 / All is a 2×2 block with no scrolling and the strip stays within the old 202 px bottom-dock height (178 px since the header row went: the 22 px title bar, kGapTight grid margins top and bottom, two 70 px card rows and a kGap) (the cap matters below about 1100 px, where one column holds two cards and scrolls). `rowCols` subtracts the grid's side margins from the budget. A row's width ranges from one column (its **minimum**, so the window can narrow and the separator can squeeze the dock) to the full row the budget allows (its maximum and its `sizeHint`); its height is fixed to the placed rows. The columns used are `min(rowCols() from the budget, widthCols() from the panel's actual width)`, and `PlateManager_Qt::resizeEvent` re-places the cards (no rebuild) whenever that count changes, so a dock squeezed by the separator, or by a window resize at an unchanged budget, goes to one column (scrolling) and widening it brings two back. `--platemanager-test` ROW squeeze drags the separator with `resizeDocks` and checks both ways. `pinPlateDock(restoreWidth)` always pins the strip's height; with `restoreWidth` it also gives a row its full width back from a Timeline beside it. Width is restored after a reflow from a layout/mode/budget change, and by `updatePlateRowBudget(dockMoved)` when a dock moved, floated or showed/hid, when the window's budget now holds a different number of columns, or when the window (not the user) squeezed the row. It is **not** restored after a reflow the panel's own resize caused while the window kept its width (`lastReflowFromResize()` with an unchanged `budgetWindowW_`: a separator drag, `rowSqueezedByUser_`), so a squeeze survives window resizes at the same column count; a layout change re-widens it (ROW squeeze kept). Resize bursts coalesce into one deferred update, and nothing is scheduled when the dock is already at full width. The Timeline floor both use is `timelineMinWidth()`. It works with `resizeDocks({plate, timeline}, {w, pair − w})`: resizeDocks spreads a list's total by weight, so the two sizes must add up to what the pair holds now (passing `9999` for the Timeline hands nearly everything to it and leaves the row at its one-column minimum; first-launch `restoreLayout` passes the window width minus the panel's for the same reason), and mid-transition the pair's widths can be stale, so it re-checks up to twice on later ticks. The scroll area has no frame.
- **Column:** fixed width, free height, scrolls; the active card is scrolled into view (`ensureWidgetVisible`, again a tick later).
- **Floating:** a map of the viewport layout (All arranges as 2x2). On `arrangementChanged`, a floating dock `adjustSize()`s to the panel's `sizeHint` a tick later, so it grows *and* shrinks with the layout; a docked one re-runs `pinPlateDock` (below).
- **`syncToViewport()`** reflows only when framing, active plate, mode, shape or row column count changed; otherwise it updates the highlight and the mini-map (int compares). Triggers: `refreshAllCards()` (layout shortcuts, session load, card clicks, viewport edits) and `MainWindow_Qt::onRemoteStateApplied()`, which the tick runs whenever `pumpNetwork()` reports a change (a peer can change the framing mode through `gfcnetworkclient`).
- `--platemanager-test [outDir]` covers modes, arrangement (including the balanced wrap), the title bar (layout, buttons, drag/double-click/floating move, the mode menus), every dock shape, the floating grow/shrink, the Timeline height at 1280 and in a narrow window, and the remote sync. With `outDir` it also saves a 96-shot matrix (bottom/left/right/floating × 1280x800/1920x1080 × 1x1/2x1/1x2/2x2 × Active/Visible/All) and checks each for overlapping or spilling cards, a panel below its extent, and a squeezed Timeline.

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
- **Styling lives in the theme, not on the widget:** the `AspectCropCombo_Qt` QSS rule gives the face the combo fill, border and hover of the card's other combos. The popup keeps the 13 px text (no font override), its caption uses `plateCaption`, and the custom field has a validator for what `aspectFromString` parses (`W:H` or a bare `W`), so a typo can't fall back to the source ratio silently.
- The "original" default is **displayed** as "Source" (and as the frame's native ratio when known) while its **canonical value stays "original"** — kept via the popup list item's `Qt::UserRole`, so selection still sends the file-original sentinel to `aspectFromString`.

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
- **Lane labels and ruler.** Lane labels elide in the middle on a dark chip (they sit over thumbnails and the light loaded fill) and add the offset when it is non-zero. With no track loaded, lane A paints the load hint; it is painted and elided, so it can't widen the dock. The scrubber paints a frame ruler at the smallest step in `{1, 2, 5, 10, 20, 25, 50, ...}` that keeps labels a label-width apart. `kScrubberPad` (8) is the transport row's side margin, so frame 1 of the view, the lane labels and the first transport button share one left edge.
- **Default playback mode is Loop** (`gfcPlaybackManager` ctor uses `LOOPMODELOOP_ID`). The Qt loop combo reflects it via `loopModeIdToComboIdx`.

## 15. Timeline frame thumbnails (filmstrip)

The track rows can render a filmstrip of decoded frames (toggle: `sett.showThumbnails`, default on; transport-bar 🎞 button `transport.thumbnails.toggle` + track right-click item, via `jefe::qt::get/setThumbnailsEnabled`).

- **Captured at decode, not by GL readback.** The live upload path is `gfcFrame::generateTexture(bool captureThumbnail)` (`gfcframe.cpp`). The decoder's CPU buffer (`gfcGLFrameInfo::dataPointer`, **BGRA**, 8- or 16-bit per `info.dataType`) is alive only between `getFrameInfo()` and `releaseMemory()` — the thumbnail is downsampled (nearest, BGRA→RGBA8) into a `GfcThumbnail` member there, before the buffer is freed. The thumbnail rides on the `gfcFrame` into `frames[indexNumber]`; `gfcSequence::getThumbnail(idx)` returns it. The old `gfcSequence::generateTexture(RawFrame*)` is dead code — don't use it.
- **Capture is opt-in + capped.** `gfcSequence::generateTextures` passes `captureThumbnail = sett.showThumbnails && (indexNumber % stride == 0)`, where `stride` caps storage at ~2000 thumbnails/sequence so long clips stay bounded.
- **Bridge:** `getTrackThumbnail(track, frameIndex)` copies the bytes out as `ThumbPixels` (RGBA8) — the widget wraps them as `QImage::Format_RGBA8888` and caches `QPixmap`s keyed `(track<<24)|frameIndex` (dropped on toggle flip and on per-track reload).
- **Layout = natural width, tick-aligned, skip-overlap** (`paintFilmstrip`): a thumbnail is always `stripH × frameAspect` (its natural ratio — never squeezed/cropped). Each loaded frame is drawn centered on its tick x; any frame whose thumb would overlap the previous drawn one is skipped. Sparse → every frame, tick-aligned with gaps; dense → auto-samples and packs. There is no manual density threshold — "min width = natural ratio" IS the threshold. Frame aspect is probed from one decoded thumbnail (16:9 fallback until one exists).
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
- **Column widths (panel-polish E):** Type/Size/Depth are `Fixed` and sized from their text in `LUTPanel_Qt::fitNameColumn` (text + 8 px header padding each side + 4); Name is `Interactive` and takes the rest, never under `kNameMinW` (80, the density test's floor). `ResizeToContents` with a global 80 px section minimum made every numeric column 80 px, which cut names to a few letters in a 240-360 px dock. `fitNameColumn` runs on viewport resize, after `refreshList`, and when a numeric section resizes.
- **Bottom docks put the preview beside the list.** `LUTPanel_Qt::resizeEvent` turns the splitter horizontal when the panel is wider than 2.5 x its height (and at least `kBesideMinW` = 640 px), back to vertical under 1.8 x; `updateContentMinHeight` then takes the larger pane minimum instead of the sum, measured at the browser pane's width.
- **States:** Apply is disabled until a row is selected; applying "(No LUT)" reports "LUT removed from the active plate"; a drop that loads nothing says so and repeats the accepted extensions. The preview's empty page says "Select a LUT in the list to see its curve or cube." The cube canvas carries its camera controls in its tooltip (it has no visible controls).
- **Image-based (.tga) LUTs load via OIIO** now: `gfcReadImageRGB8` (in the OIIO loader) feeds `CubeLUT`'s `IMAGELUT2D` path; the shipped `UnitCube.tga` is a handy identity-cube sanity check. Only 64×64 image LUTs are wired (Nuke 448×448 reports unsupported).
- **Layout direction has hysteresis (density rule, §41).** `LUTPreview_Qt::chooseDirection` picks LeftToRight when width > 1.4 x height, TopToBottom when width < 1.1 x height, and otherwise keeps the current direction, so dragging a dock edge does not make the info/controls section flip back and forth. It is never side-by-side below 368 px wide (`kSideMinW + kGap + kCanvasMinW`); see §41. The side section is clamped to [200, 280] px (`kSideMinW`, `kSideMaxW`), canvases have a 160x120 minimum (`kCanvasMinW`, `kCanvasMinH`) and the name label elides. `LUTPreview_Qt::runDirectionSelfTest` covers the flip, the 368 px clamp and the hysteresis.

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
- **Video export (`VideoEncoder_qt`):** shells out to the **FFmpeg CLI** via `QProcess` (not libav* — keeps the GPL app lean, one codepath on all platforms). Video formats are combo indices ≥ 6 (H.264/H.265/ProRes); they render a temp PNG sequence then encode. **Varying per-frame sizes** (e.g. the Beachball multipart EXRs) are normalised with a `scale=…:force_original_aspect_ratio=decrease,pad=…` filter to the first frame's even-rounded size — h264/h265 need even dims. Progress is parsed from ffmpeg's `frame=` stderr; cancel kills the process. ffmpeg resolution order: `$JEFECHECK_FFMPEG` → QSettings `Render/ffmpegPath` → bundled (`Contents/Resources/ffmpeg` on mac, next to the exe elsewhere) → system PATH.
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

The FX UI is a **single combined "effect controls" panel** for the active plate — `FXParamPanel_Qt` (`src/qt/FXParamPanel_qt.{h,cpp}`), hosted in `fxParamsDock_` (title "FX", **F3**, objectName `dock.fxparams` / menu `menu.window.fxparams` — the old "Dialogs" menu is now Window, §28). The old separate FX browser (`FXStackPanel_Qt`, an available-list + stack-list + Add/Remove/Refresh) and its `fxDock_` (F2 "FX Stack") were **removed** — all FX autoload at startup, so there is no available/loaded-status browser to show. `LUTPanel_Qt` + `lutDock_` (F4) are untouched.

Layout, top → bottom:
- **"+ Add FX"** `QToolButton` (`fxparams.addfx.button`, `QToolButton::InstantPopup`) with a hierarchical `QMenu`. The menu is (re)built lazily on `aboutToShow` from `jefe::qt::getAvailableFXMenu()` → `vector<pair<int fxIndex, string menuName>>`. Each `menuName` is `"Category/Subcategory/Name"`; we split on `'/'`, walk/create submenus for all but the last segment, and hang the leaf `QAction` (carrying `fxIndex` via `setData`) under the last submenu. Triggering a leaf calls `setActivePlate(getActivePlate())` defensively, then `addFXToActivePlate(fxIndex)`, then `refresh()`.
- A one-line **summary** under it (`fxparams.status.label`, plain `#888`): "Plate 1 · 4 effects", or the empty / no-plate state with the next step. Plates are numbered from 1, as in the Plate Manager. (It used to print a 0-based plate and parameter counts the cards already show.)
- A **`QListWidget` of per-FX cards** (`fxparams.list`) in render order. Each card (`fxparams.fxN.card`, a `QFrame` with the `fxCard` property) starts with a 24 px **header** (`.header`): drag handle (`.handle`), a checkable **power toggle** (`makePowerToggle`, objectName kept as `.active.check`: a 24×24 hit target drawn without a box, a 14 px glyph in the accent when on and grey `#808080` when off), the effect name (`.name`: the menuName's last segment, elided, full menuName in the tooltip) and a 24×24 remove button (`.remove.button`). A 24×24 **collapse chevron** (`.collapse.button`, `qticons::chevron`) leads the header: it hides `.body`, the one widget holding every row below the header, so a collapsed card is just its header (handle, power and remove still work), and `relayoutCards()` gives the list item the new height. Collapsed cards live in `collapsed_`, keyed by (plate, instance id, content hash), so they stay collapsed through rebuilds for the rest of the run; the state is not saved in sessions (`--fx-panel-test` "collapse"). The body follows the `.jfx` layout:
  - The panel maps each `FXParamMeta` to an `fxui::Item` (`FXParamType` → `fxui::Kind`, style already resolved by the bridge) and calls `fxui::layoutRows(items, groups > 1)` — every bundled effect has one group, so the italic group heading (`.group.<name>`) only appears when an effect has several.
  - **Slider row** → one `FXSliderRow_Qt` across the card (label column, scrub field, soft-range slider, reset dot). The slider track is capped at 320 px (a trailing stretch takes the rest), so a bottom dock does not stretch it across the screen. `relayoutCards()` sizes the label column per card on every list resize: the longest label when the slider keeps its minimum width, else narrower with elided labels (full text in the tooltip), never over 45 % of the card.
  - **Column row** → a flow line holding exactly one labelled non-float control (bool, choice / texture, cube / 1D-LUT picker, read-only value) is built straight into the card instead of a flow host: `makeLabelledRow(..., column=true)` puts its label in the same right-aligned label column (sized and elided by `relayoutCards()` with the slider labels, `columnLabels_` beside `sliderLabels_`), so the control starts where the slider rows' value fields start; a combo stretches up to 320 px, the slider cap. A card with no sliders sizes the column from its column-row labels alone. Lines with several controls stay packed flow rows so they can wrap.
  - **Flow row** → a host `QWidget` with `FlowLayout_Qt(hSpacing kGap, vSpacing kGapTight)` holding knobs (`FXKnob_Qt`), fields (`FXFieldEditor_Qt`), bools (label + `QCheckBox`), choice / texture / cube / 1D-LUT pickers (label + `QComboBox`, sized to a short minimum) in order, sharing a line between the file's `newLine`s and wrapping when narrow. A `spacer` is an empty 24×24 widget. Because flow rows wrap, each list item's height is `card->heightForWidth(viewport width)`, recomputed in `relayoutCards()` on viewport resize.
  - Float styles: Slider (default), Knob, Field — `makeFloatEditor(p.style, spec)`; the soft range, step, default and the file's label colour go in `FXEditorSpec`.
  - **One look for row and header tools:** collapse, power, remove and the slider reset all use `jefe::qt::kFXBareToolStyle` (`FXParamEditors_qt.h`): no box at rest, the theme hover fill, the accent border on focus. The reset button draws `qticons::resetDot(modified)` (grey ring at default, accent dot when modified; state in its `modified` property, which `--fx-editors-test` reads) instead of the old Unicode ○/● text, and its tooltip names the default. Header accessible names carry the effect name ("Collapse Gamma", "Gamma on", "Remove Gamma").
  - **Keyboard:** a focused value field nudges by one step with Up/Down (Shift: a tenth of a step), besides Enter/F2 to type.
  - **Contrast floor on the card fill (`#2b2b2b`):** secondary text there is `#9a9a9a` (group headings, "No 3D LUTs loaded"); `#888` is under 4.5:1 on the card and only used on the window colour. The slider/knob unfilled track is `#555555`.
  - **Reset and modified marking:** float editors carry their own reset dot / "Reset to default" context menu and turn the label `#d4771e` while `fxui::isModified`; every non-float row (bool, choice/texture, cube/1D-LUT pickers, read-only value) gets `attachResetMenu` on the row and the same accent label. Label colour: accent when modified, else the file's colour when not white (`fxui::isWhite`), else the theme. The theme paints every plain `QWidget` with the window colour, so the card's own containers get the `fxClear` property and a `*[fxClear="true"] { background: transparent; }` rule on the card.
  - **Object names:** `fxparams.fxN.param.<varName>.row` is the param's editor widget, with leaves `.label`, `.field`, `.slider`, `.reset`, `.knob`, `.check`, `.combo`, `.texture`, `.cube`, `.lut`, `.value` (see `tests/ui/jefecheck/locators.py`).

Wiring (all through `jefe::qt::*`, TU-safe per §1):
- power toggle → `setFXActiveOnPlate(plate, idx, on)`; remove → `removeFXFromPlate(plate, idx)`; param edits → existing `setFXParamValueOnPlate(...)`. Every card write finds `idx` **at write time** with `fxIndexOfInstanceOnPlate(plate, instanceId)`, never the index the card was built with: while a drag holds off a rebuild, a peer or the viewport can insert an FX in front, and a stale index would land the drag on another copy of the same effect (`--fx-panel-test` "drag writes follow the instance").
- **Texture params** (`FX_GUI_TEXTURE`, e.g. the two inputs of a Comp/Add) are a `QComboBox` source picker with fixed options **Previous / Track A / Track B / Track C / Track D** — mirroring the FLTK `Fl_Choice` in `fxcontrolwindow.cpp`. The stored value is the option index; `gfcFX::bind()` maps `0 → previousTexID` (prior pass's FBO result), `1..4 → trackManager.getSequence(value-1)`. Wired exactly like the `Choice` combo (same `setFXParamValueOnPlate` + `viewportRepaintRequested`), and shares its fast-path value-update branch.
- **Cube / LUT params** (`FX_GUI_CUBE` = 3D LUT, `FX_GUI_LUT` = 1D LUT; e.g. the Color/3D LUT and Color/1D LUT FX) are a `QComboBox` LUT picker fed by `jefe::qt::getCubeLutChoices()` / `getLut1DChoices()` → `vector<pair<int globalLutIndex, string name>>` (from `lutManager.get3DLutNames()` / `get1DLutNames()`). **Key gotcha:** the combo DISPLAYS lut names but the stored param value is the **global lutManager index, not the list position** — `gfcFX::bind()` reads `getLUT(value).texture3D/.texture1D`. So each item carries its global index in `Qt::UserRole`; selection writes `itemData(v)`, and both the initial set and the fast-path update locate the item whose `itemData == value` (not `setCurrentIndex(value)`). Empty list (no LUTs loaded yet) renders a "(no 3D/1D LUTs loaded)" label instead of an empty combo; a later full rebuild picks them up. This matches the FLTK `Fl_Choice` that matched the current LUT by name.
- **Drag-to-reorder:** the list is `QAbstractItemView::InternalMove`. Editors inside the cards keep their own mouse events because the field, slider, knob, check and combo *accept* presses while the handle, labels and empty card area *ignore* them and the press propagates to the list viewport, which starts the drag. Reorder detection uses a `QListWidget` subclass `FXReorderList_Qt` that overrides `dropEvent`: it snapshots each item's stashed stack index (`Qt::UserRole`) **before** and **after** the base `dropEvent`, derives the single `(from, to)` move (compare first/last differing positions; up-move when `after[lo]==before[hi]`, else down-move), and emits `itemsReordered(from, to)`. The panel calls `moveFXOnPlate(plate, from, to)`. (We override `dropEvent` rather than listen to `rowsMoved` because `QListWidget` InternalMove drops don't reliably emit `rowsMoved` across Qt versions, and `setItemWidget` items get destroyed/recreated on the move anyway.)

**Repaint:** the panel emits `viewportRepaintRequested()` after every stack-changing edit (add/remove/reorder/active-toggle/param edit); MainWindow connects it to `viewport_->update()`. Necessary because the idle playback tick (`needsPlaybackTick()` gate) skips repaints when nothing is playing, so a stack mutation otherwise wouldn't show until the next viewport mouse-move. The bridge mutators already call `plateManager.setChanged()` (§3 FX equivalent).

**Refresh fast path and the drag guard:** `plateStateChanged` fires per viewport mouse-move and during playback, so `refresh()` must stay cheap. The fingerprint is the active plate plus the list of `(instanceId, hash)` pairs (`FXMeta::instanceId`, `FXMeta::hash` = the effect's content hash). Ids alone are not enough: a favourite, session, `.fxs` or peer stack loaded through `setFXStack` can reuse ids for different effects; removing an FX and adding another with the same name also rebuilds. An unchanged fingerprint walks `refreshValuesOnly()`: cached values gate every write (§5c), float editors get `FXParamEditor_Qt::setValue` (which **ignores the editor being dragged or typed in** — `isInteracting()`; the cache stays stale then so the next refresh syncs it), bool/combo writes are signal-blocked. A changed fingerprint while any editor `isInteracting()` does **not** rebuild: a 50 ms retry timer tries again after the drag/edit ends. Rebuilds never run inside an editor's signal (the scrub field commits from `focusOutEvent`): remove, reorder, bool/combo edits and context-menu resets call `scheduleRefresh()` (queued), and the list releases card widgets with `deleteLater`. `attachResetMenu` uses `QMenu::popup` rather than `exec`, so no nested event loop can delete a card under an open menu. Proof: `--fx-panel-test <image> [shotDir]` (FX-PANEL lines; `shotDir` also saves PNGs of the dock left 250/360 px, bottom and floating 600 px, plus `effects/` with one card per loaded effect at defaults in a 300 px left dock). It shows the panel and the dock in a real window, so it needs a display and does not run in headless CI. `--ui-density-test` checks this dock with BCS, Fun, Convolution 3x3 and Chroma Key (Blue) on plate 0, and `dock.fxparams` is no longer in `kDensityDeferred`.

**Bundled effect styles:** every `type="float"` widget in `src/FX/*.jfx` names its `style` (slider / knob / field) and, where the hard range is not the useful one, a `softMinimum`/`softMaximum`; `--fx-ui-test` fails ("bundled floats styled", "bundled defaults inside soft range") if one is missing or its default is off the slider. Editing a `.jfx` changes its content hash, so sessions saved before still find the effect by menu name (the name fallback in `gfcFXStack::loadStackFromNode`); `--fx-test` loads such a session (BCS, PCC, Convolution 3x3 with their old hashes) and checks every value (FX-OLD-SESSION lines).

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

**Card pattern (mirrors FX panel §23).** `PlaylistPanel_Qt` hosts a `QListWidget` (`playlist.list`) whose items are `PlaylistItemCard` custom `QWidget` widgets set via `setItemWidget`. Each card shows an index column (`playlist.card.<i>.index`: the 1-based number, or the accent play glyph on the loaded item), a name label (`playlist.card.<i>.name`), a chevron (`playlist.card.<i>.chevron`) that collapses/expands the per-track detail section, and a per-card remove button (`playlist.card.<i>.remove`). The card widget itself is `playlist.card.<i>`. Expanded detail rows are rebuilt from `jefe::qt::getPlaylistItemDetail(index)` — two rows per loaded track: the file name (Compact vs Full-paths toggle, middle-elided) and then range, scale, filter, crop and bit depth. Cards connect `loadRequested` → `loadRow`, `removeRequested` → `removePlaylistItem` + `refreshList`, `toggleExpandRequested` → collapse the previously expanded card then expand the new one.

**`PlaylistTrackDetail` POD boundary.** The panel TU (`PlaylistPanel_qt.cpp`) does not include any rendering-chain manager headers. It reads per-item detail exclusively via `jefe::qt::getPlaylistItemDetail(int index)` → `std::vector<PlaylistTrackDetail>` (declared in `SequenceLoadBridge_qt.h`). `PlaylistTrackDetail` is a plain POD struct (filename, range, scale fields); the bridge TU (`SequenceLoadBridge_qt.cpp`) fills it from `playlistManager` + `trackManager` calls. This keeps the glad/QOpenGLWidget header-clash boundary (§1) intact.

**Auto-advance one-shot latch.** ONCE playback mode (`LOOPMODEONCE_ID`) clamps `currentFrame` at the end limit and leaves `isPlaying()` true — the engine never self-stops. Auto-advance is edge-detected in `tickPlaybackTiming()` (`SequenceLoadBridge_qt.cpp`): when current frame transitions from a non-end value to the end limit while playing ONCE-forward, the file-static `gPlaylistAdvanceLatch` is set to `true`. The latch is a one-shot: `consumePlaylistAdvanceSignal()` returns `true` and resets it atomically. `MainWindow_qt.cpp`'s idle tick calls `consumePlaylistAdvanceSignal()` and, if set and the playlist panel exists, delegates to `PlaylistPanel_Qt::advanceToNext()` which selects the next row and calls `loadPlaylistItemAndPlay`. The helper `playlistEffectiveEndLimit()` (anonymous namespace in `SequenceLoadBridge_qt.cpp`) mirrors the engine's private `gfcPlaybackManager::getEndLimit()` using only public accessors (`getLoopPriority`, `getFirstLastLoaded`, `getLastLastLoaded`, `getOutPoint`). **Maintenance note:** if the engine's end-limit boundary logic changes, `playlistEffectiveEndLimit()` must be updated to match. **Stills limitation:** auto-advance requires a frame transition into the end limit, so single-frame/still items do not auto-advance — a clip already clamped at its end (frame == end from the first tick) never triggers the edge-detect, and the latch is never set.

**Load path distinction.** `loadPlaylistItem(int index)` is the manual load path (double-click / Enter key / card `loadRequested` signal) — loads tracks without resuming playback. `loadPlaylistItemAndPlay(int index)` is the auto-advance path — loads tracks then calls `startPlayFwd()` to resume forward playback immediately. Never substitute one for the other.

**Reorder: DropOnly + buttons/keyboard; no in-list drag.** The list's drag-drop mode is `QAbstractItemView::DropOnly` (not `InternalMove`) — in-list drag reorder is intentionally disabled because a `QListWidget` InternalMove would reorder the visual rows but not the backing `playlistManager` vector, silently diverging. Reorder is implemented via the ↑/↓ toolbar buttons and `Shift+↑` / `Shift+↓` keys, each calling `movePlaylistItemUp`/`movePlaylistItemDown` then `refreshList`. Cards carry **no drag handle** (panel-polish E removed it: a grip that does not drag is a false affordance). External file drops (Finder/Explorer → list) are accepted via a `QEvent::DragEnter` / `QEvent::DragMove` event-filter that calls `de->acceptProposedAction()` for URL payloads — necessary because `DropOnly`'s model rejects URL mime by default and would suppress the `Drop` event. Drop routing: a `.jpl` file calls `loadPlaylistFile` (replaces the whole list); a media drop on an existing card calls `appendTracksToPlaylistItem`; a media drop on an empty area calls `addPlaylistFiles`.

**States and empty hints (panel-polish E).** Remove / Move Up / Move Down / Clear / Save follow the selection and the item count (`updateActionButtons()`, called from `refreshList()` and `currentRowChanged`); Loop is enabled only with Auto-advance (only `advanceToNext()` reads it) and the scale combo only with Scale override. The selection is drawn by the QSS rule `QListView[cardList="true"]::item:selected` (accent outline on the `#2e2620` tint): a solid orange fill sits under the cards' light text. Secondary text (index, detail rows, status) uses `QLabel[listSecondary="true"]`, never an inline `setStyleSheet` (an inline sheet on a label also resets its transparent background). The detail container carries `cardDetail` so the theme's `QWidget` fill does not paint a strip behind it.

**Empty hints: `jefe::qt::ui::EmptyHintView<View>`** (`src/qt/EmptyHintView_qt.h`) paints a centred, wrapped hint in an item view's viewport while it has no rows, and sets it as the accessible description. It is painted, not a child `QLabel`, because the UI tests count the list's accessibility children (`test_playlist_starts_empty`), and a child label would count as an item. Used by the playlist list and the Notes tree (`setEmptyHint("")` hides it).

**Notes dock (same pass).** The status line is `Plate N · <k notes in r rounds | no notes | no media>`; the tree's empty hint says the next step. Round rows are numbered (`notesForPlate` is most-recent first, so round = count − index), bold, with `qticons::lock()` when locked; note rows lead with the frame (`Frame 12 · Arrow · author`) and show the note colour as an icon swatch, not as the text colour (a dark note colour failed contrast on the list). `itemActivated` (Enter) jumps like a click; Delete/Backspace on the tree removes the selected note when Remove is enabled. The Lock button's tooltip says why it is disabled (guest, or nothing to lock).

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

**Layout (panel-polish E).** Each page sits in a frameless `QScrollArea` (`preferences.page.<title>`, vertical scrolling only, never narrower than its form), and the dialog opens tall enough for the longest page up to 90% of the screen, so nothing scrolls at the default size but a short screen or a large UI scale still reaches every row. Pages group their rows under form headings (`sectionHeader()`, theme `QLabel[formSection="true"]`: muted semibold with 8 px above). Value fields share a 112 px minimum width so their right edges line up. Dependent rows are disabled with their label when their switch is off (Text: the shadow rows). The Search Paths list elides paths in the middle with the full path as the item tooltip, shows an empty-state hint while empty, and Remove is enabled only with a selection.

## 28. Menu / shortcut / on-screen-help cleanup (JEF-17)

The FLTK→Qt port left docks reachable from two menus (the newer View toggles *and* a legacy "Dialogs" F-key menu), with Remote/Render also duplicated into File, and the on-screen help overlay was stale FLTK text with no key binding. The cleanup (`MainWindow_qt.cpp` `buildMenuBar`/`buildDocks`, `gfcplatemanager.cpp`):

- **Menu bar is File · View · Window · Help.** The legacy **"Dialogs" menu** became "Panels" in this cleanup and was later renamed **"Window"** (`menu.window`, owner's call: the macOS/Windows convention). Because macOS users expect the Window menu to hold Minimize/Zoom/Bring All to Front, those three are added at its bottom on macOS only (`#ifdef Q_OS_MACOS`; `menu.window.minimize` `Cmd+M` → `showMinimized()`, `menu.window.zoom` toggles `showMaximized()`/`showNormal()`, `menu.window.bringalltofront` raises and activates every visible top-level window). Check at runtime that there is exactly one Window menu (no macOS auto-Window duplication).
- **Window** is the single home for every dock: the **dock `toggleViewAction()`s** (checkable, checkmark tracks visibility), each with an F-key (`F2` Plate Manager, `F3` FX, `F4` LUTs, `F7` Notes, `F8` Timeline, `F9` Playlist), plus **Remote Session… (`F5`)** and **Render… (`F6`)** launchers and **Hide Controls (`Ctrl+Alt+F`)**. `--platemanager-test` WINDOW menu checks that the menu exists, that its 8 panel actions all have shortcuts, and that no two menu-bar actions share a shortcut. Showing a dock also `raise()`s it (via `QAction::toggled`). The old duplicate Render/Remote entries were removed from **File**.
- **`windowMenu_` is a stored member** populated in `buildDocks()` (after the docks exist), replacing the old fragile "find the View menu by title-string match" lookup.
- **View** is display + active-plate transforms: Fullscreen, Histogram, Status Bar, CC Favorites, then **Fit `F` / Flip `V` / Flop `M` / Text `T` / Reset Plate `Ctrl+R` / Reset CC `Shift+R`** — these were previously keyboard-only `QShortcut`s. Each is now a **View `QAction` that OWNS its shortcut** (`setShortcutContext(Qt::ApplicationShortcut)` so it still fires when a dock is floating). The **"all-plates" variants** (`Shift+F`, `Shift+V`, `Shift+M`, `Alt+T`, `Ctrl+Alt+R`, `Shift+Alt+R`) stay as standalone ctor `QShortcut`s (no menu entry). **Do not** also leave a `QShortcut` for a key a menu action owns — the duplicate binding is an "ambiguous shortcut" that misfires.
- **Bare `H` now toggles the on-screen help overlay** (`Help → Toggle On-Screen Help`, `menu.help.onscreen`, ApplicationShortcut). **Flop moved off `H` to `M`/`Shift+M`** to free it (flip/flop also have per-Plate-Manager-card toggle buttons, so the keys are a convenience, not the only path). Verified: typing `h` into a dialog text field does *not* trigger help (Qt's `ShortcutOverride` lets the focused editor claim printable keys).
- **The help overlay text** (`helpMessage`, `gfcplatemanager.cpp` ctor; it has a WINDOW MENU section listing F2–F9) was rewritten to match the real Qt bindings and must be kept in sync with `bindPlateAction`/`bindLayout` (MainWindow ctor), `GlViewport_Qt::keyPressEvent` (playback/in-out/track), and the viewport mouse handlers (pan/zoom/CC-drag/remote-pointer). The dead empty `gfcPlateManager::drawHelp()` stub is unused.
- **The overlay writes `Mod+` for `Qt::CTRL` keys** and the constructor swaps in `Cmd+` on macOS and `Ctrl+` elsewhere (fullscreen shows `F11 or Cmd+Ctrl+F` on macOS, `F11` elsewhere), so it names the keys on the keyboard. It also lists the File shortcuts and Notes Overlay (`N`). Plain words, not `LMB`: "drag", "Alt+click".
- **Locators**: `tests/ui/jefecheck/locators.py` gained `MENU_VIEW_FIT/FLIP/FLOP/TEXTMODE/RESETPLATE/RESETCC` and `MENU_WINDOW_*` (formerly `MENU_PANELS_*`). On macOS these objectNames don't reach the AX tree (menu items show as `qt_itemFired:`), so tests drive menus by their **keyboard shortcut** — which is why accurate, non-colliding shortcuts matter.

## 29. Shared icon factory (`qticons`) — JEF-19

The app ships **no icon asset files** and uses no `.qrc` resources; every icon is drawn with `QPainter`. The one `QStyle::standardIcon` use is deliberate: the Plate Manager dock's custom title bar (§11) draws its close/float buttons from `SP_TitleBarCloseButton`/`SP_TitleBarNormalButton`, the icons QDockWidget's native title buttons use, so they match the other docks. JEF-19 promoted the pattern that lived privately in `PlateCard_qt.cpp` (`makeMirrorPixmap`/`makeMirrorIcon`/`makeIconToggle`) into a shared module, `src/qt/qticons.{h,cpp}` (`namespace jefe::qticons`):

- **`make(PaintFn, side=16)`** renders a glyph painter onto a **2×-DPR** transparent pixmap and returns a **dual-state** `QIcon`: light glyph `0xE0E0E0` for `QIcon::Off` (normal dark-theme button) and the accent glyph `0xD4771E` for `QIcon::On` (the theme's `:checked` fill is a dark accent tint `#2e2620` with an orange border, so a dark On glyph would vanish; it was `0x1A1A1A` when the fill was solid orange). Non-checkable buttons just use Off; checkable ones (play/pause, filmstrip, Flip/Flop, the FX power toggle) get the correct contrast when checked. This is the same fixed-dark-theme + orange-accent model as the original — **not** a system light/dark query.
- **`makeIconButton(parent, icon, tooltip, accessibleName, checkable, text)`** builds a compact `QPushButton`; a tooltip is mandatory (icon-only buttons are unusable without one). Icon-only → `jefe::qt::ui::makeIconButton` metrics (24×24, 16 px glyph, `WA_LayoutUsesWidgetRect`, §41); with `text` → icon+label with padding. An empty `accessibleName` falls back to the tooltip, so pass the old label explicitly.
- **Named glyph getters** (`add`, `addFiles`, `remove`, `trash`, `up`, `down`, `chevron(bool)`, `dragHandle`, `rewind`, `stepBack`, `play`, `pause`, `stepForward`, `fastForward`, `filmstrip`, `refresh`, `folder`, `save`, `check`, `send`, `recent`, `power`, `lock`, `unlock`, `pencil`, `arrowTool`, `boxTool`, `textTool`, `copy`, `resetDot(bool)`), each a small painter routine in the `.cpp` anonymous namespace.
- **`lockToggle()`** is the one icon whose states draw *different* glyphs: Off = light open padlock, On = accent closed padlock. Use it on a checkable button whose checked state *is* the locked state (the Notes Lock Round button).

**Applied across (full sweep):** Playlist toolbar + per-card buttons (icon-only, the garbled-glyph fix), Timeline transport (`⏮|◀▶▶|⏭` + two-state play/pause + filmstrip toggle), FX `+ Add FX` / per-FX remove, LUT Apply/Refresh, and dialog `Browse…` / Prefs Add-Remove / Remote Send / TrackStrip Recent. **Left as text:** the plate `RGB/R/G/B` channel button (it's a *state label*), color swatches, combos, checkboxes, and `Done`/`Cancel`/`Render` primary buttons. Every touched button carries a tooltip. **All existing `objectName`s were preserved** (tests depend on them); the icon is set on the same widget.

**When a button is an icon button (panel-polish D).** In a dock, a button is icon-only when its action has a standard glyph that reads without a label: add, remove, delete/clear, duplicate, reset, browse/open folder, load, save, copy, refresh/reload, move up/down, collapse/expand, settings, play/stop and the transport, lock, link, and drawing tools (pencil, arrow, box, text). Every icon-only button:
- is built with `jefe::qticons::makeIconButton` or gets `jefe::qt::ui::makeIconButton` (24×24, 16 px icon), never a hand-set size;
- has a tooltip that names the action and its shortcut when one exists ("Remove the selected item (Delete)", "Play / Pause (Space)");
- keeps its old label as `setAccessibleName` (UI tests read it as the AX title; where a test already asserts a more specific accessible name, such as `"Refresh LUT list"`, that name stays);
- keeps its `objectName` unchanged.

A button **keeps its text** when an icon would be ambiguous (Remote Host/Join/Leave/Admit/Deny/Sign out/New…, the plate card's Color popup and RGB channel state, collapsible section headers), when it shows a value (the plate transform button's zoom face), or when it is a panel's main action and there is room for the label (LUT "Apply to active plate", FX "Add FX", "Load All" in the Load Sequence Manager). Modal dialogs keep text buttons unless the button sits in a cramped row; the Load Sequence Manager's track strips are cramped (four strips share the dialog), so their Browse/Reload/Unload are icon-only.

`CollapsibleSection` (the Remote dock's Connection log) uses the same `qticons::chevron` as the FX cards, in the light glyph for both states, and its header takes Tab focus (Space toggles) with an accent underline when focused.

Converted in panel-polish D: Playlist toolbar (accessible names restored to the old labels), LUT Refresh, Notes tools (Freehand/Arrow/Box/Text) + Lock Round (checkable `lockToggle`) + Remove Note, Load Sequence Manager strip Browse/Reload/Unload & Clear, Remote cloud-code Copy (both) and chat Send. Timeline transport tooltips gained their shortcuts.

New `.cpp` files are picked up by CMake's `file(GLOB src/qt/*.cpp)` — re-run `cmake -B build` after adding one so the glob re-evaluates.

**Tooltip and label copy (panel-polish E).** A tooltip that names its control reads `Name: what it does` with a colon, never `Name — description` with an em dash; a plain sentence is fine when the control's label already names it. Form labels have no trailing colon (Preferences, Render, System Specs). An empty state says what the list is for and what to do next, and an error names the problem and the way out (the Render FFmpeg message names `JEFECHECK_FFMPEG` and `PATH`; there is no Preferences field for it).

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

## 41. Density rule (24 px)

One density for every dock and dialog: **13 px text, 24 px controls, 4/8/12 px spacing, 16 px icons.** The numbers live in `src/qt/UiMetrics_qt.h` (`jefe::qt::ui`): `kFontPx=13`, `kControlH=24`, `kGapTight=4`, `kGap=8`, `kGapGroup=12`, `kIconPx=16`.

- **QSS content-box arithmetic.** `jefecheck_dark.qss` sets a 13 px base font and gives buttons, combos, line edits and spin boxes `min-height`/`max-height: 22px` on the *content box*, plus a 1 px border each side: 22 + 2 x 1 = **24**. Change one without the other and every control drifts off 24.
- **Don't `setFixedHeight` a control, and don't set per-widget fonts or sizes. Let the QSS size it.** Icon-only buttons (which buttons qualify: §29, "When a button is an icon button") are the exception and use `jefe::qt::ui::makeIconButton(QAbstractButton*)` (fixed 24x24, 16 px icon, `WA_LayoutUsesWidgetRect`, and the `iconOnly` property, which the QSS rule `[iconOnly="true"] { padding: 0; }` uses so the theme's `QToolButton` side padding does not shrink the glyph to 10 px). It is not `jefe::qticons::makeIconButton(parent, icon, tooltip, ...)` (§29), which creates a new `QPushButton` with an icon and tooltip; the two share a name only.
- **Don't fix the width of a combo or spin box either.** Its `sizeHint` covers the widest item or the widest value of its range (the checker compares against it); use `setMinimumWidth` for a floor, as the timeline frame spins do for 5 digits.
- **Helpers in `UiMetrics_qt.h`:** `applyRowMetrics` (zero margins, `kGap`), `applyGroupMetrics` (12 px margins, `kGap`), `makeIconButton`, `useWidgetRect` (for text buttons and check boxes inside `FlowLayout_Qt` or beside fields: sets `WA_LayoutUsesWidgetRect` and a 24 px minimum height, because macOS `QPushButton`/`QToolButton`/`QCheckBox` otherwise report a layout rect that differs from the painted one, so they paint ~2 px low or overlap their neighbour), and `keepMinHeightForWidth(host)` (below).
- **`kDensityExemptProperty` (`"jefeDensityExempt"`).** A widget with this dynamic property set to true is skipped by the checker with its whole subtree (GL canvases, custom-painted widgets). A label or combo that elides by design sets `kDensityElidedProperty` (`"jefeElided"`) instead, which opts it out of the `hclip` rule only.
- **`FlowLayout_Qt`** wraps rows at narrow widths and centres each line's items vertically on its tallest item. `setStretchItems(true)` is opt-in (default off) and shares each finished line's spare width among its items.
- **Wrapped rows in short docks: `keepMinHeightForWidth(host)`.** A dock (and a splitter) sizes from `minimumSize()`, which ignores height-for-width, so a short dock squeezed a two-line flow row into one line's height and the lines overlapped. The helper installs an event filter that sets the host's minimum height to `layout()->totalHeightForWidth(width())` on resize/layout request, only when it changes. It is on the timeline transport host, the playlist button/option rows and the notes tool/style/action rows. Don't also give the panel a fixed `setMinimumHeight`: an explicit minimum overrides the layout's, which is how the playlist and notes docks were squeezed before. Use the helper rather than a scroll area per panel (the LUT dock scrolls for its own reasons, below).
- **Dense-list exception:** playlist cards use `kGapTight` card margins and spacing (not `kGapGroup`) so a list of cards stays compact; their name and detail rows elide (middle and right) with the full text in the tooltip, and the list re-lays its rows on resize (`QListView::Adjust`) so cards narrow with the dock.
- **The global `QToolButton` rule in the QSS also styles Qt-internal tool buttons** (the line edit clear button, tab-bar scroll arrows). Plans B (Plate Manager) and D (Remote), which add tab bars and clearable line edits, should check those internals, not only their own buttons.
- **Dock minimum widths:** Timeline 360, LUTs 240, FX 240, Playlist 220, Notes 220, Remote 300.
- **The theme is compiled in.** `applyDarkTheme` (`main_qt.cpp`) looks for `theme/jefecheck_dark.qss` next to the binary, then in the source tree, then falls back to `:/theme/jefecheck_dark.qss` from `src/qt/theme/theme.qrc`. Bundles built outside the repo find neither file path, so without the qrc copy they ran with no theme at all. Edit the `.qss`; the qrc embeds the same file.
- **Arrows are PNGs from the qrc.** Combo and spin-box arrows are `image: url(:/theme/chevron-down.png)` / `spin-up.png` / `spin-down.png` (with `@2x` and `-disabled` variants, all listed in `theme.qrc`). Qt does not support the CSS border-triangle trick; it drew a grey bar. PNG, not SVG, so no `qsvg` image plugin is needed (the Linux CI installs only `qt6-base-dev`).
- **Shell rules (panel-polish E).** Buttons, check-box indicators and item views show keyboard focus with the dim accent border `#a8631f` (the text fields' focus colour; a checked button keeps its brighter `#d4771e`). A widget's own style sheet still wins, so a panel that styles its buttons locally keeps its own look. Other theme hooks: `QLabel[tone="hint"|"warning"|"error"]` for secondary and problem text, `QLabel:disabled` greys a label with its field, `QMenu::item:disabled`, and `QProgressBar[state="done"|"stopped"]` plus `[thin="true"]` (the Render dialog's bar: no text over the chunk, the status line carries it). Rich-text links take the palette's `Link` colour, set to the light accent `#e8b884` in `applyDarkTheme`. Don't hard-code colours in a widget for these.

**The checker** (`src/qt/UiDensityCheck_qt.{h,cpp}`) enforces rules `height`, `square` (icon-only buttons), `font`, `overlap`, `clip`, `textclip`, `hclip` and `valign`:
- `hclip`: a push/tool button, check box or radio button, or non-wrapping plain label whose text needs more width than it has; a spin box narrower than its `sizeHint` (the widest value of its range); a combo narrower than its `sizeHint`, unless it uses `AdjustToMinimumContentsLengthWithIcon` or carries `kDensityElidedProperty`.
- `valign`: items on one `QHBoxLayout`, or one line of a `FlowLayout_Qt`, whose vertical centres differ by more than 1 px (items taller than 36 px, such as multi-line labels and lists, are skipped).
- Item views are walked through the widgets they host (`setItemWidget`/`setIndexWidget`: playlist cards and FX cards today, Remote participant rows later); the view's own scroll bars, header and editors are not. A hosted widget wider than the viewport is a `clip`.
- `runDensityCheckerSelfTest` proves each rule fires on a known-bad fixture (`tall_button`, `icon_not_square`, `point_font`, `overlap`, `clip`, `textclip`, `hclip_button`/`_label`/`_combo`/`_spin`/`_check`/`_radio`, `valign_hbox`, `valign_flow`, `item_widget`, `item_widget_wide`) and stays quiet on the matching good ones (`exact_button`, `square_with_text`, `exempt`, `hidden`, `hclip_label_elided`, `hclip_combo_mincontents`/`_elided`, `valign_flow_centred`). The checker has no panel dependencies; panel-specific self-tests (`LUTPreview_Qt::runDirectionSelfTest`) are called by the harness.

**`--ui-density-test [outDir]`** (`MainWindow_Qt::runHeadlessUiDensityTest`) prints `UI-DENSITY <surface> PASS|FAIL|DEFERRED` plus one indented line per violation, then `UI-DENSITY RESULT PASS|FAIL n` (exit 0/1). With `outDir` it saves a PNG per surface. Matrix:
- Docks: Timeline, Playlist, Notes, LUTs, FX, Plate Manager, Remote, each in Bottom, Left and Floating placement at 1280x800 and 1920x1080 main-window sizes. Side-dock widths are the minimum, 1.5 x minimum, and a requested 120 (which the dock clamps to its minimum, so it repeats the minimum case). Two more Left placements at minimum width share the area with a second dock split below (Notes, or Playlist when Notes is under test): `LeftShared` at the default height and `LeftShort` resized to 240 px tall (the dock stops at its content's minimum height; the line `short-dock note` says how tall it got). Their labels and PNG names add `h<height>`.
- The playlist is seeded with one item (a generated PNG) and Compact off, so expanded cards (header and detail row) are checked; the item is removed and Compact restored afterwards.
- Dialogs: Load Sequence Manager (default, min, long path, long estimates), Preferences (every section), Render (every format in the format combo, so each quality page is checked at default and minimum size), System Specs, About (`makeAboutBox`), Export Review Package (`dlg.package`, idle).
- The Remote dock is also checked in its two `--ui-preview` states, left-docked at its minimum: the host's lobby with Admit/Deny rows and the joiner's knock card (`dock.remote lobby|knock`). Compute the width after `refreshConnectionState()`: the preview shows the connect forms until the state hides them, and a minimum read before that is too wide. The preview blocks the group write-through, so it never saves its sample values into a session group.
- Extra per-surface assertions: Timeline transport has no overlaps (a missing or hidden F/In/Out spin is a failure) and the tracks area is at least 96 px; the LUT list exists and its Name column is at least 80 px; the Load window has no horizontal scrollbar at its minimum.
- A failing self-test is reported (`UI-DENSITY selftest FAIL`) and counted, and the surfaces still run.
- **Deferred list (`kDensityDeferred`):** empty. A surface on it reports violations as `DEFERRED` without failing the run. The Plate Manager plan removed `dock.platemanager`; `dock.fxparams` left with the FX parameter plan (the run seeds plate 0 with BCS, Fun, Convolution 3x3 and Chroma Key (Blue) before checking it, §23); `dock.remote` left in panel-polish E.
- **Panel-scoped stylesheets add, they don't resize.** The Remote dock's `kRemoteStyle` once set 11 px buttons and 6 px field padding, which made 36 px fields. A panel stylesheet may add colours, weights, borders and radii (section labels, accent/danger buttons, cards); font sizes, paddings and heights come from the theme. Primary buttons there use the theme's orange hint (border `#8a5a2a`, text `#e8b884`), so they don't read as checked.
- **Load Sequence Manager strips:** header row = track name + the estimates (muted, `Ignored` width, elided to what the name leaves); file row = path, Browse, Recent, then Reload, Unload a `kGap` apart; settings row = a flow of From, To, Scale, Depth, Layer, Crop. The estimates show `–` until a path is set (an empty track still reports a 1..1 range). Error text in the strips, the Remote dock and the package dialog is `#e0836c` (5.9:1); the theme's `#d44b4b` is 4.0:1 on the strip background.
- Run scaled with `QT_SCALE_FACTOR=1.5` to check DPR handling; headless Linux needs `QT_QPA_PLATFORM=offscreen`.

**LUT dock scrolls when short.** `LUTPanel_Qt` puts its vertical splitter (browser pane, preview pane) in a `QScrollArea` (`lut.scroll`: widgetResizable, no frame, horizontal bar off, transparent). A QSplitter sizes panes from `minimumSize()`, which ignores height-for-width, so `updateContentMinHeight()` sets the browser pane's minimum to its layout's `minimumHeightForWidth` and the splitter's minimum to that plus handle plus the preview's minimum, only when the width (or the preview's size) changes. In a tall dock there is no scrollbar and the layout is unchanged; in a short one (a 1.5x-scaled 1080p window is about 720 logical px) it scrolls instead of overlapping. `LUTPreview_Qt::chooseDirection` never picks side-by-side below 368 px wide, and `minimumSizeHint` reports width 0 while side-by-side, so a narrowing dock flips it to stacked instead of being pinned wide and clipped. The density test asserts the content is never wider than the scroll viewport and the button row never overlaps the list.

**LUT preview layout** is covered in §16: `LUTPreview_Qt::chooseDirection` has hysteresis so the side section does not flip while a dock is dragged.

## See also

- `CLAUDE.md` — project conventions, build setup, platform-specific gotchas.
- `docs/superpowers/specs/` — design specs for major features (Qt load window, etc.).
