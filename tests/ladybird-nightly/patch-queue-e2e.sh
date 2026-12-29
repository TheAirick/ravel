#!/usr/bin/env bash
# shellcheck disable=SC2015,SC2001 # `cond && pass || fail`: pass never fails; sed indents output
# End-to-end test of the Ladybird patch queue (RAV-59) with small fake patches on a fake
# "upstream" source tree: no network, no Nix, no cloud.
#
#   tests/ladybird-nightly/patch-queue-e2e.sh
#
# It drives the real `scripts/ladybird-nightly.sh --check-patches` (the same queue code a nightly
# bump runs) through three cases:
#   0001-applies          applies cleanly                                       -> keep
#   0002-fixed-upstream   upstream already has the change; its test passes      -> drop (deleted)
#   0003-broken           no longer applies; its test still fails               -> stop, exit 10
# and checks the decisions, the exit codes, and that `--apply-drops` deletes only the dropped patch;
# then tests that can't run, the clean test environment, packaging patches applied first, and
# incomplete headers.
# It also checks the verdict -> exit code mapping the nightly prints for automation.
set -uo pipefail

ROOT=$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/../.." && pwd)
NIGHTLY="$ROOT/scripts/ladybird-nightly.sh"
T=$(mktemp -d "${TMPDIR:-/tmp}/lbn-e2e-XXXXXX")
trap 'rm -rf "$T"' EXIT
fails=0
pass() { echo "ok   - $*"; }
fail() { echo "FAIL - $*"; fails=$((fails + 1)); }

# ---- a fake upstream source tree ----------------------------------------------------------------
mkdir -p "$T/src/Libraries/LibWeb" "$T/patches"
cat > "$T/src/Libraries/LibWeb/Layout.cpp" <<'EOF'
int layout_depth_limit()
{
    return 0; // no limit
}
EOF
cat > "$T/src/Libraries/LibWeb/Parser.cpp" <<'EOF'
int parser_depth_limit()
{
    return 512; // upstream fixed this itself
}
EOF
cat > "$T/src/Libraries/LibWeb/Fonts.cpp" <<'EOF'
int font_cache_size()
{
    return 64; // upstream rewrote this line since the patch was made
}
EOF

# Each fake bug's "regression test" reads the source tree: it passes when the bug is gone. Tests
# run in a clean environment (only PATH, RAVEL_OUT, LADYBIRD_OUT), so the tree's path is baked in.
cat > "$T/bug-test.sh" <<EOF
#!/usr/bin/env bash
# bug-test.sh FILE PATTERN: the bug is fixed when FILE contains PATTERN.
grep -q "\$2" "$T/src/\$1"
EOF
chmod +x "$T/bug-test.sh"
export LBN_TEST_ROOT="$T"
mkdir -p "$T/tests/ladybird-regressions/case-0"
cat > "$T/tests/ladybird-regressions/case-0/run.sh" <<EOF
#!/usr/bin/env bash
$T/bug-test.sh Libraries/LibWeb/Layout.cpp 'return 600'
EOF
chmod +x "$T/tests/ladybird-regressions/case-0/run.sh"
mkdir -p "$T/tests/ladybird-regressions/case-1"
cat > "$T/tests/ladybird-regressions/case-1/run.sh" <<EOF
#!/usr/bin/env bash
$T/bug-test.sh Libraries/LibWeb/Parser.cpp 'return 512'
EOF
chmod +x "$T/tests/ladybird-regressions/case-1/run.sh"
mkdir -p "$T/tests/ladybird-regressions/case-2"
cat > "$T/tests/ladybird-regressions/case-2/run.sh" <<EOF
#!/usr/bin/env bash
$T/bug-test.sh Libraries/LibWeb/Fonts.cpp 'return 256'
EOF
chmod +x "$T/tests/ladybird-regressions/case-2/run.sh"
mkdir -p "$T/tests/ladybird-regressions/case-3"
cat > "$T/tests/ladybird-regressions/case-3/run.sh" <<EOF
#!/usr/bin/env bash
$T/bug-test.sh Libraries/LibWeb/Fonts.cpp 'return 64'
EOF
chmod +x "$T/tests/ladybird-regressions/case-3/run.sh"
mkdir -p "$T/tests/ladybird-regressions/case-4"
cat > "$T/tests/ladybird-regressions/case-4/run.sh" <<EOF
#!/usr/bin/env bash
exit 77
EOF
chmod +x "$T/tests/ladybird-regressions/case-4/run.sh"
mkdir -p "$T/tests/ladybird-regressions/case-5"
cat > "$T/tests/ladybird-regressions/case-5/run.sh" <<EOF
#!/usr/bin/env bash
[ "\$HOME" != "$HOME" ] && [ "\$QT_QPA_PLATFORM" = offscreen ] && [ -z "\${LBN_LEAK:-}" ] && [ -d "\$LADYBIRD_OUT" ]
EOF
chmod +x "$T/tests/ladybird-regressions/case-5/run.sh"
mkdir -p "$T/tests/ladybird-regressions/case-6"
cat > "$T/tests/ladybird-regressions/case-6/run.sh" <<EOF
#!/usr/bin/env bash
false
EOF
chmod +x "$T/tests/ladybird-regressions/case-6/run.sh"

