// Controller defaults: the strengths and switches of Kyty's controller profiles (one file per kind of controller,
// ~/.config/KytyPS5-Native/controllers/<kind>; format in Kyty's src/libs/padProfiles.h), for every game. The in-game
// Home menu changes the same file; mappings stay there. Changes only while no game runs.
import { DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field } from "@decky/ui";
import { useEffect, useState } from "react";
import { PadProfiles, getControllers, setController, toast } from "./api";
import { Screen, Scroll } from "./page";

// shown: an option's label is its value times this (Steam Controller haptics: 2); the file keeps the value.
export type Setting = {
  key: string;
  label: string;
  desc: string;
  unset: string;
  opts: [string, string][];
  shown?: number;
};

const pct = (...v: number[]): [string, string][] => v.map((n) => [String(n), n === 0 ? "Off" : `${n}%`]);
const VIBRATION = (label: string): Setting => ({
  key: "vibration",
  label,
  desc: "Rumble and haptics strength for these controllers",
  unset: "Default (global setting)",
  opts: pct(0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100),
});
// Steam Controllers: the haptics line is shown doubled, as in Kyty's Home menu (padProfiles.h kSteamVibrationShown).
// The line keeps its meaning, percent of full strength: 50 shows as 100%, as strong as no line (half the global
// setting, which is 100% unless changed); 100 shows as 200%.
const STEAM_HAPTICS: Setting = {
  key: "vibration",
  label: "Haptics strength",
  desc: "Haptics and rumble strength for these controllers; 200% is full strength",
  unset: "Default (100%)",
  opts: [0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100].map((n): [string, string] => [String(n), n === 0 ? "Off" : `${n * 2}%`]),
  shown: 2,
};
const SPEAKER: Setting = {
  key: "speaker_volume",
  label: "Speaker volume",
  desc: "The controller's speaker (on a Steam Controller, the sound on the grips); 100% is the PS5 slider's middle",
  unset: "Default (global setting)",
  opts: pct(0, 25, 50, 75, 100, 125, 150, 200),
};
// padShaping.h kLightBright, kLightMedium, kLightDim.
const LIGHT: Setting = {
  key: "light_brightness",
  label: "Light brightness",
  desc: "Light bar and player lights",
  unset: "Default (Bright)",
  opts: [
    ["100", "Bright"],
    ["50", "Medium"],
    ["20", "Dim"],
  ],
};
const STICK_ZONE: Setting = {
  key: "stick_dead_zone",
  label: "Stick dead zone",
  desc: "Ignored up to here",
  unset: "Default (Off)",
  opts: pct(0, 5, 10, 15, 20, 25, 30),
};
const TRIGGER_WAY: Setting[] = [
  {
    key: "trigger_start",
    label: "Trigger start",
    desc: "Ignored up to here",
    unset: "Default (Off)",
    opts: pct(0, 5, 10, 15, 20, 30, 40, 50),
  },
  {
    key: "trigger_end",
    label: "Trigger end",
    desc: "Fully pulled from here",
    unset: "Default (100%)",
    opts: pct(100, 95, 90, 85, 80, 70, 60, 50),
  },
];
// A headset's controllers (Kyty's headsetPad.h GripUse).
const GRIP: Setting = {
  key: "grip",
  label: "Grip",
  desc: "L1 and R1 in VR games. Light: pulled. Firm: pressed on. Off: only the bumpers. Where the controllers cannot do it, Light",
  unset: "Default (Light)",
  opts: [
    ["0", "Light"],
    ["1", "Firm"],
    ["2", "Off"],
  ],
};
const degrees = (...v: number[]): [string, string][] => v.map((x) => [`${x}`, `${x > 0 ? "+" : ""}${x} degrees`]);
const ANGLE: Setting = {
  key: "hand_angle",
  label: "Angle",
  desc: "Where the hands point in VR games: more is higher",
  unset: "Default (0)",
  opts: degrees(-30, -25, -20, -15, -10, -5, 0, 5, 10, 15, 20, 25, 30),
};
const isHeadset = (kind: string) => kind === "headset" || kind.startsWith("headset-");
// The rows of the Home menu's controller page, by kind, with its names.
export const SETTINGS: Record<string, Setting[]> = {
  steam: [
    STEAM_HAPTICS,
    {
      key: "grip_speaker",
      label: "Speaker on grips",
      desc: "Steam Controller (2026): the game's controller speaker plays on the grips instead of the main output",
      unset: "Default (the flag KYTY_STEAM_GRIP_SPEAKER, off)",
      opts: [
        ["1", "On"],
        ["0", "Off"],
      ],
    },
    SPEAKER,
    {
      key: "receiver_mono",
      label: "Receiver audio",
      desc: "Steam Controller (2026) over the wireless receiver: 8 kHz mono to both grips keeps more of a voice than 4 kHz stereo",
      unset: "Default (the flag KYTY_STEAM_GRIP_PUCK_MONO, 4 kHz stereo)",
      opts: [
        ["1", "8 kHz mono"],
        ["0", "4 kHz stereo"],
      ],
    },
    {
      key: "trackpad_click",
      label: "Trackpad click feedback",
      desc: "The click felt on a trackpad press",
      unset: "Default (100%)",
      opts: pct(0, 25, 50, 75, 100, 150, 200),
    },
  ],
  dualsense: [
    VIBRATION("Vibration strength"),
    {
      key: "trigger_effects",
      label: "Adaptive trigger strength",
      desc: "Adaptive trigger strength",
      unset: "Default (global setting)",
      opts: pct(0, 25, 33, 50, 66, 75, 100),
    },
    SPEAKER,
  ],
};
// What any kind has that has the part. The menu asks the pad; here the kind says it: Sony's pads have a light bar (others
// show the row once the file has a line), and the triggers of Nintendo's (USB vendor 057e) are buttons.
const partsOf = (kind: string, values: Record<string, string>): Setting[] => [
  ...(kind === "dualsense" || kind.startsWith("usb-054c-") || LIGHT.key in values ? [LIGHT] : []),
  STICK_ZONE,
  ...(kind.startsWith("usb-057e-") ? [] : TRIGGER_WAY),
];
// shaping: the Kyty in use has the settings of partsOf; hands: those of a headset's controllers. values: every line of the kind that is shown.
export const settingsOf = (kind: string, shaping: boolean, hands: boolean, values: Record<string, string>) => [
  ...(SETTINGS[kind] ?? [VIBRATION("Vibration strength")]),
  ...(hands && isHeadset(kind) ? [GRIP, ANGLE] : []),
  ...(shaping ? partsOf(kind, values) : []),
];
// A value that is not an option (set by hand): as the file has it, or for a shown scale the percent shown.
const handName = (s: Setting, value: string) =>
  s.shown && /^\d+$/.test(value) ? `${Number(value) * s.shown}%` : value;
