// The game's page from the game's own menu in the library (the gear / Options button): an item above
// "Properties...". Steam has no interface for this: its menu component is looked up among its modules
// and what it renders gets one more item. Whatever does not look as expected leaves the menu as it
// was: the page stays reachable from the Game Info tab and the plugin's page.
//
// The lookup and the two-level patch follow decky-steamgriddb PR 198 (erbmur, commit 7e48182), which
// made its "Change Artwork..." item work on Steam's beta UI (Vite); the wrapper's signature there comes
// from Decky-Metadata issue #82 / commit 3cf259c. On the older (webpack) client the menu is found by
// its module's "().LibraryContextMenu" as before.
import { MenuItem, afterPatch, fakeRenderComponent, findInReactTree, findInTree, findModuleByExport } from "@decky/ui";
import { openGame } from "./routes";
import { findInSteam } from "./steamui";

const KEY = "kytyps5-native-game";
// Marks the list class patched by this load of the plugin (a reload patches it again).
const MARK = Symbol("kytyps5-native-menu");

// The games' shortcuts, by Steam's app id.
let titles = new Map<number, string>();
export const setMenuGames = (games: { appid: number; title_id: string }[]) => {
  titles = new Map(games.filter((g) => g.appid).map((g) => [g.appid, g.title_id]));
};
// The title ID of a game's shortcut; undefined for any other app.
export const titleOf = (appid: number | undefined) => (appid ? titles.get(appid) : undefined);

const source = (f: any) => {
  try {
    return Function.prototype.toString.call(f);
  } catch {
    return "";
  }
};

// The class a wrapper renders, if it is a class component.
function menuClass(wrapper: any): any {
  try {
    const type = typeof wrapper === "function" ? fakeRenderComponent(wrapper)?.type : undefined;
    return typeof type?.prototype?.render === "function" ? type : undefined;
  } catch {
    return undefined;
  }
}

function libraryMenu(): any {
  try {
    const module = findModuleByExport((e: any) => e?.toString?.().includes("().LibraryContextMenu"));
    const legacy = menuClass(module && Object.values(module).find((e: any) => e?.toString?.().includes("navigator:")));
    if (legacy) return legacy;
  } catch {
    // no webpack module list on the Vite client
  }
  return menuClass(
    findInSteam((v) => {
      if (typeof v !== "function") return false;
      const s = source(v);
      return s.length < 220 && ["navigator:", "instance:", "..."].every((m) => s.includes(m));
    }),
  );
}

// A game's menu, not the screenshot menu or a submenu: one item launches the game.
const isAppMenu = (items: any) =>
  Array.isArray(items) && !!findInReactTree(items, (x: any) => x?.props?.onSelected?.toString?.().includes("launchSource"));

// The app the menu is for: the menu's owner may be cached from another menu, so the items' own app wins.
function appOf(items: any[], fallback: number | undefined): number | undefined {
  const owner = items.find((x: any) => x?._owner?.pendingProps?.overview?.appid && x._owner.pendingProps.overview.appid !== fallback);
  if (owner) return owner._owner.pendingProps.overview.appid;
  const app = findInTree(items, (x: any) => x?.app?.appid, { walkable: ["props", "children"] });
  return app?.app?.appid ?? fallback;
}

function addItem(items: any[], appid: number | undefined) {
  const old = items.findIndex((i: any) => i?.key === KEY);
  if (old >= 0) items.splice(old, 1);
  const titleId = titleOf(appid);
  if (!titleId) return;
  const properties = items.findIndex(
    (i: any) => !!i && !!findInReactTree(i, (x: any) => x?.onSelected?.toString?.().includes("AppProperties")),
  );
  // Submenus (Manage) have no "Properties...": left alone.
  if (properties < 0) return;
  items.splice(
    properties,
    0,
    <MenuItem key={KEY} onSelected={() => openGame(titleId)}>
      KytyPS5-Native...
    </MenuItem>,
  );
}

// Returns what takes the item out again.
export function patchLibraryMenu(): () => void {
  try {
    const menu = libraryMenu();
    if (!menu) throw new Error("the library's menu was not found");
    let appid: number | undefined;
    const inner: { unpatch: () => void }[] = [];
    const change = (items: any) => {
      try {
        if (isAppMenu(items)) addItem(items, appOf(items, appid));
      } catch (e) {
        console.error("KytyPS5-Native: the game's menu", e);
      }
    };
    const outer = afterPatch(menu.prototype, "render", (_: any[], element: any) => {
      try {
        appid =
          element?._owner?.pendingProps?.overview?.appid ??
          findInTree(element?.props?.children, (x: any) => x?.app?.appid, { walkable: ["props", "children"] })?.app?.appid;
        if (inner.length) {
          change(element?.props?.children);
          return element;
        }
        // The first menu: its element's type renders the class that lists the items.
        inner.push(
          afterPatch(element, "type", (_2: any[], ret: any) => {
            const list = ret?.type?.prototype;
            if (list && !list[MARK]) {
              list[MARK] = true;
              inner.push(
                afterPatch(list, "render", (_3: any[], ret2: any) => {
                  change(ret2?.props?.children?.[0]);
                  return ret2;
                }),
                // Steam refreshing the app's overview re-renders with new children.
                afterPatch(list, "shouldComponentUpdate", ([next]: any[], update: boolean) => {
                  if (update === true) change(next?.children);
                  return update;
                }),
              );
            }
            return ret;
          }),
        );
      } catch (e) {
        console.error("KytyPS5-Native: the game's menu", e);
      }
      return element;
    });
    return () => {
      outer.unpatch();
      inner.forEach((p) => p.unpatch());
    };
  } catch (e) {
    console.error("KytyPS5-Native: no item in the games' menu", e);
    return () => {};
  }
}
