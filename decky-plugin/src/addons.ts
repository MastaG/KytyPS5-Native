// A game's add-ons are looked for when its Kyty shortcut is opened in the library or launched, wherever
// the game is (any folder or drive, a dump folder or a .zar): no folder is scanned at start. The backend
// reads the executable once per version of it.
import { callable } from "@decky/api";
import { kytyGamePath } from "./steamapps";
import { onGamePage, onLaunch } from "./steamui";

const lookForAddonsAt = callable<[path: string], { ok: boolean; log?: string }>("look_for_addons_at");

// Apps looked at in the last minute (a page renders many times): at most 64 kept.
const recent = new Map<number, number>();

async function look(appid: number) {
  const now = Date.now();
  if ((recent.get(appid) ?? 0) > now - 60_000) return;
  recent.delete(appid);
  recent.set(appid, now);
  while (recent.size > 64) recent.delete(recent.keys().next().value as number);
  const path = await kytyGamePath(appid);
  if (!path) return;
  const r = await lookForAddonsAt(path);
  if (!r.ok) console.warn("KytyPS5-Native: add-ons of", path, r.log);
}

const lookLater = (appid: number) => {
  setTimeout(() => look(appid).catch((e) => console.error("KytyPS5-Native: add-ons", e)), 0);
};

// Returns what stops it.
export function watchAddons(): () => void {
  const offPage = onGamePage((appid) => lookLater(appid));
  const offLaunch = onLaunch(lookLater);
  return () => {
    offPage();
    offLaunch();
  };
}
