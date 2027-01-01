// A game's Controllers tab: its button mappings by kind of controller (Kyty's controller profiles,
// ~/.config/KytyPS5-Native/controllers/<kind>, "<title id>.map.<source>=<target>"). A line here wins over the
// game's shipped mapping (title-defaults) and over the line for every game; removing it brings those back.
// Laid out as the Home menu's controller pages: a kind of controller, "Applies to" this game or all games, its
// strengths, its button mapping; each value says which layer it comes from. Strengths per game only with a Kyty that
// reads them (game_strengths); before that they show the value for all games.
import { DialogButton, DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field } from "@decky/ui";
import { useEffect, useState } from "react";
import { GameInfo, GamePad, GamePads, getGameControllers, setController, setGameMapping, setGameStrength, toast } from "./api";
import { kindName, optionsWith, settingsOf, valueName, withTheirOwn } from "./controllers";

// padProfiles.cpp kSources, kTargets.
const SOURCES: [string, string][] = [
  ["South", "Bottom face button (Cross / A)"],
  ["East", "Right face button (Circle / B)"],
  ["West", "Left face button (Square / X)"],
  ["North", "Top face button (Triangle / Y)"],
  ["LeftShoulder", "Left bumper (L1)"],
  ["RightShoulder", "Right bumper (R1)"],
  ["LeftTrigger", "Left trigger (L2)"],
  ["RightTrigger", "Right trigger (R2)"],
  ["LeftStick", "Left stick click (L3)"],
  ["RightStick", "Right stick click (R3)"],
  ["LeftPaddle1", "Back button, left upper (L4)"],
  ["RightPaddle1", "Back button, right upper (R4)"],
  ["LeftPaddle2", "Back button, left lower (L5)"],
  ["RightPaddle2", "Back button, right lower (R5)"],
  ["DpadUp", "D-pad up"],
  ["DpadDown", "D-pad down"],
  ["DpadLeft", "D-pad left"],
  ["DpadRight", "D-pad right"],
  ["Back", "Share / View"],
  ["Start", "Options / Menu"],
  ["Touchpad", "Touchpad click"],
  ["Misc1", "Extra button (mute, capture, QAM)"],
];
const TARGETS: [string, string][] = [
  ["Disabled", "Nothing"],
  ["Cross", "Cross"],
  ["Circle", "Circle"],
  ["Square", "Square"],
  ["Triangle", "Triangle"],
  ["L1", "L1"],
  ["R1", "R1"],
  ["L2", "L2"],
  ["L2@191", "L2 at 75%"],
  ["L2@128", "L2 at 50%"],
  ["L2@64", "L2 at 25%"],
  ["R2", "R2"],
  ["R2@191", "R2 at 75%"],
  ["R2@128", "R2 at 50%"],
  ["R2@64", "R2 at 25%"],
  ["L3", "L3"],
  ["R3", "R3"],
  ["Options", "Options"],
  ["TouchPad", "Touchpad click"],
  ["Up", "D-pad up"],
  ["Down", "D-pad down"],
  ["Left", "D-pad left"],
  ["Right", "D-pad right"],
  ["GyroToggle", "Tilt with right stick"],
];
const targetName = (t: string) => TARGETS.find(([v]) => v === t)?.[1] ?? t;

// What a control gives without a line in the layer shown, worded as in the Home menu. Default stays unnamed here: this
// page edits a kind of controller, and what the default does depends on the one connected.
function under(p: GamePad, source: string, title: boolean): string {
  if (title && p.shipped[source]) return `Game default: ${targetName(p.shipped[source])}`;
  if (title && p.every[source]) return `All games: ${targetName(p.every[source])}`;
  return "Default";
}

