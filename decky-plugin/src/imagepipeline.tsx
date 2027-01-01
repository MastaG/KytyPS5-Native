import { DialogButton, DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field, Navigation } from "@decky/ui";
import { ReactNode, useEffect, useState } from "react";
import catalog from "./imageOptions.json"; // (beta/image-options.json, copied by tools/image-options/gen_image_options.py)
import { getImagePlan, ImagePlanInfo, MAKO_LICENSE_URL, PlanFallback, PlanOption, PlanRow, Result, setImageOption, setQssrAgain } from "./api";
import { capLabel, capOffered, capText } from "./framecap";
import { askMakoDownload, MakoWhat, makoStatus } from "./setup";

// The game page's image pipeline rows (image-pipeline-design.md section 7): the same rows, groups, labels and
// descriptions as Kyty's Home menu (Graphics tab), from the one catalog (beta/image-options.json; its copy here is
// bundled). Which rows show and which options are greyed, with the reason naming the row that blocks them, come from the
// plan file Kyty writes for the game (~/.local/state/KytyPS5-Native/plan/<title id>.json); without it every row shows and
// the page asks to start the game once. Changes go to the game's menu file for its next start, never into a running game
// (the Home menu changes the same lines; the last change wins); a value the game's env file pins (KYTYPS5_PIN) wins over
// both, and its row is greyed.

type CatRow = (typeof catalog.rows)[number];
export const reasonText = (code: string): string => {
  const text = (c: string) => catalog.reasons.find((r) => r.code === c)?.text || c;
  const colon = code.indexOf(":");
  const kind = colon < 0 ? code : code.slice(0, colon);
  if (kind === "needs" || kind === "not_with") {
    const [row, value] = code.slice(colon + 1).split("=");
    const r = catalog.rows.find((x) => x.key === row);
    const o = r?.options.find((x) => x.key === value || x.value === value);
    return text(kind).replace("{row}", r?.label || row).replace("{value}", o?.label || value);
  }
  return text(code);
};
// An option greyed only because its MAKO FG files are not on this PC: choosing it offers the download (setup.tsx).
const missingOf = (reason: string): MakoWhat | null =>
  reason === "missing:mako_package" ? "model" : reason === "missing:mako_program" ? "program" : null;
// The option a value of the row's key stands for (Upscale to: the line 2160 is the 4K option's ""), and its label.
const optionOf = (row: CatRow, value: string) =>
  row.options.find((o) => o.value === (row.menu_key === "KYTY_UPSCALE_OUTPUT" && value === "2160" ? "" : value));
// An upscaler of Kyty's, by its menu-file value: any of the row's but the first, the game's own.
export const isKytyUpscaler = (value: string): boolean =>
  (catalog.rows.find((r) => r.key === "upscaler")?.options ?? []).slice(1).some((o) => o.value === value);
const optionLabel = (row: CatRow, value: string) => optionOf(row, value)?.label ?? value;
// The same for the "Default: ..." entry, where a label's own "(default)" would say it twice.
const defaultLabel = (row: CatRow, value: string) => optionLabel(row, value).replace(" (default)", "").replace("(default, ", "(");
// The Frame rate cap in fps, where the game can get one rate only. Where it can get two, the catalog's labels name both.
const inFps = (row: CatRow, rates: number[]): CatRow =>
  row.key !== "fps_cap" || rates.length !== 1 ? row
    : ({ ...row, options: row.options.map((o) => ({ ...o, label: capLabel(o.value, o.label, rates[0]) })) } as CatRow);
// The Upscaler row with the game's own said by what it is, "TAA (game)", as in the Home menu.
const withGames = (row: CatRow, name: string): CatRow =>
  row.key !== "upscaler" || !name ? row : ({ ...row, options: row.options.map((o) => (o.value === "game" ? { ...o, label: `${name} (game)` } : o)) } as CatRow);
// What the plan's fallbacks call a row that is not in the catalog.
const FALLBACK_NAMES: Record<string, string> = { hdr: "HDR", present_mode: "Present mode", present_priority: "Frame pacing", present_queue: "Frame pacing" };
const fallbackName = (row: string) =>
  catalog.rows.find((x) => x.key === row)?.label ?? (row.startsWith("framegen_") ? "Frame generation" : FALLBACK_NAMES[row] ?? row);