cat > "$T/patches/0001-applies.patch" <<EOF
Why: Pages nested very deep crash the renderer (fake).
Upstream: https://example.invalid/issues/1
Test: tests/ladybird-regressions/case-0/run.sh
Drop-when: upstream limits layout depth itself.

diff --git a/Libraries/LibWeb/Layout.cpp b/Libraries/LibWeb/Layout.cpp
--- a/Libraries/LibWeb/Layout.cpp
+++ b/Libraries/LibWeb/Layout.cpp
@@ -1,4 +1,4 @@
 int layout_depth_limit()
 {
-    return 0; // no limit
+    return 600; // Ravel: temporary limit
 }
EOF
cat > "$T/patches/0002-fixed-upstream.patch" <<EOF
Why: The parser nests elements without a limit (fake).
Upstream: https://example.invalid/issues/2
Test: tests/ladybird-regressions/case-1/run.sh
Drop-when: upstream caps parser nesting.

diff --git a/Libraries/LibWeb/Parser.cpp b/Libraries/LibWeb/Parser.cpp
--- a/Libraries/LibWeb/Parser.cpp
+++ b/Libraries/LibWeb/Parser.cpp
@@ -1,4 +1,4 @@
 int parser_depth_limit()
 {
-    return 0; // no limit
+    return 512; // upstream fixed this itself
 }
EOF
cat > "$T/patches/0003-broken.patch" <<EOF
Why: The font cache is too small for real sites (fake).
Upstream: https://example.invalid/issues/3
Test: tests/ladybird-regressions/case-2/run.sh
Drop-when: upstream grows the font cache.

diff --git a/Libraries/LibWeb/Fonts.cpp b/Libraries/LibWeb/Fonts.cpp
--- a/Libraries/LibWeb/Fonts.cpp
+++ b/Libraries/LibWeb/Fonts.cpp
@@ -1,4 +1,4 @@
 int font_cache_size()
 {
-    return 16;
+    return 256; // Ravel: temporary
 }
EOF
echo "not a patch" > "$T/patches/README.md"

mkdir -p "$T/ravel-out" "$T/engine-out"
BUILT=(--ravel "$T/ravel-out" --engine "$T/engine-out")

# ---- 1. all three: 0003 stops the run -----------------------------------------------------------
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" 2>&1)
rc=$?
echo "$out" | sed 's/^/    /'
[ "$rc" = 10 ] && pass "a patch that no longer applies and whose test still fails stops the run (exit 10)" \
  || fail "expected exit 10, got $rc"
echo "$out" | grep -q -E '^0001-applies\.patch +applies +none +keep ' && pass "0001 applies and is kept" || fail "0001 not kept"
echo "$out" | grep -q -E '^0002-fixed-upstream\.patch +upstream +pass +drop ' && pass "0002 is already upstream, its test passes: dropped" \
  || fail "0002 not dropped"
echo "$out" | grep -q -E '^0003-broken\.patch +conflict +fail +stop ' && pass "0003 conflicts and its test fails: stop" \
  || fail "0003 did not stop"

# ---- 2. without the broken patch: the run goes on, --apply-drops deletes 0002 only --------------
mv "$T/patches/0003-broken.patch" "$T/0003-broken.patch.off"
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" --apply-drops 2>&1)
rc=$?
[ "$rc" = 2 ] && [ -f "$T/patches/0002-fixed-upstream.patch" ] \
  && pass "--apply-drops without --ravel and --engine is refused and deletes nothing" \
  || fail "--apply-drops without the builds: expected exit 2, got $rc"
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" --apply-drops "${BUILT[@]}" 2>&1)
rc=$?
echo "$out" | sed 's/^/    /'
[ "$rc" = 0 ] && pass "keep + drop: the run goes on (exit 0)" || fail "expected exit 0, got $rc"
[ -f "$T/patches/0001-applies.patch" ] && pass "--apply-drops keeps 0001" || fail "0001 was deleted"
[ ! -e "$T/patches/0002-fixed-upstream.patch" ] && pass "--apply-drops deletes 0002" || fail "0002 still there"
[ -f "$T/patches/README.md" ] && pass "files that aren't NNNN-*.patch are left alone" || fail "README deleted"

