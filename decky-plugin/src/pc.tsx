// This PC: what the system has of what PS5 games need (the AppImage's --doctor, read by the backend), with one
// button that sets up what the plugin can (kernel config, vm.max_map_count, zswap's shrinker, the group render,
// the GPU helper) and one that undoes only what it set up. The rest says what to do (BIOS, by hand).
import { Field } from "@decky/ui";
import { useEffect, useState } from "react";
import { Pc, PcCheck, PluginView, State, getPc, pcSetup, pcUndo, reboot, toast } from "./api";
import { Action, confirm } from "./setup";

const MARK: Record<PcCheck["state"], string> = { ok: "✓", warn: "!", fail: "✗", reboot: "↻" };
const HOW: Record<string, string> = { bios: " (BIOS)", hand: " (by hand)" };

export function PcRows({ view, state }: { view: PluginView; state: State }) {
  const { busy, run } = view;
  const [pc, setPc] = useState<Pc | null>(null);
  const load = async () => setPc(await getPc());
  useEffect(() => {
    load();
  }, [state.kernel.reboot, state.helper]);
  if (!state.ps5_apu) return null;
  if (!pc) return <Field label="This PC" description="Checking..." />;

  const todo = pc.checks.filter((c) => c.state !== "ok" && c.fix === "auto");
  const bad = pc.checks.filter((c) => c.state !== "ok");
  const summary = bad.length ? `${pc.checks.length - bad.length} of ${pc.checks.length} fine` : "Everything is fine";
  const setup = () =>
    confirm(
      "Set up this PC",
      "Changes: " +
        todo.map((c) => c.label).join(", ") +
        ". Files under /etc/sysctl.d, /etc/tmpfiles.d, /etc/modprobe.d or the boot loader's config, the group " +
        "render, the kyty-lodhw service. Undo removes only what this sets up. Some of it takes a reboot.",
      "Set up",
      () =>
        run("This PC", async () => {
          const r = await pcSetup();
          toast(r.ok ? r.log || "Done" : `Not all done: ${r.log}`);
          await load();
        }),
    );
  const undo = () =>
    confirm("Undo", "Remove what this plugin set up on this PC (only that)? Some of it takes a reboot.", "Undo", () =>
      run("This PC", async () => {
        const r = await pcUndo();
        toast(r.ok ? r.log || "Done" : `Not all undone: ${r.log}`);
        await load();
      }),
    );

  return (
    <>
      {pc.reboot ? (
        <Action
          label="This PC"
          description={`${summary}. Set up: reboot to use it`}
          button="Reboot"
          disabled={!!busy || state.game_running}
          onClick={() => confirm("Reboot", "Reboot now for the changes to take effect?", "Reboot", () => reboot())}
        />
      ) : todo.length ? (
        <Action
          label="This PC"
          description={`${summary}. The plugin can set up: ${todo.map((c) => c.label).join(", ")}`}
          button={busy === "This PC" ? "Working..." : "Set up"}
          disabled={!!busy || state.game_running}
          onClick={setup}
        />
      ) : (
        <Field label="This PC" description={summary} focusable />
      )}
      {pc.checks.map((c) => (
        <Field
          key={c.key}
          label={`${MARK[c.state]}  ${c.label}`}
          description={c.detail + (c.state !== "ok" ? HOW[c.fix] || "" : "")}
          focusable
          bottomSeparator="none"
        />
      ))}
      {pc.undo && (
        <Action
          label="Undo"
          description="Remove what this plugin set up on this PC"
          button="Undo"
          disabled={!!busy || state.game_running}
          onClick={undo}
        />
      )}
    </>
  );
}