// What a row of the running game does not do now, as the Home menu's row says it: "paused" or "not needed", and why.
const pauseOf = (row: string, all: PlanFallback[] | undefined) =>
  (all || []).find((f) => f.waits && f.why && (f.row === row || f.row.startsWith(`${row}_`)));
const STATE_WORDS: Record<string, string> = { paused: "paused", not_needed: "not needed", starting: "starting" };
const sentence = (s: string) => (s ? `${s[0].toUpperCase()}${s.slice(1)}` : s); // (the reasons of an older Kyty begin small)
// "4K, not 1440p. <why, with what the player can do>." / "MAKO FG (2x) off. <why>."
const fallbackText = (f: PlanFallback) => {
  if (!f.asked || !f.running || f.value === undefined) return f.text; // (undefined: the plan file of an older Kyty)
  // (the option "Game" within a sentence)
  const games = catalog.rows.find((r) => r.key === "upscaler")?.options[0].label;
  const said = (name: string, as: string) => (f.row === "upscaler" && name === games ? as : name);
  const what = f.value === "off" ? `${said(f.asked, "The game's upscaler")} off` : `${sentence(said(f.running, "the game's upscaler"))}, not ${said(f.asked, "the game's upscaler")}`;
  return [what, sentence(f.why)].filter(Boolean).map((s) => `${s}.`).join(" ");
};

