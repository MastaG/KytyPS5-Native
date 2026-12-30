// The devices that KytyLink's apps are paired as: who may connect, "Unpair", who may start games, and "New devices": whether they may ask for a code.
// Kyty's service answers, or a game that runs; else the backend has it from their files. And the code itself, wherever Steam is (watchLink).
import {
  DialogButton,
  DialogControlsSection,
  DialogControlsSectionHeader,
  Field,
  Focusable,
  ModalRoot,
  PanelSectionRow,
  Router,
  ShowModalResult,
  ToggleField,
  showModal,
} from "@decky/ui";
import { toaster } from "@decky/api";
import { Fragment, useEffect, useRef, useState } from "react";
import { FaPlaystation } from "react-icons/fa";
import { Link, LinkedDevice, getLink, linkAllow, linkStarts, linkSteam, linkTurnAway, linkUnpair, linkWatch, toast } from "./api";
import { Screen, Scroll } from "./page";
import { openLink } from "./routes";
import { Action, confirm } from "./setup";
import { Watcher } from "./watcher";

export const seenText = (d: LinkedDevice) =>
  d.connected ? "Connected" : d.days < 0 ? "-" : d.days === 0 ? "Today" : d.days === 1 ? "Yesterday" : `${d.days} days ago`;
const nameOf = (name: string) => name || "No name";
const spaced = (code: string) => `${code.slice(0, 3)} ${code.slice(3)}`;

const watcher = new Watcher((name, what) => toast(`${nameOf(name)}: ${what}`, "KytyLink: Steam"));

// The device that sees Steam now, by its name; null: none.
export function useWatcher(): string | null {
  const [name, setName] = useState(watcher.now);
  useEffect(() => watcher.watch(setName), []);
  return name;
}

// The plugin's icon in Decky's list: another colour for as long as somebody sees Steam from elsewhere.
export function LinkIcon() {
  return <FaPlaystation color={useWatcher() === null ? undefined : "#ffb000"} />;
}

// And in the side panel, first of all.
export function WatcherRow() {
  const name = useWatcher();
  if (name === null) return null;
  return (
    <PanelSectionRow>
      <Field label="Sees Steam now" description={nameOf(name)} icon={<FaPlaystation color="#ffb000" />} onActivate={openLink} onClick={openLink} focusable />
    </PanelSectionRow>
  );
}

// The code has a place and a look of its own: the name under it is what the device calls itself, and it could be digits as well.
function CodeModal({ code, name, closeModal }: { code: string; name: string; closeModal?: () => void }) {
  const end = (work: () => Promise<Link>) => {
    closeModal?.();
    work()
      .then((r) => r.ok || toast(r.log || "failed", "KytyLink"))
      .catch((e) => toast(String(e), "KytyLink"));
  };
  return (
    <ModalRoot onCancel={closeModal} closeModal={closeModal}>
      <div style={{ textAlign: "center" }}>
        <div>KytyLink</div>
        <div style={{ fontSize: "4em", lineHeight: 1.4, fontWeight: "bold", fontVariantNumeric: "tabular-nums" }}>{spaced(code)}</div>
        <div style={{ opacity: 0.7, overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }}>{name}</div>
      </div>
      <Focusable style={{ display: "flex", gap: "0.5em", marginTop: "1.5em" }}>
        <DialogButton onClick={closeModal}>Close</DialogButton>
        <DialogButton onClick={() => end(linkTurnAway)}>Turn away</DialogButton>
        <DialogButton onClick={() => end(() => linkAllow(false))}>Block new devices</DialogButton>
      </Focusable>
    </ModalRoot>
  );
}

