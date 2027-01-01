// A game's page, laid out as Steam's own page of a game: the artwork on top with the name over it,
// then what Kyty adds to the game in tabs: its settings, its graphics, its controller mappings, its patches, its add-ons, what it is.
import {
  DialogBody,
  DialogButton,
  DialogControlsSection,
  DialogControlsSectionHeader,
  DropdownItem,
  Field,
  Focusable,
  GamepadButton,
  NavEntryPositionPreferences,
  ScrollPanel,
  ScrollPanelGroup,
  Spinner,
  ToggleField,
  useParams,
} from "@decky/ui";
import { Dispatch, SetStateAction, useEffect, useRef, useState } from "react";
import { ImagePipelineSection, isKytyUpscaler, reasonText } from "./imagepipeline";
import {
  GameInfo,
  Patch,
  PatchSource,
  Patches,
  Result,
  findAddons,
  findHeadset,
  getGame,
  getPatches,
  formatName,
  gigabytes,
  setAddon,
  setAudio,
  setGameHdr,
  setLanguage,
  setVr,
  setPatch,
  setPresentMode,
  setRenderResolution,
  setUpscalePreset,
  setVblank,
  toast,
} from "./api";
import { ControllersTab } from "./gamepads";
import { GraphicsTab } from "./graphics";
import { PictureTab } from "./picture";
import { openFlags } from "./routes";
import { CONSOLE_LANGUAGES } from "./languages";

const PRESET_NAMES: Record<string, string> = {
  dynamic: "Dynamic (as on PS5)",
  dlaa: "DLAA (render at the output size)",
  ultra_quality: "Ultra quality",
  quality: "Quality",
  balanced: "Balanced",
  performance: "Performance",
  ultra_performance: "Ultra performance",
};
// The render presets' heights at the 4K output (nativeUpscaler.cpp PresetLevelFor; the run script's PRESET_HEIGHTS).
const TABLE_PRESET_HEIGHTS: Record<string, number> = {
  dlaa: 2160,
  ultra_quality: 1656,
  quality: 1440,
  balanced: 1296,
  performance: 1080,
  ultra_performance: 720,
};
// A 16:9 size beside the height the game has on a PS5.
const sizeName = (height: number, own: number) =>
  `${Math.round((height * 16) / 9)}x${height} (${height === own ? "as on PS5" : height < own ? "below PS5" : height === 2160 ? "native 4K, above PS5" : "above PS5"})`;

// Sizes and colours are those of Steam's page of a game, so the two read as one.
const CSS = `
.kyty-game { position: relative; height: calc(100% - var(--gamepadui-current-footer-height, 42px)); overflow: hidden; background: #0e141b; }
.kyty-backdrop { position: absolute; inset: -12%; background-size: cover; background-position: center; filter: blur(64px) saturate(1.5); }
.kyty-backdrop::after { content: ""; position: absolute; inset: 0; background: rgba(14,20,27,0.8); }
.kyty-scroll { position: relative; height: 100%; }
.kyty-hero { position: relative; height: 38vh; min-height: 220px; background-size: cover; background-position: center 22%; background-color: #17202b; }
.kyty-hero::after { content: ""; position: absolute; inset: 0; background: linear-gradient(to bottom, rgba(14,20,27,0.62) 0, rgba(14,20,27,0) 26%, rgba(14,20,27,0) 44%, rgba(14,20,27,0.8) 100%); }
.kyty-hero-text { position: absolute; left: 2.8vw; right: 2.8vw; bottom: 18px; z-index: 1; }
.kyty-title { font-size: 40px; font-weight: 700; line-height: 1.1; color: #fff; text-shadow: 0 2px 14px rgba(0,0,0,0.65); }
.kyty-chips { display: flex; flex-wrap: wrap; gap: 8px; margin-top: 12px; }
.kyty-chip { padding: 4px 12px; border-radius: 64px; background: rgba(255,255,255,0.16); color: #fff; font-size: 12px; font-weight: 700; letter-spacing: 0.5px; }
.kyty-tabs { display: flex; justify-content: center; gap: 2px; padding: 16px 0 12px; }
.kyty-pill { padding: 6px 16px; border-radius: 64px; color: #dcdedf; font-size: 12px; font-weight: 700; letter-spacing: 0.5px; text-transform: uppercase; white-space: nowrap; }
.kyty-pill.kyty-on { background: rgba(255,255,255,0.15); color: #fff; }
.kyty-pill.kyty-focus { background: #fff; color: #0e141b; }
.kyty-pill span { margin-left: 8px; opacity: 0.6; }
.kyty-body { padding: 0 2.8vw 2.5em; }
`;

