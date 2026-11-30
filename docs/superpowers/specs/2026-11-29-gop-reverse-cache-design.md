# Keeping the keyframe group when stepping back through long-GOP movies

Short design (a small change). Owner picked approach A on 2026-11-29.

## Why

Reverse playback of H.264/H.265 (long-GOP) movies re-decodes from the
keyframe for nearly every frame. `gfcMovieReader::readFrame` seeks back to
the keyframe before the requested frame and `decodeUntil` decodes forward
to it, throwing away every frame in between. The next request in reverse
is the frame just before, which was among those discarded. With a 30-frame
group, that's ~15 decodes per frame shown. Intra-only codecs (ProRes,
DNxHR) aren't affected: they seek cheaply.

## Goals / non-goals

- Goal: in reverse, each frame of a group decodes about once.
- Goal: the memory limit still holds (the 90 % rule, §40).
- Non-goal: changing the cache's priority or job order (§40 rulings stay).
- Non-goal: forward playback (it already decodes onward).
- Anti-goal: a 4K clip on a small budget blowing past the limit.

## Approaches

- **A, the reader keeps the frames it decodes past (picked).** Local to
  `gfcMovieReader` plus a cap set from the cache. Cheap and contained.
- B, one decode feeds the whole group into the cache. Most efficient, but
  the cache admits one frame per job, so its loader and priority code would
  need rewriting. Too big for the gain.
- C, in reverse, load each group in forward order. No memory, but the frame
  behind the playhead waits for the whole group, so reverse starts with a
  stutter.

## Design

- `Impl` gains `std::map<int64_t, std::shared_ptr<AVFrame>> gop` and
  `size_t gopBytes`.
- `decodeUntil(index, keep)`: when called after a seek (not onward), each
  frame decoded below `index` goes into `gop` instead of being freed.
  Hardware frames are already copied into system memory per decoded frame,
  so keeping them costs no extra copy.
- **Cap:** a process-wide `gfcMovieReader::setGopBufferBytes(size_t)`
  (atomic, default 256 MB). When over the cap, the frames **furthest from
  the target** (lowest index) go first, so the frames reverse needs next
  stay. The cache sets the cap on each budget change to a quarter of
  `budgetBytes()`, shared across the tracks with footage. On a 4K 10-bit
  clip with a small budget, only the few frames nearest the playhead are
  kept.
- **Accounting:** the budget is already derived from measured system
  memory (`budget = L − max(systemUsed − cacheBytes, otherFloor)`), so held
  frames shrink the budget on their own. The cap bounds how far.
- `readFrame(index)`: if `index` is in `gop`, take it out (move into a
  served slot that `fillFrame` reads, owner keeps it alive), skip the
  decoder. Decoder position (`last`/`lastIndex`) is untouched, so a later
  onward read still works.
- **Dropped:** on every `seekTo` (a new group), on close and on a hardware
  fallback. A frame is removed from `gop` as it's served, so a frame is never held twice.
- **Counter:** `gopHits()` for tests, beside `videoPacketsSent()`.

## Test (`--video-load-test`, gfcMovieSelfTests.cpp)

- H.264 and HEVC clips (keyframe every 24): read 47→0 in reverse. Expect
  `videoPacketsSent` ≤ ~2× the frame count (today it's ~12× frame count),
  every frame's bytes equal to a forward read of the same index, and
  `gopHits` > 0.
- Cap: set it to 3 frames' bytes, reverse-read, and confirm `gopBytes`
  never exceeds it and frames still match.
- ProRes (intra-only): unchanged behaviour, `gopHits` stays 0 or decodes stay one per frame.

## Left to the builder

Exact map vs. deque, where the cache sets the cap, test clip sizes.
