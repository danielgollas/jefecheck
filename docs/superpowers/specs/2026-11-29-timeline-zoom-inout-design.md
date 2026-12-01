# Timeline zoom, scroll and In/Out handles

The owner asked: "improve the timeline even more, refine the in-out mechanisms and also allow zooming in and out for range with scrollwheel or pinch". The contents below were proposed and agreed in conversation (2026-11-25 to 2026-11-29). The build approach was presented as the one sensible way, and the owner said to go ahead after panel-polish-E (merged as #154).

## Why

Today the timeline has no zoom of its own. The scrubber (with its frame ruler) and the track lanes both stretch **In–Out** across their full width (`TimelineTracks_Qt::refresh()` and `TimelinePanel_Qt::refreshFromPlayback()` → `scrubber_->setRange(in, out)`; developer_notes §14, "The timeline view IS the [in, out] range"). That ties together what you see, what plays and where you can click:

- To zoom in you have to move In and Out, which changes what plays.
- You can't see or scrub frames outside In–Out (the frame spin box is even clamped to [in, out]).
- Nothing on the timeline shows where In and Out are. You set them with the spin boxes or `I`/`O`.

Every editing app keeps zoom separate from the play range. JefeCheck should too, before the multi-clip edit tracks, which need zoom to make short clips readable.

## Goals

- The view zooms and scrolls freely. Zooming never moves In or Out.
- In–Out is a band drawn on the view, with handles you can drag.
- Frames outside In–Out are dimmed but can still be seen, clicked and scrubbed. Playback and looping stay inside In–Out, as today.
- Zoom and scroll by wheel, pinch and swipe, keys, buttons and a scroll bar.
- During playback the view can follow the playhead.

## Non-goals

- Clip edges, edit tracks and EDL import: that's the multi-clip project, which will snap to clip edges later.
- Vertical zoom (lane height). Lanes keep their current sizing rules.
- Changing what `I`, `O`, `Shift+I/O`, `Alt+I/O`, `Alt+X` or `Shift+Alt+I` do (`ShortcutCommands_qt.cpp`).
- Changing playback, the loop modes or the cache. In/out still feed `setTransport` the same way.
- Saving the zoom in sessions or playlists.

## Anti-goals

- Zoom or scroll that changes what plays or what loads.
- Lane and ruler frames that don't line up at any zoom. One mapping must drive both.
- A slow timeline: no per-frame widget, no giant widget in a scroll area. Painting stays proportional to the width in pixels, not to the frame count. Ten million frames must stay as cheap as a hundred.
- The density rules broken (13 px text, 24 px controls, `--ui-density-test`).

## Approaches

- **One shared visible range plus a custom scroll bar (picked).** A small view-state object holds the first visible frame and frames per pixel. The scrubber/ruler and the lanes both map through it, and a custom range-scroll bar under the lanes drives it. This keeps today's widgets and their painting.
- *Lanes in a `QScrollArea`.* The content widget would have to be (frames × px per frame) wide, which breaks on long timelines (Qt widget size limits, memory), and the ruler would need separate syncing.
- *Rebuild on `QGraphicsView`.* Built-in zoom and scroll, but it means rewriting the lanes, filmstrip, waveform, buffer bars and drag handling. Too big for what it buys.

## Design (as agreed)

### View state

`TimelineView_Qt` (plain class, no widget, in `src/qt/TimelineView_qt.{h,cpp}`) holds:

- `double start`, the first visible frame (may be fractional), and `double framesPerPx`.
- Bounds: the whole timeline, `[getFromFrame(), max(getToFrame(), getOutPoint())]`.
- Mapping: `xFromFrame(frame)` and `frameFromX(x)` replace `frameFromXMapped` / `xFromFrameMapped`. The scrubber and lanes both call them, keeping the `kScrubberPad` inset. A frame covers `[x(f), x(f+1))`; at high zoom, the playhead and handles sit at a frame's left edge.
- Operations:
  - `zoomAt(factor, anchorX)` keeps the frame under `anchorX` fixed.
  - `scrollBy(px)`.
  - `fitAll()`, `fitInOut()`.
  - `ensureVisible(frame, mode)`.
- **Clamps:** zooming out stops at the whole timeline. Zooming in stops at 40 px per frame. Scrolling stops at the bounds.
- `changed()` signal. The panel repaints the scrubber, the lanes and the scroll bar from it.
- **On load:** a new clip or session fits the whole timeline. A resize keeps `start` and the zoom (frames per pixel), unless the view was fitted, in which case it stays fitted.

### In/Out on the ruler

- The ruler (the existing `TimelineScrubber_Qt`, frame labels from commit 5ead992) draws In–Out as a band:
  - accent-coloured handles at In and Out;
  - the frames outside the band dimmed, on both the ruler and the lanes.
- **Dragging:**
  - Dragging a handle moves that point, and the handle snaps to the playhead and to each track's first and last frame.
  - **Sliding the range (owner's choice, 2026-11-30): a modifier-drag.** Holding Cmd (macOS) or Ctrl (Windows/Linux) and dragging anywhere between the handles slides both points, keeping their length. A plain click or drag there still seeks. The cursor turns into a horizontal-move cursor while the modifier is held over the band, and the ruler's tooltip names the gesture.
  - Holding **Shift** while dragging turns snapping off (my call; Shift doesn't conflict with Alt-click load-from-here).
  - Snapping engages within 6 px.
- A press anywhere else on the ruler seeks, as today, including outside In–Out. Alt-click still loads from here.
- In can't pass Out, and a drag clamps both to `[from, to]`. An Out already past `to` (`setOutPoint` allows that, and the spin box goes to 9999999) stays where it is until it's dragged; the drag pulls it back inside. The view bounds include it, as above.
- **Right-click on the ruler:** a menu with "Set In Here", "Set Out Here" and "Reset In and Out", which sets them to `[from, to]` like Alt+X.
- **Display:** the In–Out length shows next to the In and Out spin boxes, as a small label: `48 f · 00:00:02:00`.
- **The frame spin box** and seeking cover the view bounds, `[from, max(to, out)]`, no longer `[in, out]`.
- **Play from outside In–Out:** unchanged. Every playback tick already clamps the playhead to the play limits (`gfcPlaybackManager::boundCurrentFrameToLimits`, start limit ≥ In). Playing from before In jumps to In; from past Out it lands on Out, then stops (Once) or wraps or turns (Loop, Bounce). Seeking isn't clamped (`setCurrentFrame`), so a paused playhead can rest outside the range. No playback code changes.
- `I`, `O`, the spin boxes and all the In/Out commands stay as they are.

### Zoom and scroll

- **Wheel and trackpad:** over the ruler or lanes, a plain vertical wheel (or a two-finger vertical swipe) and Alt+wheel zoom around the pointer. Shift+wheel and a horizontal swipe scroll. Pinch (`QNativeGestureEvent` ZoomNativeGesture on macOS) zooms around the pointer. Zoom per wheel notch is ×1.25 (my call), scaled by the angle delta, so trackpad scrolling is smooth.
- **Keys:** the reserved commands get handlers:
  - `timeline.zoom-in` (`=`) and `timeline.zoom-out` (`-`) zoom ×1.5 around the playhead when it's in view, otherwise around the centre;
  - `timeline.zoom-fit` (`\`) fits the whole timeline;
  - `timeline.zoom-inout` (`Shift+\`) fits In–Out.
- **Scroll bar** (`TimelineRangeBar_Qt`, under the lanes, 12 px tall):
  - a thumb showing the visible part of the whole timeline;
  - drag the thumb's middle to scroll, drag either end to zoom (Premiere/After Effects style);
  - click the track beside the thumb to page;
  - In–Out shows as a thin band inside the bar, so you can see where the range is while zoomed in.
- **Buttons in the transport row** (icons via `jefe::qticons`, 24 px):
  - **Fit** (`\`), **In–Out** (`Shift+\`), **Playhead** (scroll so the playhead is in view, and turn Follow back on).
  - **Follow**, a toggle: while playing, when the playhead leaves the view, the view turns a page so the playhead lands at the left edge. A right-click menu on the button chooses "Page" or "Centred" (centred keeps the playhead mid-view). Scrolling or zooming by hand turns Follow off; the Playhead button turns it back on. Follow on/off and its mode are saved in QSettings `Timeline/follow` and `Timeline/followMode`. Default: on, Page. Only the button and its menu write those settings. Turning Follow off by scrolling or zooming lasts for the session, and the next launch starts from the saved value (my call).
- **Accessibility and density:** every new control gets an objectName following the dotted-leaf scheme (`timeline.rangebar`, `timeline.zoom.fit.button`, `timeline.zoom.inout.button`, `timeline.zoom.playhead.button`, `timeline.follow.button`), plus a tooltip that names its key from the registry, the way other transport tooltips do.

### Lanes

- The lanes draw through the same view. The filmstrip, waveform, buffer bars and labels clip to the visible range, and their work is proportional to visible pixels.
- Lane labels stay pinned to the left of the visible part of their bar (they don't scroll off).
- Dragging a lane still changes its track offset. The frames-per-pixel step now comes from the view, so dragging when zoomed in moves one frame at a time.
- A wheel over the lanes zooms or scrolls the same way as over the ruler.

## Tests

- **Headless view maths** (`--timeline-test`, a new pure-logic self-test, no window):
  - `zoomAt` keeps the anchor frame fixed;
  - the clamps hold (fit at most, 40 px/frame at least);
  - `fitInOut` maps In and Out to the pad edges;
  - `frameFromX(xFromFrame(f)) == f` at five zoom levels, including 10 million frames;
  - `ensureVisible` in Page and Centred mode;
  - handle snapping within 6 px and not with Shift;
  - In can't pass Out.
- **Windowed** (`--timeline-zoom-test`, once per task, in the windowed gate):
  - a load fits;
  - wheel events zoom around the pointer;
  - Shift+wheel scrolls;
  - dragging the Out handle moves the Out point and snaps to the playhead;
  - a Cmd/Ctrl-drag between the handles slides the range and keeps its length, while a plain drag there seeks;
  - a click outside In–Out seeks there;
  - while playing with Follow on, the view turns a page;
  - zoom and scroll leave In, Out and the cache transport unchanged.
- **`--ui-density-test`** passes, with the new transport buttons and the scroll bar.
- **`--shortcuts-test`:** the four zoom commands now have handlers. Its reserved-key checks are updated.

## Constraints

- Qt 6.4 (Ubuntu 24.04) is the floor. No Qt 6.5+ calls without a guard.
- The TU rules (§1): the timeline only uses `jefe::qt::*` accessors. No new bridge calls should be needed besides the existing getters and setters (`getFromFrame`, `getToFrame`, `get/setInPoint`, `get/setOutPoint`, `seekToFrame`).
- `developer_notes.md`: the "timeline view IS the in/out range" bullet is replaced with the new model, and the manual's timeline section gains zoom, the handles and Follow.

## Left to the builder

- The exact look of the dimmed area and the handles, within the theme's tokens.
- How the scroll bar's thumb ends are hit-tested.
- How the panel stores the view (a member of `TimelinePanel_Qt`, passed to both widgets).
- Whether `TimelineScrubber_Qt` gains the band/handle logic itself or uses a helper.
