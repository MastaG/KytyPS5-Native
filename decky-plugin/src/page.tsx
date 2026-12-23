// The plugin's own page, in four tabs: the games, the settings for every game, Kyty itself (Setup) and
// the other Decky plugins. Each game has a page of its own (game.tsx), also reached from the game's
// page in Steam.
import {
  DialogBody,
  DialogButton,
  DialogControlsSection,
  DialogControlsSectionHeader,
  DropdownItem,
  Field,
  Focusable,
  Tabs,
  TextField,
  ToggleField,
  useParams,
} from "@decky/ui";
import { openFilePicker } from "@decky/api";
import { ReactNode, useState } from "react";
import { FaChevronRight } from "react-icons/fa";
import {
  PluginView,
  State,
  addToSteam,
  gigabytes,
  setAudioDefault,
  setGamesDir,
  setHdr,
  setLanguageDefault,
  setPluginKeep,
  setUserName,
  setVblankDefault,
  toast,
  usePlugin,
} from "./api";
import { openControllers, openFlags, openGame, openSteamPage } from "./routes";
import { PcRows } from "./pc";
import { Action, SetupRows } from "./setup";
import { setTrophiesInSteam, showTrophies } from "./trophies";
import { CONSOLE_LANGUAGES } from "./languages";

// Under Steam's header, by the size Steam sets for it. A page that scrolls by itself also ends above
// Steam's footer (the button hints): a row under it could not be scrolled into view. Tabs leave that
// room on their own. Clipped: Tabs slide the next tab in from the right, and R1 pressed inside a tab
// put the focus on a row still outside the screen, so Steam scrolled its whole window sideways to it.
export const Screen = ({ children, tabs }: { children: ReactNode; tabs?: boolean }) => (
  <div
    style={{
      overflow: "clip",
      marginTop: "var(--basicui-header-height, 40px)",
      height: tabs
        ? "calc(100% - var(--basicui-header-height, 40px))"
        : "calc(100% - var(--basicui-header-height, 40px) - var(--gamepadui-current-footer-height, 42px))",
    }}
  >
    {children}
  </div>
);
export const Scroll = ({ children }: { children: ReactNode }) => (
  <div style={{ height: "100%", overflowY: "auto", padding: "0 2.8vw 2em", boxSizing: "border-box" }}>
    <DialogBody>{children}</DialogBody>
  </div>
);

// The game's Steam shortcut is in Steam's library.
const inSteam = (appid: number) => {
  try {
    return !!appid && !!(window as any).appStore?.GetAppOverviewByAppID(appid);
  } catch {
    return false;
  }
};

