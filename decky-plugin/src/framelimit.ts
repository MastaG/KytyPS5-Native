// The frame limit that the player has set in Steam (Performance), for games that run without Steam: the backend keeps it in a file, the
// launch wrapper gives it to gamescope. Steam has no agreed interface for its settings, and the names here can go with any update of it:
// then the limit is not known, and nothing is done.

// What is set: frames a second, 0 for no limit, null for not switched on, undefined for not known.
export function steamFrameLimit(): number | null | undefined {
  try {
    const s = (globalThis as any).settingsStore?.m_ClientSettings;
    const target = s?.gamescope_app_target_framerate;
    const enabled = s?.gamescope_enable_app_target_framerate;
    const disabled = s?.gamescope_disable_framelimit;
    if (typeof enabled !== "boolean" || typeof disabled !== "boolean") return undefined;
    if (!enabled) return null;
    if (disabled) return 0;
    return Number.isInteger(target) && target > 0 && target <= 9999 ? target : undefined;
  } catch {
    return undefined;
  }
}

// Looks at the start, when Steam says that a setting has changed, and when it launches an app; `tell` gets what is new, null also for not
// known. `onLaunch` is steamui.ts's. Returns what ends it.
export function watchFrameLimit(
  tell: (limit: number | null) => Promise<{ ok: boolean; log?: string }>,
  onLaunch: (hook: () => void) => () => void,
  everyMs = 2000,
): () => void {
  let on = true;
  let told: number | null | undefined;
  let wanted: number | null = null;
  let telling = false;
  // Steam may not have read its settings yet: until they are there, or for 15 looks, what the file says from before stays.
  let looksLeft = 15;
  const look = async () => {
    const limit = steamFrameLimit();
    if (!on || (limit === undefined && looksLeft > 0)) return;
    wanted = limit ?? null;
    if (telling) return;
    telling = true;
    try {
      // One after the other, so that the last one is what stays.
      while (on && told !== wanted) {
        const now = wanted;
        const r = await tell(now);
        if (!r.ok) throw new Error(r.log || "failed");
        told = now;
      }
    } catch (e) {
      console.error("KytyPS5-Native: frame limit", e); // (the next look tries again)
    } finally {
      telling = false;
    }
  };
  let timer: ReturnType<typeof setTimeout> | undefined;
  const first = () => {
    looksLeft = steamFrameLimit() === undefined ? looksLeft - 1 : 0;
    if (looksLeft > 0) timer = setTimeout(first, everyMs);
    else look();
  };
  first();
  // What Steam hands over is packed: it only says when to look, once Steam's own listeners have had it.
  const later = () => {
    setTimeout(look, 0);
  };
  const ends = [onLaunch(look)];
  for (const name of ["RegisterForSettingsArrayChanges", "RegisterForSettingsChanges"]) {
    try {
      const registration = (globalThis as any).SteamClient?.Settings?.[name]?.(later);
      if (registration) ends.push(() => registration.unregister?.());
    } catch (e) {
      console.warn("KytyPS5-Native: frame limit", name, e);
    }
  }
  return () => {
    on = false;
    clearTimeout(timer);
    for (const end of ends) end();
  };
}
