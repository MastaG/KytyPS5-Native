// A game's Controllers tab: its button mappings by kind of controller (Kyty's controller profiles,
// ~/.config/KytyPS5-Native/controllers/<kind>, "<title id>.map.<source>=<target>"). A line here wins over the
// game's shipped mapping (title-defaults) and over the line for every game; removing it brings those back.
// Strengths are per kind for every game (no per-game form in the format): shown, changed on the Controllers page.
import { DialogButton, DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field } from "@decky/ui";
import { useEffect, useState } from "react";
import { GameInfo, GamePad, getGameControllers, setGameMapping, toast } from "./api";
import { openControllers } from "./routes";
import { kindName } from "./controllers";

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
];
const targetName = (t: string) => TARGETS.find(([v]) => v === t)?.[1] ?? t;

// What the source gives without this game's line: the shipped mapping, else the every-game line, else the keymap.
function under(p: GamePad, source: string): string {
  if (p.shipped[source]) return `Default: ${targetName(p.shipped[source])} (this game's shipped setting)`;
  if (p.every[source]) return `Default: ${targetName(p.every[source])} (every game)`;
  return "Default (the keymap)";
}

function strengths(p: GamePad): string {
  const v = p.values;
  const pc = (k: string, unset: string) => (v[k] !== undefined ? (v[k] === "0" ? "off" : `${v[k]}%`) : unset);
  const parts = [`vibration ${pc("vibration", "global")}`];
  if (p.kind === "dualsense") parts.push(`triggers ${pc("trigger_effects", "global")}`, `speaker ${pc("speaker_volume", "global")}`);
  if (p.kind === "steam") parts.push(`trackpad click ${pc("trackpad_click", "100%")}`);
  return parts.join(", ");
}

export function ControllersTab({ game }: { game: GameInfo }) {
  const [data, setData] = useState<{ profiles: GamePad[]; game_running: boolean } | null | undefined>(undefined);
  const [kind, setKind] = useState("");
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

  const change = async (source: string | null, target: string | null) => {
    if (source)
      setData((d) =>
        d && {
          ...d,
          profiles: d.profiles.map((x) => {
            if (x.kind !== p.kind) return x;
            const g = { ...x.game };
            if (target === null) delete g[source];
            else g[source] = target;
            return { ...x, game: g };
          }),
        },
      );
    const r = await setGameMapping(game.title_id, p.kind, source, target);
    if (!r.ok) toast(r.log || "failed", game.name);
    load();
  };
  const own = Object.keys(p.game).length;

  return (
    <>
      <DialogControlsSection>
        <DropdownItem
          label="Controller"
          description="Mappings are kept per kind of controller. Only the controls a controller has apply"
          rgOptions={data.profiles.map((x) => ({
            data: x.kind,
            label: kindName(x.kind) + (Object.keys(x.game).length ? ` (${Object.keys(x.game).length} for this game)` : ""),
          }))}
          selectedOption={p.kind}
          onChange={(o) => setKind(o.data)}
        />
        <Field label="Strength for every game" description={`${strengths(p)}. Set per kind of controller, not per game`} childrenContainerWidth="fixed">
          <DialogButton onClick={() => openControllers()} style={{ minWidth: "11em" }}>
            Change
          </DialogButton>
        </Field>
        {off && <Field label="A game is running" description="Change mappings in its Home menu, or here after the game" />}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Buttons for this game</DialogControlsSectionHeader>
        {SOURCES.map(([source, label]) => {
          const value = p.game[source] ?? "";
          const opts = value && !TARGETS.some(([v]) => v === value) ? [...TARGETS, [value, `${value} (set by hand)`] as [string, string]] : TARGETS;
          return (
            <DropdownItem
              key={source}
              label={label}
              rgOptions={[{ data: "", label: under(p, source) }, ...opts.map(([data, l]) => ({ data, label: l }))]}
              selectedOption={value}
              disabled={off}
              onChange={(o) => change(source, o.data || null)}
            />
          );
        })}
        {own > 0 && (
          <Field label="Reset" description={`Remove this game's ${own} mapping${own > 1 ? "s" : ""} for ${kindName(p.kind)}`} childrenContainerWidth="fixed">
            <DialogButton disabled={off} onClick={() => change(null, null)} style={{ minWidth: "11em" }}>
              Reset
            </DialogButton>
          </Field>
        )}
      </DialogControlsSection>
    </>
  );
}
