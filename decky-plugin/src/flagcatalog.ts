// Kyty's switches the flag manager offers: those of the README's switch reference (checked against the
// source there), in tabs and sections. Each has the values it is offered with; "default" is what Kyty
// does without the switch. Frame generation and the switches that take a path (hang dump directory,
// write-watch file, black-box directory, grip dump directory, a frame-times file other than the default) are left to the
// env file.

export type Opt = [value: string, label: string];
export interface Flag {
  name: string;
  label: string;
  desc: string;
  def: string;
  opts: Opt[];
  // Shown only when get_flags' "supports" has this key true (the installed Kyty or its helper has the switch).
  needs?: string;
}
export interface Section {
  title: string;
  flags: Flag[];
}
export interface FlagTab {
  id: string;
  title: string;
  note?: string;
  sections: Section[];
}

const ONOFF: Opt[] = [
  ["1", "On"],
  ["0", "Off"],
];
const f = (name: string, label: string, def: string, desc: string, opts: Opt[] = ONOFF): Flag => ({ name, label, def, desc, opts });
const nums = (...v: string[]): Opt[] => v.map((x) => [x, x]);

export const FLAG_TABS: FlagTab[] = [
  {
    id: "cpu",
    title: "CPU",
    sections: [
      {
        title: "Threads",
        flags: [
          f("KYTY_THREAD_LAYOUT", "CPU layout", "PS5 layout", "Kyty's own threads on CPUs 13-15 and each game thread on its PS5 mask, as on a PS5", [
            ["1", "PS5 layout"],
            ["host", "Game on 0-12, host places"],
            ["0", "Host places all"],
          ]),
          f("KYTY_THREAD_RT", "Real-time priorities", "Off", "Game threads at real-time priority. 1 of 3 Wolverine runs with it froze"),
        ],
      },
      {
        title: "Synchronisation",
        flags: [
          f("KYTY_SYNC_FASTPATH", "Lockless sync fast path", "Off", "Event flag waits and semaphores skip the lock while no thread is queued"),
          f("KYTY_EQUEUE_WAKE_ALL", "Wake every event-queue waiter", "Off", "Adding or triggering an event wakes all threads waiting on the queue"),
        ],
      },
      {
        title: "System calls",
        flags: [
          f("KYTY_POSIX_SETCANCELTYPE", "pthread_setcanceltype", "Off", "Provides the call to games that import it; threads stay deferred"),
          f("KYTY_LIBC_GUEST_GETENV", "Game-only getenv/setenv", "Off", "The game's getenv and setenv see an environment of their own, not the host's"),
          f("KYTY_REACHABILITY_DIR_SLASH", "Directory path ending in /", "Off", "CheckReachability reports such a path as not found. Not checked against a PS5"),
          f("KYTY_MEM_TRANSIENT_RETRY", "Retry faults during remaps", "Off", "A fault while memory is being replaced waits and retries instead of crashing"),
        ],
      },
    ],
  },
  {
    id: "gpu",
    title: "GPU",
    sections: [
      {
        title: "Shaders and registers",
        flags: [
          f("KYTY_NATIVE_GPU_PS5_REGS", "PS5 register settings", "hqd,kfd_gds,shmem", "Register settings applied in native mode; align also sets DWORD alignment (SAROS)", [
            ["hqd,kfd_gds,shmem", "Standard"],
            ["hqd,kfd_gds,shmem,align", "Standard + align"],
          ]),
          f("KYTY_NATIVE_GPU_ATOMIC_ALIGN", "Align buffer atomics", "Off", "Atomics at unaligned offsets get an aligned offset; the fallback for align", [
            ["1", "In place"],
            ["2", "Through stubs"],
            ["0", "Off"],
          ]),
          f("KYTY_NATIVE_GPU_POPS_SLEEP", "Pixel-ordering wait sleep", "0", "Lengthens the sleep in ordered pixel shader wait loops. Wolverine needs 64 against a GPU hang", nums("0", "16", "64", "256")),
        ],
      },
      {
        title: "Memory mapping",
        flags: [
          {
            ...f("KYTY_AMM_WINMAP", "Batched memory mapping (BC-250 kernel)", "Off", "The game's streamed memory (AMM) is mapped in batches through the BC-250 kernel's window map: one CPU and one GPU page-table update per mapping call instead of one per piece. Needs the BC-250 window-map kernel (linux-cachyos-bc250 patches 0043/0044); does nothing on other kernels. Measured on GTA VI only", [
              ["1", "On"],
              ["0", "Off"],
              ["2", "GPU side only"],
            ]),
            needs: "amm_winmap",
          },
          {
            ...f("KYTY_DMEM_WINMAP", "Batched mapping of other direct memory (BC-250 kernel)", "Off", "Direct memory below the streamed-memory range is mapped in batches through the BC-250 kernel's window map: windows over the ranges in the next row (set at start) and over the game's PRT apertures (sparse memory, set when the game declares them). Shares the kernel's 16 windows with the row above; what does not fit maps as before. The CPU side opens only where the range is still empty. Needs the BC-250 window-map kernel; does nothing on other kernels. Being measured on Saros; not yet a default for any game", [
              ["1", "On"],
              ["0", "Off"],
              ["2", "GPU side only"],
            ]),
            needs: "dmem_winmap",
          },
          {
            ...f("KYTY_DMEM_WINMAP_RANGES", "Window ranges for the row above", "None", "Guest ranges that get windows at start when the row above is on, from a trace of where the game maps: Saros maps its loading data in 0x1000000000 +192 GiB, Ghost of Yotei in 0x8000000000 +256 GiB. Used only with the row above on", [
              ["0x1000000000+192G", "Saros (0x1000000000 +192 GiB)"],
              ["0x8000000000+256G", "Ghost of Yotei (0x8000000000 +256 GiB)"],
            ]),
            needs: "dmem_winmap",
          },
          f("KYTY_NATIVE_GPU_VA_DEFER", "Deferred page-table updates", "On", "Mapping calls return before page tables are updated. Off on Ghost of Yotei (stutter)"),
          f("KYTY_NATIVE_GPU_KFD_FLUSH_ON_MAP", "Flush compute VMIDs on map", "Off", "After a mapping change, also invalidate compute queues. Costs frame time; SAROS uses 1", [
            ["1", "While compute work queued"],
            ["2", "Always"],
            ["0", "Off"],
          ]),
          f("KYTY_NATIVE_GPU_RELEASE_ACKED", "Release acknowledged buffers", "Off", "Retired buffers are released without a new flush"),
          f("KYTY_NATIVE_GPU_HANDLES_CACHE", "Cache the handle list", "Off", "Reuses the last resident-handle list while nothing changed"),
        ],
      },
      {
        title: "Command stream",
        flags: [
          f("KYTY_NATIVE_GPU_TYPED_BASES", "Keep indirect draw bases", "On", "Indirect draws keep the game's bases; off gives superkeka's form"),
          f("KYTY_NATIVE_GPU_TYPED_BASE_ELISION", "Leave out repeated draw bases", "Off", "A base the GPU provably holds already is not set again. Acts only with \"Keep indirect draw bases\" on. Not measured"),
          f("KYTY_NATIVE_GPU_PACK_RESTORE", "Pack restored registers", "Off", "Adjacent restored registers go out in one packet: same values, fewer dwords. Not measured"),
          f("KYTY_NATIVE_GPU_TRANSLATE_FAST", "Faster command translation", "Off", "The translator keeps its register copies between calls instead of copying them each time: same output, about 4-10% less translation time in MastaG's bench. Not measured in a game here"),
          f("KYTY_NATIVE_GPU_TRANSLATE_SPLIT", "Translation helper thread", "Off", "A helper thread does the translator's memory-reference work alongside it: same output, about 5-8% less with the faster translation. Slower when the translating thread has under two CPUs of its own (two threads of one core included). Not measured in a game here"),
          f("KYTY_NATIVE_GPU_FLATTEN_BOUND", "Free the idle flatten buffer", "Off", "Frees the kept command-flattening buffer (over 4 MiB) after 1024 command buffers in a row used under a quarter of it. The next large one grows it again. From a code review, not a title seen growing it"),
          f("KYTY_NATIVE_GPU_LABEL_AHEAD", "Run labels as written", "Off", "Labels a wait depends on run in the order written. Behind an earlier GT7 freeze"),
          f("KYTY_NATIVE_GPU_STREAM_SLICE", "Slice open streams", "Off", "Long graphics streams are cut at chunk boundaries"),
          f("KYTY_NATIVE_GPU_REWIND_RELEASE", "End stream before rewind waits", "Off", "Ends the open stream before inlining sleeps on a rewind wait"),
          f("KYTY_NATIVE_GPU_PICK_CURSOR", "Rotating slot cursor", "Off", "Submission slots are searched from a rotating start"),
          f("KYTY_NATIVE_GPU_SPIN_PACER", "GPU spin pacer", "Keep", "Leaves out a game's GPU frame-pacer dispatch. Wolverine skips it", [
            ["skip", "Skip"],
            ["keep", "Keep"],
          ]),
          f("KYTY_NATIVE_GPU_CTX_PRIORITY", "Submission priority", "Normal", "GPU scheduler priority of the game's submissions", [
            ["low", "Low"],
            ["very_low", "Very low"],
            ["normal", "Normal"],
          ]),
          f("KYTY_AGC_EVENT_DATA_PACKED", "Packed interrupt event data", "Off", "Interrupt event data carries the context id in its upper half"),
          f("KYTY_GPU_DRAIN_IN_SUBMIT_WAIT", "Work while waiting for a flip slot", "Off", "The GPU thread runs queued host commands while it waits"),
        ],
      },
      {
        title: "Presentation",
        flags: [
          f("KYTY_FLIP_AHEAD", "Flip ahead", "Off", "A flip's copy is queued right behind its frame. Effect not measured"),
          f("KYTY_VBLANK_LEAD_MS", "Vblank lead (ms)", "0", "How early the game hears of the next vblank", nums("0", "2", "4", "6")),
          f("KYTY_VBLANK_HIGH_RATE", "120 Hz for every game", "Only games that ask", "A refresh rate of 119 Hz or more reaches every game, as before; by default only a game that asks for the PS5's 120 Hz mode gets it, the rest 60", [
            ["always", "Every game"],
          ]),
          f("KYTY_NATIVE_GPU_EXPORT_EXPLICIT_SYNC", "Explicit sync on display buffers", "Off", "Buffers the presenter imports skip the kernel's implicit fences. Ignored with flip ahead; risk of a torn or stale image. Not measured"),
          f("KYTY_VO_KEEP_DCC", "Keep compression on re-registered buffers", "Off", "A video-out buffer registered again keeps its DCC state"),
        ],
      },
    ],
  },
  {
    id: "memory",
    title: "Memory",
    sections: [
      {
        title: "Streaming (AMPR)",
        flags: [
          f("KYTY_AMPR_CROSS_WAKE", "Wake across engines", "Off", "A waiting worker wakes when the other engine moves instead of polling"),
          f("KYTY_AMPR_SINGLE_POLLER", "Single poller", "Off", "One waiting worker polls, the others sleep"),
          f("KYTY_AMPR_OWNER_LOOKUP", "Resolve buffer owners", "Off", "Map commands are matched to the command buffer that owns the buffer"),
          f("KYTY_APR_DIRECT", "Direct reads", "Off", "Game data read with O_DIRECT, bypassing the page cache"),
          f("KYTY_AMM_APR_ORDER", "Ordered map and read", "On", "Overlapping maps and reads wait for each other. Off on Wolverine (black screen otherwise)"),
        ],
      },
      {
        title: "GPU memory reclaim (AMM)",
        flags: [
          f("KYTY_AMM_RESIDENT_PACK", "Reclaim GTT", "Off", "Packs resident blocks to free GTT memory"),
          f("KYTY_AMM_DEMOTE", "Demote unused blocks", "Off", "Blocks not used lately are moved out of VRAM"),
          f("KYTY_AMM_VA_BATCH", "Batch address updates", "Off", "Address-space updates are sent in batches"),
          f("KYTY_AMM_FAST_RESERVE", "Indexed placement search", "Off", "Automatic memory placements are found through a per-block index instead of a full scan, with the same result; Compare runs both and logs the first difference. Acts only with \"Reclaim GTT\" on in this build. A line in ~/.config/KytyPS5-Native/live also changes it while a game runs", [
            ["0", "Off"],
            ["1", "On"],
            ["2", "Compare"],
          ]),
        ],
      },
      {
        title: "Host memory",
        flags: [
          f("KYTY_MALLOC_MMAP_THRESHOLD", "Allocator mmap threshold", "glibc's", "Fixes glibc's threshold. SAROS kept 20-70 MiB freed memory instead of 433 MiB", nums("1M", "4M", "16M", "32M")),
          {
            ...f("KYTYPS5_OOM_ADJ", "Out of memory: keep the game", "Off", "When RAM runs out, Linux's OOM killer ends one process. On: Kyty and what it starts get a lower oom_score_adj than the session's 200 (system services have 0), so another process is ended first; gamescope and its Xwayland (the screen the game runs on) get the same value and keep it after the game; HLX's helper stays first in line. Needs passwordless sudo for choom (the game's log says when it is refused). It does not add memory: a game that needs more than there is still runs out", [
              ["-500", "On (-500)"],
              ["-250", "Mild (-250)"],
              ["-900", "Strong (-900)"],
            ]),
            needs: "oom_adj",
          },
        ],
      },
      {
        title: "PlayGo",
        flags: [
          f("KYTY_PLAYGO_UNKNOWN_IDS", "Unknown chunks installed", "On", "Without a chunk list every chunk counts as installed"),
          f("KYTY_PLAYGO_HACK", "PlayGo hack", "Off", "The same as --playgo-hack"),
        ],
      },
    ],
  },
  {
    id: "av",
    title: "Audio & video",
    sections: [
      {
        title: "Audio",
        flags: [
          f("KYTY_AUDIO2_PUSH_WAIT_SLOT", "Wait for a free audio slot", "Off", "A synchronous AudioOut2 push returns only once a queue entry is free"),
          f("KYTY_ACM_ASYNC", "Audio codec on its own thread", "Off", "ACM batch jobs run on a thread of their own"),
        ],
      },
      {
        title: "Video playback",
        flags: [
          f("KYTY_AVPLAYER_THREADS", "Decoder threads", "4", "Threads for in-game videos (at most 16). SAROS 4K video falls behind with 1; GT7's 4K intro wants 16. More than the host's CPUs are lowered to that count", nums("1", "2", "4", "8", "12", "16")),
          f("KYTY_AVPLAYER_THREAD_PRIO", "Decoder priority", "Idle", "Decoder threads at the lowest weight or at the game's priority", [
            ["normal", "Normal"],
            ["idle", "Idle"],
          ]),
          f("KYTY_AVPLAYER_DROP", "Drop late frames", "On", "Late frames are dropped so the video stays on time"),
          f("KYTY_AVPLAYER_CONVERT", "Frame conversion", "Direct", "Frames go straight into the game's buffer, or through the old sws_scale path", [
            ["direct", "Direct"],
            ["sws", "sws_scale"],
          ]),
          f("KYTY_AVPLAYER_TRIM", "Trim memory after a video", "On", "Returns freed memory after a video stops; holds allocator locks 1-11 ms"),
          f("KYTY_AVPLAYER_STATS", "Video statistics", "On", "One statistics line per video in the log"),
        ],
      },
    ],
  },
  {
    id: "input",
    title: "Input",
    sections: [
      {
        title: "Controllers",
        flags: [
          f("KYTY_PAD_FOLLOW", "Player 1 follows the pad in use", "Off", "Player 1 moves to the controller that connected or was used last", [
            ["connect", "On connect"],
            ["input", "On input"],
            ["off", "Off"],
          ]),
          f("KYTY_PAD_TRACKPADS", "Two trackpads", "Split", "A pad with two trackpads splits the touch pad left and right, or uses the left one for all", [
            ["split", "Split"],
            ["single", "Single"],
          ]),
          f("KYTY_DUALSENSE_BT_HAPTICS", "DualSense haptics over Bluetooth", "On", "Sends the HD-haptics stream to a Bluetooth DualSense"),
        ],
      },
      {
        title: "Steam Controller (2026) grips",
        flags: [
          f("KYTY_STEAM_GRIP_HAPTICS", "Haptics on the grips", "On", "The game's haptics play on the grips"),
          // No row for KYTY_STEAM_GRIP_GAIN: the controller profile's "Haptics strength" is the one control for the
          // grips' level (Controllers page); the variable is a calibration for testing. A line of it in an env file
          // is kept and works, unlisted.
          f("KYTY_STEAM_GRIP_IDLE_OFF", "Grip audio off when idle", "On", "Turns the grips' audio mode off once quiet, on at the next sound. Off: on for the whole session"),
          f("KYTY_STEAM_GRIP_SPEAKER", "Pad speaker on the grips", "Off", "The game's controller speaker sound plays on the grips instead of the main output. A controller profile can set it per kind"),
          f("KYTY_STEAM_GRIP_SPEAKER_GAIN", "Pad speaker level", "1.0", "Level of the speaker sound on the grips (0-4)", nums("0.5", "1.0", "1.5", "2.0", "3.0")),
          f("KYTY_STEAM_GRIP_SPEAKER_GAIN_PUCK", "Pad speaker level, wireless", "Pad speaker level", "Over the wireless receiver; its 4 kHz loses more of a voice", nums("0.5", "1.0", "1.5", "2.0", "3.0")),
          f("KYTY_STEAM_GRIP_SPEAKER_GAIN_USB", "Pad speaker level, cable", "Pad speaker level", "Over USB (8 kHz)", nums("0.5", "1.0", "1.5", "2.0", "3.0")),
          f("KYTY_STEAM_GRIP_SPEAKER_FILTER", "Speech filter", "On", "Shapes the speaker sound for the grips: high-pass, a shelf where they are loudest, light compression"),
          f("KYTY_STEAM_GRIP_SPEAKER_HP_HZ", "Speech filter high-pass (Hz)", "300", "Below it the grips make little sound (20-2000)", nums("200", "300", "500", "800")),
          f("KYTY_STEAM_GRIP_SPEAKER_SHELF_HZ", "Speech filter shelf from (Hz)", "1200", "The grips are loudest at 1.2-2.6 kHz (200-3500)", nums("800", "1200", "1800")),
          f("KYTY_STEAM_GRIP_SPEAKER_SHELF_DB", "Speech filter shelf (dB)", "12", "Boost above the shelf frequency (-12 to 24)", nums("0", "6", "12", "18")),
          f("KYTY_STEAM_GRIP_PUCK_MONO", "Mono over the receiver", "Off", "Over the wireless receiver, 8 kHz mono to both grips instead of 4 kHz stereo: keeps more of a voice; haptics mixed to mono. A controller profile can set it per kind"),
        ],
      },
    ],
  },
  {
    id: "net",
    title: "Network & saves",
    sections: [
      {
        title: "Network",
        flags: [
          f("KYTY_NET_OFFLINE_ISOLATE", "Isolate offline games", "Off", "While the network is set as not connected, the game cannot reach outside the PC"),
        ],
      },
    ],
  },
  {
    id: "upscaler",
    title: "Upscaler",
    sections: [
      {
        title: "Game's TAA",
        flags: [
          f("KYTY_UPSCALER_KEEP_TAA_HASHES", "Keep TAA for listed shaders", "Off", "Keeps the game's TAA briefly while a post shader named in the profile runs"),
          f("KYTY_UPSCALER_COMPOSITE_KEEP_TAA", "Keep TAA on the composite route", "Off", "Keeps the game's TAA every frame on the composite route"),
          {
            ...f("KYTY_LIVE_RENDER_SCALE", "Live render scale (GTA VI 01.002.001)", "Off", "On (GTA VI's title default): the Render resolution rows (Game / Scale / Fixed) of the Home menu and the game's page change GTA VI's render resolution, in the Home menu while it runs (the game's own TAA only; up to 2560x1440, what its render memory plan takes at 4K). Other games and versions: no effect", [
              ["menu", "On"],
              ["0", "Off"],
            ]),
            needs: "live_render_scale",
          },
        ],
      },
      {
        title: "HLX helper",
        flags: [
          {
            ...f("KYTY_HLX_BACKEND", "HLX DLSS backend", "D3D12", "Vulkan: HLX DLSS through HelixSR's own Vulkan kernels instead of D3D12 on vkd3d-proton; HLX FSR 4 stays on D3D12. The next start builds those kernels once (about 25 minutes on a BC-250)", [
              ["vulkan", "Vulkan"],
            ]),
            needs: "hlx_vulkan",
          },
          {
            ...f("KYTY_UPSCALER_FIT", "Size to the job", "Off", "HLX FSR 4, HLX DLSS and FSR 3.1 (Kyty) get their shared images and context at the game's own render and output sizes instead of at least 4K: about 200-470 MB less memory, so they fit beside games that use almost all of it (Demon's Souls at 1080). If the game later renders larger, the game's own picture shows for a few seconds while the upscaler restarts larger (at most twice)"),
            needs: "upscaler_fit",
          },
          {
            ...f("KYTY_HLX_SKIP_GUARD", "Skip list: drop stale lines", "Off", "HLX FSR 4 leaves out a shader set for good once a game ended while that set was being built (HelixSR's HLX_FSR_skip.txt); a slower set then runs (GTA VI: 10.4 instead of 5.0 ms a frame). On: at the game's start, lines written under another vkd3d-proton (d3d12core.dll) than the one in use are dropped, the file kept as a backup first; lines for the one in use stay"),
            needs: "hlx_skip_guard",
          },
          {
            ...f("KYTY_HLX_SKIP_RETRY", "Skip list: one more try", "Off", "HelixSR cannot tell a shader set that fails to build from a game stopped (from Steam, a time limit, out of memory) while it was building: either leaves the set out for good. On: at the game's start, a line for the vkd3d-proton in use seen for the first time is dropped (the file kept as a backup first) and noted; if HelixSR writes it again, it stays. A set that really fails is built, and fails, once more"),
            needs: "hlx_skip_retry",
          },
        ],
      },
    ],
  },
  {
    id: "advanced",
    title: "Advanced",
    note: "Logging and diagnostics: for chasing a problem. Several cost frame time or memory; turn them off afterwards.",
    sections: [
      {
        title: "Logging",
        flags: [
          f("KYTY_LOG_DEBUG_OUT", "Game debug output", "Off", "The game's debug text on stderr; a stalled reader blocks the game thread"),
          f("KYTY_LOG_STREAMING_TIMING", "Streaming timing", "Off", "Streaming and flip-ahead waits in logs/live.log every 5 s"),
          f("KYTY_LOG_VQUERY_MAX", "VirtualQuery results logged", "64", "How many VirtualQuery results go to the log", nums("0", "64", "1024")),
          f("KYTY_LOG_AMM", "AMM commands", "Off", "Every AMM command as the engine runs it"),
          f("KYTY_AMM_STATS", "AMM statistics", "Off", "AMM map commands by kind every 10 s"),
          f("KYTY_LOG_SAVEDATA", "Save data trace", "Off", "Mounts, prepares, commits, cancels, unmounts"),
          f("KYTY_UPSCALER_KEEP_TAA_LOG", "Keep-TAA shader hashes", "Off", "Each distinct shader hash at the keep-TAA hooks"),
          f("KYTY_POSTFX_STATS", "Post-processing time", "Off", "The GPU time of the post-processing pass (the Picture settings) in the log every 600 frames"),
          f("KYTY_FRAME_TIMES", "Frame times", "Off", "Every flip's time to frametimes.csv in the game's working directory (about 4 MB an hour) and fps / interval percentiles in the log every 10 s", [
            ["1", "On"],
          ]),
          {
            ...f("KYTY_STATUS_SHM", "Status panel feed", "Off", "The last 256 frame intervals in /dev/shm/kyty-status (4 KB) for the BC-250's USB status panel (kyty-screen) to show FPS and frame times. A clock read per frame; cost in a game not measured"),
            needs: "status_shm",
          },
        ],
      },
      {
        title: "Hangs and waits",
        flags: [
          f("KYTY_LONG_WAITS", "Long waits (ms)", "Off", "Logs game waits longer than this", nums("50", "100", "500")),
          f("KYTY_NATIVE_GPU_WWATCH", "Write watch", "Off", "Write watch and guest wait table; about 1.7 MB ring"),
          f("KYTY_BLACKBOX", "Black box", "Off", "Holds state at a GPU stall; needs the agent"),
          f("KYTY_BLACKBOX_HOLD_MS", "Black box hold (ms)", "3000", "How long the black box holds", nums("1000", "3000", "4000")),
          f("KYTY_BLACKBOX_COREFILTER", "Core dump filter", "Off", "Sets coredump_filter 0x31 at start"),
          f("KYTY_NATIVE_GPU_WATCH_HOOK", "External hang hook", "Off", "Runs an external hook at a stall; hook children were seen stuck"),
          f("KYTY_NATIVE_GPU_MALLOC_STATS", "Host heap in stats", "Off", "Adds the host heap counter to the periodic statistics"),
        ],
      },
    ],
  },
];

// Every offered name, for the count on a tab.
export const FLAG_NAMES = new Set(FLAG_TABS.flatMap((t) => t.sections.flatMap((s) => s.flags.map((x) => x.name))));