type TabId = "settings" | "graphics" | "controllers" | "patches" | "addons" | "about";
// Settings first, then its graphics as the Home menu's Graphics page has them (upscaling rows, post-processing with a
// Kyty that has it, PPSA38500's graphics settings with a Kyty that has that engine), its controls, then what some games
// have: patches, add-ons.
const TABS: TabId[] = ["settings", "graphics", "controllers", "patches", "addons", "about"];
// The present modes offered, the first Kyty's default: [the word Kyty takes, its name here].
const PRESENT_MODES: [string, string][] = [
  ["Mailbox", "Mailbox (default)"],
  ["Fifo", "FIFO"],
];

// The refresh rates offered for a game: [what the plugin's backend takes, its name here].
const VBLANK_RATES: [string, string][] = [
  ["global", "Global setting"],
  ["60", "60 Hz"],
  ["90", "90 Hz"],
  ["120", "120 Hz"],
];

// The audio output's channels offered for a game: [what the plugin's backend takes, its name here].
const AUDIO_MODES: [string, string][] = [
  ["global", "Global setting"],
  ["auto", "Auto (the output device)"],
  ["2", "Stereo"],
  ["6", "5.1"],
  ["8", "7.1"],
];

const steamStore = () => (window as any).appStore;
// The game's Steam shortcut, as Steam knows it.
function shortcut(appid: number): any {
  try {
    return (appid && steamStore()?.GetAppOverviewByAppID(appid)) || null;
  } catch {
    return null;
  }
}
// The artwork the shortcut got from the game (its picture under its icon), as Steam serves it.
function heroOf(app: any): string {
  try {
    const url = app ? steamStore().GetCustomHeroImageURLs(app)?.[0] : "";
    return url ? (url.startsWith("/") ? `https://steamloopback.host${url}` : url) : "";
  } catch {
    return "";
  }
}
// The game's patches; a call that fails is an answer too, for the tab waits for one.
const readPatches = (titleId: string, again: boolean): Promise<Patches> =>
  getPatches(titleId, again).catch((e) => ({
    state: "failed", version: "", file: "", credits: [], mods: [], kyty: [], mine: [], others: [], error: String(e?.message ?? e),
  }));
const Scroll = ScrollPanel as any;
const ScrollGroup = ScrollPanelGroup as any;

