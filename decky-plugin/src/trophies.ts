// A Kyty game's PS5 trophies on its shortcut's achievement pages in Steam, read from the game's
// trophy list and Kyty's unlock file by the backend (get_trophies). On by default; switched off in
// the plugin's Display tab. Kyty's own in-game toast stays the notification: Steam is usually unloaded
// while a game runs.
//
// Steam has no interface for this. Its achievement pages ask its client for a game's achievements
// (GetGameAchievements / GetUserAchievements, by game id) and build icon URLs with
// BuildCachedAchievementIconURL; for a Kyty shortcut these calls are answered here, every other app
// goes to Steam as before. The game page lists an achievements section only for Steam games: it is
// added for Kyty shortcuts. Which Steam internals carry achievements was learned from Emuchievements
// (EmuDeck/Emuchievements, Witherking25 and contributors); this code is written anew.
import { callable } from "@decky/api";
import { consoleLanguage } from "./shortcuts";
import { kytyGamePath } from "./steamapps";
import { findInSteam, onGamePage } from "./steamui";

interface Trophy {
  id: number;
  grade: "platinum" | "gold" | "silver" | "bronze";
  group: number;
  hidden: boolean;
  name: string;
  detail: string;
  target: number;
  icon: boolean;
}
interface Trophies {
  title_id: string;
  title: string;
  groups: { id: number; name: string }[];
  trophies: Trophy[];
  unlocked: Record<string, number>;
  progress: Record<string, number>;
}

const getTrophies = callable<[path: string, language: number], Trophies | null>("get_trophies");
export const trophiesInSteam = callable<[], boolean>("trophies_in_steam");
export const setTrophiesInSteam = callable<[on: boolean], { ok: boolean }>("set_trophies_in_steam");

const ICONS = "http://127.0.0.1:1337/plugins/KytyPS5-Native/data/trophies/";
const GRADE = { platinum: "Platinum", gold: "Gold", silver: "Silver", bronze: "Bronze" };
// Steam's store category "Steam Achievements".
const ACHIEVEMENTS_CATEGORY = 22;

// Per app: its game path ("" for no Kyty game) and its trophies (null: none). At most 32 apps.
const paths = new Map<number, Promise<string>>();
const lists = new Map<number, Promise<Trophies | null>>();
// What is known without waiting: Kyty shortcuts with a trophy list, and shortcuts found to have none
// (not a Kyty game, or a game without a list). At most LIMIT each.
const withTrophies = new Set<number>();
const noTrophies = new Set<number>();
const LIMIT = 32;

function mark(set: Set<number>, appid: number) {
  set.delete(appid);
  set.add(appid);
  while (set.size > LIMIT) set.delete(set.values().next().value as number);
}

// Steam's query client (React Query): it keeps a game's achievements for a day, so what it fetched
// before the trophies were known (switched off, or asked before the list was read) is dropped and asked
// for again once they are.
const queryClient = () =>
  findInSteam((v) => v && typeof v.invalidateQueries === "function" && typeof v.getQueryCache === "function");
const refetch = (appid: number) => queryClient()?.invalidateQueries?.({ queryKey: ["achievements", appid] });

// Game Mode opens a game's page on its first tab, Activity, which is empty for a shortcut; the trophies
// are on Your Stuff. The tab is the page address's last part (/library/app/<appid>/tab/<tab>): a Kyty
// shortcut's page opened without one is moved to Your Stuff, replacing the history entry (Back leaves
// the page as before). A tab named in the address, chosen by the player, stays.
const APP_PAGE = /^\/library\/app\/(\d+)\/?$/;
function openOnYourStuff(appid: number) {
  setTimeout(() => {
    const history = (window as any).SteamUIStore?.WindowStore?.GamepadUIMainWindowInstance?.m_history;
    const m = APP_PAGE.exec(history?.location?.pathname ?? "");
    if (active && m && Number(m[1]) === appid) history.replace(`/library/app/${appid}/tab/YourStuff`, history.location.state);
  }, 0);
}

function remember<T>(map: Map<number, T>, appid: number, value: T): T {
  map.delete(appid);
  map.set(appid, value);
  while (map.size > LIMIT) map.delete(map.keys().next().value as number);
  return value;
}

const pathOf = (appid: number) => paths.get(appid) ?? remember(paths, appid, kytyGamePath(appid).catch(() => ""));

function trophiesOf(appid: number): Promise<Trophies | null> {
  const known = lists.get(appid);
  if (known) return known;
  const loading = (async () => {
    const path = await pathOf(appid);
    if (!path) return null;
    const t = await getTrophies(path, await consoleLanguage());
    return t?.trophies.length ? t : null;
  })().then((t) => {
    if (t) {
      withTrophies.add(appid);
      noTrophies.delete(appid);
      refetch(appid);
      openOnYourStuff(appid);
    } else {
      withTrophies.delete(appid);
      mark(noTrophies, appid);
    }
    return t;
  }).catch((e) => {
    console.error("KytyPS5-Native: trophies of", appid, e);
    return null;
  });
  return remember(lists, appid, loading);
}

