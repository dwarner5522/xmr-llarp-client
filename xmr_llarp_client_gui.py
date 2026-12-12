#!/usr/bin/env python3
"""XMR LLARP Client: the window. "You're connected while this computer mines."

It controls the same supervisor as the xmr-llarp-client CLI, so either can start or stop
it. It never mines before the user has agreed to, and it shows plainly that pausing
ends access."""

import os
import sys
import threading
from pathlib import Path

import gi

gi.require_version("Gtk", "3.0")
gi.require_version("Gdk", "3.0")
from gi.repository import Gdk, GLib, Gtk  # noqa: E402

sys.path.insert(0, str(Path(__file__).resolve().parent))
from xmrclient import __version__  # noqa: E402
from xmrclient.bootstrap import BootstrapError, import_file  # noqa: E402
from xmrclient.client import CONSENT_TEXT, ClientError, Control, read_json  # noqa: E402
from xmrclient.router import grant_command, has_net_caps  # noqa: E402
from xmrclient.settings import Settings, SettingsError  # noqa: E402

REFRESH = 2  # seconds

# LLARP Control's palette, with Monero orange for mining
THEME_CSS = b"""
window, .background, dialog { background-color: #191919; color: #e4e8e2; }
label { color: #e4e8e2; }
label.brand { color: #6fb34c; font-size: 20px; font-weight: 800; letter-spacing: 3px; }
label.big { font-size: 24px; font-weight: 700; }
label.good { color: #86cf5f; }
label.bad { color: #e5735f; }
label.mining { color: #ff8a3d; }
label.dim { color: #8e968c; }
button { background-image: none; background-color: #2a2b29; border-color: #3a3c38; color: #e4e8e2;
         text-shadow: none; box-shadow: none; }
button:hover { background-color: #34362f; }
button label { color: #e4e8e2; }
entry, spinbutton { background-color: #111211; color: #e4e8e2; border-color: #3a3c38; }
checkbutton label { color: #e4e8e2; }
"""


def rate(h):
    return f"{h / 1000:.2f} kH/s" if h >= 1000 else f"{h:.0f} H/s"