function GamesTab({ view, state }: { view: PluginView; state: State }) {
  const total = state.games.reduce((sum, g) => sum + g.size, 0);
  // Shortcuts added from this list since the state was read (its app ids are those of the last read).
  const [added, setAdded] = useState<Record<string, number>>({});
  const [adding, setAdding] = useState("");
  const add = async (titleId: string, name: string) => {
    setAdding(titleId);
    try {
      const appid = await addToSteam(titleId);
      setAdded((a) => ({ ...a, [titleId]: appid }));
      toast("Added to Steam", name);
    } catch (e) {
      toast(String((e as Error)?.message ?? e), name);
    }
    setAdding("");
  };
  const about = (g: State["games"][number]) =>
    `${g.title_id} · ${gigabytes(g.size)}` +
    (g.addons ? ` · ${g.addons_on === g.addons ? g.addons : `${g.addons_on} of ${g.addons}`} ${g.addons === 1 ? "add-on" : "add-ons"} on` : "") +
    (g.patches_on ? ` · ${g.patches_on} ${g.patches_on === 1 ? "patch" : "patches"} on` : "");
  return (
    <Scroll>
      <DialogControlsSection>
        <DialogControlsSectionHeader>
          {view.syncing
            ? "Adding to Steam..."
            : state.games.length
              ? `${state.games.length} ${state.games.length === 1 ? "game" : "games"}, ${gigabytes(total)}`
              : "Games"}
        </DialogControlsSectionHeader>
        {!state.kyty_installed && <Field label="Install KytyPS5-Native first" description="On the Setup tab" focusable />}
        {state.games.map((g) =>
          inSteam(added[g.title_id] ?? g.appid) ? (
            // In Steam's library: a button opens its Steam page; the arrow opens the game's page here.
            <Field key={g.title_id} label={g.name} description={about(g)} childrenContainerWidth="max">
              <Focusable flow-children="horizontal" style={{ display: "flex", gap: "0.5em", justifyContent: "flex-end" }}>
                <DialogButton
                  style={{ minWidth: "10em", width: "auto" }}
                  onClick={() => openSteamPage(added[g.title_id] ?? g.appid)}
                >
                  Steam page
                </DialogButton>
                <DialogButton style={{ minWidth: "3em", width: "3em", padding: 0 }} onClick={() => openGame(g.title_id)}>
                  <FaChevronRight />
                </DialogButton>
              </Focusable>
            </Field>
          ) : (
            // Not in Steam's library (removed there, or not made yet): a button adds it; the arrow opens the game's page.
            <Field key={g.title_id} label={g.name} description={`${about(g)} · not in Steam`} childrenContainerWidth="max">
              <Focusable flow-children="horizontal" style={{ display: "flex", gap: "0.5em", justifyContent: "flex-end" }}>
                <DialogButton
                  style={{ minWidth: "10em", width: "auto" }}
                  disabled={!!adding || !state.kyty_installed}
                  onClick={() => add(g.title_id, g.name)}
                >
                  {adding === g.title_id ? "Adding..." : "Add to Steam"}
                </DialogButton>
                <DialogButton style={{ minWidth: "3em", width: "3em", padding: 0 }} onClick={() => openGame(g.title_id)}>
                  <FaChevronRight />
                </DialogButton>
              </Focusable>
            </Field>
          ),
        )}
        {!state.games.length && (
          <Field
            label={state.games_dir_state === "missing" ? "Games folder not found" : "No games in the folder"}
            description="A game is a folder with sce_sys/param.json in it, or a .zar archive of one"
            focusable
          />
        )}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Games folder</DialogControlsSectionHeader>
        <Action
          label={state.games_dir}
          description="Games in it get their Steam shortcuts on their own"
          button="Change"
          disabled={!!view.busy}
          onClick={async () => {
            const start = state.games_dir_state === "missing" ? state.home : state.games_dir;
            try {
              const r = await openFilePicker(1 as any, start, false, true);
              await setGamesDir(r.realpath || r.path);
            } catch {
              return; // closed without a choice
            }
            await view.refresh();
          }}
        />
      </DialogControlsSection>
    </Scroll>
  );
}

// The refresh rates offered for every game: [what the wrapper takes, its name here].
const VBLANK_RATES: [string, string][] = [
  ["screen", "Screen (default)"],
  ["60", "60 Hz"],
  ["90", "90 Hz"],
  ["120", "120 Hz"],
];

// The audio output's channels offered for every game: [what the wrapper takes, its name here].
const AUDIO_MODES: [string, string][] = [
  ["auto", "Auto (the output device)"],
  ["2", "Stereo"],
  ["6", "5.1"],
  ["8", "7.1"],
];

