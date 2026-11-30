# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

JefeCheck is a professional C++ video frame processing and playback application for color correction, effects processing, and real-time playback of digital cinema content. Originally written 2006-2014, modernized for open-source release in 2026 under the GNU General Public License, version 2 or (at your option) any later version (distributed binaries are effectively GPLv3; project-own sources carry `// SPDX-License-Identifier: GPL-2.0-or-later`).

**GitHub:** github.com/danielgollas/jefecheck
**Version:** 2.0.0
**Default branch:** `main`

## Build System

**CMake** is the single build system for all platforms. C++20 on macOS/Linux/Windows.

**UI backend:** Qt6 is the only backend. The FLTK build path was removed in PR-43f after the migration completed.

### macOS (primary development)
```bash
brew install qt openimageio openexr curl zlib cmake freetype
cmake -B build && cmake --build build
```

### Linux (Ubuntu 24.04)
```bash
sudo apt install cmake build-essential qt6-base-dev qt6-base-private-dev libqt6opengl6-dev libopenimageio-dev openimageio-tools libopenexr-dev libimath-dev libcurl4-openssl-dev zlib1g-dev libgl-dev libglu1-mesa-dev libfreetype6-dev
cmake -B build && cmake --build build -j$(nproc)
```

### Windows (MinGW/MSYS2 via GitHub Actions)
Uses MSYS2 (UCRT64) with `mingw-w64-ucrt-x86_64-qt6-base`, `mingw-w64-ucrt-x86_64-qt6-tools`, and `mingw-w64-ucrt-x86_64-freetype`. See `.github/workflows/build.yml`.

### Runtime Resources
The app finds FX and fonts via `getApplicationDataPath()` (platform-specific install path). For development, symlink to the source tree:
```bash
ln -sf $(pwd)/src/FX FX && ln -sf $(pwd)/src/fonts fonts
```
Release builds package `src/FX/` and `src/fonts/` alongside the binary.

## Architecture

### Core Manager Pattern
Singleton-style manager classes coordinate subsystems:
- **gfcPlaybackManager** — Timeline, FPS, playback state control
- **gfcTrackManager** — Manages up to 4 video sequences/tracks
- **gfcPlateManager** — Manages 4 display quadrants (plates) with compositing, multi-plate layouts (1x1, 2x1, 1x2, 2x2)
- **gfcPlaylistManager** — Sequential playlist of items
- **gfcSessionManager** — Save/load sessions with crash recovery via XML
- **gfcNetworkManager** — RakNet-based client/server for remote control

### Rendering Pipeline
- **GlViewport** (`Fl_Gl_Window` subclass) — Main OpenGL rendering context. GLAD initialized in first `draw()` call (not in main).
- **gfcPlate** — A display quadrant with color correction, FX stack, and text overlay
- **gfcFX / gfcFXStack** — Shader-based effects pipeline. Shaders in `common/FX/` (.frag/.vert/.jfx)
- **Super Shader** — Dynamically generated GLSL in `gfcPlate::buildShader()` for gamma/exposure/BCS/LUT. Uses ARB extension functions (`glCreateShaderObjectARB`, etc.)

### Text Rendering (`GfcTextRenderer`)
Custom renderer replacing FLTK's `gl_draw`/`gl_font` (fixes text squashing in multi-plate layouts). Singleton via `textRenderer()`; FreeType glyphs in a `GL_ALPHA` atlas, drawn in a pixel-exact ortho projection; two-pass shadow; FLTK-signature wrappers (`gfc_gl_font`, `gfc_gl_draw`). **Implementation details, Retina/hinting/gamma notes, and preference persistence: `developer_notes.md` §22.** Files: `src/gfcTextRenderer.{h,cpp}`.

**Alignment constants must match FLTK:**
```
GFC_ALIGN_CENTER=0x0000, GFC_ALIGN_TOP=0x0001, GFC_ALIGN_BOTTOM=0x0002,
GFC_ALIGN_LEFT=0x0004, GFC_ALIGN_RIGHT=0x0008, GFC_ALIGN_INSIDE=0x0010, GFC_ALIGN_WRAP=0x0080
```

