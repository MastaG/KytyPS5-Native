// The flag manager: Kyty's switches (flagcatalog.ts) in tabs and sections, for every game or for one
// game, as PCSX2 and Dolphin do their per-game settings. A game's value goes to its env file
// (env/<title id>); a value for every game to env-default. When a game has none, what it starts with
// is its title defaults' value, else the one for every game, else Kyty's own: the first entry of each
// list says which.
//
// A game's page names no other game (gaps.md G43): rows and values that act only on some titles carry a title gate
// (main.py FLAG_TITLES, in "supports") and show only on those titles' pages; the page for every game shows them with
// "Applies to: <titles>" in the description. The value that is the game's title default says so.
import { ButtonItem, DialogControlsSection, DialogControlsSectionHeader, DropdownItem, Field, Tabs, useParams } from "@decky/ui";
import { useEffect, useState } from "react";
import { Flags, getFlags, getGame, hlxSkipClear, setFlag, toast } from "./api";
import { FLAG_TABS, Flag, Opt, SCREEN_NEEDS } from "./flagcatalog";
import catalog from "./imageOptions.json"; // (its "titles": the names of the titles a gate lists)
import { Screen, Scroll } from "./page";

const labelOf = (flag: Flag, value: string) => flag.opts.find(([v]) => v === value)?.[1] ?? value;
const supported = (flags: Flags, needs?: string) => !needs || flags.supports?.[needs] === true;
// The page for every game: the titles a gate acts on, by name ("" for no gate).
const titlesOf = (flags: Flags, needs?: string): string => {
  const ids = (needs && flags.flag_titles?.[needs]) || [];
  const names = ids.map((id) => catalog.titles.find((t) => t.title === id)?.name || id);
  return names.filter((n, i) => names.indexOf(n) === i).join(", ");
};
function appliesTo(flag: Flag, flags: Flags): string {
  const row = titlesOf(flags, flag.needs);
  if (row) return ` Applies to: ${row}.`;
  const values = flag.opts.filter(([, , needs]) => titlesOf(flags, needs)).map(([, label, needs]) => `${label}: ${titlesOf(flags, needs)}`);
  return values.length ? ` Applies to: ${values.join("; ")}.` : "";
}

function inherited(flag: Flag, flags: Flags, game: boolean): string {
  const td = flags.title_defaults?.[flag.name];
  if (game && td !== undefined) return `This game's default: ${labelOf(flag, td)}`;
  const all = flags.global[flag.name];
  if (game && all !== undefined) return `Every game: ${labelOf(flag, all)}`;
  return `Default: ${flag.def}`;
}

// What the game starts with, in the order inherited() gives; undefined: Kyty's own default.
function startsWith(name: string, flags: Flags, game: boolean): string | undefined {
  const all = flags.global[name];
  return game ? flags.game?.[name] ?? flags.title_defaults?.[name] ?? all : all;
}

// Whether the switch this one goes with is on; without a value it is as Kyty has it, which its row says.
const onByItself = (name: string) => FLAG_TABS.some((t) => t.sections.some((s) => s.flags.some((x) => x.name === name && x.def === "On")));
const withOn = (flag: Flag, flags: Flags, game: boolean) => !flag.with || (startsWith(flag.with, flags, game) ?? (onByItself(flag.with) ? "1" : "0")) === "1";

// HLX FSR 4's skip list (HelixSR's HLX_FSR_skip.txt, one for every game): shown in the Upscaler tab while there is one,
// with a wrapper that knows it. Clearing moves the file aside; the plugin refuses it while a game runs.
function HlxSkipRows(props: { skip: NonNullable<Flags["hlx_skip"]>; reload: () => void }) {
  const clear = async () => {
    const r = await hlxSkipClear();
    toast(r.ok ? "The next game start tries it again" : r.log || "failed");
    props.reload();
  };
  return (
    <DialogControlsSection>
      <DialogControlsSectionHeader>HLX FSR 4</DialogControlsSectionHeader>
      {/* (tier 0 is the fast shader set; the tiers themselves are in the game's log) */}
      <Field
        label={`HLX FSR 4: slower version ${props.skip.tiers.includes(0) ? "runs" : "may run"}`}
        description="A game ended while the fast one was prepared. Applies to all games."
      />
      <ButtonItem layout="below" description="At the next game start" onClick={clear}>
        Try the fast version again
      </ButtonItem>
    </DialogControlsSection>
  );
}

