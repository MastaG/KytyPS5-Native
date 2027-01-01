// What the plugin's panel and its page share: the backend's calls, the state they show and the
// shortcut sync.
import { callable, toaster } from "@decky/api";
import { useEffect, useState } from "react";
import { setMenuGames } from "./menu";
import { artVersion, Game, languageChanged, needsSync, syncAll, syncGame } from "./shortcuts";
import { kytyShortcuts } from "./steamapps";

export interface KernelItem {
  key: string;
  label: string;
  ok: boolean;
  pending: boolean;
  reverting: boolean;
  configured: string;
  file?: string;
}

export interface State {
  kyty_dir: string;
  runner: string;
  kyty_version: string;
  // The build label compiled into kyty_emulator (main.py _kyty_build): what really runs, when the folder's VERSION
  // file is older than a program put there by hand.
  kyty_build: { label: string; hash: string; tag: string; dirty: boolean; date: string } | null;
  // The tag of the Kyty the last install replaced, kept for rollback; empty without one.
  kyty_previous: string;
  channel: Channel;
  kyty_installed: boolean;
  // "plugin": installed and updated here; "package": MastaG's kytyps5-native-git (pacman updates it);
  // "appimage": the BC-250 AppImage's copy, which the AppImage updates; "": none.
  kyty_source: "plugin" | "package" | "appimage" | "";
  // PS5 trophies on the Kyty shortcuts' achievement pages in Steam.
  trophies_in_steam: boolean;
  helper: boolean;
  plugin_version: string;
  plugin_release: string;
  // RELEASE names no release of a channel (a branch build): GitHub's releases are not offered for it.
  plugin_local: boolean;
  home: string;
  games_dir: string;
  games_dir_state: "ok" | "empty" | "missing";
  art_version: number;
  // The Kyty in use makes PNGs of the games' DDS pictures.
  makes_pictures: boolean;
  ps5_apu: boolean;
  games: Game[];
  gone: Record<string, { appid: number; own?: boolean }>;
  hdr: boolean;
  // The PS5 user name games see: mode kyty | steam | custom; custom is the name typed into the user-name file (in use
  // or set aside, "" when none); steam is the Steam name as it would be passed ("" when none is found).
  user_name: { mode: string; custom: string; steam: string };
  // The other Decky plugins: `keep` is on when one is left running while a game plays (the others are turned off).
  plugins: { name: string; keep: boolean }[];
  // The refresh rate Kyty gives every game, in Hz: "60" (its default), "90" or "120".
  vblank: string;
  // The audio output's channels for every game: "auto" (what the device reports), "2", "6" or "8".
  audio: string;
  // The console language for every game: "steam" (Steam's language, through the shortcut) or one of Kyty's codes.
  language: string;
  // KytyLink, the link to Kyty's headset app, for the whole system. kytylink_supported: the launch wrapper in use knows it.
  // kytylink_built: this Kyty is built with it. kytylink_library: Kyty finds the codec it needs. kytylink_running: its service
  // answers; null: this Kyty has none, and each game has KytyLink for itself. kytylink_version: of KytyLink's library in this Kyty;
  // "": it does not say.
  kytylink: boolean;
  kytylink_supported: boolean;
  kytylink_built: boolean;
  kytylink_version: string;
  kytylink_library: boolean;
  kytylink_running: boolean | null;
  kernel: { items: KernelItem[]; method: "files" | "rpm-ostree" | "limine" | "unsupported"; ours: boolean; reboot: boolean; all_ok: boolean };
  game_running: boolean;
}

// Stable: the latest release, built from main. Nightly: prereleases built from dev.
export type Channel = "stable" | "nightly";

export interface Release {
  tag: string;
  channel?: Channel;
  kyty_url?: string;
  plugin_url?: string;
  error?: string;
}

export interface Result {
  ok: boolean;
  log?: string;
}

