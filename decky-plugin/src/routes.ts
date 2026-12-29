// Where the plugin's pages are in Steam's router, and the ways to open them.
import { Navigation } from "@decky/ui";

export const PAGE = "/kytyps5-native";
// The page opens on the tab named after it (games, settings, setup, plugins), on the games without one.
export const PAGE_ROUTE = `${PAGE}/:tab?`;
export const GAME_PAGE = `${PAGE}/game/:titleId`;
// The flag manager, for every game or (with a title id) for one.
export const FLAGS_PAGE = `${PAGE}-flags/:titleId?`;

export const openPage = (tab = "") => {
  Navigation.Navigate(tab ? `${PAGE}/${tab}` : PAGE);
  Navigation.CloseSideMenus();
};

// Controller defaults by kind of controller.
export const CONTROLLERS_PAGE = `${PAGE}-controllers`;
export const openControllers = () => {
  Navigation.Navigate(CONTROLLERS_PAGE);
  Navigation.CloseSideMenus();
};

// The devices that are paired by KytyLink.
export const LINK_PAGE = `${PAGE}-link`;
export const openLink = () => {
  Navigation.Navigate(LINK_PAGE);
  Navigation.CloseSideMenus();
};

export const openFlags = (titleId = "") => {
  Navigation.Navigate(`${PAGE}-flags${titleId ? `/${titleId}` : ""}`);
  Navigation.CloseSideMenus();
};

// A game's page in Steam's library (its Kyty shortcut).
export const openSteamPage = (appid: number) => {
  Navigation.Navigate(`/library/app/${appid}`);
  Navigation.CloseSideMenus();
};

export const openGame = (titleId: string) => {
  Navigation.Navigate(`${PAGE}/game/${titleId}`);
  Navigation.CloseSideMenus();
};