// The settings for every game; a game's own page can set some of them for that game.
function SettingsTab({ view, state }: { view: PluginView; state: State }) {
  // The PS5 user name row: Custom picked with no name saved yet, and the text being typed (null: the saved one).
  const [nameEntry, setNameEntry] = useState(false);
  const [nameText, setNameText] = useState<string | null>(null);
  const { busy, run } = view;
  return (
    <Scroll>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Display</DialogControlsSectionHeader>
        <ToggleField
          label="HDR"
          description="HDR10 when Steam's display outputs HDR (on by default). Applies from the next game start"
          checked={state.hdr}
          disabled={!!busy}
          onChange={(on) =>
            run("HDR", async () => {
              const r = await setHdr(on);
              if (!r.ok) toast(r.log || "failed");
            })
          }
        />
        <DropdownItem
          label="Screen refresh rate for games"
          description={
            "What games believe your screen can do. At 120 Hz some games offer 40 or 120 fps modes; the others stay at 60. " +
            "90 Hz is not a PS5 rate: every game gets it, and some may run too fast. " +
            "Leave it on Screen unless a game misbehaves. Applies from the next game start."
          }
          rgOptions={VBLANK_RATES.map(([data, label]) => ({ data, label }))}
          selectedOption={state.vblank}
          disabled={!!busy}
          onChange={(option) =>
            run("Screen refresh rate for games", async () => {
              const r = await setVblankDefault(option.data);
              if (!r.ok) toast(r.log || "failed");
            })
          }
        />
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Audio</DialogControlsSectionHeader>
        <DropdownItem
          label="Output channels"
          description={
            "How many speakers games are told the output has, for every game (a game's page can set its own). " +
            "Auto follows the output device, so Steam's 5.1 or 7.1 setting. Applies from the next game start"
          }
          rgOptions={AUDIO_MODES.map(([data, label]) => ({ data, label }))}
          selectedOption={state.audio}
          disabled={!!busy}
          onChange={(option) =>
            run("Audio", async () => {
              const r = await setAudioDefault(option.data);
              if (!r.ok) toast(r.log || "failed");
            })
          }
        />
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Console</DialogControlsSectionHeader>
        <DropdownItem
          label="PS5 user name"
          description={
            "The player name games see: some show it or write it into their saves' descriptions. At most 16 bytes; a " +
            "longer name is cut. Applies from the next game start"
          }
          rgOptions={[
            { data: "kyty", label: "Kyty" },
            { data: "steam", label: state.user_name.steam ? `Steam name (${state.user_name.steam})` : "Steam name (none found)" },
            { data: "custom", label: state.user_name.custom ? `Custom (${state.user_name.custom})` : "Custom" },
          ]}
          selectedOption={nameEntry ? "custom" : state.user_name.mode}
          disabled={!!busy}
          onChange={(option) => {
            // Custom with no name entered yet: nothing to switch to until one is saved in the field below.
            setNameEntry(option.data === "custom" && !state.user_name.custom);
            if (option.data === "custom" && !state.user_name.custom) return;
            run("PS5 user name", async () => {
              const r = await setUserName(option.data);
              if (!r.ok) toast(r.log || "failed");
            });
          }}
        />
        {(nameEntry || state.user_name.mode === "custom") && (
          <Field
            label="Custom name"
            description={
              nameEntry
                ? "Not in use yet: enter a name and save it. Until then games see " +
                  (state.user_name.mode === "steam" ? "the Steam name" : "Kyty")
                : undefined
            }
            childrenContainerWidth="max"
          >
            <Focusable style={{ display: "flex", gap: "8px", alignItems: "center" }}>
              <TextField
                value={nameText ?? state.user_name.custom}
                disabled={!!busy}
                onChange={(e) => setNameText(e.currentTarget.value)}
              />
              <DialogButton
                style={{ minWidth: "90px", width: "auto" }}
                disabled={!!busy || !(nameText ?? "").trim() || (nameText ?? "").trim() === state.user_name.custom}
                onClick={() =>
                  run("PS5 user name", async () => {
                    const typed = (nameText ?? "").trim();
                    const r = await setUserName("custom", typed);
                    if (!r.ok) {
                      toast(r.log || "failed");
                      return;
                    }
                    setNameEntry(false);
                    setNameText(null);
                    if (r.name !== typed) toast(`Name cut to 16 bytes: ${r.name}`);
                  })
                }
              >
                Save
              </DialogButton>
            </Focusable>
          </Field>
        )}
        <DropdownItem
          label="Console language"
          description={
            "The language games are told the console is set to, for every game (a game's page can set its own). " +
            "Steam's language is the default. A game uses it only if it has that language. " +
            "Applies from the next game start"
          }
          rgOptions={[{ data: "steam", label: "Steam's language" }, ...CONSOLE_LANGUAGES.map(([data, label]) => ({ data, label }))]}
          selectedOption={state.language}
          disabled={!!busy}
          onChange={(option) =>
            run("Console language", async () => {
              const r = await setLanguageDefault(option.data);
              if (!r.ok) toast(r.log || "failed");
            })
          }
        />
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Kyty</DialogControlsSectionHeader>
        <Action
          label="Flags"
          description="Kyty's switches for every game, by area, each with what it does. A game's page sets its own"
          button="Open"
          onClick={() => openFlags()}
        />
        <Action
          label="Controllers"
          description="Vibration, trigger effects, speaker and grips for every game, by kind of controller"
          button="Open"
          onClick={() => openControllers()}
        />
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Steam</DialogControlsSectionHeader>
        <ToggleField
          label="Trophies in Steam"
          description={
            "A game's PS5 trophies on its shortcut's achievement pages, from the game's trophy list and what Kyty " +
            "has unlocked. On by default"
          }
          checked={state.trophies_in_steam}
          disabled={!!busy}
          onChange={(on) =>
            run("Trophies", async () => {
              const r = await setTrophiesInSteam(on);
              if (!r.ok) toast("failed");
              else showTrophies(on);
            })
          }
        />
      </DialogControlsSection>
    </Scroll>
  );
}