// An add-on (DLC or licence) of a game: found in the game's executable, or a line the user wrote
// into the game's add-ons file (with the folder of its data, if it has any).
export interface Addon {
  label: string;
  on: boolean;
  found: boolean;
  folder: string;
}

export interface GameInfo {
  title_id: string;
  name: string;
  path: string;
  size: number;
  // The game's Steam shortcut, 0 before it is made.
  appid: number;
  version: string;
  // How many patches the game has, and how many are on: the collection's as last read, those that come with Kyty, the player's own.
  patches: number;
  patches_on: number;
  addons: Addon[];
  addons_known: boolean;
  // How Kyty hands the game's frames to the display: Mailbox (Kyty's default), Fifo, or Immediate set by hand.
  present_mode: string;
  // The game's own refresh rate: "global" (the setting for every game), "60", "90" or "120".
  vblank: string;
  // The game's own audio channels: "global" (the setting for every game), "auto", "2", "6" or "8".
  audio: string;
  // The game's own console language: "global" (the setting for every game) or one of Kyty's codes.
  language: string;
  // The game finds a VR headset when one comes: "automatic" or "off". vr_title: the game supports VR, only then the row is shown
  // (null: its executable was not looked at yet, findHeadset does; true as well when an older Kyty cannot say it).
  // vr_supported: the launch wrapper in use knows the setting.
  vr: string;
  vr_title: boolean | null;
  vr_supported: boolean;
  // The in-game menu's file (menu/<title id>): "default" when it holds none, else game | hlx_fsr4 | hlx_dlss_e |
  // fsr3 | hlx_fsr4_full.
  upscaler: string;
  // What the game starts with when the menu file holds none (its title-defaults).
  upscaler_default: string;
  // The game's version has a tested upscaler profile: only then the launch wrapper applies one.
  upscaler_supported: boolean;
  // The versions that have one.
  upscaler_versions: string[];
  // KYTY_UPSCALE_PRESET in the menu file: "default" when none, else dlaa | ultra_quality | quality | balanced |
  // performance | ultra_performance | dynamic. Offered where `presets` has any.
  preset: string;
  preset_default: string;
  preset_supported: boolean;
  // The presets offered for this game (what the wrapper in use applies; "dynamic": the game's own scaling, with a mapped table of sizes).
  presets: string[];
  // The height the game itself renders at, where its upscaler profile knows it (0: not); the presets then are named by their size.
  preset_own: number;
  // Its profile maps the game's table of sizes: a preset, and the title default's, holds with the game's own upscaler too.
  size_table: boolean;
  // KYTY_UPSCALE_OUTPUT in the menu file ("default": none, 4K), with a wrapper that reads it (output_supported); the
  // heights offered with HLX and with the game's own upscaler.
  output: string;
  output_supported: boolean;
  outputs_hlx: string[];
  outputs_game: string[];
  // FSR 3.1.6 (Kyty): offered with a Kyty that has it; its sharpening (KYTY_UPSCALER_SHARPNESS in the menu file,
  // "default" when none: the game's choice, else off | 0.0 .. 1.0) with a wrapper that passes it.
  fsr3_supported: boolean;
  // HLX FSR 4 Full: offered with a Kyty, a wrapper and a HelixSR release that have it.
  hlx_full_supported: boolean;
  sharpness_supported: boolean;
  sharpness: string;
  // The composite route's despeckle filter (KYTY_HLX_DESPECKLE in the menu file): "0", "2" or "default" (1).
  despeckle_supported: boolean;
  despeckle: string;
  // What the game's own upscaler is, as Kyty names it: "TAA", "FSR 3", ..., or "" (not known).
  upscaler_game_kind: string;
  // Post-processing: the wrapper reads KYTY_POSTFX_* from the menu file; those lines, the env file's pinned ones (which
  // win), its unpinned ones without a menu line (what the game starts with), a LUT file.
  postfx_supported: boolean;
  postfx: Record<string, string>;
  postfx_env: Record<string, string>;
  postfx_starts: Record<string, string>;
  postfx_lut: boolean;
  // PPSA38500 graphics settings: that title, with a Kyty that has the engine.
  graphics_supported: boolean;
  // The Render resolution rows (Game / Scale / Fixed), KYTY_RENDER_RESOLUTION in the menu file: the title's backend
  // ("live": PPSA38500 01.002.001 with its live render scale, the game's own TAA; "table": a mapped table of sizes;
  // "": none), whether the Kyty and wrapper in use take it, the menu file's value ("default": none, the title default;
  // else game | scale:<percent> | fixed:<height>), the steps offered, the game's own height where known (0: not
  // without the game running), whether the value is an upper limit (dynamic resolution), Yotei's title-default preset.
  rr_backend: string;
  rr_second_mode: boolean; // "mode": the game has a Cinematic mode, of another size than its Performance mode's; Fixed is both's
  rr_supported: boolean;
  rr: string;
  rr_scales: number[];
  rr_heights: number[];
  rr_ps5: number;
  rr_game: number; // "mode": the size without a choice (the PSSR route of a game can have another than rr_ps5; 0: another backend)
  rr_drs: boolean;
  rr_by_game: boolean; // the next start takes the game's PSSR route, on which nothing but the game sets its size
  rr_default: string;
  // Saros: the Lowest row (",min:<height>" after the value in the menu file; `rr` is the value without it): offered with
  // a Kyty that takes it, the floor (0: the game's own, rr_game_floor, capped at the upper limit), the heights offered.
  rr_floor_supported: boolean;
  rr_floor: number;
  rr_floors: number[];
  rr_game_floor: number;
  preset_versions: string[];
  // KYTY_FLIP_RATE in the menu file: "default" when none, else title | unlocked | 0 | 40 | 1 | 2.
  flip_rate: string;
  flip_rate_default: string;
  // The refresh rate the game runs at (its own, else the global one), for the cap's fps; 0: the screen's.
  refresh_hz: number;
  // KYTY_UPSCALER / KYTY_FLIP_RATE set in the game's env file, which wins over the menu file.
  env_sets: Record<string, string>;
  env_starts?: Record<string, string>;
  // This game's HDR: "global" (the switch for all games, hdr_all), "on" or "off" (hdr/<title id>).
  hdr: string;
  hdr_all: boolean;
  // The launch wrapper in use reads hdr/<title id>; an older one only the switch for all games.
  hdr_per_game: boolean;
  // From the game's param.json, for Steam's Game Info tab.
  facts: { content_id: string; languages: number; age: string; created: string; system: string };
  // How the dump is stored (main.py _dump_format).
  format: "folder" | "zar" | "kyl4" | "zar?";
  game_running: boolean;
}

