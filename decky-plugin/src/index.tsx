import { ButtonItem, Field, PanelSection, PanelSectionRow, ToggleField, staticClasses } from "@decky/ui";
import { definePlugin, routerHook } from "@decky/api";
import { getShortcuts, setKytyLink, setSteamFrameLimit, toast, usePlugin } from "./api";
import { watchAddons } from "./addons";
import { ControllersPage } from "./controllers";
import { FlagsPage } from "./flags";
import { GamePage } from "./game";
import { watchFrameLimit } from "./framelimit";
import { patchGameInfo } from "./gameinfo";
import { LinkIcon, LinkPage, WatcherRow, watchLink } from "./link";
import { patchLibraryMenu, setMenuGames } from "./menu";
import { showTrophies, trophiesInSteam } from "./trophies";
import { Page } from "./page";
import { CONTROLLERS_PAGE, FLAGS_PAGE, GAME_PAGE, LINK_PAGE, PAGE_ROUTE, openLink, openPage } from "./routes";
import { kytyFrom, kytyReplaced, kytyVersion, modeText, setupNeeds } from "./setup";
import { onLaunch } from "./steamui";

// The side panel, the plugin's main page: which Kyty runs, what needs doing (each opens the Setup tab), KytyLink, and the way
// to the plugin's full page. A game's settings are on its own page; the panel is not there during a game, as
// Steam is unloaded then.
function Content() {
  const { state, busy, syncing, run } = usePlugin();

  if (!state) return <PanelSection><PanelSectionRow><Field label="Loading..." /></PanelSectionRow></PanelSection>;

  return (
    <PanelSection>
      <WatcherRow />
      <PanelSectionRow>
        {/* All in the description: a value beside the label squeezed the text into a narrow column, and a
            long version ran past the panel's edge. */}
        <Field
          label="KytyPS5-Native"
          description={
            state.kyty_installed ? (
              <>
                <div>{kytyVersion(state)}</div>
                <div>{[kytyFrom(state), kytyReplaced(state), modeText(state)].filter(Boolean).join(". ")}</div>
              </>
            ) : (
              "Not installed"
            )
          }
        />
      </PanelSectionRow>
      {setupNeeds(state).map(([what, why]) => (
        <PanelSectionRow key={what}>
          <ButtonItem layout="below" description={why} onClick={() => openPage("setup")}>
            {what}
          </ButtonItem>
        </PanelSectionRow>
      ))}
      <PanelSectionRow>
        <ToggleField
          label="KytyLink"
          description={
            <>
              <div>
                {!state.kytylink_supported
                  ? "Needs a newer Kyty"
                  : !state.kytylink_built
                    ? "Not in this Kyty"
                    : !state.kytylink_library
                      ? "libpyrowave-shared.so.1 is missing"
                      : state.kytylink && state.kytylink_running === false
                        ? "Not running"
                        : "Stream to the KytyLink app"}
              </div>
              {state.kytylink_version && <div>Version {state.kytylink_version}</div>}
            </>
          }
          checked={state.kytylink}
          // Without KytyLink in this Kyty or its codec it can still be switched off.
          disabled={!!busy || !state.kytylink_supported || (!(state.kytylink_built && state.kytylink_library) && !state.kytylink)}
          onChange={(on) =>
            run("KytyLink", async () => {
              const r = await setKytyLink(on);
              if (!r.ok) toast(r.log || "failed");
            })
          }
        />
      </PanelSectionRow>
      {state.kytylink && (
        <PanelSectionRow>
          <ButtonItem layout="below" onClick={openLink}>
            Linked devices
          </ButtonItem>
        </PanelSectionRow>
      )}
      <PanelSectionRow>
        <ButtonItem
          layout="below"
          description={
            syncing
              ? "Adding to Steam..."
              : `${state.games.length} ${state.games.length === 1 ? "game" : "games"}; settings for every game, setup, Decky plugins`
          }
          onClick={() => openPage()}
        >
          Open
        </ButtonItem>
      </PanelSectionRow>
    </PanelSection>
  );
}

export default definePlugin(() => {
  // Nothing runs on its own but the question for KytyLink's code and the look at Steam's frame limit: shortcuts are made when the
  // plugin's panel or page is opened, a game's add-ons are looked for when its shortcut is opened or launched. The library's menu
  // only needs the shortcuts the settings know.
  getShortcuts()
    .then(setMenuGames)
    .catch((e) => console.error("KytyPS5-Native shortcuts", e));
  const stopAddons = watchAddons();
  const stopLink = watchLink();
  const stopFrameLimit = watchFrameLimit(setSteamFrameLimit, onLaunch);
  trophiesInSteam()
    .then(showTrophies)
    .catch((e) => console.error("KytyPS5-Native trophies", e));
  routerHook.addRoute(PAGE_ROUTE, Page, { exact: true });
  routerHook.addRoute(GAME_PAGE, GamePage, { exact: true });
  routerHook.addRoute(FLAGS_PAGE, FlagsPage, { exact: true });
  routerHook.addRoute(CONTROLLERS_PAGE, ControllersPage, { exact: true });
  routerHook.addRoute(LINK_PAGE, LinkPage, { exact: true });
  const unpatchMenu = patchLibraryMenu();
  const unpatchGameInfo = patchGameInfo();
  return {
    name: "KytyPS5-Native",
    titleView: <div className={staticClasses.Title}>KytyPS5-Native</div>,
    content: <Content />,
    icon: <LinkIcon />,
    onDismount() {
      stopAddons();
      stopLink();
      stopFrameLimit();
      showTrophies(false);
      unpatchMenu();
      unpatchGameInfo();
      routerHook.removeRoute(PAGE_ROUTE);
      routerHook.removeRoute(GAME_PAGE);
      routerHook.removeRoute(FLAGS_PAGE);
      routerHook.removeRoute(CONTROLLERS_PAGE);
      routerHook.removeRoute(LINK_PAGE);
    },
  };
});
