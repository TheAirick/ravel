#!/usr/bin/env python3
"""Offline negative controls for packaging and launcher boundaries."""
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
import tempfile
import unittest

from lib import ladybird_nightly
from lib.receive_artifacts import receive

ROOT = Path(__file__).resolve().parents[1]
BUILD = (ROOT / "scripts/build-release-assets.sh").read_text()


def section(source, start, end):
    i = source.index(start)
    return source[i:source.index(end, i)]


class Packaging(unittest.TestCase):
    def test_selector_relative_imports(self):
        shell = ROOT / "shell"
        cmake = (shell / "CMakeLists.txt").read_text()
        selector = section(cmake, "set(_ravel_selector_files", "foreach(_file IN LISTS _ravel_selector_files)")
        files = {shell / f for f in re.findall(r"qml/[\w/.-]+\.(?:qml|js)", selector)}
        self.assertIn(shell / "qml/components/BottomStrip.qml", files)
        for source in files:
            # Include .import directives in JS helpers as well as QML imports.
            for name in re.findall(r"""^\s*\.?import\s+["']([^"']+)["']""", source.read_text(), re.M):
                with self.subTest(source=source.name, dependency=name):
                    self.assertIn(source.parent / name, files)

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = Path(tmp.name)
        self.env = dict(PATH=os.environ["PATH"], HOME=tmp.name, TMPDIR=tmp.name,
                        QT_QPA_PLATFORM="offscreen", SRC=str(ROOT))

    def shell(self, cmd, ok=True):
        r = subprocess.run(["bash", "-eu", "-c", cmd], env=self.env, cwd=self.d,
                           capture_output=True, text=True)
        self.assertEqual(r.returncode == 0, ok, r.stdout + r.stderr)
        return r.stdout

    def test_bundle(self):
        root = self.d / "bundle & test"
        for sub in ("libexec", "nix/store/pkg/share/applications", "nix/store/pkg/share/icons"):
            (root / sub).mkdir(parents=True, exist_ok=True)
        share = root / "nix/store/pkg/share"
        (share / "applications/com.ravelbrowser.ravel.desktop").write_bytes(
            (ROOT / "packaging/com.ravelbrowser.ravel.desktop").read_bytes())
        for size in ("64x64", "128x128", "256x256", "512x512", "scalable"):
            folder = share / "icons/hicolor" / size / "apps"
            folder.mkdir(parents=True)
            (folder / ("ravel.svg" if size == "scalable" else "ravel.png")).write_text("icon")
        sentinel = self.d / "sentinel"
        sentinel.write_text("untouched")
        icon = self.d / ".local/share/icons/hicolor/64x64/apps/ravel.png"
        icon.parent.mkdir(parents=True)
        icon.symlink_to(sentinel)
        helper = root / "libexec/nix-user-chroot"
        helper.write_text('#!/bin/sh\n[ "$3" = --version ] || exit 2\nenv\n')
        self.env.update(root=str(root), portable_path="/nix/store/pkg", XDG_BIN_HOME=str(self.d / 'my & "bin"'))
        self.shell(section(BUILD, '  cat > "$root/libexec/run-in-bundle.sh"', '  cat > "$root/README.txt"'))
        self.shell('"$root/install.sh"')
        self.assertEqual(sentinel.read_text(), "untouched")
        self.assertFalse(icon.is_symlink())
        desktop = (self.d / ".local/share/applications/com.ravelbrowser.ravel.desktop").read_text()
        self.assertIn('ravel-shell" -- %u', desktop)
        self.assertIn('ravel-shell" --peek -- %u', desktop)
        if shutil.which("desktop-file-validate"):
            self.shell('desktop-file-validate "$HOME/.local/share/applications/com.ravelbrowser.ravel.desktop"')
        self.assertIn(r'my & \\"bin\\"', desktop)
        self.env.update(QT_QPA_GENERIC_PLUGINS="bad", LADYBIRD_SANDBOX_DEBUG="1",
                        SSL_CERT_FILE="/tmp/rogue.pem", RAVEL_BIN="/tmp/evil", LD_LIBRARY_PATH="/tmp")
        out = self.shell('"$XDG_BIN_HOME/ravel-shell" --version')
        for key in ("QT_QPA_GENERIC_PLUGINS", "LADYBIRD_SANDBOX_DEBUG", "SSL_CERT_FILE", "RAVEL_BIN", "LD_LIBRARY_PATH"):
            self.assertNotIn(key + "=", out)

    def test_isolation(self):
        verify = section(BUILD, "verify_portable_in_rootfs() {", "verify_portable_asset() {")
        for flag in ("--clearenv", "--new-session", "--die-with-parent", "--unshare-net",
                     "--unshare-pid", "--unshare-uts", "--unshare-ipc", "--cap-drop ALL"):
            self.assertIn(flag, verify)
        self.assertNotIn("resolv.conf", verify)
        self.assertNotIn("--unshare-net", section(BUILD, '  cat > "$root/libexec/', '  cat > "$root/README.txt"'))
        profile = (ROOT / "packaging/apparmor/ravel-portable").read_text()
        self.assertTrue(profile.startswith("abi <abi/4.0>,\n#include <tunables/global>"))
        self.assertNotIn("Downloads", profile)
        self.assertIn("/libexec/nix-user-chroot flags=(unconfined) {\n  userns,", profile)
        self.assertIn("profile ravel-portable @{RAVEL_BUNDLES}/libexec/", profile)

    def test_signatures(self):
        self.shell("ssh-keygen -q -t ed25519 -N '' -f key")
        signers = self.d / "allowed_signers"
        signers.write_text('release@ravelbrowser.com namespaces="ravel-release" ' +
                           (self.d / "key.pub").read_text())
        self.env["RAVEL_RELEASE_SIGNING_KEY"] = "key"
        sign = section(BUILD, "sign_release() (", "main() {") + 'sign_release "$PWD" "$PWD/allowed_signers"'
        checksums = self.d / "SHA256SUMS"
        checksums.write_text("test\n")
        self.shell(sign)
        checksums.write_text("tampered\n")
        self.shell("ssh-keygen -Y verify -f allowed_signers -I release@ravelbrowser.com "
                   "-n ravel-release -s SHA256SUMS.sig < SHA256SUMS", False)
        (self.d / "SHA256SUMS.sig").unlink()
        signers.write_text("# no trusted key\n")
        self.shell(sign, False)
        self.assertFalse((self.d / "SHA256SUMS.sig").exists())

    def test_release_round_trip(self):
        portable = "ravel-0.1.0-nightly.15-linux-x86_64.tar.zst"
        arch = "ravel-browser-bin-0.1.0-nightly.15-x86_64.pkg.tar.zst"
        names = ("SHA256SUMS", "build-report.txt", "ravel-browser-bin.PKGBUILD",
                 "ravel-browser-bin.SRCINFO", portable, portable + ".sha256", arch, arch + ".sha256")
        files = {name: name.encode() for name in names}
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode="w") as archive:
            root = tarfile.TarInfo(".")
            root.type = tarfile.DIRTYPE
            archive.addfile(root)
            for name, contents in files.items():
                member = tarfile.TarInfo("./" + name)
                member.size = len(contents)
                archive.addfile(member, io.BytesIO(contents))
        data.seek(0)
        receive("release", self.d, data)
        self.assertEqual({p.name: p.read_bytes() for p in self.d.iterdir()}, files)

    def test_archives(self):
        for kind, good in (("fast", "summary.md"), ("arch", "out/result.txt"), ("release", "SHA256SUMS"),
                           ("launchers", "out/rows/arch/packages.json")):
            for attack, name in ((tarfile.SYMTYPE, good), (tarfile.LNKTYPE, good), (tarfile.CHRTYPE, good),
                                 (tarfile.REGTYPE, "../escape"), (tarfile.REGTYPE, "/absolute")):
                data = io.BytesIO()
                with tarfile.open(fileobj=data, mode="w") as archive:
                    member = tarfile.TarInfo(name)
                    member.type = attack
                    member.linkname = "/etc/passwd"
                    archive.addfile(member)
                data.seek(0)
                with self.assertRaises(ValueError):
                    receive(kind, self.d, data)
                self.assertFalse(list(self.d.iterdir()))

    def test_launcher_results(self):
        source = self.d / "source"
        dest = self.d / "reply"
        dest.mkdir()
        files = ["drive.log", "drive.rc", "out/results.tsv", "out/ravel-shell.log"]
        for row in ("arch", "ubuntu", "fedora", "nixpkgs"):
            files += [f"out/rows/{row}/packages.json", f"out/rows/{row}/sway.log"]
        files += ["out/rows/arch/rofi-script-tab-1." + ext for ext in ("shown", "t_list", "t0", "rc")]
        for name in files:
            (source / name).parent.mkdir(parents=True, exist_ok=True)
            (source / name).write_text(name)
        data = io.BytesIO()
        with tarfile.open(fileobj=data, mode="w") as archive:
            for item in source.iterdir():
                archive.add(item, arcname=item.name)
        data.seek(0)
        receive("launchers", dest, data)
        for name in files:
            self.assertEqual((dest / name).read_text(), name)
        shutil.rmtree(dest / "out")
        (dest / "out").symlink_to(self.d)
        nested = io.BytesIO()
        with tarfile.open(fileobj=nested, mode="w") as archive:
            archive.addfile(tarfile.TarInfo("out/rows/arch/packages.json"))
        nested.seek(0)
        with self.assertRaises(ValueError):
            receive("launchers", dest, nested)
        self.assertFalse((self.d / "rows").exists())

    def test_cloud_host_key(self):
        pins = self.d / ".ssh/google_compute_known_hosts"
        pins.parent.mkdir()
        public = self.shell("ssh-keygen -q -t ed25519 -N '' -f host; cat host.pub")
        pins.write_text(f"compute.1234 {public}compute.* {public}")
        script = (ROOT / "scripts/cloud-test.sh").read_text()
        # Exercise cloud_vm_start and the real SSH options without opening a socket.
        command = r"""
set -o pipefail
source "$SRC/scripts/lib/cloud-vm.sh"
GCLOUD=fake_gcloud CLOUD_PROJECT=p CLOUD_ZONE=z CLOUD_VM=vm CLOUD_USER=test
fake_gcloud() {
    case "${!#}" in
        --quiet) return 0 ;;
        '--format=value(status)') echo RUNNING ;;
        '--format=value(id)') echo "$ID"; return "$ID_RC" ;;
        *natIP*) echo 192.0.2.1 ;;
        *) exit 1 ;;
    esac
}
cloud_vm_register() { :; }
cloud_vm_lock() { :; }
CLOUD_SSH_HOSTKEY_OPTS=(-o HostKeyAlias=stale)
NO_LOCK=0 KEY="" ROOT="$SRC"
""" + section(script, "SSH_OPTS=(", "ok=0\n") + r"""
echo "${#CLOUD_SSH_HOSTKEY_OPTS[@]}"
printf '%s\n' "${SSH[@]}"
"""

        def options(instance, rc=0, host="", key=""):
            self.env.update(ID=instance, ID_RC=str(rc), HOST=host, HOST_KEY=key)
            count, *args = self.shell(command).splitlines()
            self.assertIn("StrictHostKeyChecking=yes", args)
            self.assertIn("UpdateHostKeys=no", args)
            self.assertEqual(args[-1], host or "test@192.0.2.1")
            result = [a for a in args if a.startswith(("HostKeyAlias=", "UserKnownHostsFile="))]
            if not host:
                self.assertEqual(int(count), 2 * len(result))
            return result

        original = pins.read_bytes()
        self.assertEqual(options("1234"), ["HostKeyAlias=compute.1234", f"UserKnownHostsFile={pins}"])
        for invalid in ("123", "1234x", "1234\n567", ""):
            with self.subTest(instance=invalid):
                self.assertEqual(options(invalid), [])
        self.assertEqual(options("1234", rc=1), [])
        self.assertEqual(options("1234", host="user@custom", key="custom/key"),
                         ["UserKnownHostsFile=custom/known_hosts"])
        self.assertEqual(pins.read_bytes(), original)
        self.assertFalse((pins.parent / "known_hosts").exists())
        pins.write_text(f"compute.1234 {public}")
        self.shell('ssh-keygen -q -H -f "$HOME/.ssh/google_compute_known_hosts"')
        self.assertEqual(options("1234"), ["HostKeyAlias=compute.1234", f"UserKnownHostsFile={pins}"])
        pins.unlink()
        self.assertEqual(options("1234"), [])
        self.assertFalse(pins.exists())

    def test_shared_builder_clients(self):
        for name in ("build-release-assets", "cloud-test", "cloud-fast", "arch-early-check",
                     "ladybird-nightly", "lib/ladybird-nightly", "launchers/run", "matrix/run",
                     "matrix/bake-images", "bench/build-figures", "bench/tab-showcase/run",
                     "soak/cloud-soak", "chaos/run"):
            with self.subTest(script=name):
                source = (ROOT / f"scripts/{name}.sh").read_text()
                self.assertIn('"${CLOUD_SSH_HOSTKEY_OPTS[@]}"', source)
                self.assertIn("StrictHostKeyChecking=yes", source)
                self.assertNotRegex(source, r"StrictHostKeyChecking=(?!yes)")

    def test_launcher_ssh(self):
        script = (ROOT / "scripts/launchers/run.sh").read_text()
        self.assertNotRegex(script, r"ssh-agent|ssh-add|SSH_AUTH_SOCK|ssh -A")
        self.assertIn("enable-guest-attributes=TRUE", script)
        for name in ("launchers/run", "bench/build-figures", "soak/cloud-soak"):
            source = (ROOT / f"scripts/{name}.sh").read_text()
            self.assertIn("StrictHostKeyChecking=yes", source)
            self.assertNotRegex(source, r"StrictHostKeyChecking=(?!yes)")
        # Exercise the actual connection and copy commands without a VM or network.
        stub = r"""
set -o pipefail
TMP=$PWD OUT=$PWD NAME=vm ZONE=test CLOUD_KEY=key CLOUD_HOST=builder RAVEL=ravel ENVP=env
cloud_nolock() { "$@"; }
G() {
    case "$3" in
        describe) echo 192.0.2.1 ;;
        get-guest-attributes) echo "$KEY_DATA" ;;
    esac
}
sleep() { :; }
ssh() {
    echo "$*" >> calls
    [[ $1 = -a && $* = *StrictHostKeyChecking=yes* ]] || return 1
    if [[ $* = *" builder "* ]]; then
        printf closure
        return "$SEND_RC"
    fi
    [[ $* = *"UserKnownHostsFile=$TMP/known_hosts"* && $* = *" ravel@192.0.2.1 "* ]] || return 1
    [[ $(cat known_hosts) = "192.0.2.1 ssh-ed25519 $KEY_DATA" ]] || return 1
    if [[ ${!#} != true ]]; then cat > received; fi
}
connect_and_copy() {
"""
        command = (stub + section(script, "BOPTS=(", "wait_for_builder()")
                   + section(script, "IP=$(G compute", 'tar -C "$ROOT"')
                   + section(script, "# Only reads the builder", 'wait "$SETUP_PID"')
                   + "}\nconnect_and_copy")
        self.env.update(KEY_DATA="invalid key", SEND_RC="0")
        self.shell(command, False)
        self.assertFalse((self.d / "calls").exists())
        self.env["KEY_DATA"] = self.shell("ssh-keygen -q -t ed25519 -N '' -f host; cut -d' ' -f2 host.pub").strip()
        self.shell(command)
        self.assertEqual((self.d / "received").read_bytes(), b"closure")
        self.env["SEND_RC"] = "1"
        self.shell(command, False)

    def test_dependency_and_version_rejection(self):
        src = (ROOT / "scripts/arch-early-check.sh").read_text()
        parser = section(src, '  package_list=$(python3', "  mapfile -t packages")
        self.env["PKGBUILD"] = str(self.d / "PKGBUILD")
        (self.d / "PKGBUILD").write_text('depends=($(touch marker))\nmakedepends=(git)\n')
        self.shell('machine() { exit 12; }\n' + parser, False)
        (self.d / "Cargo.toml").write_text('version = "0.1.0; touch marker"\n')
        (self.d / "changes").mkdir()
        (self.d / "changes/nightly.json").write_text("{}")
        version = section(BUILD, "  REL_VER=$(python3", "  ARCH_PKGVER=")
        self.shell('parse() { ROOT=$PWD SHA=none WORKTREE=1\n' + version + '}\nparse', False)
        self.assertFalse((self.d / "marker").exists())

    def test_verified_downloads(self):
        helper = 'source "$SRC/scripts/lib/arch-container.sh"\nverify_bootstrap image sums'
        self.shell("echo image > image; sha256sum image > sums")
        self.shell(helper)
        self.shell("echo changed > image")
        self.shell(helper, False)
        self.shell("sha256sum --tag image > sums")
        self.shell(helper)
        self.shell("sha256sum --tag image >> sums")
        self.shell(helper, False)
        for url, name in (("file:///tmp/x", "x"), ("https://example.org/x", "../x"),
                          ("https://example.org/x", "/x")):
            cmake = 'download_file("%s" "${LADYBIRD_CACHE_DIR}/%s" SHA256 "%s")' % (url, name, "a" * 64)
            with self.assertRaises(ValueError):
                ladybird_nightly.cache_files({"x.cmake": cmake})

    def test_clean_summary(self):
        data = io.BytesIO()
        contents = b"\x1b[31merror\x1b[0m\n"
        with tarfile.open(fileobj=data, mode="w") as archive:
            member = tarfile.TarInfo("summary.md")
            member.size = len(contents)
            archive.addfile(member, io.BytesIO(contents))
        data.seek(0)
        receive("fast", self.d, data)
        self.assertEqual((self.d / "summary.md").read_text(), "error\n")

    def test_rofi(self):
        stub = self.d / "cli"
        stub.write_text('#!/bin/sh\ncase "$2" in list) echo "ravel error: <b>&" >&2; exit 2;; '
                        'exec) echo "$*" > "$HOME/args";; esac\n')
        stub.chmod(0o700)
        self.env.update(RAVEL_BIN=str(stub), ROFI_RETV="0")
        cmd = 'sh "$SRC/integrations/launchers/rofi/ravel-rofi"'
        out = self.shell(cmd)
        self.assertIn("\0markup-rows\x1ffalse", out)
        self.assertIn("&lt;b&gt;&amp;", out)
        self.assertFalse(list(self.d.glob("ravel-rofi.*")))
        for value in ("invalid", "tab:1:2", "tab:1\n", "a.b:x", "--bad", "tab:;"):
            self.env.update(ROFI_RETV="1", ROFI_INFO=value)
            self.shell(cmd)
            self.assertFalse((self.d / "args").exists())
        self.env["ROFI_INFO"] = "tab:123"
        # Wait for the detached selection using its output pipe, without a timing race.
        os.mkfifo(self.d / "args")
        self.shell(cmd)
        self.assertEqual(self.shell("timeout 5 cat args").strip(), "palette exec -- tab:123")


if __name__ == "__main__":
    unittest.main()