function Row(props: { flag: Flag; flags: Flags; titleId: string; disabled: boolean; change: (name: string, value: string | null) => void }) {
  const { flag, flags, titleId } = props;
  const game = !!titleId;
  const value = (game ? flags.game?.[flag.name] : flags.global[flag.name]) ?? "";
  // The values offered here (a title gate's only on its titles); one set by hand in the file that is not offered here
  // still shows.
  const offered = flag.opts.filter(([, , needs]) => supported(flags, needs));
  const opts: Opt[] = value && !offered.some(([v]) => v === value) ? [...offered, [value, labelOf(flag, value) === value ? `${value} (set by hand)` : labelOf(flag, value)]] : offered;
  const td = game ? flags.title_defaults?.[flag.name] : undefined;
  const lacking = flag.screen && flags.screen?.[flag.screen] === false ? SCREEN_NEEDS[flag.screen] : "";
  const why = flags.not_working?.[flag.name];
  return (
    <DropdownItem
      label={flag.label}
      description={`${lacking && `${lacking}. `}${why ? `Not working: ${why}. ` : ""}${flag.desc}.${game ? "" : appliesTo(flag, flags)} ${flag.name}`}
      rgOptions={[
        { data: "", label: inherited(flag, flags, game) },
        ...opts.map(([data, label]) => ({ data, label: data === td ? `${label} (this game's default)` : label })),
      ]}
      selectedOption={value}
      disabled={props.disabled || (!value && (!!lacking || !withOn(flag, flags, game)))}
      onChange={(o) => props.change(flag.name, o.data || null)}
    />
  );
}

export function FlagsPage() {
  const titleId = useParams<{ titleId?: string }>().titleId ?? "";
  const [flags, setFlags] = useState<Flags | null | undefined>(undefined);
  const [name, setName] = useState("");
  const [tab, setTab] = useState(FLAG_TABS[0].id);

  const load = () => getFlags(titleId).then(setFlags);
  useEffect(() => {
    load();
    if (titleId) getGame(titleId).then((g) => g && setName(g.name));
  }, [titleId]);

  if (!flags)
    return (
      <Screen>
        <Scroll>
          <Field label={flags === null ? "Not a game" : "Loading..."} />
        </Scroll>
      </Screen>
    );

  const game = !!titleId;
  const mine = game ? flags.game ?? {} : flags.global;
  const disabled = !game && !flags.global_supported;
  // A row whose values are all title-gated shows only where one of them is offered (or the file sets one).
  const shown = (x: Flag) =>
    supported(flags, x.needs) && (!x.opts.length || x.opts.some(([, , needs]) => supported(flags, needs)) || mine[x.name] !== undefined);
  const change = async (key: string, value: string | null) => {
    setFlags((f) => {
      if (!f) return f;
      const next = { ...(game ? f.game : f.global) };
      if (value === null) delete next[key];
      else next[key] = value;
      return game ? { ...f, game: next } : { ...f, global: next };
    });
    const r = await setFlag(titleId, key, value);
    if (!r.ok || r.log) toast(r.log || "failed");
    if (!r.ok || flags.not_working?.[key] !== undefined) load();
  };

  return (
    <Screen tabs>
      <Tabs
        activeTab={tab}
        onShowTab={setTab}
        tabs={FLAG_TABS.map((t) => {
          const set = t.sections.reduce((n, s) => n + s.flags.filter((x) => mine[x.name] !== undefined).length, 0);
          return {
            id: t.id,
            title: set ? `${t.title} (${set})` : t.title,
            content: (
              <Scroll>
                <DialogControlsSection>
                  <Field
                    label={game ? `Flags of ${name || titleId}` : "Flags for every game"}
                    description={
                      (game
                        ? "A flag set here is used instead of the game's default and the one for every game. If the Graphics tab or the " +
                          "Home menu has the same setting, the choice made there is used. The first entry is what the game gets otherwise. "
                        : "A game's own flags and its defaults are used instead of these. ") +
                      (t.note ? `${t.note} ` : "") +
                      "Applies from the next game start"
                    }
                  />
                  {disabled && (
                    <Field
                      label="The Kyty in use does not read flags for every game"
                      description="Its launch script is older than this page; set flags on a game's page until Kyty is updated"
                    />
                  )}
                </DialogControlsSection>
                {t.id === "upscaler" && flags.hlx_skip?.supported && flags.hlx_skip.exists && <HlxSkipRows skip={flags.hlx_skip} reload={load} />}
                {t.sections.filter((s) => s.flags.some(shown)).map((s) => (
                  <DialogControlsSection key={s.title}>
                    <DialogControlsSectionHeader>{s.title}</DialogControlsSectionHeader>
                    {s.flags.filter(shown).map((x) => (
                      <Row key={x.name} flag={x} flags={flags} titleId={titleId} disabled={disabled} change={change} />
                    ))}
                  </DialogControlsSection>
                ))}
              </Scroll>
            ),
          };
        })}
      />
    </Screen>
  );
}
