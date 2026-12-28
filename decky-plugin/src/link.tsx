// The devices that KytyLink's apps are paired as: who may connect, "Unpair", and "New devices": whether they may ask for a code. While a game runs it answers,
// and the code is on the TV; else the backend has both from their files.
import { DialogControlsSection, DialogControlsSectionHeader, Field, ToggleField } from "@decky/ui";
import { useEffect, useRef, useState } from "react";
import { Link, LinkedDevice, getLink, linkAllow, linkTurnAway, linkUnpair, toast } from "./api";
import { Screen, Scroll } from "./page";
import { Action, confirm } from "./setup";

export const seenText = (d: LinkedDevice) =>
  d.connected ? "Connected" : d.days < 0 ? "-" : d.days === 0 ? "Today" : d.days === 1 ? "Yesterday" : `${d.days} days ago`;
const nameOf = (name: string) => name || "No name";

const clockText = (s: number) => {
  const t = new Date(s * 1000);
  return [t.getHours(), t.getMinutes()].map((n) => String(n).padStart(2, "0")).join(":");
};
const MAY = { allowed: "Allowed", blocked: "Blocked", locked: "Locked", full: "List full" };
const mayText = (link: Link) => (link.may ? MAY[link.may] : "-") + (link.may === "locked" && link.until ? ` until ${clockText(link.until)}` : "");

export function LinkRows({ link, busy, act }: { link: Link; busy: boolean; act: (work: () => Promise<Link>) => void }) {
  return (
    <>
      <DialogControlsSection>
        <ToggleField
          label="New devices"
          description={mayText(link)}
          checked={link.may !== null && link.may !== "blocked"} // (locked or full: it was allowed)
          disabled={busy || (link.may !== "allowed" && link.may !== "blocked")}
          onChange={(on) => act(() => linkAllow(on))}
        />
        {link.asks !== null && (
          <Action label="Code on the TV" description={nameOf(link.asks)} button="Turn away" disabled={busy} onClick={() => act(linkTurnAway)} />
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
            <Action
              key={d.id}
              label={nameOf(d.name)}
              description={seenText(d)}
              button="Unpair"
              disabled={busy}
              onClick={() => confirm("Unpair?", nameOf(d.name), "Unpair", () => act(() => linkUnpair(d.id)))}
            />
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