# ---- 3. a conflicting patch whose bug upstream fixed another way is dropped, not a stop ---------
cat > "$T/patches/0004-fixed-differently.patch" <<EOF
Why: The font cache is too small (fake), fixed upstream in another way.
Test: tests/ladybird-regressions/case-3/run.sh
Drop-when: upstream grows the font cache.

diff --git a/Libraries/LibWeb/Fonts.cpp b/Libraries/LibWeb/Fonts.cpp
--- a/Libraries/LibWeb/Fonts.cpp
+++ b/Libraries/LibWeb/Fonts.cpp
@@ -1,4 +1,4 @@
 int font_cache_size()
 {
-    return 16;
+    return 32;
 }
EOF
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" 2>&1)
rc=$?
echo "$out" | sed 's/^/    /'
echo "$out" | grep -q -E '^0004-fixed-differently\.patch +conflict +pass +drop ' && [ "$rc" = 0 ] \
  && pass "a patch that conflicts but whose test passes without it is dropped" || fail "0004 not dropped (rc $rc)"

# ---- 4. patches apply in order: a later patch on top of an earlier one --------------------------
cat > "$T/patches/0005-on-top-of-0001.patch" <<EOF
Why: Builds on 0001 (fake).
Test: tests/ladybird-regressions/case-0/run.sh
Drop-when: never (fake).

diff --git a/Libraries/LibWeb/Layout.cpp b/Libraries/LibWeb/Layout.cpp
--- a/Libraries/LibWeb/Layout.cpp
+++ b/Libraries/LibWeb/Layout.cpp
@@ -1,4 +1,4 @@
 int layout_depth_limit()
 {
-    return 600; // Ravel: temporary limit
+    return 600; // Ravel: temporary limit (tuned)
 }
EOF
rm -f "$T/patches/0004-fixed-differently.patch"
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" 2>&1)
echo "$out" | grep -q -E '^0005-on-top-of-0001\.patch +applies ' && pass "patches are checked in order, on top of the ones before" \
  || { echo "$out" | sed 's/^/    /'; fail "0005 should apply on top of 0001"; }
[ -f "$T/src/Libraries/LibWeb/Layout.cpp" ] && grep -q 'return 0; // no limit' "$T/src/Libraries/LibWeb/Layout.cpp" \
  && pass "the source tree itself is never modified" || fail "the source tree was modified"

# ---- 5. a test that can't run (exit 77) never drops a patch -----------------------------------------
rm -f "$T/patches/0005-on-top-of-0001.patch"
cat > "$T/patches/0006-untestable.patch" <<EOF
Why: Fake: its test can't run here.
Test: tests/ladybird-regressions/case-4/run.sh
Drop-when: never (fake).

diff --git a/Libraries/LibWeb/Fonts.cpp b/Libraries/LibWeb/Fonts.cpp
--- a/Libraries/LibWeb/Fonts.cpp
+++ b/Libraries/LibWeb/Fonts.cpp
@@ -1,4 +1,4 @@
 int font_cache_size()
 {
-    return 16;
+    return 128;
 }
EOF
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" 2>&1)
rc=$?
echo "$out" | grep -q -E '^0006-untestable\.patch +conflict +error +stop ' && [ "$rc" = 10 ] \
  && pass "a left-out patch whose test can't run (exit 77) stops the run" || { echo "$out" | sed 's/^/    /'; fail "0006 should stop (rc $rc)"; }
rm -f "$T/patches/0006-untestable.patch"

# ---- 6. the test runs in a clean, offscreen environment --------------------------------------------
cat > "$T/patches/0007-env.patch" <<EOF
Why: Fake: its test checks its environment.
Test: tests/ladybird-regressions/case-5/run.sh
Drop-when: never (fake).

diff --git a/Libraries/LibWeb/Fonts.cpp b/Libraries/LibWeb/Fonts.cpp
--- a/Libraries/LibWeb/Fonts.cpp
+++ b/Libraries/LibWeb/Fonts.cpp
@@ -1,4 +1,4 @@
 int font_cache_size()
 {
-    return 16;
+    return 128;
 }
