// Steam's Game Info tab for a Kyty game, in Steam's own layout. For a Steam game the tab's body shows
// the description, then Developer, Publisher and Release date as label/value rows; for a shortcut it
// shows "Some detailed information on <game> is unavailable because it is a non-Steam game" instead.
// For a Kyty game's shortcut that sentence gives way to a line on what runs the game with a button to
// its settings in this plugin, and the rows show what the game's package says (title ID, content ID,
// version, size, languages, age rating, package date, system software), drawn by Steam's own row.
//
// Steam has no interface for this: the tab body's class (its render names the shortcut sentence) and
// the row (a function of {label, strDate}) are looked up among Steam's modules, and the class names
// of the description and the rows are read from the class's own render. Whatever is not found leaves
// the tab as Steam draws it, logged once.
import { DialogButton } from "@decky/ui";
import { createElement, useEffect, useState } from "react";
import { GameInfo, formatName, getGame, gigabytes } from "./api";
import { titleOf } from "./menu";
import { openGame } from "./routes";
import { findInSteam } from "./steamui";

const source = (f: any) => {
  try {
    return Function.prototype.toString.call(f);
  } catch {
    return "";
  }
};

// The class names the body gives the description and the label/value rows of a Steam game.
interface Look {
  row?: any;
  description: string[];
  text: string;
  details: string[];
}

function look(body: any): Look {
  const s = source(body);
  const desc = /className:\w+\(`([\w-]+)`,`([\w-]+)`\),children:\(0,\w+\.jsx\)\(`div`,\{className:`([\w-]+)`,children:\w+\}\)/.exec(s);
  const details = /className:\w+\(`([\w-]+)`,`([\w-]+)`\),children:\[\(0,\w+\.jsx\)\(\w+,\{className:void 0,data:\w+,association:`developer`/.exec(s);
  return {
    row: findInSteam((v) => typeof v === "function" && /^function \w*\(e\)\{return e\.strDate\?/.test(source(v))),
    description: desc ? [desc[1], desc[2]] : [],
    text: desc ? desc[3] : "",
    details: details ? [details[1], details[2]] : [],
  };
}

function Row({ looks, label, value }: { looks: Look; label: string; value: string }) {
  if (!value) return null;
  if (looks.row) return createElement(looks.row, { label, strDate: value });
  return (
    <div style={{ display: "flex", gap: "1em" }}>
      <div style={{ opacity: 0.6, textTransform: "uppercase", fontSize: "12px" }}>{label}</div>
      <div>{value}</div>
    </div>
  );
}

function useGame(titleId: string) {
  const [game, setGame] = useState<GameInfo | null>(null);
  useEffect(() => {
    let open = true;
    getGame(titleId)
      .then((g) => open && setGame(g))
      .catch(() => undefined);
    return () => {
      open = false;
    };
  }, [titleId]);
  return game;
}

function Description({ looks, titleId }: { looks: Look; titleId: string }) {
  return (
    <div className={looks.description.join(" ")}>
      <div className={looks.text}>A PlayStation 5 game, run by KytyPS5-Native.</div>
      <DialogButton style={{ width: "auto", minWidth: "14em", marginTop: "12px" }} onClick={() => openGame(titleId)}>
        KytyPS5-Native settings
      </DialogButton>
    </div>
  );
}

function Details({ looks, titleId }: { looks: Look; titleId: string }) {
  const game = useGame(titleId);
  if (!game) return null;
  const f = game.facts;
  return (
    <div className={looks.details.join(" ")}>
      <Row looks={looks} label="Title ID" value={game.title_id} />
      <Row looks={looks} label="Version" value={game.version} />
      <Row looks={looks} label="Size" value={gigabytes(game.size)} />
      <Row looks={looks} label="Format" value={game.format ? formatName(game.format) : ""} />
      <Row looks={looks} label="Languages" value={f?.languages ? String(f.languages) : ""} />
      <Row looks={looks} label="Age rating" value={f?.age ? `${f.age}+` : ""} />
      <Row looks={looks} label="Package date" value={f?.created ?? ""} />
      <Row looks={looks} label="System software" value={f?.system ?? ""} />
      <Row looks={looks} label="Content ID" value={f?.content_id ?? ""} />
    </div>
  );
}

// Returns what takes the patch out again.
export function patchGameInfo(): () => void {
  const body = findInSteam(
    (v) => typeof v === "function" && typeof v.prototype?.render === "function" && source(v).includes("#AppDetails_Shortcut_Explanation"),
  );
  if (!body) {
    console.error("KytyPS5-Native: Steam's Game Info body was not found; the tab stays as Steam draws it");
    return () => {};
  }
  const looks = look(body);
  let failed = false;
  // Off once the plugin unloads: an instance still open keeps its wrapper until it unmounts.
  let on = true;
  // [the shortcut sentence, the cover with description, rows and features, the links]
  const change = (self: any, ret: any) => {
    try {
      const titleId = titleOf(self?.props?.overview?.appid);
      const children = ret?.props?.children;
      if (!on || !titleId || self.props?.concise || !Array.isArray(children)) return ret;
      const main = children[1]?.props?.children;
      if (!Array.isArray(main) || main.length < 3) throw new Error("unexpected layout");
      children[0] = null;
      main[1] = <Description key="kytyps5-native-description" looks={looks} titleId={titleId} />;
      main[2] = <Details key="kytyps5-native-details" looks={looks} titleId={titleId} />;
    } catch (e) {
      if (!failed) console.error("KytyPS5-Native: Game Info", e);
      failed = true;
    }
    return ret;
  };
  // The class is a MobX observer: on an instance's first render, the class's render (MobX's) defines
  // the instance's own with Object.defineProperty, read-only and not configurable, and every later
  // render calls that one. For a Kyty game, Object.defineProperty is wrapped for that one call, so the
  // render it defines on this instance is wrapped too; everything else passes through unchanged.
  const proto = body.prototype;
  const first = proto.render;
  const define = Object.defineProperty;
  const render = function (this: any, ...args: any[]) {
    const self = this;
    if (!on || !titleOf(self?.props?.overview?.appid) || Object.prototype.hasOwnProperty.call(self, "render"))
      return first.apply(self, args);
    Object.defineProperty = function (target: any, key: PropertyKey, desc: PropertyDescriptor) {
      if (target === self && key === "render" && typeof desc?.value === "function") {
        const own = desc.value;
        desc = {
          ...desc,
          value: function (this: any, ...a: any[]) {
            return change(this, own.apply(this, a));
          },
        };
      }
      return define(target, key, desc);
    } as typeof Object.defineProperty;
    try {
      return first.apply(self, args);
    } finally {
      Object.defineProperty = define;
    }
  };
  proto.render = render;
  return () => {
    on = false;
    if (proto.render === render) proto.render = first;
  };
}