// A patch (a cheat) of a game: bytes of its code changed as it loads.
export interface Patch {
  name: string;
  hint: string;
  on: boolean;
}

// The patches the collection has for the game's version: "none" when it has none (`others` are the
// versions it has some for), "offline" when it could not be reached and nothing was read before.
export interface Patches {
  state: "ready" | "none" | "offline" | "failed"; // (failed: the call itself, game.tsx readPatches)
  version: string;
  file: string;
  credits: string[];
  mods: Patch[];
  // Beside the collection's, whatever its state: of the file that comes with Kyty, and of the player's own (.xml).
  kyty: Patch[];
  mine: Patch[];
  others: string[];
  error: string;
}

const readState = callable<[], State>("get_state");
// Every read also tells the library's menu which shortcuts are the games'.
export async function getState(): Promise<State> {
  const s = await readState();
  setMenuGames(s.games);
  return s;
}
// Without a channel: the one set.
export const latestRelease = callable<[channel?: Channel], Release>("latest_release");
export const setChannel = callable<[channel: Channel], Release>("set_channel");
export const installKyty = callable<[url: string, tag: string], Result>("install_kyty");
export const rollbackKyty = callable<[], Result & { tag?: string }>("rollback_kyty");
// MAKO FG's licence (main.py MAKO_LICENSE_URL; a test compares them): opened with a button, reachable with a pad (G25).
export const MAKO_LICENSE_URL = "https://creativecommons.org/licenses/by-nc/4.0/";
// MAKO FG's model (by Eugenio Segala, CC BY-NC 4.0): downloaded only after the user accepts its licence.
export interface MakoModel {
  installed: boolean;
  ok: boolean;
  version: string;
  path: string;
  source: string;
  commit: string;
  license_url: string;
  size: number;
}
export const makoModelStatus = callable<[], MakoModel>("mako_model_status");
export const installMakoModel = callable<[], Result>("install_mako_model");
export const removeMakoModel = callable<[], Result>("remove_mako_model");
// MAKO FG's own program (mako-fg-host, binary only, non-commercial terms) with its model files: the same shape.
export const makoProgramStatus = callable<[], MakoModel>("mako_program_status");
export const installMakoProgram = callable<[], Result>("install_mako_program");
export const removeMakoProgram = callable<[], Result>("remove_mako_program");
// HLX DLSS's set-up (main.py _hlx_dlss_status): built on this PC by HelixSR's setup from NVIDIA's DLSS DLL.
export interface HlxDlss {
  available: boolean;
  installed: boolean;
  running: boolean;
  game_running: boolean;
  job: "" | "running" | "done" | "failed" | "cancelled" | "stopped";
  percent: number;
  text: string;
  left: string; // "about 4 minutes left"; "": not known
  takes: string; // "about 5 minutes", all of it; "": not known
  time: string;
  why: string;
}
export const hlxDlssStatus = callable<[], HlxDlss>("hlx_dlss_status");
export const startHlxDlssSetup = callable<[], Result>("start_hlx_dlss_setup");
export const cancelHlxDlssSetup = callable<[], Result>("cancel_hlx_dlss_setup");
const installPlugin = callable<[url: string, tag: string], Result>("install_plugin");
export const kernelApply = callable<[], Result>("kernel_apply");
export const kernelRevert = callable<[], Result>("kernel_revert");
export const reboot = callable<[], void>("reboot");
// This PC: the checks of the AppImage's --doctor; "auto" ones the plugin sets up (and undoes).
export interface PcCheck {
  key: string;
  label: string;
  state: "ok" | "warn" | "fail" | "reboot";
  detail: string;
  fix: "auto" | "bios" | "hand" | "";
}
export interface Pc {
  checks: PcCheck[];
  changes: string[];
  undo: boolean;
  reboot: boolean;
}
export const getPc = callable<[], Pc>("get_pc");
export const pcSetup = callable<[], Result>("pc_setup");
export const pcUndo = callable<[], Result>("pc_undo");
export const setGamesDir = callable<[path: string], void>("set_games_dir");
export const setHdr = callable<[on: boolean], Result>("set_hdr");
export const setUserName = callable<[mode: string, name?: string], Result & { name?: string }>("set_user_name");
export const setSteamFrameLimit = callable<[limit: number | null], Result>("set_steam_frame_limit");
export const setPluginKeep = callable<[name: string, keep: boolean], Result>("set_plugin_keep");
const setArtVersion = callable<[version: number], void>("set_art_version");
export const getGame = callable<[titleId: string], GameInfo | null>("get_game");
export const setAddon = callable<[titleId: string, label: string, on: boolean], Result>("set_addon");
export const findAddons = callable<[titleId: string], Result>("find_addons");
export const setPresentMode = callable<[titleId: string, mode: string], Result>("set_present_mode");
export const setVblank = callable<[titleId: string, rate: string], Result>("set_vblank");
// PPSA38500 graphics settings (David Mora Sanchez's engine).
export interface GfxDef {
  id: string;
  group: string;
  label: string;
  desc: string;
  kind: "toggle" | "selector" | "int" | "float";
  lo: number;
  hi: number;
  step: number;
  unit: string;
  restart: boolean;
  choices: string[];
}
export interface GfxStatus {
  mode?: string;
  effective?: string;
  original?: string;
  override?: number;
  patched_at_start?: boolean;
  overwritten_by_game?: boolean;
}
export interface Graphics {
  catalog: GfxDef[];
  on: boolean;
  path: string;
  outside: boolean;
  values: Record<string, boolean | number>;
  status: Record<string, GfxStatus>;
  supported: boolean;
  game_running: boolean;
}
export const getGraphics = callable<[titleId: string], Graphics | null>("get_graphics");
// value null: the game's own; key null: every value (Reset).
export const setGraphicsValue = callable<[titleId: string, key: string | null, value: boolean | number | null], Result>(
  "set_graphics_value",
);
// key null: every KYTY_POSTFX_ line of the game (Reset); value null: no line; a neutral one only over an env file's value.
export const setPostfx = callable<[titleId: string, key: string | null, value: number | null], Result>("set_postfx");
// "default": off (no line); "50", "100", "150": on at that level.
// The image pipeline's rows (imagepipeline.tsx): Kyty's plan file for the game (null before its first start with it),
// the menu file's values of the rows' keys, the ones the env file pins (env_sets) or starts with (env_starts), and what a
// start without a line in the menu file uses (defaults).
// note: a code on a usable option (untested: the profile was not checked on this title ID), note_text its words.
export type PlanOption = { value: string; ok: boolean; reason: string; hint: string; note?: string; note_text?: string; mib: number | null; when: string; hidden?: boolean };
export type PlanRow = { key: string; visible: boolean; when: string; selected: string | null; reason: string; options: PlanOption[] };
// A choice that did not run as asked (G47): the row, what was asked, what runs, why; "start" from the launch wrapper,
// "kyty" from the emulator; text is Kyty's own sentence for it; waits: it ended by itself. state: "off", "paused", "not_needed" or
// "starting"; value: the menu file's value of what ran ("off": nothing); code: fallback_reasons of the catalog.
export type PlanFallback = { row: string; asked: string; running: string; why: string; source: string; text: string; waits: boolean; state: string; value?: string; code: string };
// keeps_speed: the game keeps its speed at any frame rate (missing in an older plan file).
export type ImagePlan = { schema: string; title: string; keeps_speed?: boolean; status: string; memory: { line: string; budget_mib?: number | null }; rows: PlanRow[]; fallbacks?: PlanFallback[] };
// running: the plan is of the game that runs now.
// title_rates: the refresh rates the game can get (Hz): one, or 60 and 120 where it may have a 120 Hz mode.
export type ImagePlanInfo = { plan: ImagePlan | null; values: Record<string, string>; env_sets: Record<string, string>; env_starts?: Record<string, string>; defaults: Record<string, string>; qssr?: QssrInfo; stale?: boolean; running?: boolean; title_rates: number[] };
// QSSR (Kyty's KYTY_QSSR): on; may_pick: Kyty picks an upscaler with Upscaling mode PS5 Pro where none is chosen; picks: it does so with what is chosen now;
// bad_end: when the last run with it began that did not end in order ("": none); again: the player has let it try again after that one.
export type QssrInfo = { on: boolean; may_pick: boolean; picks: boolean; bad_end: string; again: boolean };
export const setQssrAgain = callable<[titleId: string], Result>("set_qssr_again");
export const getImagePlan = callable<[titleId: string], ImagePlanInfo>("get_image_plan");
export const setImageOption = callable<[titleId: string, key: string, value: string], Result>("set_image_option");
export const setUpscalePreset = callable<[titleId: string, preset: string], Result>("set_upscale_preset");
// "default" (no line: the title default), "game", "scale:<percent>" or "fixed:<height>", Saros also with ",min:<height>"
// (the Lowest row); refused while a game runs.
export const setRenderResolution = callable<[titleId: string, value: string], Result>("set_render_resolution");
export const setShortcutGames = callable<[shortcuts: { path: string; appid: number }[]], Result>("set_shortcut_games");
export const setGameHdr = callable<[titleId: string, mode: string], Result>("set_game_hdr");
export const setVblankDefault = callable<[rate: string], Result>("set_vblank_default");
export const setAudio = callable<[titleId: string, mode: string], Result>("set_audio");
export const setAudioDefault = callable<[mode: string], Result>("set_audio_default");
export const setLanguage = callable<[titleId: string, code: string], Result>("set_language");
export const setKytyLink = callable<[on: boolean], Result>("set_kytylink");
// A device that is paired with this machine by KytyLink. id "": it is connected by the secret file and not paired. days: so many midnights ago it was
// there; -1: not known.
export interface LinkedDevice {
  id: string;
  name: string;
  connected: boolean;
  days: number;
  // Whether it may start and close games; null: not known, for Kyty does not answer.
  starts: boolean | null;
}
// running: Kyty's service or a game does, and answers. may: whether new devices may ask for a code; null: not known. guessed: Kyty has blocked them, after too many wrong codes. saved: false while a device that was unpaired is still in Kyty's file, which cannot be written. asks: there is a code on the TV, for the device that calls itself so. code: the code, when it is known here. service: this Kyty has one. steam: whether the apps have the entry "Steam", Gaming Mode as a whole; null: this Kyty has none. error: why the
// list cannot be read.
export interface Link extends Result {
  running: boolean;
  may: "allowed" | "blocked" | "full" | null;
  guessed: boolean;
  asks: string | null;
  code: string | null;
  service?: boolean;
  steam?: boolean | null;
  // The device that sees the entry "Steam" now, by its name; "": it has none.
  seen_by?: string | null;
  devices: LinkedDevice[];
  saved: boolean;
  error?: string;
}
export const getLink = callable<[], Link>("get_link");
export const linkAllow = callable<[on: boolean], Link>("link_allow");
export const linkTurnAway = callable<[], Link>("link_turn_away");
export const linkStarts = callable<[device: string, on: boolean], Link>("link_starts");
// Who asks for a code. Answered at once when it is another than what had the number `seen`, else after some seconds: it is asked again and again, and
// Kyty takes that for somebody who shows the code. blocked: Kyty has blocked new devices after too many wrong codes; it is said once for each time.
export interface LinkNews {
  number: number;
  asks: string | null;
  code: string | null;
  // As in Link.
  seen_by: string | null;
  blocked: boolean;
}
export const linkWatch = callable<[seen: number], LinkNews>("link_watch");
export const linkSteam = callable<[on: boolean], Link>("link_steam");
export const linkUnpair = callable<[device: string], Link>("link_unpair");
export const setVr = callable<[titleId: string, mode: string], Result>("set_vr");
export const findHeadset = callable<[titleId: string], Result & { uses?: boolean }>("find_headset");
export const setLanguageDefault = callable<[code: string], Result>("set_language_default");
export const getPatches = callable<[titleId: string, again: boolean], Patches>("get_patches");
// With no name and `on` false: all of them off.
export interface Flags {
  global: Record<string, string>;
  global_supported: boolean;
  game?: Record<string, string>;
  title_defaults?: Record<string, string>;
  supports?: Record<string, boolean>;
  // What the connected screen can do, for rows that need it; null: not known.
  screen?: Record<string, boolean | null>;
  // Switches that need something of the system: why one that is on does nothing, or "" when it is off or works.
  not_working?: Record<string, string>;
  // The page for every game: the title IDs each title gate of "supports" acts on (main.py FLAG_TITLES), for "Applies to".
  flag_titles?: Record<string, string[]>;
  // HLX FSR 4's skip list (HelixSR's HLX_FSR_skip.txt): the shader sets ("tiers") it leaves out, those written for
  // another d3d12core.dll than the HLX prefix's ("stale"), and whether the wrapper in use knows the list.
  hlx_skip?: { supported: boolean; exists: boolean; tiers: number[]; stale: number[]; d3d12core: number };
}
export const getFlags = callable<[titleId: string], Flags | null>("get_flags");
// Moves the skip list aside (refused while a game runs).
export const hlxSkipClear = callable<[], Result>("hlx_skip_clear");
export const setFlag = callable<[titleId: string, name: string, value: string | null], Result>("set_flag");
// Controller profiles (~/.config/KytyPS5-Native/controllers/<kind>): the plugin's settings of each kind, and how
// many mapping lines the file has (kept as they are).
export interface PadProfile {
  kind: string;
  values: Record<string, string>;
  mappings: number;
}
export interface PadProfiles {
  profiles: PadProfile[];
  game_running: boolean;
  // The Kyty in use has the light brightness, the stick dead zone and the triggers' start and end.
  shaping: boolean;
  hands: boolean; // the Kyty in use has the settings that only a headset's controllers have
}
export const getControllers = callable<[], PadProfiles>("get_controllers");
export const setController = callable<[kind: string, key: string, value: string | null], Result>("set_controller");
// A game's mappings by kind: its own lines, the every-game lines and the shipped ones (title-defaults) under them.
export interface GamePad {
  kind: string;
  game: Record<string, string>;
  every: Record<string, string>;
  shipped: Record<string, string>;
  values: Record<string, string>;
  // This game's strengths and switches ("<title id>.<key>="), with a Kyty that reads them.
  game_values: Record<string, string>;
}
export interface GamePads {
  profiles: GamePad[];
  game_running: boolean;
  // The Kyty in use reads strengths per game.
  game_strengths: boolean;
  // As in PadProfiles.
  shaping: boolean;
  hands: boolean; // the Kyty in use has the settings that only a headset's controllers have
}
export const getGameControllers = callable<[titleId: string], GamePads | null>(
  "get_game_controllers",
);
export const setGameStrength = callable<[titleId: string, kind: string, key: string, value: string | null], Result>(
  "set_game_strength",
);
// titleId "": the line for every game. source null with target null: every line of that layer for the kind.
export const setGameMapping = callable<[titleId: string, kind: string, source: string | null, target: string | null], Result>(
  "set_game_mapping",
);
export type PatchSource = "collection" | "kyty" | "mine";
export const setPatch = callable<[titleId: string, name: string, on: boolean, source: PatchSource], Result>("set_patch");

