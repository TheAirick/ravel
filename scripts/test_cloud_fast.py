#!/usr/bin/env python3
"""Exercise both ends of cloud-fast with a disposable Git repo and a fake VM."""
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = "scripts/cloud-fast.sh"
REMOTE = "scripts/lib/cloud-fast-run.sh"


class CloudFast(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.tmp = Path(tmp.name)
        self.repo = self.tmp / "repo"
        self.vm = self.tmp / "vm"
        self.tools = self.tmp / "bin"
        self.out = self.tmp / "results"
        for d in (self.repo, self.vm, self.tools):
            d.mkdir()
        self.env = dict(os.environ, HOME=str(self.tmp), PATH=f"{self.tools}:{os.environ['PATH']}",
                        RUNIC_CLOUD_PROJECT="fake", RUNIC_CLOUD_ZONE="fake", RUNIC_CLOUD_VM="fake",
                        RUNIC_CLOUD_USER="fake", RUNIC_GCLOUD=str(self.tools / "gcloud"),
                        RUNIC_CLOUD_CONFIG="/dev/null", RUNIC_CLOUD_ACTIVE=str(self.tmp / "active"),
                        RAVEL_CLOUD_LOCK=str(self.tmp / "lock"), RUNIC_CLOUD_KEY="/dev/null",
                        VM=str(self.vm), DISPLAY="bad", WAYLAND_DISPLAY="bad")
        for key in ("RAVEL_CLOUD_LOCK_HELD", "RUNIC_CLOUD_KEEP", "GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE"):
            self.env.pop(key, None)
        self.git("init", "-q", "-b", "main")
        for path in (SCRIPT, REMOTE, "AGENTS.md", "scripts/lib/cloud_fast.py", "scripts/lib/receive_artifacts.py", "scripts/lib/cloud-vm.sh", "shell/CMakeLists.txt"):
            (self.repo / path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(ROOT / path, self.repo / path)
        self.write("scripts/changelog.py", "print('checked')")
        self.write(".gitignore", "ignored\n")
        self.write("qmldir")
        self.write("tracked")
        self.commit()
        self.git("switch", "-qc", "a/feature.1")
        self.fake("gcloud", '''echo "$*" >> "$VM/events"
case "$3" in
 describe) echo RUNNING ;;
 start|stop) : ;;
 *) exit 1 ;;
esac''')
        self.fake("ssh", '''cd "$VM"
export HOME="$VM"
bash -c "${!#}"''')
        self.fake("nix", 'test "$1" = print-dev-env; echo nix >> "$VM/events"')
        self.fake("cmake", 'mkdir -p "$4"; echo "$PWD/shell/src/TabManager.cpp:8:2: warning: modified"')
        self.fake("ninja", '''if [[ $3 == -n ]]; then exit 0; fi
echo "other.cpp:2: warning: other"
build_dir=$2
mkdir -p "$build_dir/Ravel/Shell"
touch "$build_dir/Ravel/Shell/qmldir"
touch "$build_dir/ravel-helper-launcher"
shift 3
for t; do cp "$VM/test" "$build_dir/$t"; done''')
        self.fake("cargo", 'echo "$*" >> "$VM/cargo"')
        (self.vm / "test").write_text("""#!/usr/bin/env bash
set -eu
if [[ $0 == *-tests ]]; then [[ ! -e ${0%/*}/Ravel/Shell/qmldir ]]; fi
if [[ $0 == *-lifecycle-tests ]]; then [[ -f ${0%/*}/ravel-helper-launcher ]]; fi
[[ $PWD == */cwd && ! -e qmldir && $PWD != "$VM"* ]]
[[ -z ${DISPLAY+x} && -z ${WAYLAND_DISPLAY+x} && $QT_QPA_PLATFORM == offscreen ]]
for dir in "$HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME" "$XDG_STATE_HOME" "$XDG_CACHE_HOME" "$XDG_RUNTIME_DIR" "$TMPDIR"; do
  [[ $dir == "${PWD%/*}"/* && -d $dir ]]
done
echo "$PWD" >> "$VM/cwds"
echo 'qrc:/Main.qml:23:1: Binding loop'
echo 'qt.qml.context: warning'
echo 'PASS: zero TypeErrors'
echo 'warnings=2'
""")
        (self.vm / "test").chmod(0o755)

    def fake(self, name, body):
        path = self.tools / name
        path.write_text("#!/usr/bin/env bash\nset -eu\n" + body + "\n")
        path.chmod(0o755)

    def git(self, *args):
        subprocess.run(["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                        "-c", "commit.gpgSign=false", *args], cwd=self.repo, check=True, env=self.env)

    def commit(self):
        self.git("add", ".")
        self.git("commit", "-qm", "test")

    def write(self, path, data="x"):
        p = self.repo / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(data)
        return p

    def invoke(self, *args, code=0):
        r = subprocess.run([self.repo / SCRIPT, *args], cwd=self.repo, env=self.env,
                           capture_output=True, text=True, timeout=20)
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout

    def dry(self, *args):
        result = self.invoke("--dry-run", *args)
        self.assertFalse((self.vm / "events").exists())
        return dict(line.split("=", 1) for line in result.splitlines())

    def test_syntax_and_defaults(self):
        for path in (SCRIPT, REMOTE, "scripts/lib/cloud-install-local.sh"):
            subprocess.run(["bash", "-n", ROOT / path], check=True)
        self.assertIn("--worktree", self.invoke("--help"))
        plan = self.dry()
        self.assertEqual((plan["key"], plan["targets"], plan["timeout"]), ("a-feature-1", "ravel-shell", "180"))

    def test_bad_arguments_never_contact_cloud(self):
        for flags in (["--rev", "missing"], ["--rev", "main", "--worktree"], ["--tests"], ["--bogus"], ["--key", ".."], ["--key", "a/b"], ["--key", ""],
                      ["--key", ".run-X"], ["--tests", "ravel-shell"], ["--targets", "-C"],
                      ["--gates", "a,,b"], ["--timeout", "0"], ["--timeout", "1.5"],
                      ["--auto", "missing"], ["--targets", "x;id"], ["--gates", "x$(id)"]):
            with self.subTest(flags=flags):
                self.invoke(*flags, code=2)
        self.assertFalse((self.vm / "events").exists())

    def test_review_revision(self):
        self.write("on-branch")
        self.commit()
        self.invoke("--rev", "main", "--out", self.out)
        self.assertNotIn("on-branch", (self.out / "manifest-sha256.txt").read_text())

    def test_auto(self):
        self.write("shell/src/verify/VerifyZoom.cpp")
        self.write("shell/src/model/TabManagerLinks.cpp")
        self.write("shell/src/config/ExternalProtocolHandler.cpp")
        self.write("shell/tests/test_url_parsing.cpp")
        self.write("shell/qml/components/MiniRavelList.qml")
        self.write("crates/cli/src/lib.rs")
        self.write("changes/unreleased/example.md")
        self.commit()
        plan = self.dry("--auto", "HEAD^", "--gates", "peek,popouts")
        self.assertEqual(plan["rust"], "1")
        self.assertEqual(self.dry()["changelog"], "1")
        self.assertEqual(set(plan["tests"].split(",")), {"ravel-tabmodel-tests", "ravel-presentation-tests",
                                                        "ravel-external-scheme-tests", "ravel-url-tests"})
        self.assertIn("zoom", plan["gates"])
        self.assertIn("external-scheme", plan["gates"])
        self.assertIn("mini-ravels", plan["gates"])
        self.assertIn("popouts", plan["gates"])
        self.assertEqual(plan["gates"].count("peek"), 1)

    def test_scripts_and_worktree(self):
        self.write("scripts/x.sh")
        self.commit()
        self.write("crates/new.rs")
        self.write("shell/qml/SplitView.qml")
        self.write("changes/new")
        self.write("ignored")
        self.write("tracked", "edit")
        plan = self.dry("--auto")
        self.assertEqual((plan["rust"], plan["changelog"], plan["tests"], plan["gates"]), ("0", "0", "", ""))
        local = self.dry("--auto", "--worktree")
        self.assertEqual((local["rust"], local["changelog"]), ("1", "1"))
        self.assertIn("split-view", local["gates"])

    def test_head_and_target_union(self):
        self.write("tracked", "dirty")
        self.write("untracked")
        self.invoke("--out", self.out, "--tests", "ravel-url-tests", "--targets", "ravel-helper-launcher")
        src = self.vm / "ravel-fast/a-feature-1/src"
        self.assertEqual((src / "tracked").read_text(), "x")
        self.assertFalse((src / "untracked").exists())
        self.assertIn("Targets: ravel-helper-launcher ravel-url-tests", (self.out / "summary.md").read_text())

    def test_full_roundtrip_isolation_and_counts(self):
        self.write("shell/src/TabManager.cpp")
        self.write("changes/new")
        self.write("ignored")
        (self.repo / "tracked").unlink()
        os.symlink("qmldir", self.repo / "link with spaces")
        self.invoke("--worktree", "--rust", "--out", self.out, "--tests", "ravel-presentation-tests,ravel-lifecycle-tests", "--gates", "peek")
        src = self.vm / "ravel-fast/a-feature-1/src"
        self.assertFalse((src / "tracked").exists() or (src / "ignored").exists())
        self.assertEqual(os.readlink(src / "link with spaces"), "qmldir")
        summary = (self.out / "summary.md").read_text()
        self.assertIn(hashlib.sha256((self.out / "manifest-sha256.txt").read_bytes()).hexdigest(), summary)
        self.assertIn("1 on changed files, 2 total", summary)
        self.assertRegex(summary, r"verify-peek \| PASS \| \d+ \| 2 \| 2")
        self.assertIn("changelog | PASS", summary)
        self.assertEqual((self.vm / "cargo").read_text().splitlines(), [
            "fmt --all -- --check", "clippy --workspace --all-targets -- -D warnings", "test --workspace"])
        cwds = (self.vm / "cwds").read_text().splitlines()
        self.assertEqual(len(set(cwds)), 3)
        self.assertTrue(all(not Path(d).exists() for d in cwds))
        self.assertFalse(list((self.tmp / "active").iterdir()))
        self.assertIn("instances stop", (self.vm / "events").read_text())

    def test_palette_and_bridge_get_cli_but_only_bridge_gets_user_bus(self):
        self.env["RAVEL_CLI_BIN"] = "unexpected"
        self.fake("cargo", '''echo "$*" >> "$VM/cargo"
mkdir -p "$CARGO_TARGET_DIR/debug"
cp "$VM/test" "$CARGO_TARGET_DIR/debug/ravel"
cp "$VM/test" "$CARGO_TARGET_DIR/debug/raveld"''')
        with (self.vm / "test").open("a") as script:
            script.write('''
if [[ ${1:-} == --verify-agent-bridge || ${1:-} == --verify-palette ]]; then
  [[ $RAVEL_CLI_BIN == "$CARGO_TARGET_DIR/debug/ravel" && -x $RAVEL_CLI_BIN ]]
else
  [[ -z ${RAVEL_CLI_BIN+x} ]]
fi
if [[ ${1:-} == --verify-agent-bridge ]]; then
  [[ -x ${RAVEL_CLI_BIN%/*}/raveld ]]
  [[ $DBUS_SESSION_BUS_ADDRESS == "unix:path=/run/user/$UID/bus" ]]
else
  [[ $DBUS_SESSION_BUS_ADDRESS == disabled: ]]
fi
''')
        for gates in ("palette", "agent-bridge", "agent-bridge,palette,peek"):
            with self.subTest(gates=gates):
                out = self.tmp / gates
                self.invoke("--out", out, "--tests", "ravel-palette-tests", "--gates", gates)
                self.assertEqual((self.vm / "cargo").read_text().splitlines(), ["build --locked -p ravel-cli -p raveld"])
                (self.vm / "cargo").unlink()
                for gate in gates.split(","):
                    self.assertIn(f"verify-{gate} | PASS", (out / "summary.md").read_text())

    def test_tampering_prevents_build(self):
        self.fake("ssh", '''cd "$VM"; export HOME="$VM"
if [[ ${!#} == *flock* ]]; then echo bad > ravel-fast/.run-*/stage/tracked; fi
bash -c "${!#}"''')
        self.invoke("--out", self.out, code=70)
        self.assertNotIn("nix", (self.vm / "events").read_text())
        self.assertIn("manifest mismatch", (self.out / "logs/sync.log").read_text())
        self.assertFalse(list((self.tmp / "active").iterdir()))

    def test_stale_files_clean_and_prune(self):
        self.invoke()
        base = self.vm / "ravel-fast"
        slot = base / "a-feature-1"
        before = (slot / "src/tracked").stat().st_mtime_ns
        (slot / "src/stale").touch()
        (slot / "build/stale").touch()
        for i in range(5):
            d = base / str(i)
            d.mkdir()
            (d / ".managed").touch()
            os.utime(d / ".managed", (i, i))
        (base / "keep").mkdir()
        (base / "link").symlink_to(base / "keep")
        self.invoke("--clean-build")
        self.assertFalse((slot / "src/stale").exists() or (slot / "build/stale").exists())
        self.assertEqual(before, (slot / "src/tracked").stat().st_mtime_ns)
        self.assertEqual(sorted(p.name for p in base.iterdir() if p.is_dir()), ["2", "3", "4", "a-feature-1", "keep", "link"])

    def test_timeout_and_build_failure(self):
        (self.vm / "test").write_text("#!/usr/bin/env bash\nexec tail -f /dev/null\n")
        self.invoke("--gates", "peek", "--timeout", "1", "--out", self.out, code=1)
        self.assertIn("FAIL (124)", (self.out / "summary.md").read_text())
        self.fake("ninja", "exit 9")
        self.invoke("--gates", "peek", "--out", self.tmp / "broken", code=1)
        self.assertFalse((self.tmp / "broken/logs/verify-peek.log").exists())

    def test_invalid_lock_and_no_pass_on_interruption(self):
        self.env["RAVEL_CLOUD_LOCK_HELD"] = "1"
        self.invoke(code=75)
        self.assertFalse(list((self.tmp / "active").iterdir()))
        self.assertNotIn("instances start", (self.vm / "events").read_text())
        del self.env["RAVEL_CLOUD_LOCK_HELD"]
        self.fake("ssh", """cd "$VM"; export HOME="$VM"
if [[ ${!#} == *flock* ]]; then kill -TERM "$PPID"; exec tail -f /dev/null; fi
bash -c "${!#}" """)
        self.invoke("--out", self.out, code=143)
        self.assertFalse(list((self.tmp / "active").iterdir()))
        self.assertFalse((self.out / "summary.md").exists())
        subprocess.run(["flock", "-n", self.tmp / "lock", "true"], check=True)

    def test_local_install_rejects_incomplete_modes(self):
        for flags in (["--worktree"], ["--host", "other"], ["--skip-cargo"], ["--copy-back"]):
            r = subprocess.run([ROOT / "scripts/cloud-test.sh", "--install-local", *flags],
                               capture_output=True, env=self.env, timeout=5)
            self.assertEqual(r.returncode, 2)
        self.assertFalse((self.vm / "events").exists())

    def test_local_install_rollback_and_success(self):
        # Only synthetic store names. The real launcher and Nix never run.
        delivery = self.tmp / ".cache/ravel/rav-399-local-delivery"
        active = delivery.parent / "gc-roots/rav-305-399-local-dcbb888"
        target = delivery / "target"
        delivery.mkdir(parents=True)
        active.parent.mkdir()
        old, new = ["/nix/store/" + c * 32 + "-ravel-0.1.0" for c in "ab"]
        active.symlink_to(old)
        target.symlink_to(old)
        links = self.tmp / ".local/bin"
        links.mkdir(parents=True)
        for name in ("ravel", "raveld", "ravel-shell", "runic-lean-browser"):
            (links / name).symlink_to(delivery / "launch")
        self.fake("nix-store", "exit 0")
        check = delivery / "ravel-local.sh"
        check.write_text('#!/usr/bin/env bash\n[[ "$2" != "$REJECT" ]]\n')
        check.chmod(0o755)
        self.write("scripts/run-offscreen.sh", "#!/usr/bin/env bash\nexit 0\n").chmod(0o755)
        helper = "scripts/lib/cloud-install-local.sh"
        shutil.copy(ROOT / helper, self.repo / helper)
        # The unreviewed helper must fail even when its own checks would pass.
        r = subprocess.run(["bash", self.repo / helper, new, "c" * 40], env=dict(self.env, REJECT=""),
                           capture_output=True, timeout=5)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
        self.fake("sha256sum", "echo 'a21c91f26d0ce60101cb8c01ee743345926340b400625f667f3caf1688718653  -'")
        for reject, expected in [(new, old), ("", new)]:
            r = subprocess.run(["bash", self.repo / helper, new, "c" * 40], env=dict(self.env, REJECT=reject),
                               capture_output=True, timeout=5)
            self.assertEqual(r.returncode, int(bool(reject)), r.stderr)
            self.assertEqual((os.readlink(active), os.readlink(target)), (expected, expected))

    def test_local_install_old_matches_and_differs_from_system(self):
        # Only synthetic store names. The real launcher and Nix never run.
        delivery = self.tmp / ".cache/ravel/rav-399-local-delivery"
        active = delivery.parent / "gc-roots/rav-305-399-local-dcbb888"
        target = delivery / "target"
        delivery.mkdir(parents=True)
        active.parent.mkdir()
        links = self.tmp / ".local/bin"
        links.mkdir(parents=True)
        for name in ("ravel", "raveld", "ravel-shell", "runic-lean-browser"):
            (links / name).symlink_to(delivery / "launch")
        old, new, other_sys = ["/nix/store/" + c * 32 + "-ravel-0.1.0" for c in "abd"]
        real_readlink = shutil.which("readlink")
        self.assertIsNotNone(real_readlink)
        self.fake("readlink", f'''if [[ ${{1:-}} == -f && ${{2:-}} == /run/current-system/sw/bin/ravel-shell ]]; then
  [[ -n ${{FAKE_SYS_BIN:-}} ]] || exit 1
  printf '%s\\n' "$FAKE_SYS_BIN"
  exit 0
fi
exec {shlex.quote(real_readlink)} "$@"''')
        self.fake("sha256sum", "echo 'a21c91f26d0ce60101cb8c01ee743345926340b400625f667f3caf1688718653  -'")
        self.fake("nix-store", '''echo "$*" >> "$LOG_DIR/nix-store.log"
if [[ ${1:-} == --check-validity && ${2:-} == "${INVALID_STORE:-}" ]]; then exit 1; fi
exit 0''')
        check = delivery / "ravel-local.sh"
        check.write_text('''#!/usr/bin/env bash
set -eu
echo "$*" >> "$LOG_DIR/check.log"
case ${1:-} in
  status)
    [[ -z ${FAIL_STATUS:-} ]]
    echo "status ok"
    ;;
  check)
    [[ $2 != "${REJECT:-}" && $2 != "${SYS_PKG:-}" ]]
    ;;
  *)
    exit 2
    ;;
esac
''')
        check.chmod(0o755)
        self.write("scripts/run-offscreen.sh", "#!/usr/bin/env bash\nexit 0\n").chmod(0o755)
        helper = "scripts/lib/cloud-install-local.sh"
        shutil.copy(ROOT / helper, self.repo / helper)

        def run_case(name, pkg, sys_pkg, sys_bin=None, reject="", invalid="", fail_status=""):
            for link in (active, target):
                if link.is_symlink() or link.exists():
                    link.unlink()
                link.symlink_to(old)
            log_dir = self.tmp / f"logs-{name}"
            log_dir.mkdir()
            env = dict(self.env, LOG_DIR=str(log_dir), SYS_PKG=sys_pkg,
                       FAKE_SYS_BIN=f"{sys_pkg}/bin/ravel-shell" if sys_bin is None else sys_bin,
                       REJECT=reject, INVALID_STORE=invalid, FAIL_STATUS=fail_status)
            r = subprocess.run(["bash", self.repo / helper, pkg, "c" * 40], env=env,
                               capture_output=True, text=True, timeout=5)
            check_log = (log_dir / "check.log").read_text().splitlines() if (log_dir / "check.log").exists() else []
            nix_log = (log_dir / "nix-store.log").read_text().splitlines() if (log_dir / "nix-store.log").exists() else []
            return r, check_log, nix_log

        # old != sys_pkg: still runs check "$old" and fails closed if it fails.
        r, check_log, nix_log = run_case("diff-old-reject", new, other_sys, reject=old)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
        self.assertEqual(check_log, [f"check {old}"])
        self.assertEqual(nix_log, [])

        # old != sys_pkg: normal upgrade runs check on both old and new.
        r, check_log, _ = run_case("diff-ok", new, other_sys)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (new, new))
        self.assertEqual(check_log, [f"check {old}", f"check {new}"])

        # Missing or non-matching system binary falls back to check "$old".
        for label, bad_bin in [("sys-missing", ""), ("sys-bad-suffix", f"{old}/bin/other")]:
            r, check_log, _ = run_case(label, new, old, sys_bin=bad_bin, reject=old)
            self.assertEqual(r.returncode, 1, r.stderr)
            self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
            self.assertEqual(check_log, [f"check {old}"])

        # old == sys_pkg: invalid old store path fails closed before status/check.
        r, check_log, nix_log = run_case("same-old-invalid", new, old, invalid=old)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
        self.assertEqual(check_log, [])
        self.assertEqual(nix_log, [f"--check-validity {old}"])

        # old == sys_pkg: failing status check fails closed without touching links.
        r, check_log, _ = run_case("same-status-fail", new, old, fail_status="1")
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
        self.assertEqual(check_log, ["status"])

        # old == sys_pkg: installing pkg == sys_pkg is still rejected before touching roots/links.
        r, check_log, nix_log = run_case("same-pkg-is-sys", old, old)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
        self.assertEqual(check_log, [])
        self.assertEqual(nix_log, [])

        # old == sys_pkg: failing check "$pkg" still rolls both links back to old.
        r, check_log, _ = run_case("same-new-reject", new, old, reject=new)
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (old, old))
        self.assertEqual(check_log, ["status", f"check {new}"])

        # old == sys_pkg: upgrades cleanly while checking validity of old, status, and full check "$pkg".
        r, check_log, nix_log = run_case("same-ok", new, old)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((os.readlink(active), os.readlink(target)), (new, new))
        self.assertEqual(check_log, ["status", f"check {new}"])
        self.assertIn(f"--check-validity {old}", nix_log)
        self.assertIn(f"--check-validity {new}", nix_log)


if __name__ == "__main__":
    unittest.main()