export function GamePage() {
  const { titleId } = useParams<{ titleId: string }>();
  const [game, setGame] = useState<GameInfo | null | undefined>(undefined);
  const [failed, setFailed] = useState(""); // why the game could not be read
  const [tries, setTries] = useState(0);
  const [patches, setPatches] = useState<Patches | undefined>(undefined);
  const [tab, setTab] = useState<TabId>(TABS[0]);
  const pills = useRef<Partial<Record<TabId, HTMLDivElement | null>>>({});

  // While the game's executable is still being read for the first time, ask again.
  useEffect(() => {
    let open = true;
    let timer: ReturnType<typeof setTimeout> | undefined;
    let looked = false; // for VR, once per visit
    const load = async () => {
      let g: GameInfo | null;
      try {
        g = await getGame(titleId);
      } catch (e: any) {
        if (open) setFailed(String(e?.message ?? e) || "no answer");
        return;
      }
      if (!open) return;
      setFailed("");
      setGame(g);
      if (g && !g.addons_known) timer = setTimeout(load, 1500);
      if (g && g.vr_title === null && !looked) {
        looked = true;
        findHeadset(titleId)
          .then((r) => open && r.ok && setGame((now) => now && { ...now, vr_title: !!r.uses }))
          .catch(() => undefined);
      }
    };
    load();
    readPatches(titleId, false).then((p) => {
      if (!open) return;
      setPatches(p);
    });
    return () => {
      open = false;
      clearTimeout(timer);
    };
  }, [titleId, tries]);

  if (!game)
    return (
      <div className="kyty-game">
        <style>{CSS}</style>
        <div className="kyty-body" style={{ paddingTop: "calc(var(--basicui-header-height, 40px) + 12px)" }}>
          <DialogBody>
            {failed ? (
              <Action
                label="The game could not be read"
                description={failed}
                button="Try again"
                onClick={() => {
                  setFailed("");
                  setTries((n) => n + 1);
                }}
              />
            ) : game === undefined ? (
              <Field label="Loading..." />
            ) : (
              <Field label="This game is not in the games folder any more" description={titleId} focusable />
            )}
          </DialogBody>
        </div>
      </div>
    );

  const app = shortcut(game.appid);
  const hero = heroOf(app);
  const allPatches = patches && [...patches.kyty, ...patches.mine, ...patches.mods];
  const patchesOn = allPatches ? allPatches.filter((m) => m.on).length : game.patches_on;
  const patchesAll = allPatches ? allPatches.length : game.patches;
  const addonsOn = game.addons.filter((a) => a.on).length;
  const shown = tab;
  const titles: Record<TabId, [string, string]> = {
    patches: ["Patches", patchesAll ? `${patchesOn}/${patchesAll}` : ""],
    addons: ["Add-ons", game.addons.length ? `${addonsOn}/${game.addons.length}` : ""],
    settings: ["Settings", ""],
    graphics: ["Graphics", ""],
    controllers: ["Controllers", ""],
    about: ["About", ""],
  };

  // With a bumper the focus goes to the tab's name: what it was on is gone with the tab left.
  const pick = (id: TabId) => setTab(id);
  const tabs = TABS;
  const step = (by: number) => {
    const next = tabs[(tabs.indexOf(shown) + by + tabs.length) % tabs.length];
    pick(next);
    requestAnimationFrame(() => pills.current[next]?.focus());
  };

  return (
    <Focusable
      className="kyty-game"
      onButtonDown={(e) => {
        if (e.detail.button === GamepadButton.BUMPER_LEFT) step(-1);
        if (e.detail.button === GamepadButton.BUMPER_RIGHT) step(1);
      }}
      actionDescriptionMap={{ [GamepadButton.BUMPER_LEFT]: "Previous tab", [GamepadButton.BUMPER_RIGHT]: "Next tab" }}
    >
      <style>{CSS}</style>
      {hero && <div className="kyty-backdrop" style={{ backgroundImage: `url("${hero}")` }} />}
      <ScrollGroup focusable={false} className="kyty-scroll">
        <Scroll>
          <div className="kyty-hero" style={hero ? { backgroundImage: `url("${hero}")` } : undefined}>
            <div className="kyty-hero-text">
              <div className="kyty-title">{game.name}</div>
              <div className="kyty-chips">
                <span className="kyty-chip">{game.title_id}</span>
                {game.version && <span className="kyty-chip">{game.version}</span>}
                <span className="kyty-chip">{gigabytes(game.size)}</span>
              </div>
            </div>
          </div>

          {/* The row is entered at the tab that is open, and moving along it opens the next. */}
          <Focusable
            className="kyty-tabs"
            flow-children="horizontal"
            navEntryPreferPosition={NavEntryPositionPreferences.PREFERRED_CHILD}
          >
            {tabs.map((id) => (
              <Focusable
                key={id}
                ref={(el) => {
                  pills.current[id] = el;
                }}
                className={`kyty-pill${shown === id ? " kyty-on" : ""}`}
                focusClassName="kyty-focus"
                noFocusRing
                preferredFocus={shown === id}
                onActivate={() => pick(id)}
                onClick={() => pick(id)}
                onGamepadFocus={() => pick(id)}
              >
                {titles[id][0]}
                {titles[id][1] && <span>{titles[id][1]}</span>}
              </Focusable>
            ))}
          </Focusable>

          <div className="kyty-body">
            <DialogBody>
              {shown === "patches" && <PatchesTab game={game} patches={patches} setPatches={setPatches} />}
              {shown === "addons" && <AddonsTab game={game} setGame={setGame} />}
              {shown === "settings" && <SettingsTab game={game} setGame={setGame} />}
              {shown === "controllers" && <ControllersTab game={game} />}
              {shown === "graphics" && <SettingsTab game={game} setGame={setGame} part="graphics" />}
              {shown === "graphics" && game.postfx_supported && <PictureTab game={game} setGame={setGame} />}
              {shown === "graphics" && game.graphics_supported && <GraphicsTab game={game} />}
              {shown === "about" && <AboutTab game={game} app={app} />}
            </DialogBody>
          </div>
        </Scroll>
      </ScrollGroup>
    </Focusable>
  );
}

// A row with its action on a button at the right.
function Action(props: { label: string; description?: string; button: string; disabled?: boolean; onClick: () => void }) {
  return (
    <Field label={props.label} description={props.description} childrenContainerWidth="fixed">
      <DialogButton disabled={props.disabled} onClick={props.onClick} style={{ minWidth: "11em" }}>
        {props.button}
      </DialogButton>
    </Field>
  );
}

