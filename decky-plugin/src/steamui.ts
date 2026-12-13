// Hooks into Steam's game page. Steam has no interface for them: its classes are looked up among the
// modules of its UI. Steam's beta UI (Vite) keeps most classes out of the module list Decky's
// findModuleExport sees; DFL.findScopeDetailsByVar looks through each module's variables instead.
// Whatever is not found leaves Steam as it is and is logged once.
import { afterPatch } from "@decky/ui";

const dfl = () => (window as any).DFL;

// The first value among Steam's modules that `filter` accepts: exports first, then module variables.
export function findInSteam<T = any>(filter: (v: any) => boolean): T | undefined {
  const D = dfl();
  try {
    const found = D?.findModuleExport?.(filter);
    if (found) return found;
  } catch {
    // a module that throws when read
  }
  try {
    return D?.findScopeDetailsByVar?.((v: any) => {
      try {
        return filter(v);
      } catch {
        return false;
      }
    })?.[1];
  } catch {
    return undefined;
  }
}

type SectionsHook = (appid: number, sections: Set<string>) => Set<string> | void;
const sectionHooks = new Set<SectionsHook>();
let sectionsPatch: { unpatch: () => void } | null = null;
let sectionsMissing = false;

// The game page's class: its GetSections(overview, details) names the sections it shows.
const gamePageClass = () => findInSteam((v) => typeof v === "function" && typeof v.prototype?.GetSections === "function");

// `hook` sees each game page as it renders, with the sections Steam chose; it may return others. Returns
// what removes the hook again.
export function onGamePage(hook: SectionsHook): () => void {
  sectionHooks.add(hook);
  if (!sectionsPatch && !sectionsMissing) {
    const page = gamePageClass();
    if (!page) {
      sectionsMissing = true;
      console.error("KytyPS5-Native: Steam's game page was not found; its hooks stay off");
    } else {
      sectionsPatch = afterPatch(page.prototype, "GetSections", function (args: any[], ret: Set<string>) {
        const appid = args?.[0]?.appid;
        if (!appid || !(ret instanceof Set)) return ret;
        let sections = ret;
        for (const h of sectionHooks) {
          try {
            sections = h(appid, sections) ?? sections;
          } catch (e) {
            console.error("KytyPS5-Native: game page hook", e);
          }
        }
        return sections;
      });
    }
  }
  return () => {
    sectionHooks.delete(hook);
    if (!sectionHooks.size && sectionsPatch) {
      sectionsPatch.unpatch();
      sectionsPatch = null;
    }
  };
}

// `hook` sees every app Steam is about to launch. Returns what removes it again.
export function onLaunch(hook: (appid: number) => void): () => void {
  try {
    const registration = (window as any).SteamClient.Apps.RegisterForGameActionStart(
      (_type: number, appid: string | number) => {
        try {
          hook(Number(appid));
        } catch (e) {
          console.error("KytyPS5-Native: launch hook", e);
        }
      },
    );
    return () => registration?.unregister?.();
  } catch (e) {
    console.error("KytyPS5-Native: no launch notifications", e);
    return () => {};
  }
}
