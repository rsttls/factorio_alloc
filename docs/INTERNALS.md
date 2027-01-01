# Technical internals

[Back to README](../README.md)

This branch targets Factorio 2.1.28 on x86-64 Linux. It shares the core allocator, executable remapping and control behavior prefetching with `main`. All optional optimizations are off by default on `2.1.28-experiemental`; setting [`FA_ALL_OPT=1`](CONFIGURATION.md#optional-features-vanilla-exact) enables the verified `2.1.28` preset (with automatic CPUID-based `FA_CB_OPT=1` on Intel and `FA_CB_OPT=2` on AMD).

## Executable identification

The graphical standalone (`full`), Steam and headless x86-64 executables all report version 2.1.28 build 88205. Each has a distinct GNU build ID. The Steam launcher at `bin/x64/factorio` selects `bin/x64_/factorio` on x86-64. The allocator reads the main executable's GNU build ID from mapped ELF notes. Both graphical builds group an eight-byte-aligned GNU property with four-byte-aligned notes. The parser advances by each padded record size.

Hooks that require a known build ID accept only these three verified IDs. They still check the relevant symbols and instructions. The NURBS, collector fanout and orbital slot hooks compare full functions against fingerprints specific to the detected build because relative addresses differ. A missing ID, a different ID or a failed code check leaves the affected hook off.

## Core allocator

- **Unified virtual pool.** Reserves up to 128 GiB of virtual address space for Factorio, with lazy 1 GiB HugeTLB backing at the front and seamless overflow into 2 MiB THP. Allocations that exceed the pool can use a separate `mmap` fallback.
- **Call-site promotion and ELF function grouping.** Small numbers of allocations stay in per-class nursery arenas. Frequently allocating sites get dedicated arenas. With `FA_SYM=1` (default), the allocator reads the executable’s ELF `.symtab` and groups promoted sites of the same size class by their enclosing function. This allows related allocations from multiple call sites in a loader or constructor to share an arena. Unresolved callers use individual call sites when symbol grouping is available. If symbols are unavailable or `FA_SYM=0`, grouping uses caller-PC buckets of 256 bytes by default.
- **C++ wrapper unwinding.** The allocator recognizes supported epilogues of statically linked `operator new`, `operator new[]`, and nothrow forms in the executable to attribute allocations to their callers.
- **Arena capacity.** The process has 16,384 arena IDs, including the per-class nurseries and nine reserved alignment arenas. IDs remain assigned even after all slabs in an arena are recycled. At capacity, promoted sites can still join an existing function arena. Sites that need a new arena stay in their size class's nursery.
- **Slabs and spans.** The pool uses 64 KiB allocation quanta and 32-byte page metadata. Small and medium objects use slabs that can grow geometrically up to 2 MiB. Large objects use contiguous page spans. Per-arena min-heaps and next-fit allocation concentrate live objects in active slabs. Empty slabs can be recycled. Freed pages stay in the pool for reuse until the program calls `malloc_trim`, which returns free 2 MiB ranges to the kernel. 1 GiB HugeTLB pages are never returned.
- **Cache-conscious layout.** 64-byte alignment, odd-cache-line strides and base-offset coloring reduce cache-set conflicts. Worker threads can reuse recently freed objects through per-arena thread-local magazines.

## Huge-page executable remapping (`FA_HUGE_TEXT`)

Huge pages can also reduce instruction and read-only data TLB misses. At startup, the allocator uses the ELF program headers to find complete 2 MiB-aligned portions of the executable's segments. It copies their contents to aligned anonymous mappings, requests THP collapse and remaps them at their original virtual addresses with the appropriate protections.

- `FA_HUGE_TEXT=0` disables remapping.
- `FA_HUGE_TEXT=1` remaps executable segments.
- `FA_HUGE_TEXT=2` (default) also remaps read-only load segments and GNU RELRO ranges.

Executable remapping requires kernel support for `MADV_COLLAPSE`. If collapse or remapping fails, the original segment mapping is retained.

## Control behavior prefetching (`FA_CB_OPT`)

This optional accelerator replaces `ControlBehaviorManager::update` with a batched, three-stage AMAC (Asynchronous Memory Access Chaining) prefetch pipeline. The installer uses the executable's ELF `.symtab` to discover the manager and its finish function, and decodes the machine code to recover the relevant field offsets and virtual-table index. Installation requires a recognized layout and a patchable function prologue. Before the installation a small interpreter runs the native function on made-up behavior lists. It has to update every behavior once and in order and to finish each claimed batch, with the same arguments as the replacement and without any other work. A stripped binary or an unrecognized layout leaves the native update function active, and the allocator prints `[FA] warn: FA_CB_OPT has no effect` to stderr at startup.

### Pipeline and dispatch

- **Batching.** Each worker claims up to `FA_CB_BATCH` behaviors (64 by default) at a time with an atomic increment, reducing contention on the shared index. The original finish routine runs for each claim.
- **Stage 0 (`D1=16`).** Prefetches the behavior at that lookahead distance into the cache.
- **Stage 1 (`D2=10`).** Reads the behavior's vtable, looks up the pointer adjustment and direct jump target when a supported thunk is recognized, and prefetches its body. The worker reuses the last vtable lookup across adjacent behaviors and keeps a 128-entry thread-local vtable cache.
- **Stage 2 (`D3=4`).** Prefetches the connected red and green wire networks for behaviors whose wire layout was decoded. A disconnected wire uses the behavior address as the hint target.

Each worker uses a fixed dispatch ring and preserves the order of behaviors within a claimed batch. An unresolved thunk target falls back to virtual dispatch. Batches with at most `D1` items use the regular virtual-dispatch loop.

### Modes

| `FA_CB_OPT` | Behavior |
| :---: | :--- |
| `0` | Original Factorio worker. |
| `1` | Default outside AMD. Batched prefetching using temporal `PREFETCHT0` hints for the behavior body. |
| `2` | Default on AMD. Batched prefetching using non-temporal `PREFETCHNTA` body reads and temporal pointer and network hints. |
| `3` | Batching alone, with regular virtual dispatch. |

### Mode 2 state write hints

For a recognized `GenericOnOffControlBehavior` layout, Stage 1 prefetches the behavior base, the decoded wire fields (one hint if they share a cache line), and offsets `+0x100`, `+0x180` and `+0x1c0`. Mode 2 can replace the final body read hint with `PREFETCHW` at the decoded state byte. This is enabled by default with `FA_CB_PREFETCHW=1`.

The installer requires CPU support for PRFCHW and a decoded state offset between `0x1c0` and `0x1ff`, at least 64 bytes after each wire field. If these conditions fail, the worker uses the read hint. Set `FA_CB_PREFETCHW=0` to disable the write hint. The installer selects the worker once, so the update loop does not repeatedly test the setting.

Prefetch effectiveness depends on the CPU and the distribution of behaviors in the save. The batch-only mode provides a baseline for measuring the effect of prefetching separately from batching.

## Electric networks

The energy hooks require AVX2 and matching `ElectricSourceGroup::getDemand` and `useDemand` implementations. The preset requests three related optimizations.

- `FA_EN_OPT=1` processes four values at a time, skips zero-demand blocks and avoids redundant stores. Partial-power calculations keep multiplication and addition separate to preserve Factorio's rounding.
- `FA_EN_SPARSE=1` records changed blocks during demand calculation. At full power, eligible groups can update just those blocks. If more than 25% of the blocks change, the default threshold sends the group through the dense path.
- `FA_EN_WINDOW=1` divides demand calculations between the calling thread and one helper. A window needs at least two eligible groups with non-overlapping buffers and at least 4,096 sources in total by default. Work is assigned largest group first. Results are consumed in game traversal order.

Sparse replay and parallel windows also need the network manager hook. Parallel windows require a recognized network layout. See [diagnostics](TROUBLESHOOTING.md#compatibility-and-diagnostics) to distinguish installation from actual use.

## Entity updates

With `FA_EOL_OPT=2`, the installer checks eight entity update loops. Both ends must align with instruction boundaries. A direct branch from elsewhere in the function into the loop interior rules out replacing that loop. Each recognized loop prefetches upcoming list nodes and entity data while updates stay on the main thread. The Lab loop also checks energy and handles deactivation. Unrecognized loops keep their native implementation. The call of the replacement is written into the replaced loop itself and not into a page of our own, because an exception has to unwind through it: a script error in an event which an update raises ends the scenario, and a frame without unwind info would turn that into a crash. A positive `FA_EOL_MASK` selects individual lists using the [documented bit positions](CONFIGURATION.md#optional-features).

With `FA_EOL_WIN=4` (enabled by default under `FA_ALL_OPT=1` when `FA_EOL_OPT` is `1` or `2`), the Inserter loop uses a register-resident K=4 sliding window with state-gated 1-hop and 2-hop target prefetching (`TransportLine`, `ContainerEntity` inventory, and `CraftingMachine` inventory data). Field offsets are decoded from the executable at startup and the live `*iter_ptr` remains authoritative across mutations.

With `FA_EOL_PRED=1`, the Thruster and Lab loops prefetch further ahead than the list links allow. Following links costs one dependent cache miss per node. Entities which stay in a list keep their order from tick to tick, and woken entities are linked at the front, so each pass records the visited nodes and the next pass uses that record to prefetch nodes 8 to 10 visits ahead. The record is aligned by node identity, and after a mismatch the loop searches for its place again and follows the links meanwhile. Recorded addresses are only prefetch hints. The live `*iter_ptr` still decides what is updated, so results do not change. Lists shorter than 16 nodes use the ordinary loop. Loops with longer updates got slower with this scheme and are not covered (Exp 50). Labs also get their whole research progress vector prefetched, 16 bytes per science pack and searched from its start, not only its first cache line.

The record belongs to one list head and is replaced on every pass, so there is nothing to invalidate. It may name entities which are gone or whose memory holds something else by now. That is allowed, because recorded addresses go to prefetch instructions only and are never read. Everything which is read comes from the live list: the next node before the update, and `*iter_ptr` after it, as the game moves that pointer when the next entity is removed during an update. There is no shadow mode, since a prefetch has no result to compare. `FA_EOL_PRED=2` counts how often the record was in step, and matching checksums are the evidence for the unchanged order.

## Inserter stack search

An inserter which takes from an inventory walks its stacks from the last to the first. It passes over empty stacks, stacks with the same item as the last one it took up and, with an item in hand, stacks of other items. Chests are filled from the front, so mostly empty chests cost the most: one 600 UPS base looks at 412,000 stacks per tick this way, 37 per search. `FA_INS_STACKS=1` hands these stretches to a loop which tests four stacks at a time and returns to the native loop at the first other stack. Stacks whose items carry data are compared by the native code. `FA_INS_STACKS=2` lets the native loop do everything and checks that it takes up exactly the stacks found by the new loop.

Nothing is kept between searches, so there is nothing to invalidate. The new loop only reads, and it repeats the three native reasons to pass over a stack. Filters, the pickup and everything else stay in the native code, which sees the same first stack as before. The patch replaces two places in `Inserter::update` and relies on the registers which are live there: the stack, the size left, the last stack taken up and the inserter. A fingerprint of the whole function guards this.

## Platform hub totals

Wait conditions, circuit conditions and orbital logistics ask for the item totals of a platform hub. The native code walks every slot for that, up to 11,000 per call on `Megabase_600`, and finds 6 to 28 different items. The requester of the hub already keeps the totals of the main inventory and updates them on every transfer. `FA_HUB_COUNTS=1` (enabled by `FA_ALL_OPT=1`) copies those totals and counts the trash slots when requested. It uses the native walk for other entities, unexpected requester modes or inventories, and nonempty destinations.

The requester retains keys for items that have left the hub. A zero can also mean that the sum of a modded item wrapped to zero in 32 bits. The native walk keeps that key. Before dropping a zero, the hook checks that the main inventory slot count times the prototype stack size fits in 32 bits. If the bound fails or the prototype is unavailable, the entire call uses the native walk.

The game keeps the totals current itself, and `FA_HUB_COUNTS` keeps no copy. They are updated by `LogisticPoint::postTransferHook` and counted again by `LogisticPoint::reInitSupply`, for example after sorting the inventory. Resizing, as when a cargo bay is removed, does not count again and does not need to: every stack which no longer fits is cleared first, and that reports its items as removed. The one known gap is an owner marked for deconstruction: transfers are not followed then, and cancelling does not count again. Hubs have the flag `not-deconstructable`, and a hub without it, which only a mod can cause, goes to the native walk. The order of the result is the same, as both lists are sorted by item and quality. `FA_HUB_COUNTS=2` runs the native walk as well and compares both lists. Direct calls of `Inventory::sumCounts`, for example in orbital logistics, are not covered.

## Asteroid chunks

`SpacePlatform::update` moves every asteroid chunk of a platform on every tick. Fast platforms have thousands of them. Chunks which entered a new tile are checked against that tile and the platform bounds, one after the other, with a cache miss and unpredictable branches for each. `FA_SP_CHUNKS=1` replaces the loop head. It moves 64 chunks at a time, collects the ones to check without branching, prefetches their tiles and checks them in the native order. Chunks above a platform tile and a full removal list continue in the native code. The arithmetic keeps the native operations and their order, without fused multiply-add, so results do not change. `FA_SP_CHUNKS=2` runs the replacement on a copy and compares positions, flags and removals with the native loop.

Nothing is kept between ticks. The replacement relies on two things. The check of one chunk depends on the chunk itself, the map tiles and the platform bounds, and the loop changes none of these for other chunks, so later chunks of a block may move before earlier ones are checked. And the native code for a chunk above a platform tile returns to the loop head, where the block continues at the next chunk. `FA_SP_CHUNKS` does not install when `FA_SP_OPT` is on.

The installer needs one of the three Linux 2.1.28 builds and a matching fingerprint of the loop.

When an asteroid dies, each new chunk is offered to every collector of the platform it will drift past. The native search walks the collector set and follows three pointers per collector, although nearly all are out of reach. `FA_AC_SPAWN=1` keeps position and squared range of the collectors of one platform in set order and tests two at a time. Testing four was not faster, and its 256-bit floating point math appears to lower the clock of Alder Lake: same cycles, 1.5% more time on a save that hardly uses the search. Collectors in reach get the native call with the same arrival tick and in the same order. The copy is dropped when `AsteroidCollector::setup`, `onDestroy`, `setupBoundingBox`, `unsetupBoundingBox` or the destructor runs, which are the places that change the set or the position of a placed collector, and when the set size or its first node differ. `FA_AC_SPAWN=2` leaves the work to the native search and compares its calls.

The copy holds one platform and is made again when another platform asks. It relies on those five functions being the only ones which change the collector set or move a collector, and on the ranges of prototypes and qualities staying the same while the game runs. The functions were found by reading the executable, and each is fingerprinted. More than 4,096 collectors on one platform, or a set which does not match its size, go to the native search. The functions in `setup` and `onDestroy` count as changes when they are entered, before the set changes, which is enough as long as no search runs inside them.

## Crafting machines

These three independent experiments target Linux 2.1.28 headless, Steam and standalone graphical builds. Each checks the build ID, symbol sizes and code fingerprints before installing. `FA_ALL_OPT=1` enables all three in mode `1`. Mode `1` uses the optimization. Mode `2` runs the original operations and compares predictions. No experiment batches inventory changes across crafts.

To collect all three shadow reports with the regular preset, add these environment settings to the usual launch command.

```bash
FA_ALL_OPT=1 FA_CRAFT_STEP=2 FA_CRAFT_ITEMS=2 FA_CRAFT_FLOW=2 FA_STATS=2
```

Look for `on=1`, nonzero `checks` and `mism=0` in each report. Shadow checks cover the local decisions below. For whole-save validation, [Exp 47](../EXPERIMENTS.md) reports matching vanilla checksums in all 140 live runs, including separate and combined configurations.

### Mid-craft work

`FA_CRAFT_STEP` intercepts the first output check in `CraftingMachine::craftWithCurrentRecipe` when progress is nonzero. Factorio handles any bonus due within its `1e-6` tolerance and any ordinary product due at the exact recipe threshold. Otherwise the check can return success immediately. On full-power electric assemblers and furnaces the hook also computes energy and speed together, charges energy once, calls native pollution and animation, and computes the step and productivity rate together. Other cases resume native energy handling. Factorio advances progress and handles every completion, including repeated crafts within a tick. A nonzero `FA_CRAFT_OPT` or `FA_CRAFT_MID` takes precedence over `FA_CRAFT_STEP`.

In `[FA CRAFT_STEP]`, `visits` counts initial probes and `due` counts probes kept native. Of the `skipped` candidates, `fast` qualify for paired arithmetic, `crossing` reach the completion loop and `poll` invoke pollution. In shadow mode expect `checks=fast`. The `bad` mask identifies discrepancies in the probe result (`1`), energy remaining (`2`), pollution argument or call presence (`4`), speed (`8`), step (`16`) or productivity rate (`32`).

### Repeated item checks

`FA_CRAFT_ITEMS` reads current stacks whenever the shared production helpers check ingredients or output capacity. It respects slot order, result quality, stack limits and the extra unit of capacity needed for fractional output. The original helpers handle fluid checks, quality changes or clamps, and occupied output slots involving spoilage or per-item data. Actual removal, product rolls, transfers and callbacks remain native.

In `[FA CRAFT_ITEMS]`, `take` and `give` count eligible input and output checks. The `missing` and `full` counts are subsets. `fallback` counts calls that required the original helper. In shadow mode expect `checks` to equal `take` plus `give`.

### Production statistics

`FA_CRAFT_FLOW` stores 4,096 index hints for the shared item-and-quality `FlatMap` of doubles used during item removal and production. The hook also applies to other callers of this specialization. Every lookup validates the current vector bounds, item ID and quality. On a miss Factorio searches or inserts the key, then the hook learns the index from the updated vector. No map pointer or accumulated amount is cached. The caller still performs each addition in order.

In `[FA CRAFT_FLOW]`, `hits` counts verified indices and `misses` counts hints that require a native search. Shadow mode compares the predicted value address against the one Factorio returns on every hit, so expect `checks=hits`.

## Inserters feeding labs

`FA_INS_LAB` uses the existing inserter window on the three recognized Linux 2.1.28 builds. It checks the build ID, method fingerprints, vtables and belt layout. Use `FA_ALL_OPT=1` or enable `FA_EOL_OPT=2 FA_EOL_WIN=4` explicitly. Window `5` also works. The inserter list must be selected. A requested `FA_INS_MOTION` or an active dynamic inserter loop takes precedence.

At each visit, an electric inserter must already be at pickup with an empty hand, both lanes enabled and no tracked item. The shortcut checks both live pickup intervals on an ordinary belt. Each reachable lane must contain a single item ID and quality with no per-item objects. The lab must have room for some science input while rejecting every offered pack. The check uses current stacks, research ingredients and overload multiplier. It retains no decision across visits.

The live path also requires evidence that the inserter stays awake. It refreshes each nonempty connector's access tick in pickup order. An activation sentinel, a possible transfer, an uncertain sleep decision or any other failed check leaves the original update in charge.

With `FA_INS_LAB=2 FA_STATS=2`, look for `on=1`, nonzero `checks` and `mism=0` in `[FA INS_LAB]`. Shadow mode runs Factorio's update once and checks predicted changes. The `bad` mask records differences in the iterator (1), inserter (2), energy (4), lab (8), stacks (16), belt including connector ticks (32) and line headers (64 and 128). It does not cover every game object.

With `FA_INS_LAB=1 FA_STATS=2`, `skipped` counts omitted updates and `writes` counts connector stores. Check whole-save checksums separately. Neither mode is enabled by a preset.

## Inserter belt lookups

`FA_TL_SEEK` is opt-in and independent of `FA_TL_SCHEDULE` and `FA_EOL_WIN`. The installer checks the Linux 2.1.28 build ID, the size of `Inserter::update` and the instructions at all five sites. An unsupported build keeps the original code. The flag `tl_seek=1(on=1)` confirms live installation.

Mode `1` finds the first item at or beyond the pickup range's lower bound on either lane, including the burner fuel search. It also shortens the separate position lookup for an already selected item. Factorio still handles the upper bound, item priority, filters, lane wakeups and pickup. Searches on lines with fewer than eight items, searches already at the first item and position lookups below index eight stay native.

The first gap and first squashed item mark where spacing first differs from 64 units. Positions through the earlier marker follow directly from the first item's position. The last position is the line length minus the free distance after the last item. For queries between those endpoints the lookup walks from the closer end, using the current circular buffer. A reverse search includes equal positions so it finds the first match. Each call reads fresh line metadata and relies on Factorio keeping the two markers accurate. Failed bounds or endpoint checks send the lookup back to the original loop.

Use `FA_TL_SEEK=2 FA_STATS=2` for a shadow check. This mode compares the predicted index and position with an independent forward walk that ignores both markers and the recorded length. It always runs the original game loop. Look for nonzero `checks` and zero `mism` in `[FA TL_SEEK]`. This verifies individual lookups. Whole-save checksum equivalence remains unverified.

- `pickup` and `burner` count eligible calls by lane search order. `position` counts eligible index lookups.
- `packed`, `past`, `forward` and `reverse` count direct calculations, misses beyond the final item, and walks in each direction. `fallback` counts rejected inputs after the short-search checks.
- `reads` and `native_reads` compare the number of item distances needed for the same accepted queries. These are projections in shadow mode. They exclude the upper bound and item selection.

## Collector arm blending

`FA_ALL_OPT=1` requests `FA_AC_BLEND=2` on a recognized Linux 2.1.28 build. It checks the ELF build ID, symbol size and instruction patterns in `AsteroidCollectorArm::setAsteroidChunkTarget`. It can run independently of the target search experiment `FA_AC_RELAXED`.

When an arm acquires a target, the game prepares two temporary arrays of `N` rows, where `N` is the larger of the two angle counts. Each row accumulates angles from the start of each line. The selector reads only the first `K` rows, where `K` is the smaller of the two lengths divided by their respective steps, rounded down after single-precision division and clamped to at least one. After the search the game can move the winning index back before reading the final distance. With a positive minimum retraction count that index stays inside the same prefix. For a single row the only possible winner is zero.

Mode `1` limits both arrays to one row for zero extension. Mode `2` also handles partial extension. Both change the scratch count before allocation, so the loop bounds and sized deletes agree. Native code still calculates every retained angle, resolves ties, updates the arm and recalibrates the curve. Unsupported inputs keep the original count, including empty lines, out-of-range values and a zero minimum with multiple candidate rows.

Use `FA_AC_BLEND=3 FA_STATS=2` to check the mode 2 prediction after the native search. Shadow mode keeps both arrays full size and checks the actual search length, winner and adjusted index. The summary flag `acb=3(on=1)` confirms installation. In `[FA AC_BLEND]`, look for nonzero `checks` and zero `mism` before trying live modes. These checks cover index bounds. They do not establish whole-save checksum equivalence.

- `calls` counts visits to the hook. Mode 1 ignores nonzero extensions. `fallback` counts rejected inputs.
- `zero` counts eligible zero extensions. `trimmed` counts reductions, including `partial` reductions at nonzero extension.
- `saved` out of `rows` counts omitted loop iterations. `skipped` out of `terms` counts omitted weighted angle terms across both lines. Totals cover eligible inputs. In shadow mode all reductions are projections.

## Collector arm splines

`FA_AC_NURBS` targets `AngularUniformSegmentedLine::fromNURBS` in Linux 2.1.28 build 88205. The installer checks the ELF build ID, symbol sizes and positions, and fingerprints the full conversion, basis and derivative functions. `FA_ALL_OPT=1` requests `FA_AC_NURBS=1`. It operates independently of `FA_AC_BLEND` at a different stage of collector retargeting.

Mode `1` validates the curve once per conversion. It accepts 3–64 finite, bounded control points and a normalized quadratic knot vector with triple endpoints and strictly increasing spans of at least 1e−12. The conversion frame holds the validated count. Nothing is cached between calls. Unsupported curves, rounding modes other than nearest, and samples outside the open interval (0, 1) use the native loops.

At each interior sample only three consecutive points and two differences contribute. The evaluator finds the knot interval once and accumulates both results in the original order. It retains the native float division, separately rounded reciprocal, 1e−6 cutoff and double intermediates with contraction disabled. The next sample depends on the tangent. Factorio still chooses every step, computes the angles, grows the vectors and applies the arm updates.

Mode `2` runs after Factorio computes both results and compares all four doubles by their bit patterns. Use `FA_AC_NURBS=2 FA_STATS=2` and check for `acn=2(on=1)`, nonzero `checks` and zero `mism` in the output. In `[FA AC_NURBS]`, `curves` counts conversions reaching the loop, `rejected` counts unsupported curves and `fallback` counts samples left to Factorio. `live` counts replacements in mode `1`. For timing, use `FA_STATS=0` and hold the blend mode constant.

## Orbital cargo slots

`FA_ORBIT_SLOTS=1` caches `SpacePlatformRequestsCache::getUsedSlotCount` at the two calls inside `OrbitalLogistics::canLaunchMixedRocket`. The installer checks the build ID, all three function fingerprints and both call targets. Slot counts depend on the item stack sizes, which are fixed during one `OrbitalLogistics::update`. Each update starts with an empty cache. Calls outside the update, nested updates and competing threads use native counts.

Each entry owns byte copies of the two logistic point ranges and the additional cargo range. A hit requires the same logistic point, the same three lengths and identical contents, including quality and quantity. The table has 16 buckets with separate entries for empty and nonempty cargo. Collisions evict an entry. Fewer than eight or more than 640 combined records bypass the cache. Factorio computes every miss and handles all subsequent launch decisions.

`FA_ORBIT_SLOTS=2 FA_STATS=2` returns the native result on every hit. Check `[FA ORBIT_SLOTS]` for `on=1`, `hits=checks` with nonzero counts, and `mism=0`. In mode `1`, `hits` counts avoided calls.

## Collector fanout

`FA_AC_FANOUT` targets the ordered collector loop in `CreateAsteroidChunkEffectItem::applyInternal` on Linux 2.1.28. Enable it independently of the arm and spline options. The hook requires AVX2, the expected build ID, matching function fingerprints and call targets. Fast-math builds skip installation.

Mode `1` snapshots the ordered collector pointers, centers and quality-adjusted squared radii for **one effect**. The first offset always walks the tree. Subsequent offsets in this function only generate a position, read asteroid motion, append a chunk and offer it to collectors. The code reads the new chunk and platform velocity again after each append because the vector can relocate. The last offset releases the scratch space. A later impact always rebuilds it, including a same-tick replacement with identical tree size. Nested calls, busy scratch, changed tree bounds and counts outside 4–2,048 use Factorio’s loop.

The projection uses four doubles per vector, a scalar tail and separate multiply and add rounding. Surviving lanes call the original `addProspectiveChunk` in tree order, including zero-tick arrivals. Factorio owns all filters, duplicate checks and targeter updates. The hook can fall back only before its first offer for that chunk.

`FA_AC_FANOUT=2 FA_STATS=2` rechecks every reused geometry snapshot, compares each predicted offer against the native collector, chunk and arrival tick, and verifies the final offer count. `[FA AC_FANOUT]` reports `builds` and `reused` in chunks, `pairs` in collector visits, `checks` in shadowed chunks and `mism` in discrepancies. Check for `on=1`, nonzero `offers` and `checks`, and `mism=0`.

## Chart batching

`FA_CHART_BATCH` targets the force chart loop in `Map::runUpdateTick` on Linux 2.1.28. Both base Factorio and Space Age use it. It requires BMI2, the expected executable build ID, matching function sizes, call targets and instruction sequences. It is independent of the radar sector selector. `FA_ALL_OPT=1` selects mode `1` even when combined with `FA_RELAXED=1`.

- **Submission** walks the current set of regularly charted chunks in order. A 32-entry window prefetches the two sparse grids. A pending request stays pending. For a known subchart with an existing priority bucket and room at its tail, the code sets the request bit and appends the coordinates. Factorio handles shared charts, missing entries, new priorities and storage growth.
- **Drain** starts at the front of a bucket with at least eight requests. A 16-entry window looks ahead, then checks each chunk in order. Only a strictly older change tick permits the fast path. It writes the current tick to the subchart, clears the request bit and advances the queue. Equality, a missing chunk or a changed chunk ends the batch. Factorio handles the last item, bucket deletion, iterator changes, actual redraws, callbacks and work limits. No pending queue or chunk pointers are cached across ticks.

Mode `5` isolates the chart prefetch experiment from queue changes. It copies up to 16 coordinates in order, prefetches grid cells and then their subcharts and chunk timestamps, and calls the original request function once per coordinate. Shared charts use the original iteration order without lookahead. Factorio owns the pending bits, priorities, draining and redraws. With `FA_STATS=2`, expect `native=requests`, nonzero `pipelined` on a busy unshared chart and zero `appended`, `dup` and `drained`.

Use `1` for both paths, `3` for submission only or `4` for draining only. With `2` the game performs each operation. The shadow checks the native append or duplicate and verifies each predicted clean pop at the next iteration. Set `FA_STATS=2` and check `[FA CHART_BATCH]`. Expect `on=1`, nonzero `submit_checks` and `drain_checks` on a busy chart, `mism=0` and `pending=0`. A force without players may have no chart work. `native` counts delegated submissions. `drained` counts clean pops. In shadow each pop is checked separately, so `batches` differs from live mode.

## Pollution prefetch

`FA_POLLUTION_PREFETCH=1` observes the diffusion branch of `Surface::update` on Linux 2.1.28. The installer checks the build ID, symbol sizes, instructions and activation call before patching. The hook runs after the game decides to diffuse pollution. Factorio still does all absorption, neighbor creation, arithmetic, activation and random draws in native order.

Each surface rotates through 64 lists. On the first visit the hook records the current node and four neighbor addresses from the live chunk grid. On the next rotation it issues x86 prefetch hints 12 positions ahead. It rebuilds changed positions and refreshes one stripe of otherwise stable entries per rotation. It only uses old addresses as integer identities and prefetch operands. Removing a chunk or reusing its address can waste a hint, but cannot select a neighbor or skip an update.

The history reserves about 40 MiB of demand-paged virtual memory. Each phase holds up to eight surfaces with 2,048 positions each. Overflow and missed rotations reduce coverage. Only the first thread to enter the hook maintains the history. Neither preset enables it.

With `FA_STATS=2`, look for `[FA POLLUTION_PREFETCH] on=1`. This indicates that the hook installed. A map with pollution disabled and no active pollutants can show zero visits. `visits` counts diffusion visits across surfaces, including spores on Gleba. `matched` counts nodes seen in the same position as last time. `issued` counts rows hinted ahead and does not measure CPU cache hits. `capped` counts visits beyond the row limit and `evictions` counts replaced surface slots. Short lists of 12 or fewer entries cannot benefit from the lookahead.

## Radar

- `FA_RADAR_OPT=1` uses the `PDEP` instruction to interleave coordinate bits for `Chart::beingProcessed` lookups. `FA_RADAR_SCAN=4` searches chart columns and uses the original ring order to select the first eligible sector. If it encounters an unqueued hole, it retries in ring order.

### Experimental radar queue

`FA_ALL_OPT=1` enables `FA_RADAR_QUEUE=1`. It requires a recognized Linux 2.1.28 build, BMI2 and scan mode 4. The queue only selects the sector. Factorio still handles chart requests, sharing and events.

The cache holds up to 256 squares (about 3.7 MiB) keyed by chart, surface, center and radius. Each heap orders chunks by last charted tick and original ring rank. Cached ticks are lower bounds while charting advances. Refreshing a stale minimum and repeating until the minimum is current gives the same tie winner as a full scan. Pending minima move out of the heap until their live request bits clear. The search reads current grid and request storage every time.

Chart creation, teardown, clear, unchart, copy, initialization and backward tick writes invalidate every square. The installer checks the build ID, symbols and instruction bytes before activating the hooks. Missing hooks leave scan mode 4 in place. Holes, including pending holes during a build, use the existing scan. Unsupported geometry returns to Factorio.

Start with `FA_RADAR_QUEUE=2 FA_STATS=2`. Shadow mode returns the mode 4 result and compares the queue's selection on every successful lookup. In `[FA RADAR_QUEUE]`, look for `on=1`, increasing `hits`, nonzero `checks`, and `mism=0 unexpected=0 disabled=0`. High `gen`, `holes` or `evict` counts can explain low reuse. A mismatch or an observed unexpected decrease or removal disables the queue for the process. Mode `1` skips the comparison, so `checks=0` is normal. An unobserved chart mutation outside the guarded paths could invalidate a lower bound before it reaches the root. Validate in shadow mode on representative saves before using live mode.

## Experimental `2.1.28-experiemental` additions

- **`FA_CB_SKIP`** (requires `FA_CB_OPT > 0`): Groups quiet-eligible `ControlBehavior` objects across 12 subclasses by connected `CircuitNetwork*` in a CSR wake table, skipping behaviors whose network changed-bitmask is zero and draining idle combinator energy in parallel 256-item chunks. Mode `3` (the `FA_ALL_OPT=1` default) preserves native order using the bitmap or a sorted merge. Mode `1` (the `FA_RELAXED=1` default) uses a self-deterministic two-segment wake pass.
- **`FA_CB_PREP`** (requires `FA_CB_SKIP=3`): Before the circuit workers start, `FA_CB_PREP=1` (enabled by `FA_ALL_OPT=1`) sets one bit per woken behavior and walks the bits of both groups in ascending order. `FA_CB_PREP=0` sorts the woken indices and merges them with the behaviors which always run. Woken bits are cleared while they are read. The bits of the always group are written again whenever `FA_CB_SKIP` rebuilds its wake table, so they are as valid as that table. An index which occurs twice would make the list too short. The count is compared on every tick, and the sort runs instead when it differs. `FA_CB_PREP=2` builds both lists and compares them.
- **`FA_EN_LAZY`**: Provides a vanilla-exact `BEACON_STEADY` fast-path (mode `3`, enabled by `FA_ALL_OPT=1`) that caches exact left-to-right IEEE-754 steady demand for Beacon groups, plus an experimental surplus-power multi-tick `PREFUNDED` path (mode `1`).
- **`FA_EOL_SORT`**: Periodically re-links hot `EntityOrderList` doubly-linked lists in place to improve spatial/memory locality without moving entities. Address-independent modes (`4`, `7`, `8`, `9`, `10`) are self-deterministic across Intel and AMD CPUs. A list is sorted in every tick in which the tick plus a number made from the surface and the type of the list is a multiple of `FA_EOL_SORT_PERIOD`. This uses nothing but the state of the game, so the schedule is the same in every process and after loading a save. With mode `7`, a game which was saved and loaded goes on exactly like one that kept running (checked on two saves, 600 ticks after loading). Needs one of the three known Linux builds of 2.1.28, otherwise `FA_EOL_SORT` is off with a warning.

See [EXPERIMENTS.md](../EXPERIMENTS.md) for benchmarks and detailed design notes.

### Sorting by load order

`FA_EOL_SORT=10` sorts inserters, assemblers, furnaces, labs and asteroid collectors in the order in which the save loaded them. Sorting by address is faster than sorting by position, but addresses are not the same on every run. Entities are loaded one after the other, so the load order is close to the address order and always the same.

- **What the game does:** `Surface::load` loads the entities of a surface and adds each one with a call to `Surface::addEntityWithoutSetupSafe`.
- **What the patch does:** the call goes through `eol_load_note`, which numbers the entities of the five types. A table maps the unit number to this rank. The sort reads the rank from there. The table takes up to 8 MB.
- **Entities without a rank** are built after loading. They come last, by unit number. The same happens to entities beyond 786,432 ranked ones.
- **No stale ranks:** the game never gives a unit number twice within a map. A new map clears the table.
- **Assumption:** only one map is loaded or running at a time. If the old map still sorts while the next one loads, ranks of the new map can get lost. It stays correct then, but the order differs from other runs.
- **Not the same after loading a save:** the order depends on when the map was last loaded. So a game that was saved and loaded goes on in another order than one that kept running. Mode `7` does not have this problem. Do not use it in multiplayer.
- The checksum differs from vanilla, as the update order changes.
