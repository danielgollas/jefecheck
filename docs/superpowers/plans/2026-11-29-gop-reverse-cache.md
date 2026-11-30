# Keyframe-group keep for reverse long-GOP reads: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** After a backward seek, `gfcMovieReader` keeps the frames it decodes on the way to the requested frame, so the next reverse reads are answered without decoding.

**Architecture:** The keep is a per-reader `std::map<int64_t, std::shared_ptr<AVFrame>>` in `Impl`, filled by `decodeUntil` after a seek and capped in bytes. The loader thread sets the cap before each job from the cache budget. `readFrame` serves a kept frame without touching the decoder.

**Tech Stack:** C++20, libav*, existing `--video-load-test` (MOVIE-READER) self-test.

**Spec:** `docs/superpowers/specs/2026-11-29-gop-reverse-cache-design.md`

## Global Constraints

- Intra-only codecs (ProRes, DNx) and forward/onward reads behave exactly as today.
- Frames match a fresh random-access read bit for bit.
- The keep never exceeds its cap. A cap of 0 keeps nothing.
- libav headers stay in `gfcMovieReader.cpp` only (pimpl).
- Ruling (my call, differs from the spec's process-wide atomic): the cap is **per reader** (`setKeepBytes`), set by the loader to `budgetBytes() / 4 / tracks with footage`. That's simpler, and each track gets its share directly.
- Ruling: the keep is cleared on `seekTo`, a hardware fallback and close. Not on onward reads: in reverse, the cache also asks for frames just behind the playhead, which are ahead of the decoder, and clearing would throw the group away.

## Review Focus

- A reverse read after a timestamp gap (`gap_25.mov`): kept frames carry their real index. Test: reverse-read the gap clip, frames match a fresh read.
- Cap smaller than one frame: nothing kept, reads still correct. Test: cap 1 byte.
- Hardware decoding on: kept frames are system-memory copies. The H.264 test runs with hardware allowed (the default).
- Alternating reverse and forward reads (reverse play's behind frames): a forward read doesn't clear the keep and still decodes the right frame.
- Close/reopen: the keep doesn't leak across `open`.

---

### Task 1: The keep in gfcMovieReader

**Files:**
- Modify: `src/gfcMovieReader.h` (public API)
- Modify: `src/gfcMovieReader.cpp` (`Impl`, `decodeUntil`, `seekTo`, `readFrame`, `fillFrame`, hardware fallback, close)
- Test: `src/gfcMovieSelfTests.cpp`

**Interfaces:**
- Produces:
  - `void gfcMovieReader::setKeepBytes(size_t bytes)`, with a default of 256 MB.
  - `size_t gfcMovieReader::keptBytes() const`.
  - `int64_t gfcMovieReader::keepHits() const`, which counts reads served from the keep.

- [ ] **Step 1: Write the failing tests** in `gfcMovieSelfTests.cpp`, after the long-GOP block. For each of `h264_longgop_25.mp4` and `hevc_longgop_25.mp4`:
  - Forward-read 0..47 into `want[k]`.
  - On a fresh reader, read 47→0 and sum `videoPacketsSent()`.
  - Check: every frame has `fr.index == k` and its bytes equal `want[k]`; total packets ≤ 2 × 48; `keepHits() > 0`.
  - Print `MOVIE-READER: <clip> reverse 47..0, N packets, H kept hits`.
  - Cap: on a fresh reader with `setKeepBytes(3 * frameBytes)` (frameBytes = `keptBytes()` growth from one kept frame, or w×h×1.5 for 8-bit 420), reverse-read 47→0. Check `keptBytes() <= cap` after every read and that the frames still match.
  - Cap 1 byte: `keepHits() == 0` and the frames match.
  - Mixed: read 30, then 29 (kept), then 31 (onward), then 28 (kept). Check all match `want` and `keepHits() >= 2`.
  - Gap clip: reverse-read 40→0 of `gap_25.mov`; every frame equals a fresh reader's read of the same index.
  - ProRes: the existing reverse block also checks `keepHits() == 0`.
- [ ] **Step 2: Build and run** `--video-load-test`. Expect a compile failure (no `keepHits`).
- [ ] **Step 3: Implement.**
  - `Impl`: add `std::map<int64_t, std::shared_ptr<AVFrame>> keep`, `size_t keepBytes = 0`, `size_t keepCap = 256 MB` and `int64_t keepHits = 0`.
  - `frameBytes(const AVFrame*)` sums `f->buf[i]->size`.
  - `decodeUntil(index, err, bool keepBelow)`: when `keepBelow`, each frame with `idx < index` is inserted (an index already present replaces the old one). Then drop from `keep.begin()` while `keepBytes > keepCap`. Any frame larger than the cap is simply not kept.
  - `clearKeep()` runs in `seekTo`, in the hardware-fallback path (before its seek) and in close/open.
  - `readFrame`:
    - If `!(last && index == lastIndex)` and `keep` has `index`, move the frame into a `served` shared_ptr, erase it, `++keepHits`, and fill from `served`.
    - Otherwise, use the existing path, passing `keepBelow = !onward`.
    - `fillFrame(const std::shared_ptr<AVFrame>&, int64_t index, out)` sets `out.owner` to that frame.
    - `pumpAudio` and `readAhead` still run for a kept frame.
- [ ] **Step 4: Run** `--video-load-test`. Expect `MOVIE-READER` pass with 0 failures and the new printf lines.
- [ ] **Step 5: Commit** `Movie reader keeps the keyframe group it decodes past after a backward seek`.

### Task 2: The loader sets each reader's cap from the budget

**Files:**
- Modify: `src/gfcFrameCache.h/.cpp`: `int footageTracks() const` (tracks with `first >= 0`, at least 1).
- Modify: `src/gfcSequence.cpp` loader loop (~line 1365): before `loadFrame`, if `movieReader`, call `movieReader->setKeepBytes(size_t(std::max<int64_t>(0, frameCache.budgetBytes() / 4 / frameCache.footageTracks())))`.
- Docs: `developer_notes.md` §38 (the long-GOP bullet) and §40: one bullet on the keep, its cap and when it clears.

- [ ] **Step 1:** Add a `--cache-test` check (CACHE-TRACKS or CACHE-POLICY block): `footageTracks()` is 1 with one track attached and 2 with two.
- [ ] **Step 2: Implement and run** `--cache-test`. The new check passes. Other timing checks may fail under machine load; compare them with a qt-experimental build.
- [ ] **Step 3: Commit** `Loader caps each movie reader's kept frames at a quarter of its share of the cache budget`.