export const toast = (body: string, title = "KytyPS5-Native") => toaster.toast({ title, body });
// Release tags without the project name: 2026-10-29-6957c86 (nightly-2026-10-29-6957c86 stays as is).
export const short = (tag: string) => tag.replace(/^KytyPS5-Native-/, "");
export const tagChannel = (tag: string): Channel | "" => (!tag ? "" : tag.startsWith("nightly-") ? "nightly" : "stable");
// A release tag the way the panel shows it, on one line: "27.11 · e8a5324" (withChannel: "nightly 27.11 · e8a5324").
export const pretty = (tag: string, withChannel = false) => {
  // KytyPS5-Native-2026-12-06-3c09c3f, nightly-2026-12-09-abc1234, and the AppImage's
  // bc250-nightly-20261205-1313-df38e7d (date without dashes, a time after it).
  const m = /^(?:[A-Za-z0-9]+-)*?\d{4}-?(\d{2})-?(\d{2})(?:-\d{4})?-([0-9a-f]{6,})$/.exec(tag || "");
  if (!m) return short(tag);
  const text = `${m[2]}.${m[1]} · ${m[3]}`;
  return withChannel ? `${tagChannel(tag)} ${text}` : text;
};
export const formatName = (format: string) =>
  ({ folder: "Folder", zar: "ZAR (zstd)", kyl4: "ZAR, LZ4 (KYL4)" } as Record<string, string>)[format] ?? "ZAR, unknown kind";
