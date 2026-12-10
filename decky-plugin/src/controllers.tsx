// Controller defaults: the strengths and switches of Kyty's controller profiles (one file per kind of controller,
// ~/.config/KytyPS5-Native/controllers/<kind>; format in Kyty's src/libs/padProfiles.h), for every game. The in-game
// Home menu changes the same file; mappings stay there. Changes only while no game runs.
import { DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field } from "@decky/ui";
import { useEffect, useState } from "react";
import { PadProfile, getControllers, setController, toast } from "./api";
import { Screen, Scroll } from "./page";

type Setting = { key: string; label: string; desc: string; unset: string; opts: [string, string][] };

const pct = (...v: number[]): [string, string][] => v.map((n) => [String(n), n === 0 ? "Off" : `${n}%`]);
const SWITCH: [string, string][] = [
  ["1", "On"],
  ["0", "Off"],
];
const VIBRATION: Setting = {
  key: "vibration",
  label: "Vibration",
  desc: "Rumble and haptics strength for these controllers",
  unset: "Global setting",
  opts: pct(0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100),
};
const SETTINGS: Record<string, Setting[]> = {
  steam: [
    VIBRATION,
    {
      key: "trackpad_click",
      label: "Trackpad click",
      desc: "The click felt on a trackpad press",
      unset: "Default (100%)",
      opts: pct(0, 25, 50, 75, 100, 150, 200),
    },
    {
      key: "grip_speaker",
      label: "Speaker sound on the grips",
      desc: "Steam Controller (2026): the game's controller speaker plays on the grips instead of the main output",
      unset: "Default (the flag KYTY_STEAM_GRIP_SPEAKER, off)",
      opts: SWITCH,
    },
    {
      key: "receiver_mono",
      label: "Mono over the receiver",
      desc: "Steam Controller (2026): over the wireless receiver, 8 kHz mono to both grips instead of 4 kHz stereo; keeps more of a voice",
      unset: "Default (the flag KYTY_STEAM_GRIP_PUCK_MONO, off)",
      opts: SWITCH,
    },
  ],
  dualsense: [
    VIBRATION,
    {
      key: "trigger_effects",
      label: "Trigger effects",
      desc: "Adaptive trigger strength",
      unset: "Global setting",
      opts: pct(0, 25, 33, 50, 66, 75, 100),
    },
    {
      key: "speaker_volume",
      label: "Speaker volume",
      desc: "The controller's speaker; 100% is the PS5 slider's middle",
      unset: "Global setting",
      opts: pct(0, 25, 50, 75, 100, 125, 150, 200),
    },
  ],
};

export const kindName = (kind: string) =>
  ({ steam: "Steam Controllers", dualsense: "DualSense controllers", xbox: "Xbox controllers" })[kind] ??
  `USB controller ${kind.slice(4).replace("-", ":")}`;

export function ControllersPage() {
  const [data, setData] = useState<{ profiles: PadProfile[]; game_running: boolean } | null>(null);
  const load = () => getControllers().then(setData);
  useEffect(() => {
    load();
  }, []);
  if (!data)
    return (
      <Screen>
        <Scroll>
          <Field label="Loading..." />
        </Scroll>
      </Screen>
    );

  const change = async (kind: string, key: string, value: string | null) => {
    setData((d) =>
      d && {
        ...d,
        profiles: d.profiles.map((p) => {
          if (p.kind !== kind) return p;
          const values = { ...p.values };
          if (value === null) delete values[key];
          else values[key] = value;
          return { ...p, values };
        }),
      },
    );
    const r = await setController(kind, key, value);
    if (!r.ok) toast(r.log || "failed");
    load();
  };

  return (
    <Screen>
      <Scroll>
        <DialogControlsSection>
          <Field
            label="Controller defaults"
            description={
              "For every game, by kind of controller. The in-game Home menu (Controllers) changes the same settings; " +
              "button mappings are set there and kept here as they are. Applies from the next game start"
            }
          />
          {data.game_running && (
            <Field label="A game is running" description="Change these in its Home menu, or here after the game" />
          )}
        </DialogControlsSection>
        {data.profiles.map((p) => (
          <DialogControlsSection key={p.kind}>
            <DialogControlsSectionHeader>{kindName(p.kind)}</DialogControlsSectionHeader>
            {(SETTINGS[p.kind] ?? [VIBRATION]).map((s) => {
              const value = p.values[s.key] ?? "";
              const opts =
                value && !s.opts.some(([v]) => v === value) ? [...s.opts, [value, `${value} (set by hand)`] as [string, string]] : s.opts;
              return (
                <DropdownItem
                  key={s.key}
                  label={s.label}
                  description={s.desc}
                  rgOptions={[{ data: "", label: s.unset }, ...opts.map(([data, label]) => ({ data, label }))]}
                  selectedOption={value}
                  disabled={data.game_running}
                  onChange={(o) => change(p.kind, s.key, o.data || null)}
                />
              );
            })}
            {p.mappings > 0 && (
              <Field label="Button mappings" description={`${p.mappings} in the file, set in the Home menu; kept as they are`} focusable />
            )}
          </DialogControlsSection>
        ))}
      </Scroll>
    </Screen>
  );
}
