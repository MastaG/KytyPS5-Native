// GTA VI's Graphics tab: David Mora Sanchez's (dmorazasanchez) graphics-settings engine, ported to Kyty. Off unless
// the game's env file names a settings file (KYTY_GRAPHICS_SETTINGS); then each setting is the game's own value
// unless the file sets one. Kyty reports the last run in <file>.status.json; the in-game Graphics page changes the
// live ones at once and rewrites the file.
import { DialogButton, DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field, ToggleField } from "@decky/ui";
import { useEffect, useState } from "react";
import { GameInfo, GfxDef, Graphics, getGraphics, setGraphicsOn, setGraphicsValue, toast } from "./api";

const decimals = (step: number) => (step >= 1 ? 0 : step >= 0.1 && Number.isInteger(step * 10) ? 1 : 2);

function name(d: GfxDef, v: boolean | number): string {
  if (d.kind === "toggle") return v ? "On" : "Off";
  if (d.kind === "selector") return d.choices[Number(v)] ?? String(v);
  if (d.kind === "int") return `${v}${d.unit}`;
  return `${Number(v).toFixed(Math.max(2, decimals(d.step)))}${d.unit}`;
}

function options(d: GfxDef): (boolean | number)[] {
  if (d.kind === "toggle") return [true, false];
  const out: number[] = [];
  const n = Math.round((d.hi - d.lo) / d.step);
  for (let i = 0; i <= n; i++) out.push(Number((d.lo + i * d.step).toFixed(decimals(d.step) + 1)));
  return out;
}

// Dropdown data are strings: "" is the game's own value.
const key = (v: boolean | number) => String(v);

export function GraphicsTab({ game }: { game: GameInfo }) {
  const [g, setG] = useState<Graphics | null | undefined>(undefined);
  const load = () => getGraphics(game.title_id).then(setG);
  useEffect(() => {
    load();
  }, [game.title_id]);
  if (!g) return <Field label={g === null ? "Not this game" : "Loading..."} />;
  const off = g.game_running;
  const run = async (p: Promise<{ ok: boolean; log?: string }>) => {
    const r = await p;
    if (!r.ok) toast(r.log || "failed", game.name);
    load();
  };
  const groups = [...new Set(g.catalog.map((d) => d.group))];
  const set = Object.keys(g.values).length;

  return (
    <>
      <DialogControlsSection>
        <ToggleField
          label="Kyty graphics settings"
          description={
            g.on
              ? `On: ${g.path}${g.outside ? " (outside ~/.config/KytyPS5-Native: change it there)" : ""}. Restart settings apply at the next start; the in-game Graphics page changes the live ones at once`
              : "Off: the game's own graphics. On: the settings below over the game's values, from the next start (David Mora Sanchez's engine)"
          }
          checked={g.on}
          disabled={off || !g.supported}
          onChange={(on) => run(setGraphicsOn(game.title_id, on))}
        />
        {off && <Field label="A game is running" description="Change these in its Home menu's Graphics page, or here after the game" />}
      </DialogControlsSection>
      {g.on &&
        !g.outside &&
        groups.map((group) => (
          <DialogControlsSection key={group}>
            <DialogControlsSectionHeader>{group}</DialogControlsSectionHeader>
            {g.catalog
              .filter((d) => d.group === group)
              .map((d) => {
                const st = g.status[d.id];
                const value = g.values[d.id];
                const own = st?.original ? `Game's own (${st.original})` : "Game's own";
                const notes = [d.desc];
                if (d.restart) notes.push("applies at the next start");
                if (st?.effective && value !== undefined) notes.push(`last run: ${st.effective}`);
                if (st?.overwritten_by_game) notes.push("the game set its own value again in the last run");
                const opts = options(d);
                const shown = value === undefined ? "" : key(value);
                const rg = [{ data: "", label: own }, ...opts.map((v) => ({ data: key(v), label: name(d, v) }))];
                if (shown && !rg.some((o) => o.data === shown)) rg.push({ data: shown, label: `${name(d, value!)} (set by hand)` });
                return (
                  <DropdownItem
                    key={d.id}
                    label={d.label}
                    description={notes.join(". ")}
                    rgOptions={rg}
                    selectedOption={shown}
                    disabled={off}
                    onChange={(o) => {
                      const v = o.data === "" ? null : d.kind === "toggle" ? o.data === "true" : Number(o.data);
                      run(setGraphicsValue(game.title_id, d.id, v));
                    }}
                  />
                );
              })}
          </DialogControlsSection>
        ))}
      {g.on && set > 0 && (
        <DialogControlsSection>
          <Field label="Reset" description={`Back to the game's own value for all ${set} settings set`} childrenContainerWidth="fixed">
            <DialogButton disabled={off} onClick={() => run(setGraphicsValue(game.title_id, null, null))} style={{ minWidth: "11em" }}>
              Reset
            </DialogButton>
          </Field>
        </DialogControlsSection>
      )}
    </>
  );
}