export function ImagePipelineSection(props: {
  titleId: string;
  name: string;
  gameUpscaler: string; // LaunchSettings.upscaler_game_kind
  renderRows: ReactNode; // the Render resolution rows (the game page's own, as before)
  toast: (text: string, title: string) => void;
  written: (key: string) => void; // a row's value was written (the menu key)
}) {
  const { titleId, name } = props;
  const [info, setInfo] = useState<ImagePlanInfo | null>(null);
  useEffect(() => {
    let live = true;
    getImagePlan(titleId).then((i) => live && setInfo(i));
    return () => {
      live = false;
    };
  }, [titleId]);
  // (the plan file is from the game's last start: files downloaded since then are asked for here)
  const [have, setHave] = useState<{ model?: boolean; program?: boolean }>({});
  useEffect(() => {
    let live = true;
    (["model", "program"] as MakoWhat[]).forEach((what) =>
      makoStatus(what).then((m) => live && setHave((h) => ({ ...h, [what]: m.installed && m.ok })), () => undefined),
    );
    return () => {
      live = false;
    };
  }, [titleId]);
  if (!info) return null;
  const qssr = info.qssr;
  // Which options a row has not got at all: QSSR while it is switched off. (Asked now, not from the plan: that is of the last start.)
  const absent = (row: CatRow, value: string) => row.key === "upscaler" && value === "qssr" && !qssr?.on;
  const greyed = (po: PlanOption | undefined) => {
    if (!po || po.ok) return false;
    if (po.hidden) return false; // (switched on since that start: it has not looked)
    if (po.reason === "not_with:upscaler=game" && qssr?.may_pick) return false; // (PS5 Pro: Kyty picks then)
    const what = missingOf(po.reason);
    return !(what && have[what]);
  };
  const plan = info.plan;
  const planRow = (key: string): PlanRow | undefined => plan?.rows.find((r) => r.key === key);
  // (without a plan every row shows, but for one that only some games have: which, Kyty finds at a start)
  const shown = (key: string) => (plan ? !!planRow(key)?.visible : !catalog.rows.some((r) => r.key === key && "after_a_start" in r));
  const change = async (row: CatRow, value: string) => {
    const opt: PlanOption | undefined = planRow(row.key)?.options.find((o) => o.value === value);
    const what = opt && !opt.ok ? missingOf(opt.reason) : null;
    if (opt && what && !have[what]) {
      const m = await makoStatus(what).catch(() => null);
      if (!m) {
        props.toast(`${row.label}: ${opt.hint || reasonText(opt.reason)}`, name);
        return;
      }
      const got = () => {
        setHave((h) => ({ ...h, [what]: true }));
        write(row, value);
      };
      if (m.installed && m.ok) got();
      else askMakoDownload(what, m, (_label, job) => job(), got);
      return;
    }
    if (greyed(opt)) {
      props.toast(`${row.label}: ${opt!.hint || reasonText(opt!.reason)}`, name);
      return;
    }
    await write(row, value);
  };
  const write = async (row: CatRow, value: string) => {
    const before = info;
    setInfo({ ...info, values: { ...info.values, [row.menu_key]: value } });
    const r: Result = await setImageOption(titleId, row.menu_key, value);
    if (!r.ok) {
      props.toast(r.log || "failed", name);
      setInfo(before);
      return;
    }
    setInfo(await getImagePlan(titleId)); // (another row's default can depend on this one)
    props.written(row.menu_key);
  };
  const again = async () => {
    const r: Result = await setQssrAgain(titleId);
    if (!r.ok) props.toast(r.log || "failed", name);
    setInfo(await getImagePlan(titleId));
  };
  // What a row uses without a line: the backend's defaults, but PSSR where a Kyty upscaler runs on nothing else (the plan greys PS5).
  const defaultOf = (row: CatRow) =>
    row.key === "source" && planRow(row.key)?.options.find((o) => o.value === "standard")?.ok === false ? "pssr" : info.defaults[row.menu_key] ?? "";
  // What the Upscaler row runs without a choice of the player's on a game's PSSR path: which of the two is known from a start that had the same choices.
  const picked = () => {
    const row = catalog.rows.find((r) => r.key === "upscaler");
    const po = planRow("upscaler")?.options.find((o) => o.value === "qssr");
    const which = !po || po.hidden || info.stale ? undefined : row?.options.find((o) => o.value === (po.ok ? "qssr" : "fsr3"))?.label;
    return which ? `Kyty's pick (${which})` : "Kyty's pick";
  };
  // (with PSSR as the source the game has no upscaler of its own to name)
  const source = catalog.rows.find((r) => r.key === "source");
  const chosenSource = source && (info.env_sets[source.menu_key] ?? info.values[source.menu_key] ?? defaultOf(source));
  const gameUpscaler = chosenSource === "pssr" ? "" : props.gameUpscaler;
  const item = (row: CatRow) => {
    const pr = planRow(row.key);
    const env = info.env_sets[row.menu_key];
    const start = info.env_starts?.[row.menu_key];
    // What the row holds: the env file's pinned value, else the menu file's, else "default" (no line). Upscale to's 4K is
    // a 2160 line (the option value ""): over a title default's size it must be written (G41).
    const raw = env ?? info.values[row.menu_key] ?? "default";
    // Sharpening's "Game" is Off but for a Kyty upscaler in place of the game's own FSR 3: left out elsewhere. (The plan is from the last start, the upscaler as chosen now.)
    const noGame = row.key === "sharpen" && ((!qssr?.picks && !isKytyUpscaler(info.env_sets.KYTY_UPSCALER ?? info.values.KYTY_UPSCALER ?? info.defaults.KYTY_UPSCALER ?? "game"))
      || pr?.options.find((o) => o.value === "game")?.reason === "no_hook");
    const asShown = (v: string) => (noGame && v === "game" ? "off" : v);
    const selected = raw === "default" ? undefined : optionOf(row, asShown(raw));
    const value = selected?.value ?? raw;
    const def = asShown(defaultOf(row));
    const picks = row.key === "upscaler" && !!qssr?.picks;
    const opts = [
      { data: "default", label: `Default: ${picks ? picked() : defaultLabel(row, def)}` },
      ...row.options.filter((o) => !(noGame && o.value === "game") && (!absent(row, o.value) || o.value === value)).filter((o) => row.key !== "fps_cap" || capOffered(o.value, value, !!pr?.options.find((x) => x.value === o.value)?.ok)).map((o) => {
        const po = pr?.options.find((x) => x.value === o.value);
        // The reason is in the toast when it is chosen. A usable option with a note (a profile not checked on this copy)
        // keeps the note in its label.
        const label = po && greyed(po) ? `${o.label} (${missingOf(po.reason) ? "not downloaded" : "not available"})`
          : po && po.note ? `${o.label} (${po.note_text || reasonText(po.note)})` : o.label;
        return { data: o.value, label };
      }),
    ];
    if (raw !== "default" && !selected) opts.push({ data: raw, label: raw }); // (a value written by hand)
    const po = picks ? undefined : pr?.options.find((x) => x.value === (raw === "default" ? optionOf(row, def)?.value : value));
    // (the pin is said from the env file as it is now, not from the plan's set_by_env)
    const reason = pr && pr.reason !== "set_by_env" ? pr.reason : "";
    const pause = info.running && raw !== "off" ? pauseOf(row.key, plan?.fallbacks) : undefined;
    const state = pause && (STATE_WORDS[pause.state] ?? "paused");
    const description = [
      pause && state ? `${sentence(state)}. ${sentence(pause.why)}.` : "",
      reason ? `${reasonText(reason)}.` : po && greyed(po) ? `${po.hint || reasonText(po.reason)}.` : "",
      po?.note ? `${po.note_text || reasonText(po.note)}.` : "",
      row.description,
      row.key === "fps_cap" ? capText(selected, !!plan?.keeps_speed, !!po && (greyed(po) || !!po.note)) : selected?.description,
      env !== undefined ? `Fixed in this game's settings file: ${optionLabel(row, env)}.`
        : start !== undefined ? `Starts with ${optionLabel(row, start)} until you choose.` : "",
    ].filter(Boolean).join(" ");
    return (
      <DropdownItem
        key={row.key}
        label={pause ? `${row.label} \u00b7 ${state}` : row.label}
        description={description}
        rgOptions={opts}
        selectedOption={value}
        disabled={!!reason || env !== undefined}
        onChange={(o) => change(row, o.data)}
      />
    );
  };
  const rows = (group: string) =>
    catalog.rows
      // (Pro console mode is not listed here: it is a switch on the Flags page)
      .filter((r) => r.group === group && r.options.length > 0 && r.menu_key !== "KYTY_RENDER_RESOLUTION" && r.menu_key !== "KYTYPS5_TRINITY" && shown(r.key))
      .map((r) => item(withGames(inFps(r, info.title_rates), gameUpscaler)));
  const advanced = rows("advanced");
  return (
    <>
      <DialogControlsSection>
        <DialogControlsSectionHeader>{catalog.groups.find((g) => g.key === "graphics")?.label}</DialogControlsSectionHeader>
        <Field label="Applies at the next start" focusable />
        {plan ? (
          <Field label={`Last run: ${plan.status}`} description={(plan.memory.budget_mib ?? 0) > 0 ? plan.memory.line : undefined} focusable />
        ) : (
          <Field label={reasonText("start_once")} description="Until then some choices may not work." focusable />
        )}
        {/* What ran in place of what was asked the last time (G47: never a silent fallback). One that only waited is over. */}
        {(plan?.fallbacks || []).filter((f) => !f.waits).map((f, i) => (
          <Field key={`fb${i}`} label={`${fallbackName(f.row)}, last run`} description={fallbackText(f)} focusable />
        ))}
        {plan && info.stale ? (
          <Field label="Changed since the last run" description="Greyed choices are from the last run. Start the game once to update." focusable />
        ) : null}
        {shown("render") ? props.renderRows : null}
        {rows("graphics")}
        {qssr?.bad_end ? ( // (the Home menu asks the same: Try again)
          <Field label="QSSR" description={qssr.again ? "It tries again at the next start." : `${catalog.fallback_reasons.find((r) => r.code === "bad_end")?.text}.`} childrenContainerWidth="fixed" focusable={qssr.again}>
            {qssr.again ? null : (
              <DialogButton onClick={again} style={{ minWidth: "11em" }}>
                Try again
              </DialogButton>
            )}
          </Field>
        ) : null}
        {shown("framegen") ? (
          <Field label="MAKO FG licence" description="MAKO FG by Eugenio Segala, CC BY-NC 4.0: non-commercial use, with credit to the author" childrenContainerWidth="fixed">
            <DialogButton onClick={() => Navigation.NavigateToExternalWeb(MAKO_LICENSE_URL)} style={{ minWidth: "11em" }}>
              Open licence
            </DialogButton>
          </Field>
        ) : null}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>{catalog.groups.find((g) => g.key === "display")?.label}</DialogControlsSectionHeader>
        {rows("display")}
      </DialogControlsSection>
      {advanced.length ? (
        <DialogControlsSection>
          <DialogControlsSectionHeader>{catalog.groups.find((g) => g.key === "advanced")?.label}</DialogControlsSectionHeader>
          {advanced}
        </DialogControlsSection>
      ) : null}
    </>
  );
}
