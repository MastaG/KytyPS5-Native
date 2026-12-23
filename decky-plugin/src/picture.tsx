// Post-processing on a game's Graphics tab: Kyty's post-processing for that game (the in-game Home menu's Picture tab),
// kept as KYTY_POSTFX_* lines in the game's menu file. The wrapper passes them at the start; a value the game's env file
// pins (KYTYPS5_PIN) wins, an unpinned one is what the game starts with until there is a line. A neutral value is the
// stage off and leaves no line, except over such an env file value (main.py set_postfx). From here at the next start.
import { DialogButton, DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field } from "@decky/ui";
import { Dispatch, SetStateAction } from "react";
import { GameInfo, getGame, setPostfx, toast } from "./api";

type Row = { key: string; label: string; desc: string; lo: number; hi: number; step: number; neutral: number; name: (v: number) => string };

const pct = (v: number) => `${v}%`;
const ROWS: Row[] = [
  { key: "KYTY_POSTFX_DEBAND", label: "Debanding", desc: "Smooths colour bands in gradients", lo: 0, hi: 3, step: 1, neutral: 0, name: (v) => ["Off", "Low", "Medium", "High"][v] ?? String(v) },
  { key: "KYTY_POSTFX_SATURATION", label: "Saturation", desc: "100% leaves colours as they are", lo: 0, hi: 200, step: 10, neutral: 100, name: pct },
  { key: "KYTY_POSTFX_VIBRANCE", label: "Vibrance", desc: "Saturates the dull colours more than the strong ones; 0 leaves them", lo: -100, hi: 100, step: 10, neutral: 0, name: (v) => (v > 0 ? `+${v}` : String(v)) },
  { key: "KYTY_POSTFX_CONTRAST", label: "Contrast", desc: "100% leaves the picture as it is", lo: 50, hi: 150, step: 5, neutral: 100, name: pct },
  { key: "KYTY_POSTFX_GAMMA", label: "Gamma", desc: "1.00 leaves the picture as it is", lo: 50, hi: 200, step: 5, neutral: 100, name: (v) => (v / 100).toFixed(2) },
  { key: "KYTY_POSTFX_BRIGHTNESS", label: "Brightness", desc: "100% leaves the picture as it is", lo: 50, hi: 200, step: 5, neutral: 100, name: pct },
];
const LUT: Row = { key: "KYTY_POSTFX_LUT_MIX", label: "Colour LUT", desc: "", lo: 0, hi: 100, step: 25, neutral: 100, name: (v) => (v === 0 ? "Off" : pct(v)) };

function options(r: Row, value: number) {
  const out: { data: number; label: string }[] = [];
  for (let v = r.lo; v <= r.hi; v += r.step) out.push({ data: v, label: r.name(v) + (v === r.neutral && r.key !== LUT.key && r.name(v) !== "Off" ? " (unchanged)" : "") });
  if (!out.some((o) => o.data === value)) out.push({ data: value, label: `${r.name(value)} (set by hand)` });
  return out;
}

export function PictureTab(props: { game: GameInfo; setGame: Dispatch<SetStateAction<GameInfo | null | undefined>> }) {
  const { game, setGame } = props;
  // The value the next start uses: the env file's pinned one, the menu file's, the env file's unpinned one, else neutral.
  const valueOf = (r: Row) => {
    const n = parseInt(game.postfx_env[r.key] ?? game.postfx[r.key] ?? game.postfx_starts[r.key] ?? "", 10);
    return Number.isFinite(n) ? n : r.neutral;
  };
  const change = async (key: string | null, value: number | null) => {
    const r = await setPostfx(game.title_id, key, value);
    if (!r.ok) {
      toast(r.log || "failed", game.name);
      return;
    }
    const g = await getGame(game.title_id); // (without a line the env file's value can apply again)
    if (g) setGame(g);
  };
  const row = (r: Row) => {
    const pinned = game.postfx_env[r.key] !== undefined;
    const v = valueOf(r);
    return (
      <DropdownItem
        key={r.key}
        label={r.label}
        description={
          pinned
            ? `Fixed for this game in its settings file: ${r.name(v)}`
            : game.postfx_starts[r.key] !== undefined
              ? `${r.desc}. Until you choose here, the game starts with ${r.name(v)}`
              : r.desc
        }
        rgOptions={options(r, v)}
        selectedOption={v}
        disabled={pinned}
        onChange={(o) => change(r.key, o.data)}
      />
    );
  };
  const set = Object.keys(game.postfx).length;

  return (
    <>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Post-processing</DialogControlsSectionHeader>
        <Field label="For this game" description="Changes the game's picture on its way to the screen, from the next start" />
        {ROWS.map(row)}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Colour LUT</DialogControlsSectionHeader>
        {game.postfx_lut ? (
          row({ ...LUT, desc: "How strongly this game's colour file is applied" })
        ) : (
          <Field label="Colour LUT" description={`A .cube file at ~/.config/KytyPS5-Native/lut/${game.title_id}.cube is read at the game's start`}>
            no LUT file
          </Field>
        )}
      </DialogControlsSection>
      {set > 0 && (
        <DialogControlsSection>
          <Field label="Reset" description="Back to what the game starts with by itself" childrenContainerWidth="fixed">
            <DialogButton onClick={() => change(null, null)} style={{ minWidth: "11em" }}>
              Reset
            </DialogButton>
          </Field>
        </DialogControlsSection>
      )}
    </>
  );
}