const key = (t: Trophy) => t.id + 1; // Steam's keys start at 1 here; 0 reads as "none" in places
const steamGroup = (group: number) => group + 1; // PS5's base game is -1, Steam's is 0

function steamDescription(t: Trophy, groups: Map<number, string>) {
  const group = t.group >= 0 && groups.get(t.group) ? `${groups.get(t.group)} · ` : "";
  return `${group}${t.detail}${t.detail ? " · " : ""}${GRADE[t.grade]}`;
}

// What Steam's GetGameAchievements answers, as a message: plain fields through toObject(), the same
// as methods for code that reads it that way.
function gameMessage(appid: number, t: Trophies) {
  const names = new Map(t.groups.map((g) => [g.id, g.name]));
  const groups = t.groups.map((g) => ({
    groupid: steamGroup(g.id),
    localized_name: g.name,
    archived: false,
    ispublic: true,
    developeronly: false,
    dlcappid: 0,
    order: steamGroup(g.id),
  }));
  const achievements = t.trophies.map((x) => ({
    internal_key: key(x),
    internal_name: `TROPHY_${x.id}`,
    localized_name: x.name,
    localized_desc: steamDescription(x, names),
    hidden: x.hidden,
    archived: false,
    icon: x.icon ? `${ICONS}${t.title_id}/trop${String(x.id).padStart(4, "0")}.png` : undefined,
    icon_gray: x.icon ? `${ICONS}${t.title_id}/trop${String(x.id).padStart(4, "0")}_locked.svg` : undefined,
    groupid: steamGroup(x.group),
    min_progress_int: x.target ? 0 : undefined,
    max_progress_int: x.target || undefined,
  }));
  const plain = { appid, groups, achievements, schema_hash: 1, schema_version: 1 };
  return message(plain, {
    groups: groups.map((g) => methods(g)),
    achievements: achievements.map((a) => methods(a)),
  });
}

// What Steam's GetUserAchievements answers.
function userMessage(t: Trophies) {
  const achievements = t.trophies.map((x) => ({
    internal_key: key(x),
    unlocked: String(x.id) in t.unlocked,
    unlock_time: t.unlocked[String(x.id)] ?? 0,
    progress_int: x.target ? Math.min(t.progress[String(x.id)] ?? 0, x.target) : undefined,
    progress_float: undefined,
  }));
  const byGroup = new Map<number, Trophy[]>();
  for (const x of t.trophies) byGroup.set(steamGroup(x.group), [...(byGroup.get(steamGroup(x.group)) ?? []), x]);
  const groups = [...byGroup].map(([groupid, list]) => {
    const done = list.filter((x) => String(x.id) in t.unlocked).length;
    return { groupid, is_achievable: true, completed_achievements: done, is_completed: done === list.length, time_completed: undefined };
  });
  return message({ achievements, groups, schema_hash: 1 }, {
    achievements: achievements.map((a) => methods(a)),
    groups: groups.map((g) => methods(g)),
  });
}

// An object whose fields are also readable as methods (protobuf-style accessors).
function methods(o: Record<string, any>) {
  const m: Record<string, any> = { toObject: () => o };
  for (const [k, v] of Object.entries(o)) m[k] = () => v;
  return m;
}

function message(plain: Record<string, any>, lists: Record<string, any[]>) {
  const body: Record<string, any> = { toObject: () => plain };
  for (const [k, v] of Object.entries(plain)) body[k] = () => (k in lists ? lists[k] : v);
  // Hdr(): the transport's header; Steam's player-service path checks transport_error() (0: none).
  return {
    BSuccess: () => true,
    GetEResult: () => 1,
    Hdr: () => ({ transport_error: () => 0, eresult: () => 1 }),
    Body: () => body,
  };
}

// --- hooks ---------------------------------------------------------------------------------------

type Undo = () => void;

// Replaces obj[name] with `wrap(original)`; returns what puts the original back.
function wrapMethod(obj: any, name: string, wrap: (original: (...a: any[]) => any) => (...a: any[]) => any): Undo | null {
  const original = obj?.[name];
  if (typeof original !== "function") return null;
  const wrapped = wrap(original);
  const own = Object.prototype.hasOwnProperty.call(obj, name);
  try {
    obj[name] = wrapped;
  } catch {
    return null;
  }
  if (obj[name] !== wrapped) return null;
  return () => {
    if (obj[name] !== wrapped) return;
    if (own) obj[name] = original;
    else delete obj[name];
  };
}

const appidOf = (request: any) => Number(request?.gameid ?? request?.appid ?? 0);

