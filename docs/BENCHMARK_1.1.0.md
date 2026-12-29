# Fast Load 1.1.0 — what the speedup measures

**This is a Windows cache benchmark, not an end-to-end game, frame-rate or co-op benchmark.** The purpose is to compare the same work against [v1.0.2](https://github.com/druidqwerty/DirtTownFastLoad/tree/v1.0.2) without waiting for a real Workshop update or touching a player's files.

## Procedure

- December 29, 2026. Same Windows x64 machine, MSVC 19.51, C++17 `/O2 /MT`, local storage. Independent copies of 61 installed packs with 271 items. No game content is provided with the mod.
- Run both versions of `pic_cache.cpp` and `lru_cache.cpp` in a standalone harness. Run in order A–B–B–A, three fresh output folders per process. The OS file cache was not flushed, other processes were not stopped. Report medians over six passes per version, not the fastest run.
- For each pass, seed one valid generated 640×360 JPEG per item using `MakePreviewJpeg()` from the tests. Read the real mod manifests, nested item files, meshes and textures. Time `UpdatePicIndexAfterRender` with an empty index. Change only the synthetic pack revision so that **all filenames change, but all visuals are identical**. Measure `PrepassModPictures` and then the index update. Repeat the prepass once without a revision change. Disk serialization of the small index and game rendering are outside these timings.
- Separately feed 482 existing baseline JPEGs from the game to the validator and decode them independently with Pillow. All 482 decoded and passed the structural check. These are not the generated timing fixtures.

| Work for 271 items | v1.0.2 | v1.1.0 |
| --- | ---: | ---: |
| Index existing pictures | 1,986.8 ms | 629.9 ms |
| Check changed revision and reuse 271 pictures | 1,888.55 ms | 744.05 ms |
| Same revision check **including** in-memory index refresh | **1,891.85 ms** | **748.95 ms** |
| Already present, no revision change | 2.30 ms | 3.75 ms |

For the changed revision including refresh, the observed ratio is **2.53×**. For prepass alone the range was 1,691–2,041 ms vs 648–949 ms. All 271 matched on every run. A warm unchanged pass was about 1.45 ms **slower** with the additional file checks. A batch with new pictures has different costs: the mod rechecks their visual inputs after rendering to detect a concurrent change. Actual time depends on the drive, background I/O and number of changed assets.

The new prepass read 61 manifests, processed 434 binary dependencies (1,738,386,344 bytes) and avoided 26 repeated binary reads (177,570,500 bytes). The counters exclude TOML text and JPEGs. The per-pass cache stores fingerprints, not the full files.

## Separate checks

- Two runs per version of 128 allocations, reads and releases of a 4 MiB RGBA cache hit via `ImageLruCache::GetIntoBuffer`: 152.85 ms vs 83.0 ms median. This routine no longer makes the intermediate vector copy. This is not GPU time.
- Tests exercise all five preview policies using the actual detours and simulated engine callbacks. They cover one changed item in a 16-item pack, lower user limits, pictures outside the batch, `.try` markers, malformed and altered JPEGs, a corrupt index, dependency changes between scan and capture, and a 10,000-item index rewrite.
- Game acceptance is separate: isolated Dirt Town `staging5`, Windows x64, main menu and clean shutdown. No claim of an in-game 2.53× loading speedup, live two-player session or visual comparison of every vehicle.

© 2026 druidqwerty. MIT License.