function SetupTab({ view, state }: { view: PluginView; state: State }) {
  return (
    <Scroll>
      <DialogControlsSection>
        <DialogControlsSectionHeader>KytyPS5-Native</DialogControlsSectionHeader>
        <SetupRows view={view} state={state} />
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>This PC</DialogControlsSectionHeader>
        <PcRows view={view} state={state} />
      </DialogControlsSection>
    </Scroll>
  );
}

function PluginsTab({ view, state }: { view: PluginView; state: State }) {
  const { busy, run } = view;
  return (
    <Scroll>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Decky plugins during a game</DialogControlsSectionHeader>
        <Field
          label="Turned off while a game runs"
          description={
            "Steam is unloaded while a game runs, but Decky plugins keep running and hold memory the game needs. " +
            "They are turned off at the start (the way Decky's own menu does) and back on when you leave the game. " +
            "Turn one on here to leave it running. This Decky plugin always stays on"
          }
        />
        {state.plugins.length === 0 && <Field label="No other Decky plugin installed" />}
        {state.plugins.map((p) => (
          <ToggleField
            key={p.name}
            label={p.name}
            description={p.keep ? "Stays on during a game" : "Turned off during a game"}
            checked={p.keep}
            disabled={!!busy}
            onChange={(on) =>
              run("Decky plugins", async () => {
                const r = await setPluginKeep(p.name, on);
                if (!r.ok) toast(r.log || "failed");
              })
            }
          />
        ))}
      </DialogControlsSection>
    </Scroll>
  );
}

const TAB_IDS = ["games", "settings", "setup", "plugins"];

export function Page() {
  const view = usePlugin();
  const asked = useParams<{ tab?: string }>().tab;
  const [tab, setTab] = useState(asked && TAB_IDS.includes(asked) ? asked : "games");
  const state = view.state;
  if (!state)
    return (
      <Screen>
        <Scroll>
          <Field label="Loading..." />
        </Scroll>
      </Screen>
    );
  return (
    <Screen tabs>
      <Tabs
        activeTab={tab}
        onShowTab={setTab}
        tabs={[
          { id: "games", title: "Games", content: <GamesTab view={view} state={state} /> },
          { id: "settings", title: "Settings", content: <SettingsTab view={view} state={state} /> },
          { id: "setup", title: "Setup", content: <SetupTab view={view} state={state} /> },
          { id: "plugins", title: "Decky plugins", content: <PluginsTab view={view} state={state} /> },
        ]}
      />
    </Screen>
  );
}