class Window(Gtk.Window):
    def __init__(self):
        super().__init__(title="XMR LLARP Client")
        self.set_default_size(560, 520)
        self.set_border_width(16)
        self.settings = Settings()
        self.ctl = Control(self.settings)

        box = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=10)
        self.add(box)
        brand = Gtk.Label(label="XMR LLARP CLIENT", xalign=0)
        brand.get_style_context().add_class("brand")
        box.pack_start(brand, False, False, 0)
        note = Gtk.Label(label="You're connected while this computer mines.", xalign=0)
        note.get_style_context().add_class("dim")
        box.pack_start(note, False, False, 0)

        self.headline = Gtk.Label(xalign=0)
        self.headline.get_style_context().add_class("big")
        box.pack_start(self.headline, False, False, 6)
        self.detail = Gtk.Label(xalign=0, wrap=True)
        box.pack_start(self.detail, False, False, 0)

        grid = Gtk.Grid(column_spacing=16, row_spacing=4)
        self.values = {}
        for row, (key, title) in enumerate((("hashrate", "Mining"), ("shares", "Pseudo-shares"),
                                            ("lease", "Access if mining stops"), ("leases", "Leases"),
                                            ("edge", "Edge"), ("gateway", "Gateway"))):
            t = Gtk.Label(label=title, xalign=0)
            t.get_style_context().add_class("dim")
            v = Gtk.Label(xalign=0, selectable=key in ("edge", "gateway"))
            v.set_can_focus(False)
            grid.attach(t, 0, row, 1, 1)
            grid.attach(v, 1, row, 1, 1)
            self.values[key] = v
        self.values["hashrate"].get_style_context().add_class("mining")
        box.pack_start(grid, False, False, 6)

        buttons = Gtk.Box(spacing=8)
        self.start_btn = Gtk.Button(label="Connect (start mining)")
        self.start_btn.connect("clicked", self.on_start)
        self.pause_btn = Gtk.Button(label="Pause mining")
        self.pause_btn.connect("clicked", self.on_pause)
        buttons.pack_start(self.start_btn, False, False, 0)
        buttons.pack_start(self.pause_btn, False, False, 0)
        box.pack_start(buttons, False, False, 6)

        # llarpd needs a one-time capability to create its network interface
        self.caps_box = Gtk.Box(spacing=8)
        caps_note = Gtk.Label(label="The router needs permission to create its network interface (once).",
                              xalign=0, wrap=True)
        caps_note.get_style_context().add_class("bad")
        self.caps_btn = Gtk.Button(label="Allow network access")
        self.caps_btn.connect("clicked", self.on_grant)
        self.caps_box.pack_start(caps_note, True, True, 0)
        self.caps_box.pack_start(self.caps_btn, False, False, 0)
        box.pack_start(self.caps_box, False, False, 0)

        box.pack_start(Gtk.Separator(), False, False, 6)
        box.pack_start(self._settings_grid(), False, False, 0)
        ver = Gtk.Label(label=f"v{__version__}", xalign=1)
        ver.get_style_context().add_class("dim")
        box.pack_end(ver, False, False, 0)

        self.paused = bool((read_json(self.ctl.home / "control.json", {}) or {}).get("paused"))
        self.refresh()
        GLib.timeout_add_seconds(REFRESH, self.refresh)

    def _settings_grid(self):
        g = Gtk.Grid(column_spacing=12, row_spacing=6)
        s = self.settings
        self.mode = Gtk.ComboBoxText()
        self.mode.append("fast", "Fast (2 GB of memory)")
        self.mode.append("light", "Light (256 MB, about 10x slower)")
        self.mode.set_active_id(s["mode"])
        self.cpu = Gtk.SpinButton.new_with_range(1, 100, 5)
        self.cpu.set_value(s["cpu_percent"])
        self.threads = Gtk.SpinButton.new_with_range(0, 256, 1)
        self.threads.set_value(s["threads"])
        self.battery = Gtk.CheckButton(label="Pause on battery (pausing ends access)")
        self.battery.set_active(s["pause_on_battery"])
        self.ledger = Gtk.Entry(text=s["ledger_rpc"], placeholder_text="http://<ledger node>:26667")
        # the bootstrap file: from the snode's page (Router -> Download bootstrap file)
        self.boot = Gtk.FileChooserButton(title="Choose the bootstrap file from your snode's page")
        flt = Gtk.FileFilter()
        flt.set_name("Bootstrap files (*.signed)")
        flt.add_pattern("*.signed")
        self.boot.add_filter(flt)
        every = Gtk.FileFilter()
        every.set_name("All files")
        every.add_pattern("*")
        self.boot.add_filter(every)
        self.boot_info = Gtk.Label(xalign=0, wrap=True, max_width_chars=48)
        self.boot_info.get_style_context().add_class("dim")
        self.show_bootstrap()
        boot = Gtk.Box(orientation=Gtk.Orientation.VERTICAL, spacing=2)
        boot.pack_start(self.boot, False, False, 0)
        boot.pack_start(self.boot_info, False, False, 0)
        rows = (("Mining mode", self.mode), ("CPU share (%)", self.cpu), ("Threads (0 = use the CPU share)", self.threads),
                ("", self.battery), ("Ledger RPC", self.ledger), ("Bootstrap file", boot))
        for i, (title, w) in enumerate(rows):
            g.attach(Gtk.Label(label=title, xalign=0), 0, i, 1, 1)
            g.attach(w, 1, i, 1, 1)
        save = Gtk.Button(label="Save settings")
        save.connect("clicked", self.on_save)
        g.attach(save, 1, len(rows), 1, 1)
        self.saved = Gtk.Label(xalign=0)
        self.saved.get_style_context().add_class("dim")
        g.attach(self.saved, 0, len(rows), 1, 1)
        return g

    def show_bootstrap(self):
        files = self.settings["bootstrap"]
        if not files:
            self.boot_info.set_text("none yet: download it from your snode's page (Router → Download bootstrap file)")
            return
        try:
            from xmrclient.bootstrap import inspect

            addresses = [a for f in files for a in inspect(Path(f).read_bytes())]
            self.boot_info.set_text("routers: " + ", ".join(a[:12] + "….snode" for a in addresses))
        except (OSError, BootstrapError) as e:
            self.boot_info.set_text(f"the saved bootstrap file can't be used ({e}): choose it again")

    # ---- actions

    def on_save(self, _):
        s = self.settings
        try:
            s.set("mode", self.mode.get_active_id())
            s.set("cpu_percent", int(self.cpu.get_value()))
            s.set("threads", int(self.threads.get_value()))
            s.set("pause_on_battery", self.battery.get_active())
            s.set("ledger_rpc", self.ledger.get_text().strip())
            chosen = self.boot.get_filename()
            if chosen:
                copy, _ = import_file(chosen, s.home)
                s.set("bootstrap", [str(copy)])
            s.save()
            self.boot.unselect_all()
            self.show_bootstrap()
            self.saved.set_text("saved" + (": reconnect to apply" if self.ctl.pid() else ""))
        except (SettingsError, BootstrapError) as e:
            self.error(str(e))

    def on_start(self, _):
        if self.ctl.pid():
            self.background(self.ctl.stop)
            return
        if not self.settings["consent"] and not self.ask_consent():
            return
        self.background(self.ctl.start)

    def on_grant(self, _):
        import subprocess

        def grant():
            r = subprocess.run(grant_command(self.settings["llarpd"]), capture_output=True, text=True)
            if r.returncode not in (0, 126):  # 126: the user cancelled the password prompt
                raise ClientError(f"couldn't allow it: {r.stderr.strip() or r.returncode}. Run: sudo "
                                  + " ".join(grant_command(self.settings["llarpd"])[1:]))

        self.background(grant)

    def on_pause(self, _):
        self.paused = not self.paused
        self.ctl.set_paused(self.paused)
        self.refresh()

    def ask_consent(self):
        d = Gtk.MessageDialog(transient_for=self, modal=True, message_type=Gtk.MessageType.QUESTION,
                              buttons=Gtk.ButtonsType.NONE, text="Pay for access by mining?")
        d.format_secondary_text(CONSENT_TEXT)
        d.add_buttons("Not now", Gtk.ResponseType.CANCEL, "I agree: mine while connected", Gtk.ResponseType.OK)
        ok = d.run() == Gtk.ResponseType.OK
        d.destroy()
        if ok:
            self.settings["consent"] = True
            self.settings.save()
        return ok

    def background(self, fn):
        self.start_btn.set_sensitive(False)

        def work():
            err = None
            try:
                fn()
            except (ClientError, OSError) as e:
                err = str(e)
            GLib.idle_add(self.after_action, err)

        threading.Thread(target=work, daemon=True).start()

    def after_action(self, err):
        self.start_btn.set_sensitive(True)
        if err:
            self.error(err)
        self.refresh()

    def error(self, text):
        d = Gtk.MessageDialog(transient_for=self, modal=True, message_type=Gtk.MessageType.ERROR,
                              buttons=Gtk.ButtonsType.CLOSE, text=text)
        d.run()
        d.destroy()

    # ---- status

    def set_class(self, label, cls):
        ctx = label.get_style_context()
        for c in ("good", "bad", "mining"):
            ctx.remove_class(c)
        ctx.add_class(cls)

    def refresh(self):
        st = self.ctl.status()
        running = st["running"]
        need_caps = not running and os.geteuid() != 0 and not has_net_caps(self.settings["llarpd"])
        self.caps_box.set_visible(need_caps)
        self.start_btn.set_label("Disconnect" if running else "Connect (start mining)")
        self.pause_btn.set_sensitive(running)
        self.pause_btn.set_label("Resume mining" if self.paused else "Pause mining")
        v = self.values
        if not running:
            self.headline.set_text("Not connected")
            self.set_class(self.headline, "bad")
            self.detail.set_text(f"It stopped: {st['problem']}" if st.get("problem")
                                 else "Connecting starts mining. Nothing mines until you connect.")
            for k in v:
                v[k].set_text("—")
            return True
        if st.get("connected"):
            self.headline.set_text("Connected")
            self.set_class(self.headline, "good")
        else:
            self.headline.set_text("Connecting…" if "paused" not in (st.get("state") or "") else "Mining paused")
            self.set_class(self.headline, "bad" if "paused" in (st.get("state") or "") else "mining")
        detail = st.get("state") or ""
        if st.get("problem"):
            detail = f"Problem: {st['problem']}"
        elif "paused" in detail:
            detail = "Mining is paused, so access ends when the current lease runs out. Only mining gateways stay reachable."
        elif not st.get("connected"):
            detail = f"{detail}. The first lease comes after about half a lease period of mining."
        self.detail.set_text(detail)
        m = st.get("miner") or {}
        if m.get("running") and not m.get("starting"):
            v["hashrate"].set_text(f"{rate(m.get('hashrate_10s', 0))}  ({m.get('threads', '?')} threads, {m.get('mode')} mode)")
            v["shares"].set_text(f"{m.get('accepted', 0)} accepted, {m.get('rejected', 0)} rejected")
        else:
            v["hashrate"].set_text("starting…" if m.get("running") else "stopped")
            v["shares"].set_text("—")
        le = st.get("lease") or {}
        left = le.get("seconds_left", 0)
        v["lease"].set_text(f"{left // 60} min {left % 60:02d} s" if le.get("expiry") else "no lease yet")
        v["leases"].set_text(str(le.get("received", 0)) + (f"   ({le['note']})" if le.get("note") else ""))
        v["edge"].set_text(st.get("edge") or "—")
        v["gateway"].set_text(st.get("gateway") or "—")
        return True


def main():
    css = Gtk.CssProvider()
    css.load_from_data(THEME_CSS)
    Gtk.StyleContext.add_provider_for_screen(Gdk.Screen.get_default(), css, Gtk.STYLE_PROVIDER_PRIORITY_APPLICATION)
    w = Window()
    w.connect("destroy", Gtk.main_quit)
    w.show_all()
    w.refresh()  # hides what doesn't apply (show_all showed everything)
    w.start_btn.grab_focus()
    Gtk.main()


if __name__ == "__main__":
    main()
