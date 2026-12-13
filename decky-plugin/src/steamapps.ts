// Steam's shortcuts that start a PS5 game in Kyty, whoever made them: this plugin (kytyps5-run.sh), the
// BC-250 AppImage's --add-shortcuts (the AppImage itself), the kytyps5-native-git package's syncer
// (/usr/bin/kytyps5-run) or by hand (kyty_emulator). The game is the
// first argument of the launch options: a dump folder or a .zar, on any drive.
const steam = () => (window as any).SteamClient;
const appStore = () => (window as any).appStore;

export const SHORTCUT_APP_TYPE = 1073741824;
const KYTY_EXE = [/KytyPS5-Native[^/"]*\.AppImage"?$/i, /\/kytyps5-[\w.-]*run(\.sh)?"?$/, /\/kyty_emulator"?$/];

export interface ShortcutInfo {
  exe: string;
  options: string;
}

// The shortcut's exe and launch options, as Steam reports them for the app; null when Steam does not
// answer in time or the app is no shortcut.
export function shortcutInfo(appid: number, timeout = 3000): Promise<ShortcutInfo | null> {
  return new Promise((resolve) => {
    let registration: { unregister?: () => void } | undefined;
    let finished = false;
    const finish = (info: ShortcutInfo | null) => {
      if (finished) return;
      finished = true;
      clearTimeout(timer);
      // Steam may answer inside RegisterForAppDetails, before it returns.
      setTimeout(() => registration?.unregister?.(), 0);
      resolve(info);
    };
    const timer = setTimeout(() => finish(null), timeout);
    try {
      registration = steam().Apps.RegisterForAppDetails(appid, (d: any) =>
        finish(d ? { exe: d.strShortcutExe ?? "", options: d.strShortcutLaunchOptions ?? "" } : null),
      );
    } catch (e) {
      console.error("KytyPS5-Native: app details", appid, e);
      finish(null);
    }
  });
}

export const isKytyExe = (exe: string) => KYTY_EXE.some((re) => re.test(exe.trim()));

// The game a Kyty shortcut starts: the first launch option, quoted or not.
export function gamePath(options: string): string {
  const m = /^\s*(?:"([^"]+)"|(\S+))/.exec(options);
  return m ? (m[1] ?? m[2]).replace(/\/+$/, "") : "";
}

// The game path of a Kyty shortcut, "" for any other app.
export async function kytyGamePath(appid: number): Promise<string> {
  const overview = appStore()?.GetAppOverviewByAppID(appid);
  if (overview?.app_type !== SHORTCUT_APP_TYPE) return "";
  const info = await shortcutInfo(appid);
  return info && isKytyExe(info.exe) ? gamePath(info.options) : "";
}

// Every Kyty shortcut, by game path (the first one found for a path).
export async function kytyShortcuts(): Promise<Map<string, number>> {
  const apps = [...(appStore()?.allApps ?? [])].filter((a: any) => a.app_type === SHORTCUT_APP_TYPE);
  const found = await Promise.all(apps.map(async (a: any) => [await kytyGamePath(a.appid), a.appid] as const));
  const byPath = new Map<string, number>();
  for (const [path, appid] of found) if (path && !byPath.has(path)) byPath.set(path, appid);
  return byPath;
}