function hookClient(): Undo[] {
  const undo: Undo[] = [];
  const found = (what: string, u: Undo | null) => {
    if (u) undo.push(u);
    else console.warn(`KytyPS5-Native trophies: ${what} not found`);
  };
  // The Steam client's own achievement messages (the request, then a transport), with their handlers.
  const client = findInSteam(
    (v) => v && typeof v.GetGameAchievements === "function" && typeof v.SendMsgGetUserAchievements === "function",
  );
  // The Steam player service's (a transport, then the request).
  const service = findInSteam(
    (v) => v && typeof v.GetGameAchievements === "function" && typeof v.GetGlobalAchievementPercentages === "function",
  );
  for (const [obj, at, label] of [[client, 0, "client"], [service, 1, "service"]] as const) {
    found(`${label} GetGameAchievements`, wrapMethod(obj, "GetGameAchievements", (original) => async function (this: any, ...a: any[]) {
      const appid = appidOf(a[at]);
      const t = (await pathOf(appid)) ? await trophiesOf(appid) : null;
      return t ? gameMessage(appid, t) : original.apply(this, a);
    }));
    found(`${label} GetUserAchievements`, wrapMethod(obj, "GetUserAchievements", (original) => async function (this: any, ...a: any[]) {
      const appid = appidOf(a[at]);
      const t = (await pathOf(appid)) ? await trophiesOf(appid) : null;
      return t ? userMessage(t) : original.apply(this, a);
    }));
  }
  // No rarity offline: Steam's answer for "no data" (k_EResultNoMatch).
  found("GetGlobalAchievementPercentages", wrapMethod(service, "GetGlobalAchievementPercentages", (original) => async function (this: any, ...a: any[]) {
    return (await pathOf(appidOf(a[1]))) ? { GetEResult: () => 42, BSuccess: () => false } : original.apply(this, a);
  }));
  // Icons: Steam turns an icon name into a URL of its cache; ours are full URLs already.
  const urls = findInSteam((v) => v && typeof v.BuildCachedAchievementIconURL === "function");
  found("BuildCachedAchievementIconURL", wrapMethod(urls, "BuildCachedAchievementIconURL", (original) => function (this: any, ...a: any[]) {
    return typeof a[1] === "string" && a[1].startsWith(ICONS) ? a[1] : original.apply(this, a);
  }));
  // The app's store categories: "has achievements" for a Kyty shortcut with trophies.
  const overview = (window as any).appStore?.allApps?.[0];
  const proto = overview && Object.getPrototypeOf(overview);
  found("BHasStoreCategory", wrapMethod(proto, "BHasStoreCategory", (original) => function (this: any, ...a: any[]) {
    return (a[0] === ACHIEVEMENTS_CATEGORY && withTrophies.has(this?.appid)) || original.apply(this, a);
  }));
  return undo;
}

// Steam's query client: what it has cached of a game's achievements is dropped after the game ran
// with Steam kept (--keep-steam), so new unlocks show.
function watchGameEnd(): Undo {
  const client = queryClient();
  try {
    const registration = (window as any).SteamClient.GameSessions.RegisterForAppLifetimeNotifications((n: any) => {
      const appid = n?.unAppID;
      if (n?.bRunning || !paths.has(appid)) return;
      lists.delete(appid);
      client?.invalidateQueries?.({ queryKey: ["achievements", appid] });
    });
    return () => registration?.unregister?.();
  } catch (e) {
    console.warn("KytyPS5-Native trophies: no app lifetime notifications", e);
    return () => {};
  }
}

let active: Undo[] | null = null;
// Steam keeps one set of sections while they stay the same: so does this, one per set it gave.
let withSection = new WeakMap<Set<string>, Set<string>>();

// On: Kyty shortcuts get their trophies in Steam. Off: Steam as it was.
export function showTrophies(on: boolean) {
  if (on && !active) {
    active = [
      ...hookClient(),
      watchGameEnd(),
      onGamePage((appid, sections) => {
        // Shortcuts only ("nonsteam"), and not those known to have no trophies. The section draws
        // nothing until Steam has the list (it hides itself with none), so it is there from the first
        // open; the list is read meanwhile and Steam's queries are refreshed when it arrives.
        if (sections.has("achievements") || !sections.has("nonsteam") || noTrophies.has(appid)) return undefined;
        if (!lists.has(appid)) trophiesOf(appid);
        else if (withTrophies.has(appid)) openOnYourStuff(appid);
        let more = withSection.get(sections);
        if (!more) withSection.set(sections, (more = new Set([...sections, "achievements"])));
        return more;
      }),
    ];
  } else if (!on && active) {
    for (const undo of active) undo();
    active = null;
    // Steam forgets what it was told here, and asks itself next time.
    for (const appid of withTrophies) refetch(appid);
    lists.clear();
    paths.clear();
    withTrophies.clear();
    noTrophies.clear();
    withSection = new WeakMap();
  }
}
