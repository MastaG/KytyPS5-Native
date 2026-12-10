// Steam shortcuts for the games: made through SteamClient (only the frontend has it), with artwork
// composed from the game's own sce_sys/icon0.png and pic0.png (from the folder or the .zar).
import { callable } from "@decky/api";
import { kytyShortcuts } from "./steamapps";

export interface Game {
  title_id: string;
  name: string;
  path: string;
  size: number;
  icon: string;
  shortcut_path?: string;
  appid: number;
  keep_steam: boolean;
  // False for a shortcut this plugin found (made by the AppImage or by hand) and left as it is.
  own?: boolean;
  // Add-ons known for the game, and how many of them are switched on.
  addons: number;
  addons_on: number;
  // Patches switched on for the game.
  patches_on: number;
}

const getArt = callable<[path: string], { icon: string; pic: string }>("get_art");
type Art = { capsule: string; hero: string; wide: string };
const getCachedArt = callable<[titleId: string], Partial<Art>>("get_cached_art");
const saveArt = callable<[titleId: string, kind: string, data: string], void>("save_art");
const setGame = callable<[titleId: string, appid: number, keepSteam: boolean, path?: string, own?: boolean], void>("set_game");

const steam = () => (window as any).SteamClient;
const appStore = () => (window as any).appStore;
const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

export const shortcutName = (g: Game) => `${g.name} (PS5)`;

// Steam's language names and the console language each one maps to. Depends on upstream Kyty: the
// numbers follow its console language list (src/common/localization.cpp), and a number past its
// MAX_CONSOLE_LANGUAGE stops the emulator from starting.
const CONSOLE_LANGUAGE: Record<string, number> = {
  japanese: 0,
  english: 1,
  french: 2,
  spanish: 3,
  german: 4,
  italian: 5,
  dutch: 6,
  portuguese: 7,
  russian: 8,
  koreana: 9,
  tchinese: 10,
  schinese: 11,
  finnish: 12,
  swedish: 13,
  danish: 14,
  norwegian: 15,
  polish: 16,
  brazilian: 17,
  turkish: 19,
  latam: 20,
  arabic: 21,
  czech: 23,
  hungarian: 24,
  greek: 25,
  romanian: 26,
  thai: 27,
  vietnamese: 28,
  indonesian: 29,
  ukrainian: 30,
};

const LANGUAGE_KEY = "kytyps5-native-language";

async function steamLanguage(): Promise<string> {
  try {
    return (await steam().Settings.GetCurrentLanguage()) ?? "";
  } catch {
    return "";
  }
}

// The console language for Steam's language; English when the console has none for it.
export async function consoleLanguage(): Promise<number> {
  return CONSOLE_LANGUAGE[await steamLanguage()] ?? 1;
}

// A language Steam has and the console does not keeps the emulator's default.
async function languageOption(): Promise<string> {
  const language = CONSOLE_LANGUAGE[await steamLanguage()];
  return language === undefined ? "" : ` --console-language=${language}`;
}

// True when the shortcuts were last written for another Steam language.
export async function languageChanged(): Promise<boolean> {
  const language = await steamLanguage();
  return !!language && localStorage.getItem(LANGUAGE_KEY) !== language;
}

function exists(appid: number): boolean {
  return !!appid && !!appStore()?.GetAppOverviewByAppID(appid);
}

async function image(b64: string): Promise<HTMLImageElement | null> {
  if (!b64) return null;
  const img = new Image();
  img.src = `data:image/png;base64,${b64}`;
  try {
    await img.decode();
    return img;
  } catch {
    return null;
  }
}

// Draws `img` over the whole w x h canvas, cropping what does not fit (as CSS object-fit: cover).
function cover(ctx: CanvasRenderingContext2D, img: HTMLImageElement, w: number, h: number, pad = 0) {
  const s = Math.max((w + 2 * pad) / img.width, (h + 2 * pad) / img.height);
  const dw = img.width * s;
  const dh = img.height * s;
  ctx.drawImage(img, (w - dw) / 2, (h - dh) / 2, dw, dh);
}

function canvas(w: number, h: number, draw: (ctx: CanvasRenderingContext2D) => void): string {
  const c = document.createElement("canvas");
  c.width = w;
  c.height = h;
  draw(c.getContext("2d")!);
  return c.toDataURL("image/png").split(",")[1];
}

