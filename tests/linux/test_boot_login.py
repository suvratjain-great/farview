#!/usr/bin/env python3
"""Boot login setup, lock watchdog and fail-safe paths, against stubbed system tools."""

import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "linux/packaging/farview-boot-login"

STUBS = {
    "getent": 'echo "kim:x:${KIM_UID:-1000}:1000::/home/kim:/bin/bash"',
    "passwd": 'echo "kim $(cat "$S/pwstate" 2>/dev/null || echo P) 2026-01-01"',
    "gsettings": 'cat "$S/lockdown" 2>/dev/null || echo false',
    "gnome-shell": ":",
    "sleep": ":",
    "runuser": 'shift 3; exec "$@"',
    "systemctl": r'''
echo "systemctl $*" >>"$S/calls"
case "$*" in
  "show -p Id --value display-manager.service") cat "$S/dm_unit" ;;
  "restart "*) [ ! -e "$S/restart_fails" ] ;;
  "--user is-active "*) [ -e "$S/swaylock_active" ] ;;
esac''',
    "loginctl": r'''
echo "loginctl $*" >>"$S/calls"
case "$1" in
  list-sessions) for d in "$S"/sessions/*; do [ -d "$d" ] && echo "${d##*/} x x"; done ;;
  show-session) cat "$S/sessions/$2/$4" 2>/dev/null ;;
  terminate-session) [ -e "$S/terminate_fails" ] || rm -rf "$S/sessions/$2" ;;
  terminate-user) [ -e "$S/terminate_user_fails" ] || rm -rf "$S"/sessions/* ;;
esac
exit 0''',
    "busctl": r'''
echo "busctl $*" >>"$S/calls"
case "$*" in
  *" Lock") [ ! -e "$S/lock_fails" ] && : >"$S/screen_locked" ;;
  *" GetActive") if [ -e "$S/screen_locked" ]; then echo "b true"; else echo "b false"; fi ;;
esac''',
    "systemd-run": r'''
echo "systemd-run $*" >>"$S/calls"
[ ! -e "$S/lock_fails" ] && : >"$S/swaylock_active"''',
    "swaylock": ":",
}


class BootLoginTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        base = Path(self.tmp.name)
        self.root, self.state, self.bin = base / "root", base / "state", base / "bin"
        for d in (self.root, self.state / "sessions", self.bin):
            d.mkdir(parents=True)
        for name, body in STUBS.items():
            stub = self.bin / name
            stub.write_text(f"#!/bin/bash\n{body}\n")
            stub.chmod(0o755)
        self.self_path = self.put("usr/lib/farview/farview-boot-login", SCRIPT.read_text())
        self.self_path.chmod(0o755)
        self.env = {
            "PATH": f"{self.bin}:/usr/bin:/bin",
            "S": str(self.state),
            "FARVIEW_BOOT_ROOT": str(self.root),
            "FARVIEW_BOOT_POLLS": "3",
            "FARVIEW_BOOT_TRIES": "2",
            "HOME": "/home/kim",
        }
        self.put("etc/pam.d/swaylock", "auth include login\n")
        locker = self.put("usr/lib/x86_64-linux-gnu/libexec/kscreenlocker_greet", "#!/bin/sh\n")
        locker.chmod(0o755)
        for name in ("plasma", "sway"):
            exe = {"plasma": "startplasma-wayland", "sway": "sway"}[name]
            self.put(f"usr/share/wayland-sessions/{name}.desktop", f"[Desktop Entry]\nExec={exe}\n")

    def tearDown(self):
        self.tmp.cleanup()

    # helpers
    def put(self, rel, text):
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        return path

    def path(self, rel):
        return self.root / rel

    def flag(self, name, text=""):
        (self.state / name).write_text(text)

    def calls(self):
        f = self.state / "calls"
        return f.read_text() if f.exists() else ""

    def run_script(self, *args, ok=True):
        r = subprocess.run([str(self.self_path), *args], env=self.env, capture_output=True,
                           text=True, timeout=60)
        if ok is not None:
            self.assertEqual(r.returncode == 0, ok, f"{args}: {r.returncode}\n{r.stdout}{r.stderr}")
        return r

    def dm(self, unit):
        self.flag("dm_unit", unit + "\n")

    GDM_ORIGINAL = "# GDM\n[daemon]\n#  AutomaticLoginEnable = true\n\n[security]\n"

    def setup_gdm(self):
        self.dm("gdm.service")
        return self.put("etc/gdm3/custom.conf", self.GDM_ORIGINAL)

    def setup_sddm(self):
        self.dm("sddm.service")

    def setup_greetd(self):
        self.dm("greetd.service")
        return self.put("etc/greetd/config.toml",
                        '[terminal]\nvt = 1\n\n[default_session]\ncommand = "agreety"\n')

    def session(self, sid="2", service="gdm-autologin", type_="wayland", user="1000",
                cls="user", locked="yes"):
        d = self.state / "sessions" / sid
        d.mkdir()
        for key, value in {"User": user, "Service": service, "Type": type_, "Class": cls,
                           "State": "active", "LockedHint": locked}.items():
            (d / key).write_text(value + "\n")

    def assert_no_autologin(self):
        for rel in ("etc/gdm3/custom.conf", "etc/greetd/config.toml"):
            if self.path(rel).exists():
                self.assertNotIn("farview", self.path(rel).read_text())
        self.assertFalse(self.path("etc/sddm.conf.d/zz-farview-autologin.conf").exists())

    def done(self):
        return self.path("run/farview/boot-login.done").exists()

    # setup and removal
    def test_gdm_enable_and_disable_restore_the_file(self):
        conf = self.setup_gdm()
        out = self.run_script("enable", "--user", "kim").stdout
        self.assertIn("Full-disk encryption", out)
        self.assertIn("keyring", out)
        text = conf.read_text()
        self.assertIn("[daemon]\n# BEGIN farview-boot-login\nAutomaticLoginEnable=true\n"
                      "AutomaticLogin=kim\n", text)
        state = self.path("etc/farview/boot-login.conf").read_text()
        for line in ("UID=1000", "USER=kim", "DM=gdm", "METHOD=gnome"):
            self.assertIn(line + "\n", state)
        self.assertTrue(self.done(), "the boot that enables it must not be gated")
        dropin = self.path("etc/systemd/system/gdm.service.d/50-farview-boot-login.conf")
        self.assertIn("ExecStartPre=+/bin/sh -c '", dropin.read_text())
        self.assertNotRegex(dropin.read_text().split("sh -c", 1)[1], r"[$%]")
        self.run_script("enable", "--user", "kim", ok=False)
        self.assertIn("on for kim", self.run_script("status").stdout)

        self.run_script("disable")
        self.assertEqual(conf.read_text(), self.GDM_ORIGINAL)
        self.assertFalse(dropin.parent.exists())
        self.assertFalse(self.path("etc/farview/boot-login.conf").exists())
        self.assertIn("off", self.run_script("status").stdout)

    def test_gdm_without_daemon_section(self):
        self.dm("gdm.service")
        conf = self.put("etc/gdm3/daemon.conf", "[security]\n")
        self.run_script("enable", "--user", "kim")
        self.assertIn("# BEGIN farview-boot-login\n[daemon]\nAutomaticLoginEnable=true\n",
                      conf.read_text())
        self.run_script("disable")
        self.assertEqual(conf.read_text(), "[security]\n")

    def test_sddm_and_greetd(self):
        self.setup_sddm()
        self.run_script("enable", "--user", "kim", "--session", "plasma")
        auto = self.path("etc/sddm.conf.d/zz-farview-autologin.conf")
        self.assertEqual(auto.read_text(),
                         "[Autologin]\nUser=kim\nSession=plasma.desktop\nRelogin=false\n")
        self.run_script("disable")
        self.assertFalse(auto.exists())

        toml = self.setup_greetd()
        original = toml.read_text()
        self.run_script("enable", "--user", "kim", "--session", "sway")
        self.assertIn('[initial_session]\ncommand = "sway"\nuser = "kim"\n', toml.read_text())
        self.run_script("disable")
        self.assertEqual(toml.read_text(), original)

    def refused(self, *args, why):
        r = self.run_script("enable", "--user", "kim", *args, ok=False)
        self.assertIn(why, r.stderr)
        self.assert_no_autologin()
        self.assertFalse(self.path("etc/farview/boot-login.conf").exists())

    def test_refuses_when_locking_cannot_be_guaranteed(self):
        self.setup_gdm()
        self.flag("pwstate", "NP")
        self.refused(why="no usable password")
        (self.state / "pwstate").unlink()
        self.flag("lockdown", "true")
        self.refused(why="lock screen is disabled")
        (self.state / "lockdown").unlink()
        self.env["KIM_UID"] = "0"
        self.refused(why="system account or root")
        del self.env["KIM_UID"]
        self.put("var/lib/AccountsService/users/kim", "[User]\nSession=gnome-xorg\n")
        self.refused(why="cannot be locked reliably")

        self.setup_sddm()
        self.put("usr/share/wayland-sessions/gnome.desktop", "Exec=gnome-session\n")
        self.refused("--session", "gnome", why="only works under GDM")
        self.put("home/kim/.config/kscreenlockerrc", "[Daemon]\nRequirePassword=false\n")
        self.refused("--session", "plasma", why="without a password")
        (self.bin / "swaylock").unlink()
        if not shutil.which("swaylock"):
            self.refused("--session", "sway", why="swaylock is not installed")

        self.dm("lightdm.service")
        self.refused(why="unsupported display manager")

    def test_never_overwrites_an_existing_autologin(self):
        conf = self.setup_gdm()
        conf.write_text("[daemon]\nAutomaticLoginEnable=true\nAutomaticLogin=sam\n")
        r = self.run_script("enable", "--user", "kim", ok=False)
        self.assertIn("already has automatic-login", r.stderr)
        self.assertIn("AutomaticLogin=sam", conf.read_text())

        self.setup_sddm()
        self.put("etc/sddm.conf", "[Autologin]\nUser=sam\n")
        r = self.run_script("enable", "--user", "kim", "--session", "plasma", ok=False)
        self.assertIn("already has automatic-login", r.stderr)

    def test_disable_restores_a_greetd_file_without_a_final_newline(self):
        self.dm("greetd.service")
        conf = self.put("etc/greetd/config.toml", '[default_session]\ncommand = "agreety"')
        self.run_script("enable", "--user", "kim", "--session", "sway")
        self.assertIn("\n# BEGIN farview-boot-login\n", conf.read_text())
        self.run_script("disable")
        self.assertEqual(conf.read_text(), '[default_session]\ncommand = "agreety"\n')

    def test_disable_keeps_the_guard_when_the_file_cannot_be_edited(self):
        conf = self.setup_greetd()
        self.run_script("enable", "--user", "kim", "--session", "sway")
        sed = self.bin / "sed"
        sed.write_text('#!/bin/bash\n[ "$1" = -i ] && exit 1\nexec /usr/bin/sed "$@"\n')
        sed.chmod(0o755)
        self.run_script("disable", ok=False)
        self.assertIn("[initial_session]", conf.read_text())
        self.assertTrue(self.path("etc/farview/boot-login.conf").exists())
        self.assertTrue(self.path("etc/systemd/system/greetd.service.d").exists())

    def lose_markers(self, conf):
        conf.write_text("".join(l for l in conf.read_text().splitlines(True)
                                if "farview-boot-login" not in l))

    def test_autologin_that_lost_its_markers_is_never_left_unguarded(self):
        for setup, args in ((self.setup_gdm, []), (self.setup_greetd, ["--session", "sway"])):
            conf = setup()
            original = conf.read_text()
            self.run_script("enable", "--user", "kim", *args)
            self.lose_markers(conf)
            r = self.run_script("disable", ok=False)
            self.assertIn("still logs kim in automatically", r.stderr)
            self.assertTrue(self.path("etc/farview/boot-login.conf").exists())
            # A boot that cannot lock must not open the desktop to viewers either.
            self.flag("pwstate", "NP")
            self.run_script("preflight")
            self.assertFalse(self.done())
            (self.state / "pwstate").unlink()
            conf.write_text(original)
            self.run_script("disable")

    def test_kde_system_wide_passwordless_unlock_is_refused(self):
        self.setup_sddm()
        self.put("etc/xdg/kscreenlockerrc", "[Daemon]\nRequirePassword=false\n")
        self.refused("--session", "plasma", why="without a password")
        self.put("home/kim/.config/kscreenlockerrc", "[Daemon]\nRequirePassword=true\n")
        self.run_script("enable", "--user", "kim", "--session", "plasma")

    # boot-time behaviour
    def test_preflight_arms_the_watchdog(self):
        conf = self.setup_gdm()
        self.run_script("enable", "--user", "kim")
        self.run_script("preflight")
        self.assertFalse(self.done())
        self.assertIn("systemctl restart farview-boot-watchdog.service", self.calls())
        self.assertIn("AutomaticLogin=kim", conf.read_text())

    def test_preflight_removes_autologin_when_guard_is_unavailable(self):
        for break_it in (lambda: self.flag("restart_fails"), lambda: self.flag("lockdown", "true")):
            conf = self.setup_gdm()
            self.run_script("enable", "--user", "kim")
            break_it()
            self.run_script("preflight")
            self.assert_no_autologin()
            self.assertEqual(conf.read_text(), self.GDM_ORIGINAL)
            self.assertTrue(self.done())
            self.assertIn("automatic login was removed", self.run_script("status").stdout)
            self.run_script("disable")
            for name in ("restart_fails", "lockdown"):
                (self.state / name).unlink(missing_ok=True)

    def test_unit_removes_autologin_when_the_script_is_gone(self):
        for setup, args in ((self.setup_gdm, []), (self.setup_greetd, ["--session", "sway"]),
                            (self.setup_sddm, ["--session", "plasma"])):
            setup()
            self.run_script("enable", "--user", "kim", *args)
            unit = (self.state / "dm_unit").read_text().strip()
            text = self.path(f"etc/systemd/system/{unit}.d/50-farview-boot-login.conf").read_text()
            command = re.search(r"^ExecStartPre=\+/bin/sh -c '(.*)'$", text, re.M).group(1)
            self.run_script("preflight")
            saved = self.self_path.read_text()
            self.self_path.unlink()
            r = subprocess.run(["/bin/sh", "-c", command], env=self.env, capture_output=True,
                               text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assert_no_autologin()
            self.assertTrue(self.done())
            self.self_path.write_text(saved)
            self.self_path.chmod(0o755)
            self.run_script("disable")

    def boot(self, setup, args, service, type_="wayland"):
        setup()
        self.run_script("enable", "--user", "kim", *args)
        self.run_script("preflight")
        self.session(service=service, type_=type_)
        self.path("run/user/1000").mkdir(parents=True, exist_ok=True)
        self.path("run/user/1000/wayland-1").write_text("")

    def stamp(self):
        return self.path("run/user/1000/farview-boot-lock.ok").exists()

    def test_watchdog_locks_each_desktop(self):
        cases = (
            (self.setup_gdm, [], "gdm-autologin", "wayland", "org.gnome.ScreenSaver"),
            (self.setup_sddm, ["--session", "plasma"], "sddm-autologin", "wayland",
             "org.freedesktop.ScreenSaver"),
            (self.setup_greetd, ["--session", "sway"], "greetd", "tty",
             "WAYLAND_DISPLAY=wayland-1"),
        )
        for setup, args, service, type_, evidence in cases:
            with self.subTest(service=service):
                self.boot(setup, args, service, type_)
                self.run_script("watchdog")
                self.assertTrue(self.stamp())
                self.assertTrue(self.done())
                self.assertIn(evidence, self.calls())
                self.assertNotIn("terminate", self.calls())
                self.run_script("disable")
                shutil.rmtree(self.path("run"))
                shutil.rmtree(self.state / "sessions" / "2")
                for name in ("calls", "screen_locked", "swaylock_active"):
                    (self.state / name).unlink(missing_ok=True)

    def test_watchdog_ends_the_session_when_it_cannot_lock(self):
        for setup, args, service in ((self.setup_gdm, [], "gdm-autologin"),
                                     (self.setup_greetd, ["--session", "sway"], "greetd")):
            with self.subTest(service=service):
                self.boot(setup, args, service)
                self.flag("lock_fails")
                self.run_script("watchdog")
                self.assertIn("loginctl terminate-session 2", self.calls())
                self.assertFalse(self.stamp())
                self.assertFalse((self.state / "sessions" / "2").exists())
                self.assertTrue(self.done())
                self.run_script("disable")
                (self.state / "calls").unlink()

    def test_gnome_needs_logind_to_report_locked(self):
        self.setup_gdm()
        self.run_script("enable", "--user", "kim")
        self.run_script("preflight")
        self.session(locked="no")
        self.path("run/user/1000").mkdir(parents=True)
        self.run_script("watchdog")
        self.assertFalse(self.stamp())
        self.assertIn("terminate-session 2", self.calls())

    def test_session_that_cannot_be_ended_keeps_viewers_out(self):
        self.boot(self.setup_gdm, [], "gdm-autologin")
        for name in ("lock_fails", "terminate_fails", "terminate_user_fails"):
            self.flag(name)
        self.run_script("watchdog", ok=False)
        self.assertIn("loginctl terminate-user kim", self.calls())
        self.assertFalse(self.done())
        self.assertFalse(self.stamp())

    def test_password_login_is_left_alone(self):
        self.boot(self.setup_gdm, [], "gdm-password")
        self.run_script("watchdog")
        self.assertTrue(self.done())
        self.assertNotIn("busctl", self.calls())
        self.assertNotIn("terminate", self.calls())

    def test_other_sessions_are_ignored(self):
        self.setup_gdm()
        self.run_script("enable", "--user", "kim")
        self.run_script("preflight")
        self.session("3", service="sshd", type_="tty")
        self.session("4", service="gdm-launch-environment", user="120", cls="greeter")
        self.run_script("watchdog", ok=False)  # still waiting when the poll limit hits
        self.assertFalse(self.done())
        self.assertNotIn("terminate", self.calls())


if __name__ == "__main__":
    unittest.main()
