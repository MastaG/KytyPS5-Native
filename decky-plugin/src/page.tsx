// The plugin's own page, in four tabs: the games, the settings for every game, Kyty itself (Setup) and
// the other Decky plugins. Each game has a page of its own (game.tsx), also reached from the game's
// page in Steam.
import {
  DialogBody,
  DialogControlsSection,
  DialogControlsSectionHeader,
  DropdownItem,
  Field,
  Tabs,
  ToggleField,
  useParams,
} from "@decky/ui";
import { openFilePicker } from "@decky/api";
import { ReactNode, useState } from "react";
import { FaChevronRight } from "react-icons/fa";
import {
  PluginView,
  State,
  gigabytes,
  setAudioDefault,
  setGamesDir,
  setHdr,
  setPluginKeep,
  setVblankDefault,
  toast,
  usePlugin,
} from "./api";
import { openControllers, openFlags, openGame } from "./routes";
import { PcRows } from "./pc";
import { Action, SetupRows } from "./setup";
import { setTrophiesInSteam, showTrophies } from "./trophies";

// Under Steam's header, by the size Steam sets for it. A page that scrolls by itself also ends above
// Steam's footer (the button hints): a row under it could not be scrolled into view. Tabs leave that
// room on their own.
export const Screen = ({ children, tabs }: { children: ReactNode; tabs?: boolean }) => (
  <div
    style={{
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

function GamesTab({ view, state }: { view: PluginView; state: State }) {
  const total = state.games.reduce((sum, g) => sum + g.size, 0);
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
        {state.games.map((g) => (
          <Field
            key={g.title_id}
            label={g.name}
            description={
              `${g.title_id} · ${gigabytes(g.size)}` +
              (g.addons ? ` · ${g.addons_on === g.addons ? g.addons : `${g.addons_on} of ${g.addons}`} ${g.addons === 1 ? "add-on" : "add-ons"} on` : "") +
              (g.patches_on ? ` · ${g.patches_on} ${g.patches_on === 1 ? "patch" : "patches"} on` : "")
            }
            focusable
            highlightOnFocus
            onActivate={() => openGame(g.title_id)}
            onClick={() => openGame(g.title_id)}
          >
            <FaChevronRight style={{ opacity: 0.5 }} />
          </Field>
        ))}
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
          label="Refresh rate"
          description={
            "The rate Kyty gives games, for every game (a game's page can set its own). Kyty paces the frames on it. " +
            "Screen: 120 Hz on a screen running at 120 Hz, else 60. 120 Hz reaches a game only if the game supports " +
            "the PS5's 120 Hz mode; otherwise it runs at 60. Applies from the next game start"
          }
          rgOptions={VBLANK_RATES.map(([data, label]) => ({ data, label }))}
          selectedOption={state.vblank}
          disabled={!!busy}
          onChange={(option) =>
            run("Refresh rate", async () => {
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