export const gigabytes = (bytes: number) => `${(bytes / 1e9).toFixed(1)} GB`;

// Decky's own installer (as its store): asks, swaps the files and reloads this plugin alone. Without
// it, the backend swaps them and restarts Decky.
export async function updatePlugin(release: Release) {
  const decky = (window as any).DeckyBackend;
  if (decky?.call) {
    await decky.call("utilities/install_plugin", release.plugin_url!, "KytyPS5-Native", release.tag, "", 2);
    // This view is the old version's: wait for the new one (the user confirms Decky's prompt first)
    // and, if Decky's panel shows this plugin, have it show the new one, as when the panel is opened.
    for (let i = 0; i < 60; i++) {
      await new Promise((r) => setTimeout(r, 2000));
      try {
        if ((await getState()).plugin_release === release.tag) {
          toast(`Plugin updated to ${short(release.tag)}`);
          const decky = (window as any).DeckyPluginLoader?.deckyState;
          if (decky?.publicState?.().activePlugin?.name === "KytyPS5-Native") decky.setActivePlugin("KytyPS5-Native");
          return;
        }
      } catch {
        // the backend restarts with the new version
      }
    }
    return;
  }
  const r = await installPlugin(release.plugin_url!, release.tag);
  toast(r.ok ? "Updated, Decky restarts" : r.log || "failed");
}