function PatchesTab(props: { game: GameInfo; patches?: Patches; setPatches: Dispatch<SetStateAction<Patches | undefined>> }) {
  const { game, patches, setPatches } = props;
  const [looking, setLooking] = useState(false);
  const again = async () => {
    setLooking(true);
    setPatches(await readPatches(game.title_id, true));
    setLooking(false);
  };
  const change = async (name: string, on: boolean, source: PatchSource = "collection") => {
    // From the state as it is now: two switches flipped at once both count.
    const list = source === "collection" ? "mods" : source;
    setPatches((p) => p && { ...p, [list]: p[list].map((m) => (name && m.name !== name ? m : { ...m, on })) });
    const r = await setPatch(game.title_id, name, on, source);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setPatches(await readPatches(game.title_id, false));
    }
  };

  if (!patches)
    return (
      <DialogControlsSection>
        <Field label="Looking for patches..." description={`For version ${game.version} of the game`} focusable>
          <Spinner style={{ width: 24, height: 24 }} />
        </Field>
      </DialogControlsSection>
    );
  const rows = (list: Patch[], source: PatchSource) =>
    list.map((m) => (
      <ToggleField
        key={`${source} ${m.name}`}
        label={m.name}
        description={m.hint || undefined}
        checked={m.on}
        onChange={(value) => change(m.name, value, source)}
      />
    ));
  // What is there without the collection, whether or not that could be read.
  const files = (
    <>
      {patches.kyty.length > 0 && (
        <DialogControlsSection>
          <DialogControlsSectionHeader>Comes with Kyty</DialogControlsSectionHeader>
          {rows(patches.kyty, "kyty")}
        </DialogControlsSection>
      )}
      {patches.mine.length > 0 && (
        <DialogControlsSection>
          <DialogControlsSectionHeader>Your file</DialogControlsSectionHeader>
          {rows(patches.mine, "mine")}
        </DialogControlsSection>
      )}
    </>
  );
  const headed = patches.kyty.length + patches.mine.length > 0;
  const header = headed && <DialogControlsSectionHeader>HEN collection</DialogControlsSectionHeader>;
  if (patches.state !== "ready")
    return (
      <>
        {files}
        <DialogControlsSection>
          {header}
          <Action
            label={
              patches.state === "failed"
                ? "The patches could not be read"
                : patches.state === "offline"
                  ? "The patch collection could not be reached"
                  : patches.others.length
                    ? "No patches for this version"
                    : "No patches for this game"
            }
            description={
              patches.state === "offline" || patches.state === "failed"
                ? patches.error
                : patches.others.length
                  ? `The collection has them for ${patches.others.join(", ")}, not for ${patches.version || "this one"}`
                  : "The HEN Cheats Collection has none for it"
            }
            button={looking ? "Looking..." : patches.state === "none" ? "Look again" : "Try again"}
            disabled={looking}
            onClick={again}
          />
        </DialogControlsSection>
      </>
    );

  const on = patches.mods.filter((m) => m.on).length;
  return (
    <>
      {files}
      <DialogControlsSection>
        {header}
        <Action
          label={`${patches.mods.length} ${patches.mods.length === 1 ? "patch" : "patches"} for version ${patches.version}`}
          button="All off"
          disabled={!on}
          onClick={() => change("", false)}
        />
        {rows(patches.mods, "collection")}
      </DialogControlsSection>
      <DialogControlsSection>
        <Action
          label="Look again"
          description={
            (patches.credits.length ? `Made by ${patches.credits.join("; ")}. ` : "") +
            "From the HEN Cheats Collection (github.com/TeeKay87/HEN-Cheats-Collection)" +
            (patches.error ? `. Could not be reached now: ${patches.error}` : "")
          }
          button={looking ? "Looking..." : "Look"}
          disabled={looking}
          onClick={again}
        />
      </DialogControlsSection>
    </>
  );
}

// Where the listed add-ons come from: the executable's labels, the user's own lines in the game's file, or both.
function addonSource(addons: { found: boolean }[]): string {
  const found = addons.filter((a) => a.found).length;
  const hand = addons.length - found;
  if (!hand) return "Found in the game's executable";
  if (!found) return `Added by hand in the game's file (${hand})`;
  return `Found in the game's executable (${found}) and added by hand in the game's file (${hand})`;
}

function AddonsTab(props: { game: GameInfo; setGame: Dispatch<SetStateAction<GameInfo | null | undefined>> }) {
  const { game, setGame } = props;
  const [looking, setLooking] = useState(false);
  const change = async (label: string, on: boolean) => {
    setGame((g) => g && { ...g, addons: g.addons.map((a) => (a.label === label ? { ...a, on } : a)) });
    const r = await setAddon(game.title_id, label, on);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setGame(await getGame(game.title_id));
    }
  };
  return (
    <DialogControlsSection>
      {!game.addons_known ? (
        <Field label="Looking for add-ons..." description="Reading the game's executable" focusable>
          <Spinner style={{ width: 24, height: 24 }} />
        </Field>
      ) : game.addons.length ? (
        <Field
          label="DLC and licences"
          description={`${addonSource(game.addons)}, all on to begin with: Kyty tells the game it has them. Switch off the ones it should not have. Applies from the game's next start`}
          focusable
        />
      ) : (
        <Field
          label="None found"
          description={`The game's executable names none. One can be added by hand: a line with its label in ~/.config/KytyPS5-Native/addcont/${game.title_id}`}
          focusable
        />
      )}
      {game.addons.map((a) => (
        <ToggleField
          key={a.label}
          label={a.label}
          description={a.found ? undefined : a.folder ? `Added by hand, its data in ${a.folder}` : "Added by hand"}
          checked={a.on}
          onChange={(value) => change(a.label, value)}
        />
      ))}
      {game.addons_known && (
        <Action
          label="Look again"
          description="After the game was updated or replaced"
          button={looking ? "Looking..." : "Look"}
          disabled={looking}
          onClick={async () => {
            setLooking(true);
            await findAddons(game.title_id);
            setGame(await getGame(game.title_id));
            setLooking(false);
          }}
        />
      )}
    </DialogControlsSection>
  );
}