### Image I/O
- **gfcImageLoaderOIIO** — OpenImageIO for all general formats (JPEG, PNG, TIFF, EXR with multi-layer support)
- **gfcMovieReader / gfcImageLoaderMovie** — `.mov`/`.mp4`/`.mxf` (ProRes, H.264, H.265, DNxHR) via linked libav* (pimpl; libav headers only in `gfcMovieReader.cpp`); GPU YUV→RGB at upload; sound via `gfcAudioEngine` + Qt Multimedia. See `developer_notes.md` §38.
- **gfcImageLoaderDPX** — Custom DPX parser (kept for potential performance, uses `gfcpixelbuffer.h` for bitmap ops)
- **gfcpixelbuffer.h** — Drop-in replacement for removed GFL SDK types (`GFL_BITMAP`, `GFL_COLOR`, `gflResize`, `gflCrop`, etc.)
- Custom EXR loader disabled — OIIO handles EXR natively
- Image saving stubbed out (TODO: implement via OIIO)

### UI
- **Qt6** GUI hosted in `src/qt/`. Single `MainWindow_Qt` with native menu bar, central `GlViewport_Qt` (QOpenGLWidget), and dockable panels (Plate Manager, Timeline, FX, LUTs, Playlist).
- **FX panel** (`FXParamPanel_Qt`, dock "FX", F3) — one combined effect-controls panel for the active plate: a hierarchical "+ Add FX" menu (categorized by each FX's `menuName`), per-FX cards (24 px header: drag handle, power toggle `fxparams.fxN.active.check`, name, remove) whose body follows the `.jfx` layout — each float drawn as its file's `style` (slider row / knob / field, default slider) over its soft range (`softMinimum`/`softMaximum`, or the rule for huge hard ranges), bools, choice/texture pickers (Previous / Track A–D) and cube/1D-LUT pickers sharing lines between `newLine`s and wrapping when narrow; orange label = changed from default, reset dot / right-click "Reset to default"; drag-to-reorder. Every card write finds its FX by persistent instance id (saved as `instanceId` in stack XML). Old sessions/playlists/favourites whose effect file changed load by menu name, then name (files only; network stays exact-hash). Cube/LUT combos store the global lutManager index (carried in item data), not the list position. All FX autoload at startup, so there is no separate FX browser. Headless: `--fx-ui-test <fxDir>`, `--fx-editors-test`, `--fx-panel-test <img>` (needs a window). See `developer_notes.md` §23.
- **Menu bar** (JEF-17): **File · View · Window · Help**. *View* = display + active-plate transforms (Fullscreen, Histogram, Status Bar, CC Favorites, Fit `F`/Flip `V`/Flop `M`/Text `T`/Reset `Ctrl+R`/Reset-CC `Shift+R`) plus *Plate Manager Shows ▸ Active / Visible / All*. *Window* (was "Panels", originally the legacy "Dialogs" menu) is the single home for every dock toggle, each with a key: Plate Manager `F2`, FX `F3`, LUTs `F4`, Notes `F7`, Timeline `F8`, Playlist `F9`; plus Remote (`F5`), Render (`F6`), Hide Controls (`Ctrl+Alt+F`), and on macOS the standard Minimize (`Cmd+M`) / Zoom / Bring All to Front. Bare **`H` toggles the on-screen help overlay** (flop moved to `M`); the overlay text is kept in sync with the real key bindings. See `developer_notes.md` §28.
- **Playlist dock** (`PlaylistPanel_Qt`) — snapshots the current multi-track setup as a playlist item (Add Current), or builds items from arbitrary file sets (Add Files…). Each item shows collapsible per-track detail cards (filename, range, scale); Compact and Full-paths checkboxes control label verbosity. Drag-drop: drop a `.jpl` file to replace the list, drop media onto a card to append tracks to that item, drop media on empty space to add a new item. Keyboard: Enter/double-click to load, Delete/Backspace to remove, Shift+↑/↓ to reorder. Drag a card by its grip (`playlist.card.<i>.handle`) to reorder: an accent line marks where it lands, and the drop moves the backing `gfcPlaylistManager` entry (`movePlaylistItemTo`) before the cards are rebuilt from it, so view and vector never diverge. There are no Move Up/Down buttons (the context menu keeps Move Up/Down). **Clear** asks first (Clear / Cancel, Cancel default; skipped when the list is empty). Scale override combo applies a decode scale to all tracks on load. Auto-advance (loop-once → advance to next item and resume play) + Loop (wrap at end). See `developer_notes.md` §25. Playlists can also be opened from **File → Open Playlist…**, with a **File → Recent Playlists** submenu (JEF-18) mirroring Recent Sessions (`QSettings "Playlist/recent"`, cap 5).
- **Review summary and review package** (JEF-39): File → **Export Review Summary…** writes every session media's notes (media → round → frame) as PDF/TXT/CSV, with thumbnails in the PDF; File → **Export Review Package…** / **Open Review Package…** bundle the session, notes, custom LUTs and (optionally) media into a `.jcreview` (ustar) and open one with relinking (a cheap file-name match by default; fingerprint relinking is an opt-in Preferences → Search Paths toggle) and notes union-merge. See `developer_notes.md` §37.
- Native file dialogs via `QFileDialog`.
- Modal dialogs: About (`MainWindow_Qt::makeAboutBox`, a `QMessageBox`), System Specs (`MinSpecsDialog_Qt`), Preferences (`PreferencesWindow_Qt`), Render (`RenderDialog_Qt`). The Load Sequence Manager (`LoadWindowDialog_Qt`) is modeless (`setModal(false)`): the main window stays usable while it is open.
- **Preferences** (`PreferencesWindow_Qt`, File → Preferences…) is a sidebar-navigated dialog with six sections: **General** (background RGB color + checkerboard toggle, default browse path with picker, start fullscreen, open Load Window at startup, crash-recovery session, on-launch session behavior, aspect-fit opacity, thumbnails, feedback-message size/fade — plus the folded Playback & Engine controls: memory limit (% of RAM, default 90), when loading can't keep up (Automatic / Keep time / Show every frame), hardware decoding for movies (Auto / Off), default decode filter, default bit depth), **Text** (size, color, hint mode, filter, gamma, shadow enable/offset/blur/color — live preview via `GfcTextRenderer`), **Formats** (EXR: ignore display window, ignore header aspect ratio), **Search Paths** (enable, recursive, path list with add/remove, and a review-package "Also match moved media by fingerprint" toggle — off by default), and **Remote** (nickname, chat fade/auto-fade/background/font-size/opacity/line-count, remote-pointer fade/color), and **Shortcuts** (the shortcut registry's page: Editing / JefeCheck 1.7 preset menu, search, double-click capture with Replace/Cancel conflict bar, reset dots, Reset to preset, `.jcshortcuts` Import/Export; `ShortcutsPage_qt.{h,cpp}`, `developer_notes.md` §42). Color pickers are live (real-time viewport preview) and the viewport repaints while the dialog is open. Removed as part of the JEF-16 audit: the standalone "Paths" tab, the FLTK placeholder pages, the inert engine knobs (rendering engine, vsync, decode partitions, force PBO), `balanceReads`, the "Frames to read ahead" decode-to-upload queue cap (it never set how far ahead frames load; fixed at 5), and the send/auto-accept load-request toggles. See "Preferences System" below and `developer_notes.md` §27.
- The Remote Session dialog (`RemoteDialog_Qt`) is **modeless** (persistent, `show()`/`raise()`, owned by `MainWindow_Qt::remoteDialog_`) so status/participants/chat stay visible during a live session — see `developer_notes.md` §26.
- Dark VFX theme at `src/qt/theme/jefecheck_dark.qss`. It is also compiled in via `theme.qrc` as the last fallback.
- **Density rule:** 13 px text, 24 px controls, 4/8/12 spacing; constants in `src/qt/UiMetrics_qt.h`, checked by `--ui-density-test`. Don't `setFixedHeight` controls; let the QSS size them. See `developer_notes.md` §41.
- **Button icons** are drawn programmatically (no asset files) via the shared `jefe::qticons` factory (`src/qt/qticons.{h,cpp}`, JEF-19) — dual-state light/dark `QIcon`s for the dark theme's orange `:checked` accent. Used across the Playlist, Timeline transport, FX/LUT panels and dialog Browse/Add/Remove/Send buttons. See `developer_notes.md` §29.
- Object names follow the dotted-leaf scheme documented in `tests/ui/jefecheck/locators.py` so Mac2/XCUITest can resolve widgets via `identifier ENDSWITH '<leaf>'`.

### Load Sequence Manager

The Qt build's load flow has two paths:

- **Cmd+L → Load Sequence Manager** (`LoadWindowDialog_Qt`). Modeless, with four track strips. Edits live-update each track's preview frame; while it is open, all plates render their tracks' previews (deterministic — `viewport.loadWindowOpen_` is the single source of `gfcPlate::showPreview`). "Load All" closes it and fires `trackManager.startLoadingSequence` per non-empty track.
- **Cmd+O → Quick Load…** and **drag-drop on viewport**: existing fast path. `jefe::qt::loadFileIntoPlate` runs immediately; no preview indirection.

`Cmd+Shift+O` opens a saved session (File → Open Session…, FLTK convention).

OIIO loader resize uses `OIIO::ImageBufAlgo::resize` with `Filter2D::create` so the Preferences → Engine → Default decode filter setting (`nearest` / `triangle` / `mitchell` / `lanczos3`, default `lanczos3`) actually controls scale quality.

### Movie loading (`gfcMovieReader`, `gfcAudioEngine`)

`.mov`/`.mp4`/`.mxf` load like a sequence (one `sequencesIn` entry, timeline 1…n) with sound; libav* is **linked for reading**, export still shells out to the FFmpeg CLI. The rate is held as a rational and a movie load sets it. Headless: `--video-load-test`, `--audio-device-test`, `--video-colour-test <dir>`, `--video-perf-test <movie>`. See `developer_notes.md` §38.

### Render & export (`RenderDialog_Qt`, `gfcImageSaverOIIO`, `VideoEncoder_Qt`)

The Render dialog (File → Render…, F6) renders the active plate's frame range and writes:
- **Stills** — JPEG / PNG / TIFF / TGA / BMP / EXR via OIIO (`gfcImageSaverOIIO`). The render path is `gfcPlateManager::renderPlate` → `gfcPlate::draw3DrectWithFX(forRender)` → **super-shader pass** → FBO readback → OIIO write. The caller (`onRenderClicked`) **must** make the viewport GL context current first (resolve the MainWindow via `parentWidget()`, not `window()`). The FX stack is baked into the FBO, then a dedicated pass applies the **super-shader (gamma/exposure/BCS + the plate's LUT)** into the other FBO buffer *before* read-back — otherwise renders drop colour correction and the LUT (they were previously only applied in the on-screen last pass). Render dialog has a **"Bake aspect / crop bars"** toggle (`gfcRenderParams.bakeCropBars`, default off) that burns the letterbox into the output. See `developer_notes.md` §30.
- **Video** — H.264 / H.265 (mp4) / ProRes (mov) by rendering a temp PNG sequence then encoding with the **FFmpeg CLI** (`VideoEncoder_Qt`, `QProcess` — not libav*).

Controls: output **resolution** (`gfcRenderParams.outWidth/outHeight` size the FBO; 0 = source), per-format quality (JPEG quality/progressive/subsampling, PNG level, TIFF/EXR compression, EXR depth, **8/16-bit** PNG/TIFF, video CRF-vs-bitrate + preset). **16-bit / EXR renders use a float (`RGBA16F`) FBO** for real precision (8-bit renders keep the 8-bit FBO). The render is incremental (`QTimer::singleShot(0)` per frame — responsive + cancellable) with a progress bar and a "Show in folder" status link.

Export uses the FFmpeg **CLI** (movie reading links libav*, §38). FFmpeg is bundled per-platform (release packaging *and* `CMakeLists.txt` fetch a GPL static build into the bundle); resolved at runtime via `$JEFECHECK_FFMPEG` → QSettings → bundled → PATH. Headless verification: `--render-test` / `--video-test` / `--playlist-test` / `--fx-test` / `--cc-test` (renders a frame, applies exposure+gamma, re-renders, asserts the output changed — proves the super-shader reaches renders). See `developer_notes.md` §18–21, §30.

## Key Dependencies

| Library | Purpose | License |
|---------|---------|---------|
| Qt6 | GUI framework (Widgets + OpenGLWidgets) | LGPL v3 |
| OpenImageIO | Image I/O (all formats) | BSD |
| FreeType | Font rasterization with hinting | FreeType License (BSD-like) |
| GLAD | OpenGL loading (compatibility profile 3.3) | Public domain |
| CLI11 | CLI argument parsing | BSD |
| OpenEXR / Imath | EXR support (via OIIO) | BSD |
| RakNet | Networking (vendored in src/) | GPL v2 or later |
| libcurl | HTTP | MIT |
| zlib | Compression | zlib |
| xmlParser | XML parsing (vendored in src/) | BSD |
| FFmpeg | Movie reading (libav*, linked) + export CLI (H.264/H.265/ProRes); bundled per-platform | GPL v2 or later / bundled GPLv3 |

**Removed dependencies:** FLTK 1.4 (replaced by Qt6 in PR-43f), GFL SDK (proprietary), FLU (proprietary), Boost, GLEW, Botan, stb_truetype

**Bundled fonts:** Roboto Regular/Bold (Apache 2.0, default), Inter Regular/Bold (SIL OFL), DejaVu Sans Regular/Bold (Bitstream Vera)

## Directory Layout

```
src/                    All C++ source. Entry point: main.cpp
src/FX/                 Effect shaders (.frag/.vert), metadata (.jfx), LUTs (.lut/.cub)
src/fonts/              Bundled TTF fonts (Roboto, Inter, DejaVu Sans)
third_party/glad/       Generated GLAD loader (OpenGL 3.3 compatibility)
third_party/cli11/      CLI11 single-header argument parser
scripts/                Build/setup scripts (build_linux.sh)
docs/                   User manual, quick start, design specs, plans
docs/manual.md          User manual (converted from 2014 .docx)
docs/quick-start.md     Quick reference guide
docs/manual-images/     Screenshots (2014, need updating)
.github/workflows/      CI (build.yml) and releases (release.yml)
```

## Platform-Specific Notes

### macOS
- OpenGL is Metal-backed (GL 2.1 via Apple's translation layer). OpenGL is deprecated but functional.
- `GLhandleARB` is `void*` (not `GLuint`). Shader functions use ARB variants (`glShaderSourceARB`, `glLinkProgramARB`). Do NOT mix ARB and modern GL calls.
- GLAD must be initialized via `mw.vp->make_current()` + `gladLoadGL()` before any GL calls in `main()`.
- `Fl_Gl_Window::pixels_per_unit()` returns 2.0 on Retina displays.
- FreeType: use `<OpenGL/glu.h>` (not `<GL/glu.h>`).

### Linux
- X11 `#define None 0L` conflicts with OIIO's `enum { None=0 }` and CLI11 internals. Include order matters: CLI11 first (top of main.cpp), then `#undef None` before OIIO headers (in `gfcimageloaderoiio.h`).
- OIIO 2.x `tostring()` API differs from 3.x. Metadata extraction uses manual type checking with `#if OIIO_VERSION_MAJOR >= 3` guard.
- GCC is stricter than Clang: missing returns are SIGILL (not just UB), `const` correctness enforced, `mutable` required for mutexes in const methods.
- Link GLU explicitly (`-lGLU`).
- `#include <cmath>` required for `powf`/`floorf` (GCC doesn't implicitly include).

### Windows (MinGW/MSYS2)
- `using namespace std;` in headers causes `std::byte` vs Windows `byte` conflict. Removed from `mtpoly.h`.
- `alloca.h` doesn't exist — use `malloc.h`. Guard: `#if (defined(__GNUC__) || defined(__GCCXML__)) && !defined(_WIN32)`
- `GLhandleARB` casts require `(GLuint)(uintptr_t)` on 64-bit.
- Link: `glu32 opengl32 ws2_32 winmm iphlpapi`.
- `-fpermissive` needed for `void*` to `long` casts in FLTK callbacks.
- `#include <windows.h>` must come before `<GL/glu.h>` (GLU callbacks need Windows types).

## Key Code Patterns

### Qt UI code — read `developer_notes.md` first

**Before touching anything under `src/qt/` or wiring a new Qt control into the rendering chain, read `developer_notes.md` at the repo root.** It documents (in full, with line/file refs) every pattern the FLTK→Qt port landed on. Index of load-bearing gotchas:

- §1 **TU separation** — only `SequenceLoadBridge_qt.cpp` includes the rendering-chain managers; everything else routes through `jefe::qt::*` accessors (glad + QOpenGLWidget can't share a TU on macOS).
- §2 `updatePlatesFromGUI` vs `updateAllFromGUI` (use the former from Qt) · §3 **plate-card slots must call `propagatePlateChanges()`** (GUI write alone is a silent no-op) · §4 `gfcPlate::showPreview` has one writer (`setLoadWindowOpen`).
- §5–6 **macOS drag-perf playbook** (QueuedConnection, targeted signals, cache-gated writes, 60Hz throttle; AppKit a11y cascade fires per write).
- §8 CBArgs enum (`LOOPMODEONCE_ID` = positional 22/23/24, translate at the bridge) · §11 Plate Manager follows its dock shape (row / column / floating viewport map), Active/Visible/All modes, title-bar plate map, wide-short card with Transform and Color popups · §12 AspectCropCombo is a `QToolButton` (aspect vs crop orthogonal).
- §13 **playback FPS pacing** (seed `targetFPS` in ctor; `steady_clock`; on-screen FPS is an EMA indicator) · §18–20 **render/export** (OIIO saver; viewport via `parentWidget()`; float FBO for 16-bit/EXR; FFmpeg CLI not libav*; incremental, never a `QThread`) · §21 **pick subsystem** (GL color-pick pass, GL context current).
- §38 **movie loading and audio** (libav* pimpl, GPU YUV→RGB at upload, rational rate, audio clock/slices, self-test flags, GPL v2-or-later relicence).
- §40 **rolling frame cache** (frame table + coordinator, byte budget from the RAM %, priority order, retarget on every seek, Keep time / Show every frame (the sound leads whenever playback keeps up), rolling on/off toggle (off = load until full from an anchor, Alt-click/Alt+I load from here), audio thread, buffer-bar segments, --cache-test).
- §39 **frame upload** (Metal-native formats, IOSurface binding on macOS, staging-buffer tickets and texture pool, idle trim, one CPU copy per queued frame, `--upload-bench`).
- §26 **remote-session runtime** (pump always-on outside `needsPlaybackTick`; TU-safe getters for status/participants/chat/errors; `remoteDialog_` modeless lazy-created; chat+pointer overlay in `paintGL`; `--remote-test` two-process harness).
- §42 **keyboard shortcuts registry** (every key is a registry `QAction`; Global = ApplicationShortcut on the window, Player = WidgetShortcut on viewport + timeline; add commands in `ShortcutCommands_qt.cpp`, window-level ones via `bindRun`; hold keys; chat and LUT-cube `ShortcutOverride`; help overlay uses PortableText; `--shortcuts-test`, `--shortcuts-focus-test`).

### Image Loading Flow
1. `gfcFrame::loadFrame()` creates a loader based on file extension
2. `GFCLOADER_GFL` and `GFCLOADER_FIL` → `gfcImageLoaderOIIO` (replaced GFL)
3. `GFCLOADER_EXR` → `gfcImageLoaderOIIO` (custom EXR loader disabled)
4. `GFCLOADER_DPX` → `gfcImageLoaderDPX` (custom parser)
5. Loader fills `gfcGLFrameInfo` (GL format, data pointer, target)
6. `gfcFrame::generateTexture()` uploads to GL via `glTexImage2D`
7. Texture target is `GL_TEXTURE_RECTANGLE_ARB` — tex coords are in pixel space, not normalized

### OIIO Loader (`gfcimageloaderoiio.cpp`)
- Discovers EXR layers from channel names (e.g. `R,G,B,right.R,right.G,right.B`)
- Reads selected layer's channels using `inp->read_image(0, 0, chBegin, chBegin+srcChannels, ...)`
- Converts RGB→BGRA (swizzle) for OpenGL `GL_BGRA` format
- Supports texture format modes: `GFC_4BPC`, `GFC_8BPC`, `GFC_16BPC`, `GFC_16HALF`, `GFC_S3TCDX1`
- Sets `texCoords` to pixel space `(0, 0, width, height)` and `quadSizeX/Y` for the viewport

### Shader System
- `gfcPlate::startSuperShader()` / `stopSuperShader()` — dynamically built GLSL for color correction
- `gfcPlate::buildShader()` constructs vertex + fragment shader source strings based on active features (LUT, gamma/exposure, BCS, RGBA masks)
- `gfcFX::load()` / `gfcFX::bind()` — loads .jfx effect definitions, compiles shaders from .frag/.vert files
- All shader handles (`ssProgram`, `ssVertexShader`, `ssFramgmentShader`) MUST be initialized to 0 in constructors — uninitialized handles cause trace traps on macOS
- Text renderer disables active shader programs (`glGetHandleARB`/`glUseProgramObjectARB(0)`) before drawing text quads

### Preferences System
- Persistence is **Qt `QSettings`** via `src/qt/qt_prefs_persist.{h,cpp}` — the single store for every preference. `loadPreferences()` reads all keys into the global `sett` (gfcSettings) at startup; `writePreferences()` writes `sett` back on Preferences → Done. The legacy XML `saveSettings()`/`readSettings()` (`gfcStructures.cpp`) are dead stubs, not called anywhere in the Qt build.
- `PreferencesWindow_Qt` snapshots `sett` into `sett_backup_` when the dialog opens; every page mutates `sett` live as the user edits (so other UI, e.g. the viewport background, updates immediately). Cancel restores `sett = *sett_backup_` verbatim instead of writing anything.
- Text-renderer prefs (`GfcTextRenderer`, a separate singleton, not part of `sett`) use **deferred persistence**: live edits call `textRenderer()` setters directly for instant preview, `QSettings` `Text/*` keys are written only on Done (`writeTextPrefs()`), and Cancel calls `jefe::qt::applyTextPrefs()` to re-read the last-saved `Text/*` values back into the renderer, reverting unsaved live edits.
- File dialogs are native `QFileDialog` (the old FLTK `NativeFileChooser` wrapper is gone).
- See `developer_notes.md` §27 for the full persistence model, section-by-section key list, checkerboard background, and EXR display-window/aspect wiring.

## Known Issues

- **`gfcTrack.cpp` is an exact duplicate of `gfcSequence.cpp`** — excluded from build in CMakeLists.txt. The `subsequence` branch was an incomplete refactoring.
- **Image saving not implemented** — `gfcimagesaver.cpp` has stubs for OIIO-based saving (TODO).
- **Image-based LUT loading disabled** — `trilerp.cpp` IMAGELUT2D case returns -1 (needs OIIO image reading).
- **Custom EXR loader disabled** — `gfcimageloaderexr.cpp` excluded from build due to OpenEXR 3.x API changes. OIIO handles EXR.
- **Text rendering quality** — FreeType with light hinting is good but not Core Text quality on macOS. Diagonal strokes (/, 7, k) have some stairstepping at small sizes. Possible future improvement: render via Core Text on macOS.
- **`--cache-test` needs ffmpeg** — its media (and the `--video-load-test` media it also generates, including libx265 and libvpx-vp9 clips) is made at test time with the ffmpeg CLI; without one it prints `CACHE-TEST SKIP: ffmpeg not found` and exits 3 (the ffmpeg lookup is the export's: `$JEFECHECK_FFMPEG` → QSettings → bundled → `PATH`).
- **Preferences font dropdown z-order** — `Fl_Choice` popup may appear behind the preferences window on macOS. Workaround: make window modal.

## CI & Releases

- **Build CI** (`.github/workflows/build.yml`): Runs on push to `main` and all PRs targeting `main`. Builds on macOS (ARM64), Linux (x64 Ubuntu 24.04), and Windows (x64 MSYS2/MinGW).
- **Release CI** (`.github/workflows/release.yml`): Triggers on `v*` tags. Builds Release binaries on all 3 platforms, packages with FX plugins and fonts, publishes to GitHub Releases via `softprops/action-gh-release`.
- **To publish a release:** `git tag v2.0.0 && git push origin v2.0.0`
- **Artifacts:** `jefecheck-linux-x64.tar.gz`, `jefecheck-macos-arm64.tar.gz`, `jefecheck-windows-x64.zip`

## Documentation

- **User Manual:** `docs/manual.md` (1,104 lines, converted from 2014 .docx)
- **Quick Start:** `docs/quick-start.md` (250 lines, task-oriented how-to reference)
- **Screenshots:** `common/Manual/Images/` (41 images from 2014, need retaking for current UI)
- **Original .docx files:** `common/Manual/JefeCheckManual.docx`, `common/Manual/JefeCheckQuickStart.docx` (archived)

## Notes

- No automated test suite exists.
- The `gfc` prefix on classes stands for the project's internal namespace convention.
- Always initialize GL object handles to 0 in constructors (uninitialized handles crash `glDeleteObjectARB`). GLAD must be initialized before any GL call — done on first `GlViewport::draw()`.
- Version string lives in three places: `src/gfcStructures.h` (`JEFE_VERSION`), `CMakeLists.txt` (`project VERSION`), and the About box in `src/qt/MainWindow_qt.cpp` (a hardcoded copy, because that TU cannot include `gfcStructures.h`). The packaging scripts default to the same number.
- Legacy branches (`floatEXR`, `gfcTrackIntroduced`, `subsequence`, `trackloading`) contain incomplete refactoring from the original development period.