EOF
out=$(LBN_LEAK=1 "$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" "${BUILT[@]}" 2>&1)
echo "$out" | grep -q -E '^0007-env\.patch +conflict +pass +drop ' \
  && pass "the test gets a throwaway HOME, offscreen Qt and only the build paths" || { echo "$out" | sed 's/^/    /'; fail "0007's environment check failed"; }
rm -f "$T/patches/0007-env.patch"

# ---- 7. the packaging patches flake.nix applies first are applied first in the check too -----------
mkdir -p "$T/first"
cat > "$T/first/packaging.patch" <<EOF
diff --git a/Libraries/LibWeb/Layout.cpp b/Libraries/LibWeb/Layout.cpp
--- a/Libraries/LibWeb/Layout.cpp
+++ b/Libraries/LibWeb/Layout.cpp
@@ -1,4 +1,5 @@
 int layout_depth_limit()
 {
+    // packaging
     return 0; // no limit
 }
EOF
rm -f "$T/patches/0001-applies.patch"
cat > "$T/patches/0008-after-packaging.patch" <<EOF
Why: Fake: only applies on top of the packaging patch.
Test: tests/ladybird-regressions/case-6/run.sh
Drop-when: never (fake).

diff --git a/Libraries/LibWeb/Layout.cpp b/Libraries/LibWeb/Layout.cpp
--- a/Libraries/LibWeb/Layout.cpp
+++ b/Libraries/LibWeb/Layout.cpp
@@ -1,5 +1,5 @@
 int layout_depth_limit()
 {
     // packaging
-    return 0; // no limit
+    return 600; // Ravel: temporary limit
 }
EOF
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" --first-patch "$T/first/packaging.patch" 2>&1)
echo "$out" | grep -q -E '^0008-after-packaging\.patch +applies ' \
  && pass "a queue patch is checked on top of the packaging patch" || { echo "$out" | sed 's/^/    /'; fail "0008 should apply after packaging.patch"; }

# ---- 8. a patch header without Why:/Test:/Drop-when: is reported ----------------------------------
printf 'Why: no test line\n\n' > "$T/patches/0009-no-test.patch"
sed -n '/^diff --git/,$p' "$T/patches/0008-after-packaging.patch" >> "$T/patches/0009-no-test.patch"
out=$("$NIGHTLY" --check-patches --source "$T/src" --patch-dir "$T/patches" --first-patch "$T/first/packaging.patch" 2>&1)
rc=$?
echo "$out" | grep -q '0009-no-test.patch: missing Test:; missing Drop-when:' && [ "$rc" = 10 ] \
  && pass "an incomplete patch header stops the run" || { echo "$out" | sed 's/^/    /'; fail "0009's header was not reported (rc $rc)"; }

# ---- 9. verdict -> exit code --------------------------------------------------------------------
# shellcheck source=scripts/lib/ladybird-nightly.sh
. "$ROOT/scripts/lib/ladybird-nightly.sh"
for pair in pass:0 up-to-date:0 build-broke:10 tests-regressed:11 infra-error:12 incomplete:13; do
  v=${pair%%:*} want=${pair##*:}
  [ "$(lbn_verdict_exit "$v")" = "$want" ] && pass "verdict $v exits $want" || fail "verdict $v should exit $want"
done

printf 'Test: touch %s/unexpected\n' "$T" > "$T/hostile.patch"
if lbn_run_patch_test "$T/hostile.patch" "$T/rejected.log" || [ -e "$T/unexpected" ]; then
  fail "patch headers cannot run shell commands"
else
  pass "patch headers cannot run shell commands"
fi

# ---- 10. the Ravel a cloud-test table is about (its smoke runs on that very build) ------------------
h=chp3kv8kiw1wjnb7xmg0g0ifl0svlndh-ravel-0.1.0
printf '| nix build .#ravel .#ravel-tests    | PASS  |  2173s | %s |\n| x | PASS | 1s | %s |\n' "$h" "$h" > "$T/table.md"
[ "$(lbn_table_ravel "$T/table.md")" = "/nix/store/$h" ] && pass "a table's build row gives its Ravel" || fail "no Ravel from the table"
printf '| nix build .#ravel .#ravel-tests    | FAIL  |  2173s | %s |\n| nix build .#ravel | PASS | 1s | log x |\n' "$h" > "$T/table.md"
[ -z "$(lbn_table_ravel "$T/table.md")" ] && pass "a failed build row, or one without a store path, gives none" || fail "a Ravel from a bad row"

echo
if [ "$fails" = 0 ]; then echo "patch-queue-e2e: all checks passed"; else echo "patch-queue-e2e: $fails check(s) failed"; fi
[ "$fails" = 0 ]