export function ControllersTab({ game }: { game: GameInfo }) {
  const [data, setData] = useState<GamePads | null | undefined>(undefined);
  const [kind, setKind] = useState("");
  // As the Home menu's "Applies to": this game's lines, or the lines for all games.
  const [title, setTitle] = useState(true);
  const load = () =>
    getGameControllers(game.title_id).then((d) => {
      setData(d);
      // Opens on the first kind this game has mappings for, its own or shipped.
      if (d) setKind((k) => k || (d.profiles.find((p) => Object.keys(p.game).length || Object.keys(p.shipped).length) ?? d.profiles[0]).kind);
    });
  useEffect(() => {
    load();
  }, [game.title_id]);
  if (!data) return <Field label={data === null ? "Not a game" : "Loading..."} />;
  const p = data.profiles.find((x) => x.kind === kind) ?? data.profiles[0];
  const off = data.game_running;
  const layer = title ? p.game : p.every;
  const own = Object.keys(layer).length;
  const others = withTheirOwn(p.kind, data.profiles.map((x) => x.kind));

  const mapping = async (source: string | null, target: string | null) => {
    const r = await setGameMapping(title ? game.title_id : "", p.kind, source, target);
    if (!r.ok) toast(r.log || "failed", game.name);
    load();
  };
  const strength = async (key: string, value: string | null) => {
    const r = title ? await setGameStrength(game.title_id, p.kind, key, value) : await setController(p.kind, key, value);
    if (!r.ok) toast(r.log || "failed", game.name);
    load();
  };

  return (
    <>
      <DialogControlsSection>
        <DropdownItem
          label="Controller"
          description="Settings are kept per kind of controller. Only the controls a controller has apply"
          rgOptions={data.profiles.map((x) => ({
            data: x.kind,
            label: kindName(x.kind) + (Object.keys(x.game).length ? ` (${Object.keys(x.game).length} for this game)` : ""),
          }))}
          selectedOption={p.kind}
          onChange={(o) => setKind(o.data)}
        />
        <DropdownItem
          label="Applies to"
          description={
            title
              ? "What is set for this game is used instead of the setting for all games. Default goes back to that"
              : "Every game without a setting of its own"
          }
          rgOptions={[
            { data: "game", label: `This game (${game.title_id})` },
            { data: "all", label: "All games" },
          ]}
          selectedOption={title ? "game" : "all"}
          onChange={(o) => setTitle(o.data === "game")}
        />
        {off && <Field label="A game is running" description="Change these in its Home menu, or here after the game" />}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>{kindName(p.kind)}</DialogControlsSectionHeader>
        {others && <Field label="These have their own settings" description={others} focusable />}
        {settingsOf(p.kind, data.shaping, data.hands, { ...p.values, ...p.game_values }).map((s) => {
          const every = p.values[s.key] ?? "";
          const mine = p.game_values[s.key] ?? "";
          // This game, with a Kyty that reads strengths per game: its own line over the one for all games.
          if (title && data.game_strengths)
            return (
              <DropdownItem
                key={s.key}
                label={s.label}
                description={s.desc}
                rgOptions={[
                  { data: "", label: every ? `All games: ${valueName(s, every)}` : s.unset },
                  ...optionsWith(s, mine).map(([data, l]) => ({ data, label: l })),
                ]}
                selectedOption={mine}
                disabled={off}
                onChange={(o) => strength(s.key, o.data || null)}
              />
            );
          // This game with an older Kyty: the value for all games, read-only; no per-game line is written.
          if (title)
            return (
              <DropdownItem
                key={s.key}
                label={s.label}
                description={`${s.desc}. The Kyty installed keeps this for all games only: change it under All games`}
                rgOptions={[{ data: "", label: every ? `All games: ${valueName(s, every)}` : s.unset }]}
                selectedOption=""
                disabled
              />
            );
          return (
            <DropdownItem
              key={s.key}
              label={s.label}
              description={s.desc}
              rgOptions={[{ data: "", label: s.unset }, ...optionsWith(s, every).map(([data, l]) => ({ data, label: l }))]}
              selectedOption={every}
              disabled={off}
              onChange={(o) => strength(s.key, o.data || null)}
            />
          );
        })}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>{title ? "Button mapping for this game" : "Button mapping for all games"}</DialogControlsSectionHeader>
        {SOURCES.map(([source, label]) => {
          const value = layer[source] ?? "";
          const opts = value && !TARGETS.some(([v]) => v === value) ? [...TARGETS, [value, `${value} (set by hand)`] as [string, string]] : TARGETS;
          return (
            <DropdownItem
              key={source}
              label={label}
              rgOptions={[{ data: "", label: under(p, source, title) }, ...opts.map(([data, l]) => ({ data, label: l }))]}
              selectedOption={value}
              disabled={off}
              onChange={(o) => mapping(source, o.data || null)}
            />
          );
        })}
        {own > 0 && (
          <Field
            label={title ? "Reset this game's mapping" : "Reset the mapping for all games"}
            description={`${own} line${own > 1 ? "s" : ""} for ${kindName(p.kind)}`}
            childrenContainerWidth="fixed"
          >
            <DialogButton disabled={off} onClick={() => mapping(null, null)} style={{ minWidth: "11em" }}>
              Reset
            </DialogButton>
          </Field>
        )}
        <Field
          label="L2 / R2 at a percentage"
          description="A button gives that pull, a trigger is scaled to it. Default: the input settings' mapping, where Share / View is the touchpad click on a controller without a touchpad. Tilt with right stick is for a controller without a gyro. Applies from the next game start"
        />
      </DialogControlsSection>
    </>
  );
}
