# Stall black box: design (2026-12-09)

Proposal, then an adversarial feasibility check of it, as written before anything was built. f1762380 is the emulator
build that was deployed on the BC-250 test board then (sha256-8 of the binary); its symbol map was archived on the build
host in `~/kyty-symbols/f1762380/`.

Status since: step 1 B1 is `KYTY_BLACKBOX` (src/graphics/native_gpu/nativeBlackbox.{h,cpp}, commit cb64966ad "native
gpu: stall black box step 1, manifest and bounded hold"); the agent, the manual trigger and the run manifest of B2, B4
and S0b are in `tools/bc250-runs/blackbox/`. B3 (split symbols per build) is a build-host script outside this tree.
"Box" below is the BC-250 test board, "build host" the machine that builds the emulator in an `archlinux:latest`
container. "ISSUES #n" and the run names (stl3-def12, ww25, hang-132, run 93, ...) refer to the project's run and issue
log, which is not part of this repository.

## Proposal

**Stall black box: one proposal (read-only; nothing was built, changed or started)**

**Design rule.** The emulator never gathers the evidence itself. At the first stall it only holds still for a short time and writes a few facts. An agent outside the process does the capture: full process state, GPU state and a filtered core. All questions are then answered offline against symbols kept for each build. Event history (a "flight recorder", a bounded ring of timestamped events) comes later as its own opt-in. It runs on every hot path, and ISSUES #20 hypothesis (d) is that this kind of cost hides the stall (0 stalls in 41 runs with the probe).

**Corrections and conflicts between the three inputs**
1. Build-id of the deployed binary. Two inputs say f1762380 has build-id fa38ec1c… (readelf -n). The flight-recorder input says e91a8ce8… for "the binary on the box". This is unresolved. Run `readelf -n` again before archiving anything against it.
2. "eu-stack after the release would answer question G" (retrospective) is not safe. Observation: at 12:16 Foreground Work stayed in its futex only because StopAndExit never ran. Inference: in a normal stop, StopGpu may complete the very SendCommandSync it waits on, and the process exits 0.5-2 s later. The capture must happen before StopGpu, so the minimum version needs the hold.
3. A ptrace freeze also freezes the emulator's watchdog. So the time limit must be enforced by the agent, not only inside the emulator.
4. Inference to check in the dry run: freezing a healthy game could make the watchdog report a false "gfx stall" when it resumes.

**Step 0: no build, scripts and archive only (needs the owner's go; everything below is a proposal)**
- S0a. Archive the lld map for f1762380 now: build host `_Build/linux-no-qt/kyty_emulator_clang_lld.map`, 19:35, 11.9 MB, 41,680 symbols. Key it by sha256 and build-id. The next build overwrites it.
  - Answers: question G for the deployed build without a rebuild, once a backtrace exists.
  - Cost: 12 MB per build. Keep the last 30 builds.
  - Degrades: if this is skipped, the deployed build's frames stay as addresses.
- S0b. Fixes to the capture scripts:
  - dmesg since the run's start line, with UFW lines dropped (today it is the last 40 lines, mostly UFW BLOCK);
  - a copy of the hang dump into a unique folder per event (today the shared `hang-PPSA07631` folder mixes events and holds a stale `kfd_waits.txt` from 12-07: retrospective J);
  - a run manifest at each launch: build hash, env diff, Steam up or down, presses, loggers running. This would have stopped the stall-rate accounting being corrected twice (retrospective H).
  - These would also have surfaced the unexamined line "Failed to create signal event notification slot" (176 times on 12-09).
- Value: the first two would already have closed J and H. Effort: hours.

**Step 1: minimum first version, one build, one switch**

B1. Hold and trigger in the watchdog. Switch `KYTY_BLACKBOX=1`, off by default.
- Where:
  - in WatchLoop after DumpHangLocked and WwatchFlush, just before RunHangHook and StopAndExit (nativeShadow.cpp:5495-5502);
  - same hook in DrainAndExit (:4858) and ShadowStopGpu (:11177) when the cause is a stall.
- What the emulator does (plain open/write/close, no exec, fork or system()):
  - writes `<KYTY_BLACKBOX_DIR>/<pid>-<n>/manifest.txt` with: reason, CLOCK_MONOTONIC and BOOTTIME, build-id, kyty load base, title module map (name, base, size for eboot and each PRX; title code is anonymous, so maps cannot name it), unmet labels with addresses, hang dump path, deadline in ms;
  - creates `trigger`, then polls for `done` every 10 ms.
- When it holds:
  - only if `/dev/shm/kyty-bb/armed-<pid>` exists, so there is no delay when no agent is running;
  - for at most min(`KYTY_BLACKBOX_HOLD_MS`, default 3000, hard cap 4000; time left before the deadline minus 3500 ms);
  - for 0 ms if the manifest write fails.
- Also under the switch:
  - write 0x31 to /proc/self/coredump_filter at start. The kernel crash core then skips the memfd behind direct memory, which would otherwise be faulted in (up to about 12 GiB);
  - refuse `KYTY_NATIVE_GPU_WATCH_HOOK=1` and log it. That is the 12:16 lesson: hook children in D state in execve → amdgpu_flush.
- Cost:
  - off: one getenv at start, one branch at stop;
  - on, before the trigger: one mkdir and one prctl-free open (sudo removes the ptrace_scope issue);
  - at the trigger: up to 3 s later exit 70.
- Degrades: no agent, a dead agent or a missing `done` file → after the cap, the stop runs exactly as today.

B2. External agent `kyty-blackbox.sh` (installed on the box, e.g. in `~/.local/bin`). Started with the loggers, normal priority (`chrt -o -p 0`). It writes `armed-<pid>` and polls the trigger every 20 ms (the kyty-hang-extern.sh pattern). It runs two lanes at once and owns the time limit (T = hold from the manifest).
- Lane P, the process, in this order:
  1. per task `/proc/<pid>/task/*/{comm,stat,wchan,syscall,stack}`, plus maps, smaps_rollup, status and fdinfo. No ptrace; estimate 50 ms.
  2. One gdb session under `timeout -s KILL $((T-300ms))`:
     - `handle SIGSEGV SIGTRAP SIGBUS nostop noprint pass`
     - `thread apply all bt`
     - `info registers` for every thread
     - 64 KiB of raw words above sp per thread (about 9 MiB for about 140 threads)
     - `generate-core-file` with the filter at 0x31, only if free disk ≥ 8 GB and time is left.
  3. `kill -CONT <pid>`. Inference: if gdb is killed, a SIGSTOP from the attach may stay pending. The dry run checks this.
- Lane G, the GPU, with no waves halted and no render or KFD fd opened:
  - debugfs kfd hqds and mqds, amdgpu_fence_info, ring rptr and wptr;
  - each unmet label read on the CPU side through /proc/<pid>/mem and on the GPU side with umr on VMID 8 and the gfx VMID, 32 words around each (kyty-stall-labels.py, restricted to the manifest's labels).
- Then `done`. After the release, a second pass: the same GPU lane again, then the existing wolv-hangwatch steps (umr registers and waves, devcoredump, dmesg since start), and a copy of the hang dump.
- Retention: at most 5 event folders or 10 GB.
- Answers from the retrospective:
  - #20 G: which Kyty path Foreground Work is blocked in (host backtrace);
  - #20 B (H2): the W value seen by CPU and GPU during the stall. Every one of the ten auto captures read umr 0.28-0.44 s after the release;
  - #20 E and I: kernel stacks;
  - #1: HQD parked positions and label views (hang-132), active waves (run 93), with halting only on flagged titles;
  - from the core offline: question F with no new build, and any later question about host memory (event queues, tracker, wait table, g_ww_rec).
- Cost:
  - off: none;
  - on, idle: one sleeping process;
  - at capture, measured on stand-in processes, not on Kyty: gdb bt for 101 threads 178 ms; gcore 0.15 s at 6 MB filtered, about 0.7 s per touched GiB. Estimate for Saros: host RssAnon about 0.5 GiB, so 1-2 s and 0.5-1 GB of core before zstd.
  - RAM: the core goes into the page cache while MemAvailable is 50-250 MB. Inference: writeback may stretch the time. The dry run measures it.
- Degrades:
  - attach blocks on a thread in D state → timeout → the /proc data and lane G are kept, SIGCONT is sent;
  - gcore skipped for lack of disk or time → backtraces are kept;
  - lane G times out → lane P is still complete.

B3. Symbols for every deployed build.
- Build with `-DKYTY_KEEP_SYMBOLS=ON`, then `objcopy --only-keep-debug` → `kyty_emulator.<build-id>.debug` (.symtab only). The deployed copy gets `strip --strip-all`. Archive it with the map on the build host (and a second machine) under `.build-id/xx/…`.
- Answers: names for every frame in B2's backtraces (`gdb <debug> -c core`) and for raw words (load base from maps).
- Cost: none at run time; disk per build.
- Check once: the `.text` hash of the stripped copy equals a plain build. --strip-all is link-only, so they should match.
- Degrades: the archive step missed → .eh_frame still unwinds (it is present in the stripped f1762380); only the names are lost.

B4. Manual trigger `kyty-snap <pid>`. This is B2 run by hand, with no hold. Use it for freezes where the GPU is fine: the Saros 6 s freeze at 23:42, the Wolverine #4 spinners, the Demon's Souls black screen. A crash already leaves a core under 0x31 through systemd-coredump. Check that coredump.conf has MaxUse and KeepFree set.

What B1-B4 would have saved: questions G, F, E and B, each from the first stall, instead of builds 19b285a6, e5560e94, 012c6c2b and f1762380 and their series.

**Step 2: answers become scripts (one build)**
- C1. `-g` split DWARF (debuglink, same build-id) plus `tools/bc250-runs/kyty_gdb.py` with these commands:
  - `kyty-threads`
  - `kyty-mutex <guest addr>`: PthreadMutexPrivate → owner → Waiter list
  - `kyty-waitgraph`: cycles
  - `kyty-hoststack`: continues past PthreadCallOnHostStack from rbx
  - `kyty-guestret`: checks the call instruction before each candidate
  - `kyty-ww`, `kyty-eq`
  - Check first, as its own variable: does `-g` change `.text` under LTO? If it does, only the debug-file workflow (B3) is used for deployed builds.
  - The 12-05 dbg build shows the types survive LTO (`ptype PthreadMutexPrivate`).
- C2. `KYTY_BLACKBOX_WAITS=1`: the LongWait table (longWait.h:130, 1024 × 64 B) without WWATCH, so every core describes itself. Add per-mutex stamps under the lock already held (pthread.cpp:474-489): owner_since_tsc, owner guest caller, last unlock tid, and trylock owners. Trylock is unwrapped today (pthread.cpp:2412-2434), so a trylock owner is invisible.
  - Cost on: a clock read and 2-4 stores per guest wait. Not measured; needs a control.
- C3. Guest-page file for GPU-resident memory, in the agent, `KYTY_BLACKBOX_PAGES_MB=64`. The agent reads /proc/<pid>/mem pages for wait-table objects, labels ±1 page and pointer-valued registers into renderD128. An offline ELF tool appends them to the core as PT_LOAD segments, and logs what was skipped. Never use `dump-excluded-mappings`, which would read 11-13 GB.
- C4. Hang dump per event with a bound: every unfinished submission per slot. Today only 8 slot-0 submissions are kept, so L was missing in 4 of 7 stalls. Keep copies at `KYTY_BLACKBOX_KEEP_MB=32` per slot with eviction; heaptrack saw m_hang_kept at 125 MB live.

**Step 3: flight recorder, its own switch and its own measurement**
- C5. `KYTY_FLIGHT=1|2`, `KYTY_FLIGHT_MB=16` (max 64).
  - Storage: per-thread rings in `/dev/shm/kyty-flight-<pid>.bin`. R = 2048 records and S = 1024 sparse records, 32 B each, rdtsc timestamps. Pool of 160 thread slots; exited slots are reused oldest first.
  - Header: build-id, load bases, TSC↔MONOTONIC↔BOOTTIME pairs, state word.
  - No flush is needed: the file outlives exit 70, a crash, SIGKILL and D state (the ww25 records were lost because nothing flushed them).
  - Producers:
    - HostWait RAII at SendCommandSync, SuspendPoint, CommandScheduler, AMPR, ajm, videoOut and Shadow condition variables (C3 list of the recorder input), with a lint test against untracked waits;
    - an HLE scope in OnHostStack<Fn>::Call (49 exports). The PRINT_NAME macro change cannot be switched off: say so when proposing it;
    - EOP drain, TriggerInterrupt, equeue trigger and pickup, submissions, map/unmap and UnmapMemoryBatch, thread create, rename and exit;
    - rate counters.
  - Answers:
    - #20 D, and the order of unmap → SendCommandSync → stall;
    - L, partly (CPU side only);
    - #1 faults after PRT mappings made with wait=false;
    - #11, the AMM order;
    - #4.
  - Cost: estimated 15-30 ns per event, 16 MiB of shmem. Not measured.

**Step 4: kernel ring (a change on the box)**
- C6. ftrace instance `instances/kyty` (separate from lavd's bpf_trace_printk), 1024 KiB per CPU = 12 MiB:
  - gpu_scheduler, amdgpu job and fence events;
  - kfd evict and restore, mmu_notifier, compaction;
  - sched_switch and sched_wakeup filtered to the pid.
- The agent turns tracing off first at the trigger. Answers #1 (found only after about 80 runs), #2, and #20's syncobj waits. It needs its own overhead check.

**Summary**

| Step | Component | Switch | Emulator change | Past questions answered at first event |
|---|---|---|---|---|
| 0 | map archive, scripts, manifest | none | no | G (names), J, H |
| 1 | hold + agent + symbols + snap | KYTY_BLACKBOX | small | G, F, E, B, I; #1 HQD and labels |
| 2 | DWARF + gdb lib, waits, pages, dump | _WAITS, _PAGES_MB | medium | F, chain cycles, C (stall case), A |
| 3 | flight recorder | KYTY_FLIGHT | large | D, order and timing; #1 faults, #11, #4 |
| 4 | kernel ftrace ring | box script | none | #1, #2, kernel side of #20 |

**What it still will not catch**
- Kernel and scheduler stalls where logins block (#12, RT_SIBLING). Only netconsole and the external 2 s samplers see those.
- Kworker waits before step 4.
- GPU-side timing (L: 8-10 ms delivery). That needs timestamps in the command stream, which changes GPU behaviour, so it would be a separate opt-in.
- The writer of an arbitrary address in a clean run. That needs a hardware watch armed in advance.
- Title-internal spinlocks and atomics.
- Allocation-site heap history (heaptrack-level).
- State after a forced reboot, unless pstore is set up.
- Hangs the emulator does not detect: a kernel ring timeout without a Kyty stall can only be captured without a hold.
- Threads in D state: attach fails, only /proc data is kept.
- Pages outside the 64 MiB selection, and VRAM-placed BOs.
- Any effect of the capture on the stall rate.

**What must be measured before the build is trusted (6 runs of 90 s per arm, Saros, empty save, Steam down, no hold-X, one variable per series)**
1. Control: the new build with all switches unset against f1762380. Metrics: time from the run line to the opening video, flips.csv bands, thread CPU ticks, RSS. Within the run-to-run spread → the compiled-in cost is acceptable.
2. KYTY_BLACKBOX=1 with the agent armed against (1). It should be identical before any trigger. If not, the trigger setup is perturbing the run.
3. Dry run of the capture path on a healthy game: `kyty-snap` during loading, n=3. Record per step: attach, bt and gcore times; core size on disk and compressed (compsize); MemAvailable during the write; whether flips resume; whether a false "gfx stall" follows; whether a SIGSTOP stays pending.
   - Total ≤ 2.5 s and the game continues → the 3 s hold fits.
   - gcore > 1.5 s → mark unallocated guest ranges MADV_DONTDUMP (step 2) or make gcore post-release only.
   - A false stall → the watchdog needs a freeze-aware sample (skip a poll gap > 500 ms).
4. Steps 2 and 3 each repeat (1) and (2) for their own switch. For FLIGHT, levels 1 and 2 are separate series, plus a 10M-append microbenchmark at top clock and at the low P-state.
5. Stall rate: at 1 in 4 to 26 starts, 6-18 runs cannot compare rates. Rough binomial estimate: about 150 starts per arm to detect a threefold change at 5 %. A black-box build is a different build for rate claims, and each `ISSUES.md` row must say which switches were on.

**Glossary terms to add (`glossary.md`):** gcore, coredump_filter, .eh_frame, GNU build-id, split DWARF / debuglink, ptrace freeze, flight recorder, HLE scope, PT_LOAD.

Paths cited (line numbers as of integrate-dev before cb64966ad): `src/graphics/native_gpu/nativeShadow.cpp` (4858, 5477-5502, 11177), `src/kernel/longWait.h:130`, `src/kernel/pthread.cpp` (474-489, 977, 2412-2434), `src/graphics/guest_gpu/graphicsRun.cpp:109-125`, `CMakeLists.txt:1086-1093`; project issue log row 20, the W watch capture of the 2026-12-09 19:38 Saros stall.

## Feasibility check

**Black-box proposal: feasibility check against the box and the build host (read-only)**

The box was idle (`pgrep -x kyty_emulator` found nothing). I changed and built nothing. The one live test was a throwaway 97-thread Python process on the box. I attached sudo gdb and eu-stack to it, timed them, then killed it and removed its temp files.

The main finding: under the proposed filter (0x31) the core contains no guest memory at all, so questions about title state can't be answered from the core alone. That depends on the C3 page grab, which can't be part of step 2. Two more points need fixing: the shutdown and signal paths are wrongly called stall paths, and part of the stated reason for deferring the flight recorder is out of date.

**Claims**

| # | Claim | Verdict | Evidence |
|---|---|---|---|
| 1 | Deployed f1762380 has build-id fa38ec1c… | Holds | `readelf -n` on the box's `~/.local/share/KytyPS5-Native/appimage/kyty_emulator` (hash f1762380) and on the build host's `_Build/linux-no-qt/kyty_emulator` both give fa38ec1c5165…. The other id, e91a8ce8…, belongs to an older copy elsewhere on the box (11-27, hash db91429c), an old build. Conflict closed. |
| 2 | S0a: the lld map can name frames in f1762380 | Holds | Map: 19:35, 11,897,900 B, same link as the binary. Its `_start` at 0x5216c0 matches the ELF entry point, and `GuestGpu::SendCommandSync` is named at 0xb84e80. |
| 2a | f1762380 can be rebuilt later to get symbols | Does not hold | The build script runs `pacman -Syu` in `archlinux:latest` on every build, so the toolchain changes between builds. `libAmpr.cpp`, `gemBacking.h` and `nativeUpscaler.cpp` were modified after the binary was built. The map is the only symbol source for f1762380. |
| 3 | `.eh_frame` is present in the stripped binary | Holds | `.eh_frame` 0x138798 bytes and `.eh_frame_hdr` are there; there is no `.symtab`. |
| 4 | sudo gets around ptrace_scope=1 | Holds | Attach as user: "Operation not permitted". sudo gdb `thread apply all bt` on 97 threads took 157-162 ms; sudo eu-stack took 151-152 ms. Not measured on Kyty itself (427 mappings, title frames without unwind info). |
| 5 | About 140 threads | Does not hold | The threads logger for the 19:37 run shows 97 tasks, so the stack copy is about 6 MiB, not 9. |
| 6 | gdb honours coredump_filter and skips no-dump mappings | Holds | `use-coredump-filter` is on and `dump-excluded-mappings` is off. Debuginfod is set to "ask" and `/etc/profile.d/debuginfod.sh` exists. Add `-iex 'set debuginfod enabled off'` (tested, works). |
| 7 | 0x31 keeps the memfd behind direct memory out of the core | Holds, and goes further than the proposal says | Guest memory is a `MAP_SHARED` memfd mapping (`memoryAddressSpace.inc:87/96/548`, `gemBacking.h:686-692/895/1526/1782`). That counts as shared anonymous memory, which 0x31 drops. **So the core has no guest memory at all**: no labels, no title data, and probably no guest stacks (they come from `Memory::AllocateGuestStackMemory`, `pthread.cpp:859`; I didn't check where that allocates). The GPU-side mappings (`gemBacking.h:715-716`) are driver mappings, which never go into a core under any filter (inference from the kernel's TTM code; not checked on this kernel). "Faulted in up to about 12 GiB" is unverified. It is plausible: at the 19:38 stall RssShmem was 0 MB and system-wide Shmem 10 MB, so the memfd is almost all unpopulated. |
| 8 | Core of about 0.5 GiB | Plausible | At the 19:38 stall: VmRSS 400 MB, RssAnon 377-381 MB (memwatch log). An older Saros mapwatch log: VmData 412 MiB, 427 mappings. Write time not measured. |
| 9 | MemAvailable is 50-250 MB at a stall | Does not hold for 19:38 | It was 645-658 MB in that run. Even so, a 0.4 GB core is close to what is free. |
| 10 | Hold arithmetic: min(3000, deadline − 3500) | Holds | All 10 automatic captures log "deadline in 7455-7478 ms" at the trigger (lockup_timeout gfx 10000, margin 1000, job 1502 ms old). The hold comes out at 3 s, leaving about 4.4 s for StopAndExit, which needed 0.5-2 s before. `gpu_recovery=0` confirmed. The amdgpu timer keeps running while gdb holds the process frozen, so the agent must stop at the absolute deadline in the manifest. |
| 11 | Hook placement in WatchLoop (`nativeShadow.cpp:5495-5502`) | Holds | Order is WwatchFlush, then RunHangHook, then StopAndExit. |
| 11a | Same hook in DrainAndExit (`:4858`) and ShadowStopGpu (`:11177`) "when the cause is a stall" | Does not hold | DrainAndExit is the signal path (`_exit(128+sig)`); ShadowStopGpu is the exit/exec path. A stall never goes through either. |
| 12 | "A crash already leaves a core" (B4) | Partly | `core_pattern` goes to systemd-coredump, LimitCORE is infinity, and gamescope cores (3 MB) were stored on 12-06 and 12-08. But: (a) any signal that DrainAndExit handles ends in `_exit`, so no core; (b) `coredump.conf` sets neither MaxUse nor KeepFree. KeepFree defaults to 15 % of the disk, about 71 GB, while only 36 GB is free (93 % used), so a large core may be refused or deleted (inference from systemd's documented defaults; not tested). |
| 13 | gdb can attach while the W watch is armed | Holds | The watch uses perf hardware breakpoints that raise SIGTRAP (`nativeWwatch.cpp:189-241`), not ptrace, so there is no tracer conflict. How gdb handles those SIGTRAPs with `nostop pass` is unverified. |
| 14 | The GPU-side reads won't hang the GPU or the box | Holds for what already ran | kfd `hqds`, `umr -vr`/`-vm` on VMID 8 and 1, and 4-byte reads through `/proc/pid/mem` already ran at stalls (`kyty-stall-hook.sh`, `kyty-hang-extern.sh`, `kyty-stall-labels.py`) with no hang recorded. The proposal's 32-word reads and C3's whole-page reads are unverified: the driver may use an SDMA copy for larger reads of VRAM-placed buffers (inference, not checked on this kernel). |
| 15 | Symbols from a KYTY_KEEP_SYMBOLS build line up | Holds only within one build | Stripping the same KEEP_SYMBOLS link keeps its build-id. A separate plain build gets a different build-id: lld hashes the whole output, `.symtab` included (inference). The `.text` comparison is only valid inside the same container run (see 2a). The 12-05 builds have 8-byte build-ids (822a317f…, 18f33246…), so the archive index must accept both lengths. |
| 16 | Hypothesis (d), "probe-style cost hides the stall (0 in 41)", as the reason to defer the flight recorder | Does not hold | ISSUES #20 later records a stall on `5a538a66` with no probe (stl3-def12), and 10 automatic stalls with `KYTY_NATIVE_GPU_WWATCH=1`, which costs more than the probe. Deferring is still reasonable under the project rules, but not for this reason. |
| 17 | "Trylock is unwrapped, so a trylock owner is invisible" | Does not hold | `NativeMutexTrylock` (`pthread.cpp:1954-1978`) sets `owner` under `mutex->m`, so `WaitStateMutexOwner` sees it. What is missing is only the caller and the time. The cited lines are wrong: 474-489 is `struct Waiter`, and 2412-2434 is error mapping plus `PthreadMutexTrylock`. |
| 18 | `longWait.h:130`, 1024 slots | Holds | The 64 B slot size was not checked. |
| 19 | J: the shared hang-dump folder mixes events | Holds | `hang-PPSA07631-auto-193808/dump` holds slot0 seq 83-84 and 541-560 from earlier runs next to 12803-12810. |
| 20 | "Failed to create signal event notification slot" | Not refuted | It is a kernel (KFD) message: 1045 lines across `logs/run*/saros-dmesg*.txt`, none in the 19:38 `run.log`. The dmesg filter in S0b must keep it. |
| 21 | Flight recorder at 15-30 ns per event | Unverified | No call-rate data exists. |
| 22 | About 150 starts per arm | Plausible | For a threefold change at 5 %, power 0.8: about 60 per arm at 1 in 10, about 190 at 1 in 26. |

**Rules**
- **Default-off:** B1 holds.
- **Bounded:** flight files in `/dev/shm`, `armed-<pid>` files, C4's per-slot copies and the debug/map archive have no total limit or cleanup across runs. The 10 GB retention is about 28 % of the 36 GB free.
- **One variable per run:** B1 bundles three variables under one switch: the hold, the coredump_filter write and the refusal of the hang hook.

**Changes the proposal needs**
1. S0a must also archive, with the map: `git diff` plus the untracked `nativeWwatch.cpp`, and the toolchain version (`readelf -p .comment`). Do it before the next build overwrites the map.
2. Drop correction 1: fa38ec1c is right.
3. B1: put the hold in WatchLoop only. Make the DrainAndExit/ShadowStopGpu hook a separate crash/exit trigger, or remove it. If DrainAndExit runs inside a signal handler, only signal-safe calls may be used there (unchecked).
4. B1: split the coredump_filter write and the hang-hook refusal into their own switches, or name all three as one variable in the control series.
5. Change "the core holds guest memory or GPU ranges" to "the core is host heap only". Guest stacks, labels and the guest's pointer to each mutex need C3 (or reads in B2 while gdb is attached). Pull the page grab into step 1. Until a dry run shows the larger reads are safe, keep `/proc/pid/mem` reads to the sizes already used.
6. B2: `-iex 'set debuginfod enabled off'`; limit backtraces (`bt 64`) because title frames have no unwind info; plan for 97 threads; run as root, then `chown` the output and give the user write access to `/dev/shm/kyty-bb`.
7. B4: set `MaxUse` and `KeepFree` in `coredump.conf` explicitly (a change on the box, needs the owner's go). Record which signals DrainAndExit catches, since those exit without a core.
8. B3: compare `.text` only within one container run. Index build-ids of both 8 and 20 bytes.
9. C2: fix the line references; drop "trylock owner invisible". Add caller and time stamps on trylock as well.
10. Restate why step 3 is deferred (claim 16). Add retention for `/dev/shm` flight files, `armed-*` files and the archive.
11. Dry run, measure: gdb attach and bt time on Kyty itself; gcore size and time at about 0.4 GB; MemAvailable during the write; SIGTRAP handling with the W watch armed; whether the TTM page reads go through SDMA.

Paths: project issue log (row 20); build host `_Build/linux-no-qt/kyty_emulator_clang_lld.map` and its build script; box `~/.local/share/KytyPS5-Native/appimage/kyty_emulator`, `~/.local/share/KytyPS5-Native/logs/hang-PPSA07631-auto-193808/`, `~/.local/share/KytyPS5-Native/logs/memwatch-saros-stl5-ww56.txt`, `~/.local/share/KytyPS5-Native/logs/mapwatch-saros-play4.txt`.