// Steam's custom artwork kinds: 0 capsule (600x900), 1 hero (1920x620), 3 wide capsule (920x430).
async function composeArt(g: Game): Promise<Art | null> {
  const art = await getArt(g.path);
  const icon = await image(art.icon);
  const pic = (await image(art.pic)) ?? icon;
  if (!icon || !pic) return null;
  return {
    capsule: canvas(600, 900, (ctx) => {
      ctx.filter = "blur(12px) brightness(0.85)";
      cover(ctx, pic, 600, 900, 24);
      ctx.filter = "none";
      ctx.drawImage(icon, 70, 220, 460, 460);
    }),
    hero: canvas(1920, 620, (ctx) => cover(ctx, pic, 1920, 620)),
    wide: canvas(920, 430, (ctx) => {
      ctx.filter = "blur(12px) brightness(0.85)";
      cover(ctx, pic, 920, 430, 24);
      ctx.filter = "none";
      ctx.drawImage(icon, 310, 65, 300, 300);
    }),
  };
}

// Raised when the artwork's look changes: shortcuts get it again, the cache keeps one per version.
export const ART_VERSION = 2;

async function setArtwork(appid: number, g: Game) {
  const key = `${g.title_id}-v${ART_VERSION}`;
  let art = (await getCachedArt(key)) as Art;
  if (!art.capsule) {
    const made = await composeArt(g);
    if (!made) return;
    art = made;
    for (const kind of ["capsule", "hero", "wide"] as const) await saveArt(key, kind, art[kind]);
  }
  await steam().Apps.SetCustomArtworkForApp(appid, art.capsule, "png", 0);
  await steam().Apps.SetCustomArtworkForApp(appid, art.hero, "png", 1);
  await steam().Apps.SetCustomArtworkForApp(appid, art.wide, "png", 3);
}

// A shortcut already in Steam with this name (one the settings lost, or made by hand): taken over
// instead of adding another.
function byName(name: string): number {
  const app = [...(appStore()?.allApps ?? [])].find((a: any) => a.app_type === 1073741824 && a.display_name === name);
  return app?.appid ?? 0;
}

// Adds or updates the shortcut of one game; returns its app id. A game that already has a Kyty
// shortcut of someone else's (the AppImage's --add-shortcuts, or one made by hand: `others`, by game
// path) keeps that one, untouched: no second shortcut, and its name, launcher and options stay.
export async function syncGame(
  g: Game,
  runner: string,
  kytyDir: string,
  redoArt = false,
  others?: Map<string, number>,
): Promise<number> {
  if (g.own === false && exists(g.appid)) {
    if (g.shortcut_path !== g.path) await setGame(g.title_id, g.appid, g.keep_steam, g.path, false);
    return g.appid;
  }
  let appid = exists(g.appid) ? g.appid : byName(shortcutName(g));
  if (!appid) {
    const theirs = (others ?? (await kytyShortcuts())).get(g.path.replace(/\/+$/, ""));
    if (theirs) {
      await setGame(g.title_id, theirs, g.keep_steam, g.path, false);
      return theirs;
    }
  }
  const fresh = !appid;
  if (fresh) {
    appid = await steam().Apps.AddShortcut(shortcutName(g), `"${runner}"`, "", "");
    await sleep(500);
  }
  steam().Apps.SetShortcutName(appid, shortcutName(g));
  steam().Apps.SetShortcutExe(appid, `"${runner}"`);
  steam().Apps.SetShortcutStartDir(appid, `"${kytyDir}/"`);
  steam().Apps.SetShortcutLaunchOptions(
    appid,
    `"${g.path}"${g.keep_steam ? " --keep-steam" : ""}${await languageOption()}`,
  );
  steam().Apps.SetShortcutIcon(appid, g.icon);
  if (fresh || redoArt) await setArtwork(appid, g);
  await setGame(g.title_id, appid, g.keep_steam, g.path);
  return appid;
}

// Shortcuts of games that are no longer in the folder. One this plugin did not make is only forgotten.
export async function removeGone(gone: Record<string, { appid: number; own?: boolean }>) {
  for (const [titleId, { appid, own }] of Object.entries(gone)) {
    if (own !== false && exists(appid)) steam().Apps.RemoveShortcut(appid);
    await setGame(titleId, 0, false);
  }
}

export async function syncAll(
  games: Game[],
  gone: Record<string, { appid: number }>,
  runner: string,
  kytyDir: string,
  redoArt = false,
) {
  // Read once for all games: Steam answers per shortcut.
  const others = games.some((g) => !exists(g.appid)) ? await kytyShortcuts() : new Map<string, number>();
  for (const g of games) await syncGame(g, runner, kytyDir, redoArt, others);
  await removeGone(gone);
  const language = await steamLanguage();
  if (language) localStorage.setItem(LANGUAGE_KEY, language);
}

// True when a game has no shortcut yet, one was removed or the game moved (packed to .zar or unpacked):
// an automatic sync is worth it.
export function needsSync(games: Game[], gone: Record<string, { appid: number; own?: boolean }>): boolean {
  return (
    Object.keys(gone).some((t) => gone[t].own !== false && exists(gone[t].appid)) ||
    games.some((g) => !exists(g.appid) || g.shortcut_path !== g.path)
  );
}