// part "graphics": the Graphics tab's upscaling rows; else the Settings tab's rows.
function SettingsTab(props: {
  game: GameInfo;
  setGame: Dispatch<SetStateAction<GameInfo | null | undefined>>;
  part?: "graphics";
}) {
  const { game, setGame } = props;
  // A mode set by hand in the game's file that is not offered here still shows as the game's.
  const modes = PRESENT_MODES.some(([mode]) => mode === game.present_mode)
    ? PRESENT_MODES
    : [...PRESENT_MODES, [game.present_mode, game.present_mode] as [string, string]];
  const change = async (mode: string) => {
    setGame((g) => g && { ...g, present_mode: mode });
    const r = await setPresentMode(game.title_id, mode);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setGame(await getGame(game.title_id));
    }
  };
  const changeVblank = async (rate: string) => {
    setGame((g) => g && { ...g, vblank: rate });
    const r = await setVblank(game.title_id, rate);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setGame(await getGame(game.title_id));
    }
  };
  // A setting changed here: shown at once, read back from the backend when it fails.
  const apply = async (patch: Partial<GameInfo>, call: () => Promise<Result>) => {
    setGame((g) => g && { ...g, ...patch });
    const r = await call();
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setGame(await getGame(game.title_id));
    }
  };
  // The env file's value the next start uses for a key, `menu` being the menu file's ("default": none): a pinned one
  // (KYTYPS5_PIN) always, another only while the menu file has none. The row shows it, and the note says where it is from.
  const envPinned = (key: string) => game.env_sets[key] !== undefined;
  const envValue = (key: string, menu: string) => game.env_sets[key] ?? (menu === "default" ? game.env_starts?.[key] : undefined);
  const envNote = (key: string, menu: string, valueName: (v: string) => string) => {
    const v = envValue(key, menu);
    if (v === undefined) return "";
    return envPinned(key) ? ` Fixed in this game's settings file: ${valueName(v)}.` : ` Starts with ${valueName(v)} until you choose.`;
  };
  // KYTY_RENDER_RESOLUTION's value as the rows say it.
  const rrName = (value: string) => {
    const [size, floor] = value.split(",min:");
    const name = size === "game" ? "Game" : size.startsWith("scale:") ? `Scale ${size.slice(6)} %` : size.startsWith("fixed:") ? `${size.slice(6)}p` : size;
    return floor ? `${name}, Lowest ${floor}p` : name;
  };
  // The Render resolution rows (Game / Fixed, and Scale with limits to set, and its value), as in the Home menu, for the next start, with every
  // upscaler (PPSA38500's live scale too: its render preset row is gone with them, as in the Home menu).
  const upNext = envValue("KYTY_UPSCALER", game.upscaler) ?? (game.upscaler === "default" ? game.upscaler_default : game.upscaler);
  const rrShown = game.rr_supported;
  const rrRows = () => {
    const pinned = envPinned("KYTY_RENDER_RESOLUTION");
    const note = envNote("KYTY_RENDER_RESOLUTION", game.rr, rrName);
    const env = envValue("KYTY_RENDER_RESOLUTION", game.rr);
    const rr = env === undefined ? game.rr : env.split(",")[0];
    const rrFloor = env === undefined ? game.rr_floor : Number(env.split(",min:")[1]) || 0;
    const table = game.rr_backend === "table";
    // Wolverine 01.001.005: its own fixed path holds one step of its resolution table; the heights are its table's.
    const step = game.rr_backend === "step";
    // Demon's Souls 01.007.000 / GT7 01.710.000: a render size written at start.
    const mode = game.rr_backend === "mode";
    // Saros 01.005.002: Unreal Engine's dynamic-resolution bounds (900p .. 1296p on a PS5), live.
    const bounds = game.rr_backend === "bounds";
    // Astro Bot 01.019.000: its own Fixed Resolution setting, its tiers (and tier 3 resized at start).
    const tier = game.rr_backend === "tier";
    const hlx = upNext !== "game";
    const [kind, n]: [string, number] =
      rr === "game"
        ? ["game", 0]
        : rr.startsWith("scale:")
          ? ["scale", Number(rr.slice(6))]
          : rr.startsWith("fixed:")
            ? ["fixed", Number(rr.slice(6))]
            : ["default", 0];
    // No line: what the start really uses, 0 for the game's own size. Ghost of Yotei: its preset as a height. PPSA38500: with
    // one of Kyty's upscalers the render preset's (kytyps5-run.sh: env file, menu file, title defaults), else the game's own.
    const preset = envValue("KYTY_UPSCALE_PRESET", game.preset) ?? (game.preset === "default" ? game.preset_default : game.preset);
    const presetHeight = TABLE_PRESET_HEIGHTS[table ? game.rr_default : game.rr_backend === "live" && hlx ? preset : ""] || 0;
    const defHeight = !table && presetHeight === game.rr_ps5 ? 0 : presetHeight;
    // A percentage that the menu file still has from before the table of heights, of a size that only the running game shows: Kyty makes it a height.
    const former = kind === "scale" && !bounds;
    const shown = kind === "default" ? (defHeight ? "fixed" : "game") : former ? "fixed" : kind;
    // HLX's target: its output height when set below 4K (Ghost of Yotei), else 4K. Heights above it are not offered.
    const target = hlx && table && game.outputs_hlx.includes(game.output) ? Number(game.output) : 2160;
    // What Kyty's upscaler makes of it (the row Upscale to): a height is told as a share of that.
    const output = Number(envValue("KYTY_UPSCALE_OUTPUT", game.output) ?? game.output) || 2160;
    const heights = game.rr_heights.filter((h) => h <= target).sort((a, b) => b - a); // (large to small, for firstHeight)
    const heightLabel = (h: number) => {
      const share = hlx ? ` · ${Math.round((100 * h) / output)} % of ${output === 2160 ? "4K" : `${output}p`}` : "";
      return `${game.rr_drs ? "up to " : ""}${h}p${h === game.rr_ps5 ? " (PS5)" : ""}${share}`;
    };
    // A share of the game's own upper limit, in whole steps of 72 lines (src/loader/renderDrsBounds.h BoundsFor).
    const scaleHeight = (p: number) => Math.min(2160, Math.ceil((game.rr_ps5 * p) / 100 / 72 - 0.5 - 1e-6) * 72);
    const scaleLabel = (p: number) => `${p} % · up to ${scaleHeight(p)}p`;
    // Saros's Lowest row: the floor goes after the value (",min:<height>"); "default" with a floor is written as "game".
    const floorRow = bounds && game.rr_floor_supported;
    const floor = floorRow ? rrFloor : 0;
    const withFloor = (value: string, f: number) => (f ? `${value === "default" ? "game" : value},min:${f}` : value);
    const write = (value: string) =>
      apply({ rr: value, rr_floor: floor }, () => setRenderResolution(game.title_id, withFloor(value, floor)));
    // The upper limit's height (Game: the game's own 1296p), and the floors offered under it.
    const ceiling = kind === "scale" ? scaleHeight(n) : kind === "fixed" ? n : game.rr_ps5;
    const floorShown = Math.min(floor || game.rr_game_floor, ceiling);
    let floorValues = game.rr_floors
      .filter((h) => h <= ceiling)
      .sort((a, b) => a - b)
      .map((h) => ({
        data: h === game.rr_game_floor ? 0 : h,
        label: `${h}p${h === game.rr_game_floor ? " (PS5)" : ""}${h === ceiling ? " · the upper limit" : ""}`,
      }));
    // (a floor above the upper limit runs as that limit: it stands in for the limit's own entry)
    if (!floorValues.some((v) => v.data === floor))
      floorValues = [...floorValues.filter((v) => v.data !== ceiling), { data: floor, label: `${floorShown}p · the upper limit` }];
    const writeFloor = (f: number) => {
      const value = kind === "default" && f ? "game" : rr;
      return apply({ rr: value, rr_floor: f }, () => setRenderResolution(game.title_id, withFloor(value, f)));
    };
    const firstHeight = (want: number) => heights.find((h) => h <= want) || heights[heights.length - 1];
    const values =
      shown === "scale"
        ? [...game.rr_scales].sort((a, b) => a - b).map((p) => ({ data: `scale:${p}`, label: scaleLabel(p) }))
        : [...heights].reverse().map((h) => ({ data: `fixed:${h}`, label: heightLabel(h) }));
    if (kind === "default" && defHeight) values.unshift({ data: "default", label: `${heightLabel(defHeight)} · this game's default` });
    if (kind !== "default" && kind !== "game" && !values.some((v) => v.data === rr))
      values.push({ data: rr, label: former ? `${n} % of the PS5 size` : `${kind === "scale" ? scaleLabel(n) : heightLabel(n)} (not offered now)` });
    return (
      <>
        <DropdownItem
          label="Render resolution"
          description={
            (game.rr_by_game ? `${reasonText("not_with:source=pssr")}. ` : "") +
            "The size the game draws at. " +
            (mode && game.rr_game !== game.rr_ps5
              ? `Game: ${game.rr_game}p with Upscaling mode PS5 Pro.`
              : mode && !game.rr_second_mode
              ? "Up to the PS5's size."
              : mode
              ? "Fixed: in both of its modes."
              : bounds
              ? `${floorRow ? "Sets the upper limit" : "Scale moves both limits"}; ${game.rr_game_floor}-${game.rr_ps5}p on a PS5.`
              : tier
              ? "Fixed holds one size."
              : step
              ? "Fixed holds the nearest size."
              : table
              ? "Sets the upper limit."
              : "Up to 1440p, as on a PS5.") +
            note
          }
          rgOptions={[
            { data: "game", label: kind === "default" && !defHeight ? "Game (default)" : "Game" },
            ...(game.rr_scales.length ? [{ data: "scale", label: "Scale" }] : []),
            { data: "fixed", label: "Fixed" },
          ]}
          selectedOption={shown}
          disabled={pinned || game.rr_by_game}
          onChange={(option) => {
            if (option.data === shown) return;
            write(option.data === "game" ? "game" : option.data === "scale" ? "scale:100" : `fixed:${firstHeight(defHeight || game.rr_game || game.rr_ps5 || 1440)}`);
          }}
        />
        {shown !== "game" && !game.rr_by_game && (
          <DropdownItem
            label={shown === "scale" ? "Scale" : "Height"}
            description="Smaller: faster, softer"
            rgOptions={values}
            selectedOption={kind === "default" ? "default" : rr}
            disabled={pinned}
            onChange={(option) => option.data !== rr && write(option.data)}
          />
        )}
        {floorRow && (
          <DropdownItem
            label="Lowest"
            description={
              `The smallest size in heavy scenes (${game.rr_game_floor}p on a PS5)` + (note && `.${note}`)
            }
            rgOptions={floorValues}
            selectedOption={floor}
            disabled={pinned}
            onChange={(option) => option.data !== floor && writeFloor(option.data)}
          />
        )}
      </>
    );
  };
  // A profile with render presets, or one that maps the game's table of sizes: the size the game renders at. The game's own size is the default and
  // writes nothing; a lower one is the player's choice, never a default.
  const renderRow = () => {
    if (rrShown) return rrRows();
    if (game.preset_supported) {
      const hlx = isKytyUpscaler(upNext);
      const value = game.env_sets.KYTY_UPSCALE_PRESET ?? game.preset;
      const start = game.preset === "default" ? game.env_starts?.KYTY_UPSCALE_PRESET : undefined; // (what no line gives then)
      const own = game.preset_own;
      const table = game.size_table;
      const name = (p: string) => (own && TABLE_PRESET_HEIGHTS[p] ? sizeName(TABLE_PRESET_HEIGHTS[p], own) : PRESET_NAMES[p] || p);
      // Without HLX the preset of the game's own size is the default row itself: listed only when the menu file holds it. A game
      // whose size is not known has it at quality. A table takes a preset with either upscaler, so its default is the title default's.
      // By size, small to large; "dynamic" (no fixed size) first.
      const presets = game.presets
        .filter((p) => (own ? TABLE_PRESET_HEIGHTS[p] !== own : p !== "quality") || hlx || table || value === p)
        .sort((a, b) => (TABLE_PRESET_HEIGHTS[a] || 0) - (TABLE_PRESET_HEIGHTS[b] || 0));
      const fixedDefault = game.preset_default === "dynamic" || game.presets.includes(game.preset_default) ? game.preset_default : "quality";
      const options = [
        {
          data: "default",
          label:
            start !== undefined || table || hlx
              ? `Default: ${name(start ?? (table ? game.preset_default : fixedDefault))}`
              : own
                ? `Default: ${sizeName(own, own)}`
                : "Default: as on PS5",
        },
        ...presets.map((p) => ({ data: p, label: name(p) })),
      ];
      if (value !== "default" && !options.some((o) => o.data === value))
        options.push({ data: value, label: `${name(value)} (not offered for this game)` });
      return (
        <DropdownItem
          label="Render resolution"
          description={
            "Larger: sharper. Smaller: faster." + envNote("KYTY_UPSCALE_PRESET", game.preset, name)
          }
          rgOptions={options}
          selectedOption={value}
          disabled={envPinned("KYTY_UPSCALE_PRESET")}
          onChange={(option) => apply({ preset: option.data }, () => setUpscalePreset(game.title_id, option.data))}
        />
      );
    }
    if (!game.preset_versions.length) return null;
    return (
      <Field
        label="Render resolution"
        description={
          game.preset_versions.includes(game.version)
            ? "Needs a newer Kyty: update it in Setup"
            : `Needs version ${game.preset_versions.join(", ")}; this is ${game.version || "another"}`
        }
        focusable
      />
    );
  };
  const changeAudio = async (mode: string) => {
    setGame((g) => g && { ...g, audio: mode });
    const r = await setAudio(game.title_id, mode);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setGame(await getGame(game.title_id));
    }
  };
  const changeLanguage = async (code: string) => {
    setGame((g) => g && { ...g, language: code });
    const r = await setLanguage(game.title_id, code);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      setGame(await getGame(game.title_id));
    }
  };
  // The Graphics tab: the image pipeline's rows (imagepipeline.tsx; the Home menu's Graphics tab), with the Render
  // resolution rows first; those depend on the upscaler and its size, so they are read again after a change of either.
  if (props.part === "graphics")
    return (
      <ImagePipelineSection
        titleId={game.title_id}
        name={game.name}
        gameUpscaler={game.upscaler_game_kind}
        renderRows={renderRow()}
        toast={toast}
        written={async (key) => {
          if (key !== "KYTY_UPSCALER" && key !== "KYTY_UPSCALE_OUTPUT" && key !== "KYTY_IMAGE_SOURCE") return;
          const g = await getGame(game.title_id);
          if (g) setGame(g);
        }}
      />
    );
  return (
    <DialogControlsSection>
      <DropdownItem
        label="Screen refresh rate"
        description={
          "What this game believes your screen can do. At 120 Hz it can offer its 40 or 120 fps modes, if it has any; " +
          "otherwise it stays at 60. 90 Hz is not a PS5 rate, and the game may run too fast with it. " +
          "Leave it on Global setting unless the game misbehaves. Applies from the next game start."
        }
        rgOptions={VBLANK_RATES.map(([data, label]) => ({ data, label }))}
        selectedOption={game.vblank}
        onChange={(option) => changeVblank(option.data)}
      />
      <DropdownItem
        label="Audio output channels"
        description={
          "How many speakers this game is told the output has. Stereo can lighten a game that mixes more " +
          "channels than it needs; 7.1 on a 5.1 output is mixed down by the system. " +
          "Applies from the game's next start"
        }
        rgOptions={AUDIO_MODES.map(([data, label]) => ({ data, label }))}
        selectedOption={game.audio}
        onChange={(option) => changeAudio(option.data)}
      />
      <DropdownItem
        label="Console language"
        description={
          "The language this game is told the console is set to. The global setting is Steam's language unless " +
          "one is chosen for every game. The game uses it only if it has that language. " +
          "Applies from the game's next start"
        }
        rgOptions={[{ data: "global", label: "Global setting" }, ...CONSOLE_LANGUAGES.map(([data, label]) => ({ data, label }))]}
        selectedOption={game.language}
        onChange={(option) => changeLanguage(option.data)}
      />
      <DropdownItem
        label="Present mode"
        description={
          "How finished frames reach the display. Mailbox shows the newest one and never holds the game back. " +
          "FIFO waits for the display on every frame: steadier for a game that runs faster than the display, " +
          "slower for one that only just keeps up. Applies from the game's next start"
        }
        rgOptions={modes.map(([data, label]) => ({ data, label }))}
        selectedOption={game.present_mode}
        onChange={(option) => change(option.data)}
      />
      <DropdownItem
        label="HDR"
        description={
          game.hdr_per_game
            ? "HDR10 when Steam's display outputs HDR. Like all games follows the HDR switch on the plugin page's Settings tab. " +
              "Applies from the game's next start"
            : "Needs a newer Kyty: update it in Setup. Until then the HDR switch for all games is used"
        }
        disabled={!game.hdr_per_game}
        rgOptions={[
          { data: "global", label: `Like all games (${game.hdr_all ? "on" : "off"})` },
          { data: "on", label: "On" },
          { data: "off", label: "Off" },
        ]}
        selectedOption={game.hdr}
        onChange={(option) => apply({ hdr: option.data }, () => setGameHdr(game.title_id, option.data))}
      />
      {game.vr_title && (
        <DropdownItem
          label="VR headset"
          description={
            !game.vr_supported
              ? "Needs a newer Kyty: update it in Setup"
              : "Applies from the game's next start"
          }
          disabled={!game.vr_supported}
          rgOptions={[
            { data: "automatic", label: "Automatic (default)" },
            { data: "off", label: "Off" },
          ]}
          selectedOption={game.vr}
          onChange={(option) => apply({ vr: option.data }, () => setVr(game.title_id, option.data))}
        />
      )}
      <Action
        label="Flags"
        description="Kyty's switches for this game, over the ones for every game and the game's defaults"
        button="Open"
        onClick={() => openFlags(game.title_id)}
      />
    </DialogControlsSection>
  );
}

function AboutTab({ game, app }: { game: GameInfo; app: any }) {
  return (
    <DialogControlsSection>
      <Field label="Title ID" focusable>
        {game.title_id}
      </Field>
      {game.version && (
        <Field label="Version" focusable>
          {game.version}
        </Field>
      )}
      <Field label="Size" description={game.path} focusable>
        {gigabytes(game.size)}
      </Field>
      <Field label="Format" focusable>
        {formatName(game.format)}
      </Field>
      <Field label="Steam shortcut" focusable>
        {app ? app.display_name : "Not made yet"}
      </Field>
      <Field label="Log of the last start" description={`~/.local/share/KytyPS5-Native/logs/${game.title_id}.log`} focusable />
    </DialogControlsSection>
  );
}
