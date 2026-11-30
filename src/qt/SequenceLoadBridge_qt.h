// SPDX-License-Identifier: GPL-2.0-or-later
// Tiny shim between the Qt UI and the rendering chain's manager
// singletons. Lives in its own TU because the manager headers pull glad,
// and Qt's QOpenGLWidget headers pull system OpenGL — the two refuse to
// share a translation unit on macOS. This file pulls glad; the .cpp pulls
// the chain headers and stays Qt-free.
#ifndef JEFECHECK_QT_SEQUENCE_LOAD_BRIDGE_H
#define JEFECHECK_QT_SEQUENCE_LOAD_BRIDGE_H

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../gfcFXUi.h"
#include "../gfcReviewSummary.h"

class gfcPlateGUI_Qt;

namespace jefe::qt {

// Wires up gfcPlateGUI_Qt and gfcSequenceGUI_Qt instances on every
// plate / sequence and constructs the gfcPlateManagerGUI_Qt. Safe to
// call once at app startup; calling again would leak the previous GUIs.
// Also creates the audio output (jefe::qt::audio) and installs it on
// audioEngine; it opens asynchronously on its own thread.
void initializeRenderingChain();
// Call before initializeRenderingChain() to skip creating the audio output
// (headless suites that install a fake device). Default: enabled.
void setAudioOutputEnabled(bool enabled);

// Default texture format (bit depth) used by the Qt drag-drop / Cmd+O
// load path. Mirrors gfcSettings::defaultTextureFormat. The Qt status
// bar's depth combo reads/writes through these accessors so
// MainWindow_qt.cpp doesn't need to include gfcStructures.h directly
// — that header pulls glad and won't share a TU with QtGui on macOS.
int  getDefaultTextureFormat();
void setDefaultTextureFormat(int format);

// Default decode-filter ID used by the OIIO loader's resize path
// (gfcImageLoaderOIIO routes params.filterType into ImageBufAlgo::resize).
// Mirrors gfcSettings::defaultDecodeFilter — exposed via the bridge so
// MainWindow_qt.cpp can restore from QSettings without including
// gfcStructures.h (which drags glad). Values are UIConstants.h FILTER*_ID
// enum entries.
int  getDefaultDecodeFilter();
void setDefaultDecodeFilter(int filterId);

// Walks the install-time LUT path (sett.lutPath, falling back to
// <Resources>/FX/, then ./FX/) and loads every .lut/.cube/.cub/.tga
// via lutManager. Each load may call glGenTextures, so the caller
// MUST make the GL context current before invoking. Called from
// MainWindow_Qt once the QOpenGLWidget is alive.
void initializeInstallLUTs();

// Loads Roboto Regular + Bold from the install bundle's fonts/ dir
// (with a dev-mode fallback to ./fonts/, matching CLAUDE.md's symlink
// convention) and configures the GfcTextRenderer's DPI / shadow
// defaults. The renderer's drawText path short-circuits when no font
// is loaded, so without this every gfc_gl_draw call from gfcPlate
// (plate label, frame number, AOI corner readouts) is a silent no-op.
//
// `dpiScale` is the QOpenGLWidget's devicePixelRatioF() — the renderer
// bakes glyph atlases at fontSize * dpiScale texels and renders in a
// pixel-exact ortho projection, so the value must match the framebuffer's
// physical:logical pixel ratio (2 on macOS Retina).
//
// The bundled fonts are tiny (~170KB each) and FreeType reads them into
// a std::vector — no GL state is touched on first call. The atlas
// caches are cleared on font reload, which DOES call glDeleteTextures,
// so the caller MUST make the GL context current before invoking.
void initializeTextRenderer(float dpiScale);

// Per-frame tick. Drives the playback engine and reads back
// plateManager's "dirty" flag (setChanged was called). Caller should
// schedule this on a QTimer at ~60 Hz and ask the viewport to repaint
// when the return value is true. Cheap when nothing's playing — just
// a timestep update + a flag swap.
bool tickPlayback();

// Decoupled playback tick (preferred over tickPlayback). Splits the
// per-tick work into a cheap, no-GL timing step and an expensive,
// GL-bound texture upload so the timer can run at a high rate (for tight
// FPS pacing) without paying makeCurrent/doneCurrent on every tick.
//
//   tickPlaybackTiming()       — advances currentFrame at the target FPS,
//                                updates animations and track widgets, and
//                                returns the plateManager dirty flag. No GL
//                                context required; safe to call at 250+ Hz.
//   hasPendingTextureUploads() — true when any track has decoded frames
//                                queued for GPU upload. Gate the GL trio on
//                                this so makeCurrent only runs when needed.
//   uploadPendingTextures()    — drains the rawFrames queues onto GL
//                                textures. Caller MUST make the viewport's
//                                GL context current first.
bool tickPlaybackTiming();
bool hasPendingTextureUploads();
void uploadPendingTextures();
// The upload pools (staging buffers, pooled textures, IOSurfaces) free what
// has sat unused for 2 s. uploadPoolsNeedTrim() is cheap and true at most
// once a second while any pool holds memory; trimUploadPools() then needs
// the viewport's GL context current.
bool uploadPoolsNeedTrim();
void trimUploadPools();

// Cheap predicate — true when the playback engine is actively playing
// OR when at least one track has frames waiting in its rawFrames queue
// that need to be uploaded to GL. When both are false, the 60Hz timer
// callback in MainWindow_qt.cpp can skip the makeCurrent/tickPlayback
// pair entirely — saves ~60 GL-context switches per second at idle.
bool needsPlaybackTick();
bool hasActiveViewportAnimation();

// Destructively reads plateManager's dirty flag. The idle timer calls this
// when NOT ticking playback/animation so a bare setChanged() (any state edit
// whose call site didn't force its own viewport repaint — e.g. a mirrored
// remote change) still repaints once while playback is stopped.
bool consumePlateChanged();

// Hands back the gfcPlateGUI_Qt that gfcPlate reads its rendering
// state from for plate `whichPlate`. PlateCard_Qt binds its widgets
// to this so user edits land on the plate the viewport is drawing,
// not a parallel copy. Returns null until initializeRenderingChain()
// has run, or when the plate index is out of range.
gfcPlateGUI_Qt* getPlateGUIQt(int whichPlate);

// Active-plate selection. The viewport-side keyboard shortcuts (fit,
// flip, flop, track-cycle) target the active plate; clicking a plate
// card calls setActivePlate to choose which one. Out-of-range indices
// are silently ignored.
void setActivePlate(int whichPlate);
int  getActivePlate();

// Transport / timeline hooks. The Qt TimelinePanel widgets call into
// these for play, step, scrub, in/out, FPS, and loop mode; the
// per-tick refreshFromPlayback() reads the current state back so the
// playhead and frame counter advance during playback.
void togglePlayFwd();
// JefeCheck 1.7's transport buttons ('>' / '<'): start playing that way, switch to it while
// playing the other way, or stop when already playing that way.
void playForwardToggle();
void playReverseToggle();
void rewindPlayback();
void fastFwdPlayback();
void setPlayDirection(int direction);   // FLTK '.' = +1 fwd, ',' = -1 rev
int  getPlayDirection();               // +1 forward, -1 reverse
void seekToFrame(int frame);
void setLoopMode(int mode);     // 0 once, 1 loop, 2 bounce
int  getLoopMode();
void setTargetFPS(float fps);
float getTargetFPS();
// Exact rational player rate (e.g. 24000/1001); setTargetFPS maps through
// gfcPlaybackManager::rationalFromFPS.
void getTargetRate(int& num, int& den);
// Source timecode of the active plate's track at the current frame
// ("HH:MM:SS:FF", ';' before FF when drop-frame). Empty unless that track is a
// movie and the frame maps inside it.
std::string activeTrackSourceTimecode();
// True when the active plate's track is a movie with variable frame rate.
bool activeTrackIsVariableRate();
// Average rate of the active plate's movie (0 when not a movie).
float activeTrackMovieAverageFPS();
// The on-screen "fps:" readout: an EMA of the real frame-advance interval
// (reports the target exactly while within 2% of it).
float getMeasuredFPS();
int  getCurrentFrame();
int  getFromFrame();
int  getToFrame();
int  getInPoint();
int  getOutPoint();
void setInPoint(int frame);
void setOutPoint(int frame);
void setInPointAndLoad();   // FLTK Alt+I: set the in point at the playhead; rolling cache off: refill from there
bool getRollingCache();     // sett.rollingCache: the frame cache follows the playhead (true) or loads until full
void setRollingCache(bool on);
void loadAllFromFrame(int frame);   // FLTK Alt+click on the timeline: load every track from this timeline frame
bool isPlaying();

// Histogram overlay (Ctrl+H active quad / Ctrl+Alt+H all plates). Toggles
// gfcPlate's in-viewport draggable histogram sub-window; the render path
// already draws it when visible.
void toggleHistogramActiveQuad();
void toggleHistogramAll();

// On-screen help overlay (FLTK's bare 'h' toggleHelp; bare H is flop in
// Qt, so this is a Help-menu item with no single-key shortcut).
void toggleOnScreenHelp();

// Color-pick dispatch for in-viewport overlays (the draggable histogram
// sub-window). Coordinates are framebuffer pixels, bottom-left origin
// (the caller applies the device-pixel-ratio + Y-flip). The down/drag
// calls return nonzero when an overlay consumed the event, so the caller
// can suppress its own pan/zoom for that drag. The caller MUST have the
// viewport GL context current (these run a selection render + read-back).
// Source pixel size of the given plate's current frame (0 if nothing loaded).
// The render dialog uses it to seed/scale the output-resolution controls.
void getRenderSourceSize(int quadrant, int& w, int& h);

int  viewportPickDown(int xFb, int yFb, bool ctrl, bool alt, bool shift);
int  viewportPickDrag(int xFb, int yFb, int dxFb, int dyFb,
                      bool ctrl, bool alt, bool shift);
void viewportPickUp(int xFb, int yFb, bool ctrl, bool alt, bool shift);

// LUT browser — backs the Qt LUT dock. Names mirror lutManager's
// public API (getAllNames). loadLUTFile pulls a .lut/.cub/.cube/.tga
// off disk; applyLUTToActivePlate(idx) calls plateManager.setLUT on
// whichever plate is active. autoloadLUTs scans a directory and
// loads everything matching the supported extensions.
void autoloadLUTs(const std::string& path);
std::vector<std::string> getLutNames();
bool loadLUTFile(const std::string& path);
void applyLUTToActivePlate(int guiLutIndex);
void applyLUTToPlate(int plateIdx, int guiLutIndex);
int  getLUTOnActivePlate();

// Per-plate slot writes from PlateCard_Qt only update the Qt plate GUI
// (e.g. `gui->setGamma(v)`). The actual gfcPlate fields are mirrored
// from the GUI via `updateValueFromGUI`; without an explicit propagate
// call after each edit, the super-shader rebuild never sees the new
// value and color-correction controls silently do nothing. Call this
// after any direct `gui->setX(...)` write that should affect rendering
// (gamma, exposure, BCS, flip/flop, RGBA mask, scale, pan, rotation).
//
// Cheap — iterates 4 plates and calls each plate's updateValuesFromGUI.
// Does NOT touch layout (framingMode) or active-quad selection, unlike
// the older updateAllFromGUI helper that has its own use sites.
void propagatePlateChanges();

// FX browser / stack — backs the Qt FX Stack dock. Each FX is a
// shader effect (.jfx + .frag/.vert) loaded into fxManager; each
// plate has its own gfcFXStack of selected effects in render order.
//
// initializeInstallFXs scans the standard FX directory (same path
// resolution as initializeInstallLUTs) and calls fxManager.loadFX on
// every .jfx; like LUTs the load compiles GLSL via the ARB shader
// extensions, so a GL context must be current when called.
//
// addFXToActivePlate / removeFXFromActivePlate operate on whichever
// plate is currently active. The stack-side functions
// (getFXStackOnPlate, removeFXFromPlate) take an explicit plate idx
// for tests and the per-card UI.
void initializeInstallFXs();
std::vector<std::string> getAvailableFXNames();
std::vector<std::string> getFXStackOnPlate(int plateIdx);
void addFXToActivePlate(int fxIndex);
void removeFXFromPlate(int plateIdx, int stackIndex);
void clearFXStackOnPlate(int plateIdx);

// Enable / disable an FX in-place on a plate's stack (active checkbox).
// Bounds-checked in gfcFXStack::setActive; flags plateManager dirty so
// the next paintGL re-composites with the new active set.
void setFXActiveOnPlate(int plateIdx, int fxIndex, bool active);

// Drag-to-reorder: move the FX at `from` to position `to` on the plate's
// stack (erase + insert semantics, not an adjacent swap). No-op for
// invalid/equal indices; flags plateManager dirty.
void moveFXOnPlate(int plateIdx, int from, int to);

// Categorized "+" menu source. Returns one entry per available FX where
// `.first` is the fxManager index to pass to addFXToActivePlate and
// `.second` is that FX's menuName ("Category/Subcategory/Name"), falling
// back to its plain name when menuName is empty. The ordering/indexing
// matches getAvailableFXNames() and addFXToActivePlate (both walk
// fxManager's post-sortFXs fxArray), so .first is a valid fxIndex.
std::vector<std::pair<int, std::string>> getAvailableFXMenu();

// Choices for an FX cube (3D LUT) / lut (1D LUT) param picker. Each pair is
// (globalLutIndex, displayName). The global index is what gfcFX::bind() reads
// and what setFXParamValueOnPlate stores as the param value — NOT the list
// position (display order ≠ stored value). Mirrors the FLTK Fl_Choice fed by
// lutManager.get3DLutNames() / get1DLutNames().
std::vector<std::pair<int, std::string>> getCubeLutChoices();
std::vector<std::pair<int, std::string>> getLut1DChoices();

// FX parameter metadata, flattened across groups in declaration order.
// Mirrors gfcFXWidget without dragging glad/gfcfx.h into Qt translation
// units. The Qt FX param panel renders this list.
enum class FXParamType {
    Unknown,
    Float,
    Bool,
    Choice,
    Texture,
    Cube,
    LUT,
    Spacer,
    Newline,
    Other,
};

struct FXParamMeta {
    std::string group;
    std::string name;
    std::string label;
    std::string varName;
    std::string tooltip;
    FXParamType type = FXParamType::Unknown;
    float value = 0.0f;
    float minimum = 0.0f;
    float maximum = 0.0f;
    float step = 0.0f;
    float defaultValue = 0.0f;
    std::vector<std::string> options;
    // Resolved widget style: a Float is never Default (it becomes Slider).
    fxui::Style style = fxui::Style::Default;
    // Slider range inside [minimum, maximum], from fxui::softRange.
    float softMinimum = 0.0f, softMaximum = 0.0f;
    int labelR = 255, labelG = 255, labelB = 255;
};

// The fxui layout kind of a parameter type (the one mapping the bridge and panel share).
fxui::Kind fxKindOf(FXParamType t);

struct FXMeta {
    std::string name;
    std::string menuName;
    std::string author;
    std::string version;
    std::string description;
    bool active = false;
    bool loadedAndCompiled = false;
    std::uint32_t instanceId = 0;
    // Content hash of the effect's files: with instanceId, it tells two stacks apart
    // even when a loaded stack reuses ids.
    std::string hash;
    std::vector<FXParamMeta> params;
};

// Returns the FX stack on `plateIdx` with full per-FX param metadata.
// Walks gfcFXStack copies, so this is a snapshot — refresh on
// plateStateChanged or after add/remove. Empty for invalid plate idx.
std::vector<FXMeta> getFXStackMetaOnPlate(int plateIdx);

// The plate's FX stack as stack XML (what a session saves), and replacing the whole
// stack from such XML the way favourites and .fxs files load (name fallback on, saved
// instance ids kept). Empty string / no-op for an invalid plate idx.
std::string getFXStackXmlOnPlate(int plateIdx);
void setFXStackXmlOnPlate(int plateIdx, const std::string& xml);

// Current stack index of the FX with this instance id on the plate, or -1. Cheap
// (no metadata copy): editors resolve their FX with it at write time, because the
// index a card was built with goes stale when the stack changes under a drag.
int fxIndexOfInstanceOnPlate(int plateIdx, std::uint32_t instanceId);

// Headless self-test (run by --fx-test): adds the BCS effect to plate 0,
// checks the style / soft range / label colour getFXStackMetaOnPlate reports,
// then removes it. Prints FX-META PASS|FAIL lines; returns true on pass.
bool fxMetaSelfTest();

// Names one FX parameter by the FX's persistent instance id rather than its
// stack position, so the reference survives reorders, saves and reloads.
struct FXParamRef {
    int plate = -1;
    std::uint32_t instanceId = 0;
    std::string varName;
};

// Sets the parameter from a normalised t in [0, 1] (clamped). Float: mapped over
// the soft range by fxui::fromNormalized; Bool: t >= 0.5; Choice: the option at
// round(t * (options - 1)). Texture, cube, LUT and other kinds return false, as
// does a ref that names no FX or parameter. Repaints through setChanged().
bool setFXParamNormalized(const FXParamRef& ref, float t);

// The parameter's normalised position, the inverse of setFXParamNormalized: a
// Float past its soft range reads 0 or 1. Empty for the kinds and refs that
// setFXParamNormalized rejects.
std::optional<float> getFXParamNormalized(const FXParamRef& ref);

// Headless self-test (run by --fx-test): instance ids on plate 0 survive copies,
// reorders and a save/load round trip, legacy stacks get fresh ids, and the
// normalised setter/getter follow the id. Prints FX-ID PASS|FAIL lines; returns
// true on pass. Leaves plate 0's stack empty.
bool fxParamIdentitySelfTest();

// Mutates an FX widget value on `plateIdx`'s stack. The Qt FX param
// panel's editor widgets call this on user edit; gfcFX::bind reads
// the new value at the next composite. Float widgets pass `value`
// verbatim, bool widgets pass 0.0 / 1.0, choice widgets pass the
// option index as a float (matching processNetFXAttribInfo). Texture
// /cube/LUT slots are not yet wired — those rebind GL texture handles
// rather than scalar uniforms and will land separately. Calls
// plateManager.setChanged() so the next paintGL repaints.
void setFXParamValueOnPlate(int plateIdx,
                            int fxIndex,
                            const std::string& groupName,
                            const std::string& widgetName,
                            float value);

// Render dialog. Qt-friendly mirror of `gfcRenderParams` without dragging glad
// / FLTK headers into the Qt TU. Format mirrors gfcRenderFormats:
// 0=JPEG, 1=EXR, 2=TIFF, 3=TGA, 4=BMP, 5=PNG. Defaults match `gfcRenderParams`'s ctor.
struct RenderParams {
    int quadrant = 0;
    int format   = 0;        // gfcRenderFormats enum value
    int from     = 1;
    int to       = 1;
    int padding  = 4;
    float scale  = 1.0f;
    int outWidth  = 0;       // target output resolution (0 = source size)
    int outHeight = 0;
    std::string path;        // output directory (no trailing slash required)
    std::string prefix;
    std::string postfix;
    std::string formatString;  // e.g. "jpg" — drives extension; CreateRenderFilename appends it
    // Format-specific quality knobs. Defaults mirror gfcRenderParams's ctor
    // so a caller that doesn't set them keeps the prior behavior.
    int jpegQuality     = 95;   // 0..100
    bool jpegProgressive = false;
    int jpegSubsampling = 0;    // 0 4:4:4, 1 4:2:2, 2 4:2:0
    int pngQuality      = 6;    // zlib level 0..9
    int tiffCompression = 0;    // 0 LZW, 1 none, 2 zip
    int exrCompression  = 3;    // index into the EXR compression list (zip)
    int exrFormat       = 0;    // GFC_HALF=0, GFC_FLOAT=1
    int bitsPerChannel  = 8;    // 8 or 16 (PNG/TIFF)
    bool bakeCropBars   = false; // burn aspect/crop letterbox bars into output
    bool burnInNotes    = false; // burn annotation markup into output
};

// Returns a sample filename built from `params` using the existing
// `CreateRenderFilename` helper. Used by the dialog to render a live
// "first frame: …" preview as the user edits path/prefix/format.
std::string previewRenderFilename(const RenderParams& params);

// Synchronously renders `params`'s frame range on the GUI thread. The
// caller MUST have a current GL context (the Qt mainwindow's
// QOpenGLWidget keeps one current). Returns the count of frames written.
//
// `onProgress(framesDone, framesTotal)` is invoked after each frame so the
// dialog can drive a progress bar (it calls processEvents to repaint). The
// render runs one frame per renderPlate call to make that granular.
int triggerSyncRender(const RenderParams& params,
                      const std::function<void(int, int)>& onProgress = {});

// Cancel hooks (kept for symmetry with the FLTK callback shape).
void abortRender();
bool isRendering();

// Remote sessions. The Qt RemotePanel uses these to drive gfcNetworkManager
// and the existing gfcNetworkClient/Server GUI abstractions.
//
// `connectAsServer` calls gfcNetworkManager::startServer with the
// supplied params; `connectAsClient` calls startConnection. Both
// silently no-op if a session is already active in the other role.
struct RemoteServerParams {
    std::string serverName;
    int port = 60000;
    std::string password;
};

struct RemoteClientParams {
    std::string clientName;
    std::string serverIP;
    int port = 60000;
    std::string password;
};

void connectAsServer(const RemoteServerParams& params);
void connectAsClient(const RemoteClientParams& params);

// Cloud coordinator mode. Cloud host: dials the coordinator URL and
// asks it to create a session (the port is ignored); the assigned short code
// is surfaced via remoteSessionCode() once it arrives. Cloud client: dials the
// coordinator and joins by that code. Both funnel into
// gfcNetworkManager::startServer / startConnection with coordinatorMode set.
//
// WARNING: connectAsCloudHost BLOCKS for up to ~5s waiting for the coordinator
// to assign the session code (gfcNetworkManager::startServer's bounded wait).
// Callers MUST invoke it OFF the GUI thread (QtConcurrent / a worker) so the Qt
// event loop keeps running, then marshal the result back to the UI thread.
struct RemoteCloudHostParams {
    std::string coordinatorUrl;
    // Shown to participants.
    std::string hostName;
    // Coordinator access JWT. Empty = anonymous; the coordinator
    // answers auth-required if it gates create-session.
    std::string authToken;