// One game's Steam shortcut, made (or updated, with the artwork it has none of) now: the games list's "Add to Steam".
// Returns the shortcut's app id.
export async function addToSteam(titleId: string): Promise<number> {
  const s = await getState();
  if (!s.kyty_installed) throw new Error("Kyty is not installed");
  const g = s.games.find((x) => x.title_id === titleId);
  if (!g) throw new Error("The game is not in the games folder any more");
  return syncGame(g, s.runner, s.kyty_dir, artVersion(s.makes_pictures), true);
}

// Artwork for all of them takes memory and time: not beside a game.
const wantsArt = (s: State) => s.art_version < artVersion(s.makes_pictures) && !s.game_running;

let syncRunning = false;
async function sync(s: State) {
  if (syncRunning) return;
  syncRunning = true;
  try {
    const redoArt = wantsArt(s);
    await syncAll(s.games, s.gone, s.runner, s.kyty_dir, artVersion(s.makes_pictures), redoArt);
    if (redoArt) await setArtVersion(artVersion(s.makes_pictures));
  } catch (e) {
    console.error("KytyPS5-Native sync", e);
  }
  syncRunning = false;
}

const wantsSync = async (s: State) =>
  s.kyty_installed && (needsSync(s.games, s.gone) || wantsArt(s) || (await languageChanged()));

