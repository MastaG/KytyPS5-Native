// KytyPS5-Native itself: where it comes from, its version, the release channel, install, updates,
// the previous version and the kernel config. Shown on the plugin page's Setup tab; the side panel
// only shows what needs doing (setupNeeds) and links here. Releases are looked for only when asked.
import { ConfirmModal, DialogButton, DropdownItem, Field, showModal } from "@decky/ui";
import {
  Channel,
  KernelItem,
  PluginView,
  Release,
  State,
  installKyty,
  kernelApply,
  kernelRevert,
  latestRelease,
  pretty,
  reboot,
  rollbackKyty,
  setChannel,
  short,
  tagChannel,
  toast,
  updatePlugin,
} from "./api";

export const confirm = (title: string, text: string, ok: string, action: () => void) =>
  showModal(<ConfirmModal strTitle={title} strDescription={text} strOKButtonText={ok} onOK={action} />);

// A row with its action on a button at the right.
export function Action(props: { label: string; description?: string; button: string; disabled?: boolean; onClick: () => void }) {
  return (
    <Field label={props.label} description={props.description} childrenContainerWidth="fixed">
      <DialogButton disabled={props.disabled} onClick={props.onClick} style={{ minWidth: "11em" }}>
        {props.button}
      </DialogButton>
    </Field>
  );
}

// The AppImage's and the package's Kyty update on their own: only the plugin's own install is
// updated or rolled back here.
const kytyUpdate = (state: State, release: Release | null) =>
  state.kyty_source === "plugin" && !!release?.kyty_url && release.tag !== state.kyty_version;
const pluginUpdate = (state: State, release: Release | null) =>
  !!release?.plugin_url && !!state.plugin_release && !state.plugin_local && release.tag !== state.plugin_release;

// The version shown: the folder's VERSION while the program is that version's, else the program's own build.
export function kytyVersion(state: State): string {
  if (!state.kyty_installed) return "Not installed";
  const b = state.kyty_build;
  const hash = /([0-9a-f]{7,})$/.exec(state.kyty_version)?.[1] ?? "";
  if (!b || (b.tag && b.tag === state.kyty_version) || (b.hash && hash && (hash.startsWith(b.hash) || b.hash.startsWith(hash))))
    return pretty(state.kyty_version) || "Installed";
  const [y, m, d] = b.date.split("-");
  return b.tag ? pretty(b.tag) : `Build ${b.hash.slice(0, 9)}${b.dirty ? ", modified" : ""} · ${d}.${m}.${y.slice(2)}`;
}

// Said when the program is not the one its folder's VERSION names.
export function kytyReplaced(state: State): string {
  const b = state.kyty_build;
  if (!b || kytyVersion(state) === (pretty(state.kyty_version) || "Installed")) return "";
  return `Put in by hand over ${pretty(state.kyty_version) || state.kyty_version || "the copied version"}`;
}

export function kytyFrom(state: State): string {
  return state.kyty_source === "appimage"
    ? "From the AppImage, which updates it"
    : state.kyty_source === "package"
      ? "From the kytyps5-native-git package (pacman updates it)"
      : state.kyty_installed
        ? `Installed by this plugin${tagChannel(state.kyty_version) ? `, ${tagChannel(state.kyty_version)} channel` : ""}`
        : "Not installed";
}

export function modeText(state: State): string {
  return !state.ps5_apu ? "Vulkan path (native mode needs the PS5's APU)" : state.helper ? "Native mode, root helper running" : "Root helper not running";
}

const kernelText = (it: KernelItem) =>
  it.reverting ? "on until reboot" : it.ok ? "on" : it.pending ? "after reboot" : it.configured ? `set to ${it.configured}` : "off";

// What the side panel points out: [what, why], in the order to do them.
export function setupNeeds(state: State): [string, string][] {
  const needs: [string, string][] = [];
  if (!state.kyty_installed) needs.push(["Install KytyPS5-Native", "Nothing to start the games with yet"]);
  if (state.ps5_apu && state.kernel.reboot) needs.push(["Reboot", "For the new kernel config"]);
  else if (state.ps5_apu && state.kernel.method !== "unsupported" && !state.kernel.all_ok)
    needs.push(["Kernel config", "The recommended config is off"]);
  return needs;
}