    // --- Host-side session policy, from the selected session group ---------
    // These are HOST-only by construction: the coordinator takes them at
    // create-session and enforces them for everyone. A joiner cannot set,
    // see, or override any of them.
    /** Each joiner waits for Admit/Deny. */
    bool requireKnock = true;
    /** Optional shared password, checked before a joiner reaches the lobby. */
    std::string sessionPassword;
    /**
     * Minutes of inactivity after which the coordinator closes the session and
     * STOPS BILLING. 0 = never. Host departure and an explicit close already
     * end a session; this covers the third case — a host that stops
     * participating without disconnecting (a sleeping laptop holding the
     * socket open), where the meter would otherwise run against wall-clock
     * time nobody was using.
     */
    int idleTimeoutMinutes = 30;
    /** 0 = unlimited. Counts admitted participants, not pending knocks. */
    int maxParticipants = 8;
};

struct RemoteCloudJoinParams {
    std::string clientName;
    std::string coordinatorUrl;
    std::string sessionCode;
    // Optional: joining needs no account, but a valid token earns a
    // verified badge in the host's admit prompt.
    std::string authToken;
};

void connectAsCloudHost(const RemoteCloudHostParams& params);
void connectAsCloudClient(const RemoteCloudJoinParams& params);

// The coordinator-assigned session code (empty when not a cloud host or before
// the code has been assigned). Reads gfcNetworkManager::getAssignedSessionCode.
std::string remoteSessionCode();

// True while a cloud connect (connectAsCloudHost/Client) is running on a worker
// thread and owns the networkManager. GUI-thread manager readers (the remote
// getters, drawNetworkOverlay) honor this and no-op; GlViewport_qt checks it so
// its paintGL overlay call can skip too. See gCloudConnectInFlight in the .cpp.
bool cloudConnectInFlight();

// Latches an app-shutdown flag (wire to QCoreApplication::aboutToQuit) so a
// detached cloud-connect worker won't touch networkManager as globals tear down.
// Also closes and destroys the audio output, so its thread stops rendering
// from audioEngine before static teardown.
void beginBridgeShutdown();

// App quit (wired to QCoreApplication::aboutToQuit in main): joins every
// track's loader and audio thread before static teardown, and no load starts
// after it.
void shutdownTracks();

void disconnectRemote();

// Headless two-process connection smoke-test helpers (--remote-test).
// Server role: host on `port`, pump for `settleMs` ms, return peak
// participant count. Client role: connect to `ip:port`, hold for `holdMs` ms
// (optionally sending a play message), then return.
void remoteTestPeerConnect(const std::string& ip, int port, int holdMs, bool play,
                           int connectTimeoutMs = 3000);
bool remoteTestServerSawPlay(int port, int settleMs);
// Split-phase host for the WebRTC harness (see .cpp for the one-shot-play
// rationale): start + await the loopback client, then settle for the peer's play.
bool remoteTestServerStart(int port, int loopbackTimeoutMs);
bool remoteTestServerSettleForPlay(int settleMs);
// --coord-test cloud-coordinator E2E helpers. Host role: start in
// coordinator mode (create-session), wait for the assigned code + loopback client
// to come up. Peer role: join by code, hold, toggle play. See the .cpp.
bool coordTestHostStart(const std::string& coordUrl, int loopbackTimeoutMs);
// --coord-live-test: same bring-up against a REAL coordinator, with the
// default host policy (knock on). Returns true only once the host's own
// loopback client appears as a participant — which is exactly what host policy
// can block, and what the test-double coordinator cannot exercise.
bool coordLiveHostStart(const std::string& coordUrl, const std::string& authToken,
                        int loopbackTimeoutMs);
// Second phase of --coord-live-test: pump until a knock arrives, print who it
// says it is, admit it, and report whether it became a participant. Returns the
// number of knocks admitted (0 = nobody knocked within the window).
int coordLiveAwaitAndAdmit(int timeoutMs);
// Joiner half of --coord-live-test: knock at `code` and print each phase the
// panel would render, so the Knocking state is verified end to end rather than
// inferred from the transport flag.
void coordLivePeerJoin(const std::string& coordUrl, const std::string& code,
                       int timeoutMs);
std::string coordTestGetCode();
void coordTestPeerJoin(const std::string& coordUrl, const std::string& code,
                       int holdMs, bool play, int connectTimeoutMs = 12000);
bool coordTestSettleForPlay(int settleMs);
// --asset-test late-join LUT/FX transfer helpers. Host role:
// load a fixture into the host managers (returns its content hash, "" on
// failure / no-GL FX), start the RakNet server, pump it while the peer syncs.
// Peer role reuses remoteTestPeerConnect; these getters read the peer's
// post-sync manager state (TU-safe wrappers over lutManager/fxManager).
// Offscreen GL bring-up (offscreen_gl_qt.cpp, its own TU to keep Qt's GL
// headers away from glad). loadLUT/loadFX create GL objects, so the headless
// harness needs a current context first. Returns false if GL can't come up.
bool setupOffscreenTestGL();
std::string assetTestLoadLUT(const std::string& path);
std::string assetTestLoadFX(const std::string& path);
bool assetTestServerStart(int port);
void assetTestServerPump(int ms);
bool remoteHasLUTHash(const std::string& hash);
int  remoteLUTCount();
bool remoteHasFXHash(const std::string& hash);
int  remoteFXCount();
bool isRemoteConnected();
bool isRemoteServer();

// ---------------------------------------------------------------------------
// Remote panel state — ONE source of truth.
//
// The panel used to derive its appearance from four independently-updated
// values (getConnected, getIsServer, the assigned session code, and an
// in-flight flag), each set at a different moment by a different thread. When
// they disagreed the UI rendered a state the system was not in: a phantom
// session with an empty participant list, chat that went nowhere, and an End
// Session button with nothing to end.
//
// remoteUiState() samples all of them together and resolves them into one
// consistent answer, so the invariants live HERE rather than being re-derived
// at each call site. The panel's job is then a pure render of this struct.
// ---------------------------------------------------------------------------
// Lobby, host side. Mirrors jefe::net::PendingJoiner without dragging
// the transport headers into Qt TUs (developer_notes §1). `displayName` is
// peer-supplied — render it as Qt::PlainText, never rich text. `email` is
// non-empty only when `verified`, which is the only part of a knock the host
// can trust: an unverified joiner can call itself anything.
struct RemotePendingJoiner {
    std::string joinerId;
    std::string displayName;
    std::string email;
    bool verified = false;
};

/** Admit (or, with false, refuse) one pending joiner. Host-only; else a no-op. */
void remoteDecideJoiner(const std::string& joinerId, bool admit);

/**
 * The coordinator's last refusal code (e.g. "auth-required",
 * "insufficient-credits", "no-session"), or "" when there has been none.
 * The panel keys its message — and its decision to sign in and retry — on
 * this, rather than telling everyone "the session was refused".
 */
std::string remoteCoordinatorErrorCode();
/** Human-readable text that came with it. */
std::string remoteCoordinatorErrorMessage();

enum class RemotePhase {
    Offline,      // no session; show the connect forms
    Connecting,   // a connect attempt is in flight
    Knocking,     // joined a knock-protected session; waiting on the host
    HostingLan,   // hosting over RakNet/LAN — nothing metered
    HostingCloud, // hosting through the coordinator — metered, has a code
    Joined,       // in someone else's session
};

struct RemoteUiState {
    RemotePhase phase = RemotePhase::Offline;
    /** Human-readable status line. Never empty. */
    std::string statusText;
    /** Coordinator-assigned code. Non-empty ONLY in HostingCloud. */
    std::string sessionCode;
    /** True when a session exists to leave or end. */
    bool inSession = false;
    /** True when this peer is the host (End Session vs Leave). */
    bool isHost = false;
    /**
     * Credits are shown only while hosting a CLOUD session: offline there is
     * nothing to charge, a LAN session is not metered, and a joiner is free —
     * showing them a balance would imply a cost that does not exist.
     */
    bool showCredits = false;
    /**
     * Joiners knocking, waiting on this host's decision. Non-empty only
     * while hosting a cloud session. Part of the state struct rather than a
     * separate getter so the panel has ONE place it reads state from, and
     * --ui-preview can populate a lobby without a second override path.
     */
    std::vector<RemotePendingJoiner> pending;
};

/** Resolve the current remote state. Safe to call from the GUI thread. */
RemoteUiState remoteUiState();

// Per-peer session-health snapshot for the Remote dialog indicator.
// `name` resolves the peer's nickname when possible, else its PeerId as a
// string. `rttMs` is -1 when unknown (RakNet always, WebRTC on localhost).
// `bytes` is the running total (sent+received); `kbps` is derived from deltas
// between refreshes and left 0 here. `path` is "direct" / "relay" / "n/a".
// Honors gCloudConnectInFlight (returns empty during a cloud connect).
struct RemotePeerStat {
    std::string name;
    long rttMs = -1;
    double kbps = 0.0;
    unsigned long long bytes = 0;   // running total (sent + received)
    std::string path;               // "direct" / "relay" / "n/a"
    bool connected = false;
};
std::vector<RemotePeerStat> remotePeerStats();

/**
 * Raise the viewport's on-screen feedback message — the same one plate
 * operations already use, honoring the Preferences size/fade settings. Exposed
 * so a knock arriving with the Remote panel closed is visible without a second
 * notification mechanism.
 */
void showViewportMessage(const std::string& text);

std::vector<std::string> remoteParticipants();
std::string              remoteStatusText();
std::vector<std::string> remoteChatLog();
std::vector<std::string> remoteErrors();
std::vector<std::string> remoteNetworkLog();
void sendChatMessageText(const std::string& text);
bool pumpNetwork();

struct ChatEntry {
    std::string sender;
    std::string message;
    std::string timeHHMM;
    int  type;     // GFCNETMESSAGETYPE_NORMAL / _SYSTEM / _LOAD
    bool isSelf;
    int  color;    // packed RGB, 0 = unset
};
std::vector<ChatEntry> remoteChatEntries();

// Chat overlay + keyboard chat entry.
// drawNetworkOverlay renders the ported networkManager.draw() chat/pointer
// overlay into the current GL context (w, h are framebuffer pixels).
// remoteChatModeActive returns true while the user is composing a message.
// remoteChatBegin / remoteChatCancel start/discard; remoteChatAppend /
// remoteChatBackspace edit; remoteChatSubmit sends and resets.
void drawNetworkOverlay(int w, int h);
bool remoteChatModeActive();
void remoteChatBegin();
void remoteChatShowNow();       // restart the chat overlay's fade (shown at full opacity)
void remoteChatToggleShown();   // show a faded chat overlay again, or fade it out now (1.7 Ctrl+Y)
void remoteChatCancel();
void remoteChatBackspace();
void remoteChatAppend(const std::string& s);
void remoteChatSubmit();
// The message being composed (empty outside chat mode).
std::string remoteChatText();

// Remote pointer broadcast. Sends the local cursor position to all
// session peers. xPx/yPx are framebuffer pixel coords with GL bottom-left
// framebuffer pixels, GL bottom-left origin (caller applies dpr scale and
// Y-flip); quadID is the plate under the cursor (dragPlate_). Converts to the
// plate's image space before sending. No-ops when disconnected or quadID < 0.
void sendRemotePointer(int xPx, int yPx, int quadID);

// Playlist. The Qt PlaylistPanel calls these to drive gfcPlaylistManager +
// gfcTrackManager without dragging glad in.
//
// `getPlaylistItemNames` returns one entry per playlist item; the display name
// is the basename of the item's first track filename.
//
// `addPlaylistFile(path)` builds a single-track gfcPlaylistItem via
// `gfcPlaylistManager::createPlaylistItemFrom({path})` and appends.
//
// `loadPlaylistItem(index)` mirrors the FLTK double-click handler —
// `trackManager.setPlaylistItem(playlistManager.getItem(index))` —
// so the chosen playlist entry replaces the active sequences.
std::vector<std::string> getPlaylistItemNames();
void addPlaylistFile(const std::string& path);
void removePlaylistItem(int index);
void movePlaylistItem(int index, int direction);  // -1 up, +1 down
// Move item `from` so it ends up at row `to` (the Playlist dock's card drag and
// Shift+Up/Down). Out-of-range or equal rows are a no-op.
void movePlaylistItemTo(int from, int to);
void clearPlaylist();
void loadPlaylistItem(int index);
int  getSelectedPlaylistItem();
// Save/load the whole playlist as a `.jpl` (XML). `savePlaylistFile`
// appends `.jpl` if the path has no extension.
void savePlaylistFile(const std::string& path);
void loadPlaylistFile(const std::string& path);

// Build a playlist item from the CURRENT live setup — every track's load
// params, the per-plate FX stacks, and the full program state (layout,
// playback mode/FPS, in/out, per-plate CC/flip/flop/crop/RGBA, per-track
// offset/hold). Mirrors gfcTrackManager::getPlaylistItem().
void addCurrentAsPlaylistItem();

// Build one multi-track item (A..D) from the given files and append it.
void addPlaylistFiles(const std::vector<std::string>& paths);

// Append more tracks to an existing item (drop-media-on-card).
void appendTracksToPlaylistItem(int index, const std::vector<std::string>& paths);

// Per-track detail for one item, for the card's collapsible body. Plain
// POD so the card TU stays glad-free (no gfc* headers). All fields derive
// from gfcLoadParams.
struct PlaylistTrackDetail {
    std::string letter;       // "A".."D"
    std::string path;         // full path; the panel shortens per toggle
    int  fromFrame = 0;
    int  toFrame = 0;
    int  totalFrames = 0;
    int  scalePct = 100;
    std::string filter;       // "linear" / "bilinear"
    bool crop = false;
    std::string bitDepth;     // "8"/"16"/"16f"/"32f"/"dxt1"
};
std::vector<PlaylistTrackDetail> getPlaylistItemDetail(int index);

// Scale override applied before each playlist load (RAM-limited / remote).
// pct in {25,50,100}; 0 clears the override. Maps to setScaleOverride.
void setPlaylistScaleOverride(int pct);

// Auto-advance support. consumePlaylistAdvanceSignal() returns true exactly
// once when forward playback reaches the end in ONCE mode (edge-detected in
// the playback tick); reading it clears the latch. isPlaylistItemPlayingOnce
// reports whether the current playback mode is ONCE.
// currentContentIsPlaylistItem() returns true only when the content currently
// loaded into the rendering chain was loaded via a playlist entry (either
// loadPlaylistItem or loadPlaylistItemAndPlay). Quick-load (Cmd+O), drag-drop,
// and clearPlaylist all clear this flag so auto-advance never fires against
// content the user loaded independently of the playlist.
bool consumePlaylistAdvanceSignal();
bool isPlaylistItemPlayingOnce();
bool currentContentIsPlaylistItem();

// Load a playlist item and (re)start forward playback from its first frame —
// used by auto-advance. Normal double-click load stays loadPlaylistItem().
void loadPlaylistItemAndPlay(int index);

// Stop playback if currently playing (used to halt at the end of a non-looping
// playlist so the once-mode end-clamp doesn't spin the idle tick).
void pausePlaybackIfPlaying();

// Startup health checks. The main window's "Startup:" status label
// reads these to render Loading / Ready / Errors. Tests poll for
// "Ready" before driving the panel so they don't race the autoload.
//
// Expected counts are computed by walking the install directory (the
// same path initializeInstallLUTs/FXs use); loaded counts query
// fxManager / lutManager. A discrepancy means a .jfx or .lut/.cube
// failed parsing or shader compile — the user gets a status hint, the
// suite catches the regression.
int getExpectedFXCount();
int getLoadedFXCount();
int getExpectedLUTCount();
int getLoadedLUTCount();

// Incremental autoload — used by MainWindow_Qt to drive the LUT/FX
// load one file per QTimer::singleShot(0, ...) iteration. Returning
// to the event loop between each shader compile keeps the main
// thread responsive: the AX system can register the window, paint
// events fire, and Mac2 driver queries (find main window, find
// element by predicate) get answered while the load is still in
// progress. The monolithic autoloadFXsFromPath was blocking the
// main thread for 5-10 seconds — long enough to break the WDA
// launch handshake on test runs.
//
// resolveInstallPath returns the directory the install bundle ships
// LUTs/FXs in, with the same fallback chain as initializeInstallLUTs.
// Empty string means no directory was found. getInstall*Paths return
// the list of files to load, sorted alphabetically. loadOne*File
// performs the load (GL context must be current). finalizeFXLoad
// runs sortFXs + rebuildFXHashMap once after the FX list is fully
// populated.
std::string resolveInstallPath();
std::vector<std::string> getInstallLUTPaths(const std::string& dir);
std::vector<std::string> getInstallFXPaths(const std::string& dir);
void loadOneLUTFile(const std::string& path);
void loadOneFXFile(const std::string& path);
void finalizeFXLoad();

// EXR layer selection — backs the per-plate layer combo on PlateCard_Qt.
// `getLayersOnPlate` returns the EXR layer names the loader discovered
// when the plate's current track was previewed (one entry per layer; an
// empty vector if no sequence is loaded yet, or a single empty-string
// entry for non-EXR files). `getActiveLayerOnPlate` returns the layer
// name currently driving the OIIO loader's channel selection. `setLayer-
// OnPlate` switches the layer and triggers a full async sequence reload
// (matching the FLTK shift-click-on-timeline behavior); plate→track
// resolution happens inside the bridge so the UI doesn't need to know
// about gfcTrackManager.
std::vector<std::string> getLayersOnPlate(int plateIdx);
std::string getActiveLayerOnPlate(int plateIdx);
void setLayerOnPlate(int plateIdx, const std::string& layerName);

// Native aspect ratio of the plate's loaded preview frame, formatted
// "W.WW:1" (e.g. "2.39:1"), or empty when no frame is loaded yet. Derived
// from the decoded frame's pixel dimensions. The Aspect control shows this
// next to its "original" entry so the user sees the file's true ratio.
std::string getPlateNativeAspect(int plateIdx);

// Headless self-test: drives every aspect-ratio preset string through
// gfcPlateGUI_Qt::setAspectChoice -> aspectFromString and asserts the renderer
// aspect uses gfcPlate's height/width convention (every landscape "W:H" preset
// maps into (0,1)). Prints ASPECT-TEST PASS/FAIL; returns true on pass. Needs no GL.
bool runAspectSelfTest();

// Loads the file into sequence `whichSequence` as a preview frame and
// flips the matching plate's GUI into showPreview mode so the rendering
// chain picks up the new frame on the next draw call. Caller is
// responsible for making the GL context current — generateTexture()
// uploads in the calling thread. Returns true on success.
//
// `kickOffSequenceLoad`: when the previewed file turns out to be part
// of a numbered image sequence (findSequenceFiles found > 1 file),
// also start the async multi-frame load via gfcSequence::startLoading.
// Frames flow into the rawFrames queue; tickPlayback() drains them
// onto the GPU. Defaults to true so dropping a single image of a
// sequence does the obvious thing — load the whole sequence.
// `scale` is a 0..1 multiplier applied to the per-sequence load scale
// (the FLTK loadWindow's scale chooser stored "100", "50", "25").
// Drag-drop maps Shift = 0.5 and Shift+Cmd = 0.25; plain drop and
// Cmd+O pass 1.0. Out-of-range values clamp to (0, 1].
bool loadFileIntoPlate(const std::string& path,
                       int whichSequence,
                       bool kickOffSequenceLoad = true,
                       float scale = 1.0f);

// Pan / zoom hooks called from GlViewport_Qt's mouse handlers. They
// drive a specific plate's transform through plateManager. dx/dy are
// the per-event delta in pixels; zoomDelta is the wheel scroll amount
// (positive zooms in). All three call plateManager.setChanged() so
// the next paintGL pass picks up the change.
void panPlate(int plateIdx, float dx, float dy);
void zoomPlate(int plateIdx, float zoomDelta);

// Gang-pan: pan every plate by the same delta in one shot. The FLTK
// build invokes this on Alt+drag in GlViewport.cpp — the Qt viewport
// mirrors the modifier convention. plateManager.panAllPlates handles
// the iteration internally and calls setChanged once at the end.
void panAllPlates(float dx, float dy);

// Gang-zoom: scale every plate by the same delta in one shot. Wraps
// plateManager.zoomAllPlates. Used by viewport key+drag color paths
// that share the gang-modifier convention.
void zoomAllPlates(float zoomDelta);

// Color-correction deltas. Each call applies `delta` to the named
// field additively (the underlying gfcPlateManager setters take an
// `isDelta` flag; we pass 1 so the value is summed onto the current
// field rather than overwritten). Single-plate variants target
// `plateIdx` and are no-ops when plateIdx < 0. Gang variants hit
// every plate via the matching plateManager.set*All() path. Each
// flags plateManager dirty so the next paintGL repaints.
//
// Used by GlViewport_Qt's W/E/Q/D/S key+drag handlers to mirror
// FLTK GlViewport.cpp's adjustmentValue = (eventX - prevX) * 0.01
// convention (drag right = increase).
void adjustPlateGamma(int plateIdx, float delta);
void adjustPlateExposure(int plateIdx, float delta);
void adjustPlateBrightness(int plateIdx, float delta);
// Aspect / crop on a plate (aspect = content-height/width factor the crop math
// uses; e.g. 0.5 letterboxes a square source). Used by the headless --cc-test
// to exercise the render's crop-bar baking.
void setPlateAspect(int plateIdx, float aspect);
void setPlateCrop(int plateIdx, bool on);
void adjustPlateContrast(int plateIdx, float delta);
void adjustPlateSaturation(int plateIdx, float delta);

void adjustAllPlatesGamma(float delta);
void adjustAllPlatesExposure(float delta);
void adjustAllPlatesBrightness(float delta);
void adjustAllPlatesContrast(float delta);
void adjustAllPlatesSaturation(float delta);

// Drive every plate's showPreview flag from a single writer. Used by
// GlViewport_Qt::setLoadWindowOpen — while the Load Sequence Manager
// is open every plate renders its track's previewFrame; closing the
// dialog flips them all back. Routed through the bridge so the
// viewport TU doesn't have to pull gfcplatemanager.h (which drags
// glad into Qt headers). Calls plateManager.setChanged().
void setAllPlatesShowPreview(bool showPreview);

// Replace the on-screen help overlay (H) text. Generated from the shortcut registry; the
// hard-coded string in gfcPlateManager is only the fallback.
void setHelpMessage(const std::string& text);

// Hit-test for the plate under viewport pixel (x, y). y is top-down
// in Qt's coord system. Falls back to 0 in single-plate mode.
int plateAtViewportPos(int x, int y, int viewportW, int viewportH);

// Basename of the sequence currently bound to plate `plateIdx`, or
// empty string if no frame has been loaded yet. Reads through
// trackManager → gfcSequence::filenameGeneric, which is the source
// path the loader populates from --open-file or drag-and-drop. Used
// by the status-bar "Loaded:" label and by behavioral tests that
// need to verify the load actually reached gfcSequence.
std::string getLoadedSequenceName(int plateIdx);

// Publishes the GL framebuffer that represents "the screen" for the current
// context. QOpenGLWidget renders into its own FBO (not 0); the FX/FBO code in
// gfcPlate must rebind THIS to return to screen, or the viewport (and sibling
// plates) go black after an FX pass. GlViewport_Qt::paintGL calls this each
// frame with defaultFramebufferObject().
void setScreenFBO(unsigned fbo);

// Keyboard-shortcut hooks. `framingMode` is one of UIConstants.h's
// FRAMING*_ID values; the others operate on the currently-active
// plate (or all plates when the *All variant is used). All of them
// flag plateManager dirty so the next paintGL picks up the change.
void setFramingMode(int framingMode);
// Current FRAMING*_ID value of the plate manager.
int getFramingMode();
void fitActivePlate();
void fitAllPlates();
void toggleFlipActive();
void toggleFlopActive();
void toggleFlipAll();
void toggleFlopAll();
void cycleTrackOnActivePlate(int direction);  // -1 prev, +1 next

// Cycle the active plate's text-overlay mode through 0=off, 1=basic,
// 2=extended (filename + resolution + format + EXIF metadata). The
// `*All` variant cycles every plate in lockstep; both the active and
// all-plate paths reset to mode 0 if all plates were already past
// mode 2, mirroring the FLTK behavior. textMode is per-plate so
// users can keep one plate clean while another shows metadata.
void toggleTextModeActive();
void toggleTextModeAll();
/** Turn the text overlay off on every plate (textMode 0). */
void clearTextModeAll();

// Plate reset shortcuts. `resetActivePlate` clears every per-plate
// override on the active plate (zoom, pan, rotation, flip/flop,
// channel masks, color correction) — same scope as the FLTK Ctrl+R.
// `resetAllPlates` runs that across the four plates. The color-only
// variants leave transformations alone and only reset gamma /
// exposure / contrast / brightness / saturation, mirroring FLTK's
// Shift+R behavior. All four flag plateManager dirty so the next
// paint shows the cleaned state, and call refreshAllCards via the
// caller so the plate-card spinboxes pick up the new values.
void resetActivePlate();
void resetAllPlates();
void resetActiveColorCorrection();
void resetAllColorCorrections();

// Set the displayed track for `plateIdx` directly. Mirrors
// `applyLUTToPlate` — drives plateManager.setTrackOnPlate (which
// updates both the GUI and the plate's internal track field) and
// flags the manager dirty so the next paintGL picks up the new
// sequence. The plate-card's track combo routes through this so
// combo changes actually swap the rendered sequence; without it the
// GUI value object updates but gfcPlate::track stays stale.
void setTrackOnPlate(int plateIdx, int trackIdx);

// Track currently bound to plate `plateIdx` (0..3 for tracks A..D),
// reading through plateManager so it reflects post-bridge state.
// Returns -1 for invalid indices.
int getTrackOnPlate(int plateIdx);

// Playback control. Only pause is wired today; oneFrameFwd / Rev
// are no-ops until the Qt build runs the playback manager loop, but
// stubbing them here lets the keyboard handler stay symmetric with
// the FLTK reference.
void pausePlayback();
void stepFrame(int direction);  // -1 reverse, +1 forward

// Per-track load estimates surfaced to the Qt Load Window's strip
// estimates label: total frame count, an approximate decoded-RGBA
// byte budget, and a wall-clock estimate based on the last
// loadPreview() timing. The byte count is bpp * width * height *
// frames using the GUI's currently-selected bit depth.
struct TrackEstimates {
    int    frames;
    size_t bytes;
    float  seconds;
};

TrackEstimates getTrackEstimates(int trackIdx);

// Re-runs loadPreview on the given track. Caller must ensure the
// viewport's GL context is current before invoking. Returns true if
// the preview decoded successfully.
bool reloadTrackPreview(int trackIdx);

// Aborts any in-flight load, clears loaded frames, drops preview,
// resets GUI defaults.
void unloadAndClearTrack(int trackIdx);

// For each track with a non-empty filename, abort any in-flight load
// and (re)start a full sequence load. Returns the number started.
int startLoadingAllTracks();

// Per-track parameter snapshot for the Qt Load Window. Mirrors the
// FLTK loadWindow's per-track widget state without dragging
// gfcSequenceGUI/gfcSequence into Qt translation units. `channel-
// Options` is populated only when the underlying GUI is a
// gfcSequenceGUI_Qt (the channel/layer list the OIIO loader
// discovered on the last preview); `filenameGeneric` is the
// numbered-sequence pattern (e.g. /path/foo.####.dpx) the loader
// derived from the source path.
struct TrackParams {
    std::string filename;
    int from              = 1;
    int to                = 1;
    int scalePct          = 100;
    int compression       = 0;
    int channel           = 0;
    bool crop             = false;
    std::vector<std::string> channelOptions;
    std::string filenameGeneric;
};

TrackParams getTrackParams(int trackIdx);

// Per-track snapshot for the timeline track rows. All frame values are
// in global-timeline coordinates (offset already folded in), so the
// widget can map them straight through the same x<->frame transform the
// scrubber uses. `present` is false for an empty track (draw a
// placeholder lane). [rangeStart, rangeEnd] is the trim range; the
// resident frames may have holes: `loadedCount` is how many are resident,
// `firstLoadedFrame` where the first resident run starts (rangeStart when
// none), and getTrackLoadedSegments() returns the runs themselves.
// `loadedVersion` moves whenever the resident set may have changed.
struct TrackTimelineState {
    bool        present          = false;
    int         rangeStart       = 1;
    int         rangeEnd         = 1;
    int         offset           = 0;
    int         numFrames        = 0;
    int         firstLoadedFrame = 1;
    int         loadedCount      = 0;
    bool        hasAudio         = false;
    bool        muted            = false;
    uint64_t    audioPeaksVersion = 0;
    uint64_t    loadedVersion    = 0;
    std::string label;
};

// Per-track sound state / mute (timeline speaker toggle). Mute is saved with the session.
struct TrackAudioState { bool hasAudio = false; bool muted = false; };
TrackAudioState getTrackAudioState(int trackIdx);
void setTrackMuted(int trackIdx, bool muted);

// Waveform peak summary (10 ms bins, abs peak of the stereo mix), copied out.
// rateNum/rateDen is the movie's rate; offset the track's frame offset.
struct WaveformPeaks {
    bool present = false;
    uint64_t version = 0;
    int binsPerSecond = 100;
    int64_t firstSample = 0;
    int rateNum = 24, rateDen = 1;
    int offset = 0;
    std::vector<float> peaks;
};
// Copies the whole peaks vector: call only when audioPeaksVersion changed, and cache.
WaveformPeaks getTrackWaveform(int trackIdx);

TrackTimelineState getTrackTimelineState(int trackIdx);
// The track's resident runs as inclusive 1-based timeline frames (offset
// folded in), in order. Walks the frame table: call it only when
// TrackTimelineState::loadedVersion changed.
std::vector<std::pair<int, int>> getTrackLoadedSegments(int trackIdx);

// Frame offset of a track on the global timeline. setTrackOffset shifts
// the whole sequence left/right (drag / "Set offset..." popup) and flags
// the viewport dirty so it repaints at the new frame mapping.
int  getTrackOffset(int trackIdx);
void setTrackOffset(int trackIdx, int offset);

// "Load from here" (Alt+click on the timeline): wraps
// trackManager.startLoadingSequenceAt, which on a loaded track is a jump
// (the playhead moves there and the frame cache loads around it); no reload.
// No-op for an empty track.
void startLoadingTrackAt(int trackIdx, int frame);

// Hold-last-frame mode (right-click popup). gfcSequence::getHoldMode()
// is an int; the widget only needs on/off, so the bridge translates:
// getTrackHoldMode == (getHoldMode() != 0); setTrackHoldMode(true) ->
// setHoldMode(1), (false) -> setHoldMode(0).
bool getTrackHoldMode(int trackIdx);
void setTrackHoldMode(int trackIdx, bool hold);

void setTrackFilename(int trackIdx, const std::string& path);
void setTrackFrom(int trackIdx, int v);
void setTrackTo(int trackIdx, int v);
void setTrackScalePct(int trackIdx, int pct);  // 100 / 50 / 25
void setTrackCompression(int trackIdx, int compEnum);
void setTrackChannel(int trackIdx, int channelIdx);
void setTrackCrop(int trackIdx, bool on);

// A copy of a frame's filmstrip thumbnail for the timeline widget.
// present=false when thumbnails are off, the track/frame is invalid, or
// that frame hasn't decoded yet. rgba is tightly-packed RGBA8 (wrap as
// QImage::Format_RGBA8888).
struct ThumbPixels {
    bool present = false;
    int  w = 0;
    int  h = 0;
    std::vector<unsigned char> rgba;
};

ThumbPixels getTrackThumbnail(int track, int frameIndex);
// Test hook: renders the timeline tracks widget offscreen and returns the first
// 0-based frame index whose thumbnail it drew on `track`, or -1 if none.
int timelineFirstThumbnailDrawn(int track);

bool getThumbnailsEnabled();        // reads sett.showThumbnails
void setThumbnailsEnabled(bool on); // writes sett.showThumbnails; setChanged()

// Qt-safe snapshot of a LUT for the LUT-panel preview. The bridge .cpp
// (which includes trilerp.h) copies the sample data out so the widget
// never touches CubeLUT/glad. guiLutIndex is the LUT-panel row:
// 0 = "(No LUT)" → valid=false; row r>=1 → lutManager.getLUT(r-1).
struct LutPreviewData {
    bool        valid    = false;
    int         type     = 0;      // CubeLUT::LUTTYPES
    bool        is3D     = false;  // type != JEFECHECK1D
    int         size     = 0;      // samples (1D) or cube edge (3D)
    int         fromBits = 0;
    int         toBits   = 0;
    float       max1D    = 1.0f;
    std::string name;
    // 1D: `size` output samples (raw, in [0, max1D]).
    std::vector<float> curve1D;
    // 3D: structured cube grid (with adjacency, for faces/lattice/dots).
    // `cubeSize` is the working edge after any subsample; `cubeRGB` holds
    // cubeSize^3 nodes × 3 floats = the node's clamped output RGB, x-major:
    // node (x,y,z) at index ((x*cubeSize + y)*cubeSize + z) * 3.
    int                cubeSize = 0;
    std::vector<float> cubeRGB;
};

LutPreviewData getLutPreview(int guiLutIndex);

// Lightweight per-LUT metadata for the sortable LUT browser table (no cube
// data copied). One entry per loaded LUT, in lutManager order; the panel's
// gui index for entry i is (i + 1) (row 0 is the "(No LUT)" slot).
struct LutSummary {
    std::string name;
    bool is3D     = false;
    int  size     = 0;
    int  fromBits = 0;
    int  toBits   = 0;
};
std::vector<LutSummary> getLutSummaries();

// --- Session save/restore ---------------------------------------------------
// loadSession / loadRecoverySession decode preview frames, so the CALLER must
// make the viewport's GL context current first (the bridge is context-free).
bool saveSession(const std::string& path);
bool loadSession(const std::string& path);
// Recovery / last-session file (getApplicationDataPath()+recoverySession.jcs).
bool getHasRecoverableSession();
bool loadRecoverySession();     // loads it; does NOT delete (caller decides)
void writeRecoverySession();    // writes it unconditionally
void removeRecoverySession();
// The crash-recovery session file sessionManager.writeCrashSession() writes.
std::string recoverySessionPath();
// Recent sessions (manager keeps sett.recentSessions, cap 5).
std::vector<std::string> getRecentSessions();
void setRecentSessions(const std::vector<std::string>& paths);
// Recent playlists (sett.recentPlaylists, cap 5). loadPlaylistFile /
// savePlaylistFile push onto this automatically; these seed/read back QSettings.
std::vector<std::string> getRecentPlaylists();
void setRecentPlaylists(const std::vector<std::string>& paths);
// Startup-session preference (0 Empty / 1 Reopen / 2 Ask).
int  getStartupSessionBehavior();
void setStartupSessionBehavior(int mode);
// General prefs: read-only accessors so MainWindow_qt.cpp avoids including
// gfcStructures.h (it drags glad, incompatible with QOpenGLWidget in this TU;
// developer_notes.md §1).
bool getStartFullscreen();
bool getOpenLoadWindowAtStartup();
std::string getDefaultBrowsePath();
// Color-correction favorites (slot 0..4, on the active plate).
void saveCCFavoriteFromActive(int slot);
void applyCCFavoriteToActive(int slot);
// Brought-back JefeCheck 1.7 keys, all on the active plate. Channel 0 R, 1 G, 2 B, 3 A
// (a toggle follows gfcPlate: solo the channel, or back to RGB if it already is solo).
void toggleChannelOnActive(int channel);
bool getChannelOnActive(int channel);
void showTrackOnActive(int track);       // 0..3
void scrollLUTOnActive(int direction);   // +1 / -1
// FX-stack favourites (slot 0..4): load replaces the stack, append adds to it.
void loadFXFavoriteToActive(int slot);
void appendFXFavoriteToActive(int slot);
void saveFXFavoriteFromActive(int slot);
// The favourites file holds colour and FX favourites. Colour favourites load at startup;
// FX favourites load once the FX autoload has finished, because each FX is looked up among
// the loaded effects. Until then a save keeps the file's FX favourites as they are.
bool saveFavoritesFile(const std::string& path);
bool loadCCFavoritesFile(const std::string& path);
bool loadFXFavoritesFile(const std::string& path);
std::string getFavoritesFilePath();   // getApplicationDataPath()+favorites.jcs
// Tests: getFavoritesFilePath() returns `path` instead (empty = the real file again), so a
// test that saves a favourite never touches the user's.
void setFavoritesFilePathForTest(const std::string& path);

// --- Notes dock ---------------------------------------------------------------
// NotesPanel_Qt must not include gfcreview.h / gfcrevision.h / gfcnote.h; only
// this TU may (developer_notes.md §1). The dock uses the plain-data accessors below.

// One drawn note, flattened out of gfcNote so the panel never touches the
// polymorphic type. typeIndex mirrors gfcNoteType (0 stroke, 1 arrow, 2 box,
// 3 text) without pulling in gfcnote.h's enum.
struct NoteRow {
    std::string id;
    std::string author;
    int   typeIndex = 0;
    int   quadID = 0;
    int   from = 0, to = 0;
    bool  always = false;
    float colorR = 1.0f, colorG = 0.2f, colorB = 0.2f;
    int   size = 3;
};

// One round of notes and the notes drawn on THIS plate within it (a shared
// gfcReview can hold notes for other quads too -- see gfcNote::quadID in the
// spec -- those are filtered out here since this plate's dock only shows its
// own markup).
struct RevisionRow {
    std::string id;
    std::string author;
    long long   created = 0;   // time_t, widened for the panel's plain int use
    bool        locked = false;
    std::vector<NoteRow> notes;
};

// Revisions for the media loaded on `plateIdx`, most-recent first. Empty
// (not an error) when nothing is loaded or no notes have been drawn yet.
// Lazily loads the sidecar the first time a given plate's media is asked
// about (gfcNoteStore::load), then serves the in-memory gfcReview after
// that, the same lazy-load-once shape gfcSessionManager uses for its XML.
std::vector<RevisionRow> notesForPlate(int plateIdx);

// True when `plateIdx` has media loaded (so the dock's controls should be
// enabled even if no notes have been drawn on it yet).
bool notesAvailableForPlate(int plateIdx);

// Lock/unlock state of `plateIdx`'s review, for the dock's single "Lock
// Round" button (it flips to "Unlock Round" and back rather than being two
// buttons -- mirrors the transport play/pause toggle).
enum NoteLockState { NOTELOCK_NONE = 0, NOTELOCK_OPEN = 1, NOTELOCK_LOCKED = 2 };
int  noteLockState(int plateIdx);

// Locks the open (last unlocked) revision, persists the sidecar, and
// broadcasts GFCNETID_REVISIONLOCKMESSAGE (see gfcnetworkmanager.h). Returns
// false (refuses, changes nothing) when there is no open revision, or when
// !isNotesHost().
bool lockOpenRevision(int plateIdx);

// Unlocks the most recent revision if it is locked, persists the sidecar, and
// broadcasts GFCNETID_REVISIONUNLOCKMESSAGE so every peer unlocks it too.
// Returns false when nothing is locked, or when !isNotesHost().
bool unlockLatestRevision(int plateIdx);

// True when this client may lock/unlock: solo (no remote session) is always
// allowed; in a session, only the host may (mirrors "Locking is a host
// action" in the design). Also gates the dock's lock button enablement.
bool isNotesHost();

// The name attributed to notes THIS client adds/removes -- sett.nickName,
// falling back to "local" when unset (matches the Remote panel's nickname
// field, preferences.remote.nickname.edit).
std::string localAuthorName();

// True when `noteId` on `plateIdx` may be removed by this client: its
// revision must be unlocked, and the requester must be the note's author or
// the session host (mirrors "Removal is limited to the note's author or the
// host" in the spec). Query-only, for the Remove button's enabled state.
bool canRemoveNote(int plateIdx, const std::string& noteId);

// Removes `noteId` from `plateIdx`'s review, persists, and broadcasts
// GFCNETID_NOTEREMOVEMESSAGE. Refuses (returns false, changes nothing) when
// !canRemoveNote -- callers should already have disabled the control, this
// is the belt-and-suspenders check.
bool removeNoteFromPlate(int plateIdx, const std::string& noteId);

// --- Drawing-tool selection ---------------------------------------------
// State only: the reviewer's chosen tool/colour/size, so the dock does not
// reach into gfcPlate directly.
enum NoteTool { NOTETOOL_FREEHAND = 0, NOTETOOL_ARROW, NOTETOOL_BOX, NOTETOOL_TEXT };
void setActiveNoteTool(int tool);
int  activeNoteTool();
void setActiveNoteColor(float r, float g, float b);
void getActiveNoteColor(float& r, float& g, float& b);
void setActiveNoteSize(int size);
int  activeNoteSize();

// Bare `N` visibility toggle (MainWindow_qt.cpp); on-screen only, the overlay
// call site in gfcPlate.cpp reads it.
// --- Mouse drawing on the viewport --------------------------------------
// Armed by picking a tool in the Notes dock; disarmed by Escape or by
// toggling the tool off. While armed the viewport draws instead of panning,
// which is why it is an explicit flag rather than "a tool is selected" —
// a reviewer who has ever touched the dock would otherwise lose panning
// for the rest of the session.
bool noteDrawingArmed();
void setNoteDrawingArmed(bool armed);

/** Begin a note on the plate under the cursor. Framebuffer coords, GL y-up.
    False when the point misses the image or the round is locked. */
bool noteDrawBegin(int xFb, int yFb, int plateIdx);
/** Extend the in-progress note. No-op when none is in progress. */
void noteDrawAppend(int xFb, int yFb);
/** Commit: add to the open revision, broadcast, save the sidecar.
    False when nothing was in progress or the note was degenerate. */
bool noteDrawEnd();
/** Discard an in-progress note (Escape). */
void noteDrawCancel();
bool noteDrawInProgress();
/** True when the in-progress note is a text note, which needs its words
    before noteDrawEnd() will commit it. */
bool noteDrawIsText();
/** Set the words of the in-progress text note. No-op for other note types. */
void noteDrawSetText(const std::string& text);

/**
 * Scripting hooks for demos and tests. They drive the SAME draw session the
 * pencil uses, taking normalised image coordinates instead of mouse
 * positions, so noteDrawEnd() then commits, broadcasts and saves exactly as it
 * does for a real stroke -- only the input is synthesised. demoNoteBegin()
 * refuses wherever the pencil's own begin would: no media, or a locked round.
 * tool is a NoteTool value.
 */
bool demoNoteBegin(int plateIdx, int tool, float nx, float ny,
                   float r, float g, float b, int size);
void demoNoteAppend(float nx, float ny);

/** Push every plate's notes from the review store into the renderer. Call
    after anything that changes a review: a draw, a sync event, a media load. */
void syncPlateNotes();

/**
 * One piece of media in the session, for the review summary and the review
 * package. `mediaPath` is the normalised pattern notes are keyed by;
 * `anyFramePath` is a real file of it. `track` is the first track (0..3)
 * holding it, or -1 when only a playlist item does — then `playlistItem` and
 * `playlistTrack` say which item and which of its tracks.
 */
struct SessionMedia {
    std::string mediaPath;
    std::string anyFramePath;
    int track = -1;
    int playlistItem = -1;
    int playlistTrack = -1;
};

/** Tracks A–D in order, then every playlist item's tracks in playlist order;
    a media already listed is not repeated. */
std::vector<SessionMedia> getSessionMediaSet();

/** The summary model for @a media, from the in-memory reviews (sidecars load
    on first touch). Thumbnail paths are left empty. */
gfcReviewSummary::Doc buildReviewSummary(const std::vector<SessionMedia>& media,
                                         const std::string& title);

/** The first plate showing @a track, or -1. */
int plateShowingTrack(int track);

/**
 * Points plate @a plateIdx at round @a roundIndex of the review for
 * @a mediaPath only, whatever plate those notes were drawn on. The plate draws
 * copies owned by the bridge until the next syncPlateNotes(), which restores
 * the normal list. Returns false for an unknown plate or round.
 */
bool setPlateNotesToRound(int plateIdx, const std::string& mediaPath, int roundIndex);

/**
 * Makes sure @a track has its frame list, starting the track's load when it
 * has none (a single image quick-loaded shows as a preview without one).
 * Only STARTS the async load -- gfcSequence::forceLoad (what a forRender=true
 * frame request falls back to for a frame not yet decoded) needs that frame's
 * load params, which are recorded only once the loader thread has reached it,
 * so a render immediately after this call can still see an empty frame. The
 * caller must wait for at least one decoded frame (see renderSummaryThumbnails
 * in MainWindow_qt.cpp) before rendering. Returns whether the track now has
 * frames.
 */
bool prepareTrackForRender(int track);

/**
 * Whether a render of timeline @a frame on @a track can decode it: the frame is
 * loaded, or the track's async loader has reached it (gfcSequence::forceLoad
 * decodes from the load parameters recorded then). False for a frame outside
 * the track.
 */
bool isTrackFrameReady(int track, int frame);

/**
 * Whether @a track's frame at timeline @a frame can be loaded: true for any
 * frame inside a loaded track, since every frame keeps its load parameters
 * and a forced load decodes it; false outside the track. Nothing restarts
 * (no reload, no announcement, no crash-session write); @a allowAnnounce is
 * kept for the callers.
 */
bool restartTrackLoadAtFrame(int track, int frame, bool allowAnnounce);

/**
 * Frees every resident frame of @a track, as the rolling cache does when it
 * evicts; returns how many. The frame cache loads them back around the
 * playhead. Deletes textures, so the viewport GL context must be current.
 */
int evictTrackFrames(int track);

/**
 * Puts back a playlist selection read earlier with getSelectedPlaylistItem()
 * and currentContentIsPlaylistItem(): selects item @a index (-1 for none) and
 * sets whether the loaded content counts as that playlist item (auto-advance
 * arming). Loads nothing and, unlike a playlist load, sends nothing to remote
 * peers.
 */
void restorePlaylistSelection(int index, bool contentFromPlaylist);

/**
 * Mutes (or unmutes) what this client sends to remote peers when local state
 * changes -- seeks, play/pause, in/out, FX, playlist -- the same switch the
 * network client flips while applying an inbound message. Only mute around
 * work that pumps no events: an inbound message unmutes it when applied.
 */
void setRemoteBroadcastsMuted(bool muted);

/** Every frame file of the sequence @a anyFramePath belongs to, in frame order. */
std::vector<std::string> listSequenceFrames(const std::string& anyFramePath);

/** The sidecar document of the in-memory review for @a mediaPath (loaded on first touch). */
std::string reviewXmlForMedia(const std::string& mediaPath);

/** The fingerprint recorded on the review for @a mediaPath, or "". */
std::string reviewFingerprint(const std::string& mediaPath);

/** Records @a fingerprint on the review for @a mediaPath and saves its sidecar.
    Returns false when the sidecar could not be written (the value stays in memory). */
bool setReviewFingerprint(const std::string& mediaPath, const std::string& fingerprint);

/** The source file of the loaded LUT sessions call @a lutName, or "" when none is loaded under that name. */
std::string lutSourcePath(const std::string& lutName);

/** What loadLUTFileReportingConflict() did with a LUT file. */
enum class LutLoadOutcome {
    Loaded,                   // a new LUT was added
    SameAlreadyLoaded,        // a LUT of this file name is loaded and its source has identical bytes
    DifferentAlreadyLoaded,   // the name is loaded but its bytes differ, or its source can't be read
    Failed,                   // the file could not be loaded
};

/** Loads the LUT at @a path like loadLUTFile(), but says whether a LUT of the same
    file name was already loaded and, if so, whether it is the same file. The caller
    makes the GL context current. */
LutLoadOutcome loadLUTFileReportingConflict(const std::string& path);

/** Whether @a path lies inside a directory LUTs autoload from (sett.lutPath, the bundle FX/, ./FX/). */
bool isInstallLutPath(const std::string& path);

/** Drops the in-memory review for @a mediaPath and republishes plate notes, so
    the next use reads its sidecar from disk again (after a package merge). */
void reloadReviewFromDisk(const std::string& mediaPath);

/** Preferences -> Search Paths. */
std::vector<std::string> getSearchPaths();
bool getSearchPathsRecursive();
/** Sets the search paths for this run (not persisted); @a enabled is "use search paths". */
void setSearchPaths(const std::vector<std::string>& paths, bool recursive, bool enabled);
/** Review-package relink: whether the (slower) fingerprint step also runs. Default off. */
bool getRelinkByFingerprint();
void setRelinkByFingerprint(bool on);

/** Whether an FX with this name is loaded. */
bool isFxLoaded(const std::string& fxName);

/** JEFE_VERSION (gfcStructures.h), for callers that cannot include that header
    themselves (it drags glad, which doesn't share a TU with Qt's QtGui on macOS). */
std::string appVersion();

/**
 * Put one of each note type on a plate, for --notes-demo. Coordinates are
 * literal normalised values so the result is identical every run, which is
 * what makes it usable as a visual regression shot rather than a picture.
 */
void addDemoNotes(int plateIdx);

/**
 * Decodes frame `index` (0-based) of a movie to float RGB (w*h*3, unclamped)
 * with the same YUV->RGB maths as the GPU upload pass (file matrix/range,
 * chroma siting, nearest luma), i.e. the picture a 16-bit track shows. Used
 * by Stamp Notes on movies; non-planar layouts go through the same CPU
 * conversion their upload uses. Opens a reader of its own (sound off).
 */
bool decodeMovieFrameRGB(const std::string& path, int64_t index, int& w, int& h,
                         std::vector<float>& rgb, std::string* err);

/** Outcome of stampNotesIntoExr(), so the caller can report it plainly. */
struct NoteStampResult {
    std::string sourcePath;   // the frame file on disk the stamp copied from
    int width = 0;
    int height = 0;
    int noteCount = 0;        // notes embedded in the header (the whole review)
    long markedTexels = 0;    // non-transparent texels in this frame's notes layer
    std::string error;        // set when the stamp failed
};

/**
 * Copy the plate's CURRENT frame file to outExr with its notes
 * attached -- the review's geometry as a jefecheck:notes JSON header
 * attribute, and this frame's visible markup rasterised into a notes.R/G/B/A
 * layer. The beauty channels come from the file on disk; nothing is
 * re-rendered, so the FX stack and colour correction cannot alter them.
 *
 * Requires the viewport GL context to be current, because the layer is
 * rasterised on the GPU. outExr must end in .exr and differ from the source.
 */
bool stampNotesIntoExr(int plateIdx, const std::string& outExr,
                       bool writeHeader, bool writeLayer,
                       NoteStampResult& result);

bool notesVisible();
void setNotesVisible(bool visible);
void toggleNotesVisible();

/** Decode-and-upload benchmark (--upload-bench <dir>): loads every image in
    @a dir at each bit depth (8-bit, 16-bit, half), timing the decode and the
    GL upload separately, and reads the first half-float texture back to check
    that values above 1.0 survive. The GL context must be current. Prints
    UPLOAD-BENCH lines; returns 0 when the half-float texture keeps HDR values
    (the footage must contain some), 2 otherwise. */
int runUploadBench(const std::string& dir);

}  // namespace jefe::qt

#endif