export const getShortcuts = callable<[], { title_id: string; appid: number }[]>("get_shortcuts");

// The plugin's state for a view: read when the view opens, and again after each action.
export function usePlugin() {
  const [state, setState] = useState<State | null>(null);
  const [release, setRelease] = useState<Release | null>(null);
  const [busy, setBusy] = useState("");
  const [syncing, setSyncing] = useState(false);

  // New games in the folder (and the folder itself) get their shortcuts on their own.
  const refresh = async () => {
    // Games of Kyty shortcuts outside the games folder are listed too: their paths come from Steam.
    await setShortcutGames([...(await kytyShortcuts())].map(([path, appid]) => ({ path, appid }))).catch(() => undefined);
    const s = await getState();
    setState(s);
    if ((await wantsSync(s)) && !syncRunning) {
      setSyncing(true);
      await sync(s);
      setSyncing(false);
      setState(await getState());
    }
  };
  // Releases are read when asked for (Updates, Install, the channel), not when a view opens.
  useEffect(() => {
    refresh();
  }, []);

  const run = async (what: string, work: () => Promise<void>) => {
    setBusy(what);
    try {
      await work();
    } catch (e) {
      toast(String(e), what);
    }
    setBusy("");
    await refresh();
  };

  return { state, release, setRelease, busy, syncing, refresh, run };
}

export type PluginView = ReturnType<typeof usePlugin>;