export const optionsWith = (s: Setting, value: string): [string, string][] =>
  value && !s.opts.some(([v]) => v === value) ? [...s.opts, [value, `${handName(s, value)} (set by hand)`]] : s.opts;
export const valueName = (s: Setting, value: string) => s.opts.find(([v]) => v === value)?.[1] ?? handName(s, value);

// The names are Kyty's (padProfiles.cpp KindLabel).
export const kindName = (kind: string) =>
  ({
    steam: "Steam Controllers",
    dualsense: "DualSense controllers",
    xbox: "Xbox controllers",
    headset: "VR controllers",
    "headset-frame_controller_valve": "Steam Frame controllers",
    "headset-touch_controller": "Touch controllers",
    "headset-touch_controller_plus": "Touch Plus controllers",
    "headset-vive_controller": "Vive wands",
    "headset-index_controller": "Index controllers",
    "headset-motion_controller": "Windows Mixed Reality controllers",
    "headset-mixed_reality_controller": "HP Reverb G2 controllers",
    "headset-pico_neo3_controller": "Pico Neo 3 controllers",
    "headset-pico4_controller": "Pico 4 controllers",
    "headset-pico_ultra_controller_bd": "Pico 4 Ultra controllers",
  })[kind] ??
  (isHeadset(kind) ? `VR controllers (${kind.slice(8).replace(/_/g, " ")})` : undefined) ??
  `USB controller ${kind.slice(4).replace("-", ":")}`;

// Under "VR controllers", which are all kinds without a file of their own: those that have one, "" when none has.
export const withTheirOwn = (kind: string, kinds: string[]) =>
  kind === "headset"
    ? kinds
        .filter((k) => k !== kind && isHeadset(k))
        .map(kindName)
        .join(", ")
    : "";

export function ControllersPage() {
  const [data, setData] = useState<PadProfiles | null>(null);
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

  const kinds = data.profiles.map((p) => p.kind);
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
            {withTheirOwn(p.kind, kinds) && (
              <Field label="These have their own settings" description={withTheirOwn(p.kind, kinds)} focusable />
            )}
            {settingsOf(p.kind, data.shaping, data.hands, p.values).map((s) => {
              const value = p.values[s.key] ?? "";
              const opts = optionsWith(s, value);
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