export function SetupRows({ view, state }: { view: PluginView; state: State }) {
  const { release, setRelease, busy, run } = view;
  const own = state.kyty_source === "plugin" || !state.kyty_installed;
  const kyty = kytyUpdate(state, release);
  const plugin = pluginUpdate(state, release);

  const install = () =>
    run("Installing KytyPS5-Native", async () => {
      const rel = release?.kyty_url ? release : await latestRelease();
      setRelease(rel);
      if (!rel.kyty_url) {
        toast(rel.error ? `No connection to GitHub: ${rel.error}` : "No release to install");
        return;
      }
      const r = await installKyty(rel.kyty_url, rel.tag);
      toast(r.ok ? `Installed ${short(rel.tag)}` : r.log || "failed");
    });

  const update = () =>
    run("Update", async () => {
      if (kyty) {
        const r = await installKyty(release!.kyty_url!, release!.tag);
        if (!r.ok) {
          toast(r.log || "failed");
          return;
        }
        toast(`${pretty(release!.tag, true)} installed`);
      }
      if (plugin) await updatePlugin(release!);
    });

  const check = () =>
    run("Check", async () => {
      const r = await latestRelease();
      setRelease(r);
      const k = kytyUpdate(state, r);
      const p = pluginUpdate(state, r);
      toast(r.error ? `No connection to GitHub: ${r.error}` : k || p ? `${pretty(r.tag, true)} is out` : "Up to date");
    });

  const kernelRow = () => {
    if (!state.ps5_apu) return null;
    const k = state.kernel;
    const now = k.items.map((it) => `${it.label} ${kernelText(it)}`).join(", ");
    if (k.method === "unsupported")
      return <Field label="Kernel config" description="Not supported on this OS: set it by hand (README)" focusable />;
    if (k.reboot)
      return (
        <Action
          label="Kernel config"
          description="Changed: reboot to use it"
          button="Reboot"
          onClick={() => confirm("Reboot", "Reboot now for the kernel config to take effect?", "Reboot", () => reboot())}
        />
      );
    if (!k.all_ok)
      return (
        <Action
          label="Kernel config"
          description={`The recommended config is off. Now: ${now}`}
          button="Apply"
          disabled={!!busy}
          onClick={() =>
            confirm(
              "Recommended kernel config",
              "Kernel options only, the kernel stays the same: GTT 14 GiB (ttm.pages_limit, big games need it) and " +
                "amdgpu sched_policy=2 vm_update_mode=0 cwsr_enable=0 (the GPU queues PS5 games use). " +
                `Now: ${now}. ` +
                (k.method === "rpm-ostree"
                  ? "Set as kernel arguments with rpm-ostree kargs (a new deployment). "
                  : k.method === "limine"
                    ? "Set as kernel arguments in /etc/limine-entry-tool.d/kytyps5-native.conf, then limine-update. "
                    : "Files: /etc/default/grub.d/kytyps5-native.cfg, /etc/modprobe.d/kytyps5-native.conf. ") +
                "Takes effect after a reboot; Revert removes them.",
              "Apply",
              () =>
                run("Kernel", async () => {
                  const r = await kernelApply();
                  toast(r.ok ? ["Applied, reboot to use it", r.log].filter(Boolean).join(". ") : r.log || "failed");
                }),
            )
          }
        />
      );
    if (k.ours)
      return (
        <Action
          label="Kernel config"
          description="The recommended config is on, set by this plugin"
          button="Revert"
          disabled={!!busy}
          onClick={() =>
            confirm("Revert", "Remove the kernel options this plugin added (only those)? Takes effect after a reboot.", "Revert", () =>
              run("Kernel", async () => {
                const r = await kernelRevert();
                toast(r.ok ? ["Reverted, reboot to finish", r.log].filter(Boolean).join(". ") : r.log || "failed");
              }),
            )
          }
        />
      );
    return <Field label="Kernel config" description="The recommended config is on (set by hand)" focusable />;
  };

  return (
    <>
      <Field
        label="KytyPS5-Native"
        description={
          <>
            <div>{kytyVersion(state)}</div>
            <div>{[kytyFrom(state), kytyReplaced(state), modeText(state)].filter(Boolean).join(". ")}</div>
          </>
        }
        focusable
      />
      {own && (
        <DropdownItem
          label="Release channel"
          description="Stable: the latest release. Nightly: builds of the development branch"
          disabled={!!busy}
          rgOptions={(["stable", "nightly"] as Channel[]).map((c) => ({ data: c, label: c }))}
          selectedOption={release?.channel ?? state.channel}
          onChange={(option) =>
            run("Channel", async () => {
              const r = await setChannel(option.data);
              setRelease(r);
              if (r.error) toast(`No ${option.data} release: ${r.error}`);
            })
          }
        />
      )}
      {!state.kyty_installed ? (
        <Action
          label="Install"
          description="The latest release of the channel, from GitHub"
          button={busy === "Installing KytyPS5-Native" ? "Installing..." : "Install"}
          disabled={!!busy || state.game_running}
          onClick={install}
        />
      ) : state.plugin_local && state.kyty_source !== "plugin" ? (
        <Field
          label="Updates"
          description={`Nothing to update here: Kyty comes from ${state.kyty_source === "package" ? "the package (pacman updates it)" : "the AppImage"}, and this plugin is a local build (${state.plugin_release}), which GitHub's releases would replace`}
          focusable
        />
      ) : (
        <Action
          label="Updates"
          description={
            kyty || plugin
              ? `${pretty(release!.tag, true)} is out`
              : release && !release.error
                ? "Up to date"
                : state.kyty_source === "plugin"
                  ? state.plugin_local
                    ? `Kyty only, looked for when asked; this plugin is a local build (${state.plugin_release})`
                    : "Looked for only when asked"
                  : "This plugin's own: Kyty itself updates with its source"
          }
          button={busy === "Update" ? "Updating..." : busy === "Check" ? "Checking..." : kyty || plugin ? "Update" : "Check"}
          disabled={!!busy || ((kyty || plugin) && state.game_running)}
          onClick={kyty || plugin ? update : check}
        />
      )}
      {state.kyty_source === "plugin" && (
        <Action
          label="Previous version"
          description={state.kyty_previous ? `Back to ${pretty(state.kyty_previous, true)}` : "No previous version kept yet"}
          button={busy === "Rollback" ? "Restoring..." : "Go back"}
          disabled={!!busy || !state.kyty_previous || state.game_running}
          onClick={() =>
            confirm(
              "Previous version",
              `Go back to ${pretty(state.kyty_previous, true)}? The one installed now (${pretty(state.kyty_version, true)}) is kept as the previous.`,
              "Go back",
              () =>
                run("Rollback", async () => {
                  const r = await rollbackKyty();
                  toast(r.ok ? `${pretty(r.tag || state.kyty_previous, true)} restored` : r.log || "failed");
                  setRelease(await latestRelease());
                }),
            )
          }
        />
      )}
      {release?.error && <Field label="No connection to GitHub" description={release.error} focusable />}
      {kernelRow()}
    </>
  );
}