// Shows each code for as long as it counts, and says when Kyty has blocked new devices. As long as it asks, Kyty knows that there is somebody who does.
// Returns what ends it.
export function watchLink(): () => void {
  let on = true;
  let seen = 0;
  let shown = "";
  let modal: ShowModalResult | undefined;
  const show = (code: string, name: string) => {
    const what = code && `${code} ${name}`;
    if (what === shown) return;
    shown = what;
    modal?.Close();
    modal = code ? showModal(<CodeModal code={code} name={name} />) : undefined;
    // Steam's pages are behind a game.
    if (code && Router.MainRunningApp) toaster.toast({ title: `KytyLink: ${spaced(code)}`, body: name, duration: 20000, critical: true, onClick: openLink });
  };
  const ask = async () => {
    while (on) {
      try {
        const now = await linkWatch(seen);
        if (!on) return;
        seen = now.number;
        show(now.code ?? "", nameOf(now.asks ?? ""));
        watcher.seen(now.seen_by);
        if (now.blocked) toast("New devices: Blocked", "KytyLink");
      } catch (e) {
        show("", "");
        console.error("KytyPS5-Native: KytyLink", e);
        await new Promise((r) => setTimeout(r, 2000));
      }
    }
  };
  ask();
  return () => {
    on = false;
    watcher.end();
    show("", "");
  };
}

const MAY = { allowed: "Allowed", blocked: "Blocked", full: "List full" };

export function LinkRows({ link, busy, act }: { link: Link; busy: boolean; act: (work: () => Promise<Link>) => void }) {
  return (
    <>
      <DialogControlsSection>
        <ToggleField
          label="New devices"
          description={link.may ? MAY[link.may] : "-"}
          checked={link.may !== null && link.may !== "blocked"} // (full: it was allowed)
          disabled={busy || (link.may !== "allowed" && link.may !== "blocked")}
          onChange={(on) => act(() => linkAllow(on))}
        />
        {link.asks !== null && (
          <Action label={link.code ? `Code ${spaced(link.code)}` : "Code on the TV"} description={nameOf(link.asks)} button="Turn away" disabled={busy} onClick={() => act(linkTurnAway)} />
        )}
        {link.service && (
          <ToggleField
            label="Steam"
            description={link.steam === null ? "Not in this Kyty" : typeof link.seen_by === "string" ? `Connected: ${nameOf(link.seen_by)}` : "Linked devices get all of Steam: games, shop, power off"}
            checked={link.steam === true}
            disabled={busy || typeof link.steam !== "boolean"}
            onChange={(on) => act(() => linkSteam(on))}
          />
        )}
      </DialogControlsSection>
      <DialogControlsSection>
        <DialogControlsSectionHeader>Linked devices</DialogControlsSectionHeader>
        {!link.saved && <Field label="Unpair not saved" focusable />}
        {link.error ? (
          <Field label="List unusable" description={link.error} focusable />
        ) : (
          link.devices.length === 0 && <Field label="No devices" focusable />
        )}
        {link.devices.map((d) =>
          d.id ? (
            <Fragment key={d.id}>
              <Action
                label={nameOf(d.name)}
                description={seenText(d)}
                button="Unpair"
                disabled={busy}
                onClick={() => confirm("Unpair?", nameOf(d.name), "Unpair", () => act(() => linkUnpair(d.id)))}
              />
              {link.service && (
                <ToggleField
                  label="Can start games"
                  indentLevel={1}
                  checked={d.starts === true}
                  disabled={busy || d.starts === null}
                  onChange={(on) => act(() => linkStarts(d.id, on))}
                />
              )}
            </Fragment>
          ) : (
            <Field key="secret" label={nameOf(d.name)} description="Connected by the secret file" focusable />
          ),
        )}
      </DialogControlsSection>
    </>
  );
}

export function LinkPage() {
  const [link, setLink] = useState<Link | null>(null);
  const [busy, setBusy] = useState(false);
  // What was asked before an action must not take the place of what that has answered.
  const turn = useRef(0);
  const load = async () => {
    const mine = turn.current;
    const now = await getLink();
    if (mine === turn.current) setLink(now);
  };
  useEffect(() => {
    load();
    const timer = setInterval(load, 2000);
    return () => clearInterval(timer);
  }, []);
  const act = async (work: () => Promise<Link>) => {
    turn.current++;
    setBusy(true);
    try {
      const r = await work();
      if (r.ok) setLink(r);
      else toast(r.log || "failed", "KytyLink");
    } catch (e) {
      toast(String(e), "KytyLink");
    }
    turn.current++;
    setBusy(false);
    load();
  };
  return (
    <Screen>
      <Scroll>{link ? <LinkRows link={link} busy={busy} act={act} /> : <Field label="Loading..." />}</Scroll>
    </Screen>
  );
}
