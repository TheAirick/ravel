#!/usr/bin/env python3
"""Unit tests for RAV-163 lossless cosmetic rule rewrites in scripts/build-block-lists.py."""

from __future__ import annotations

import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest


REPO_ROOT = Path(__file__).resolve().parent.parent


def load_module():
    path = Path(__file__).resolve().parent / "build-block-lists.py"
    spec = importlib.util.spec_from_file_location("build_block_lists", path)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


bbl = load_module()


class TestLosslessRewrites(unittest.TestCase):
    def test_already_indexed_selectors_untouched(self) -> None:
        for sel in (
            ".ad-banner",
            "#cookie-modal",
            ".foo.bar",
            ".foo > .bar",
            ".foo[data-x='1']",
            "#ad-box:not(.keep)",
        ):
            self.assertTrue(bbl.is_adblock_indexed_generic_selector(sel), sel)
            self.assertEqual(bbl.rewrite_cosmetic_selector_lossless(sel), (None, None), sel)

    def test_tag_class_and_tag_id_rewrites(self) -> None:
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless("article.cookie-banner"),
            (".cookie-banner:is(article)", "tag_class_to_is"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless("div.-cookie-notice"),
            (".-cookie-notice:is(div)", "tag_class_to_is"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless("ins.adsbygoogle[data-ad-client]"),
            (".adsbygoogle:is(ins)[data-ad-client]", "tag_class_to_is"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless("div#cmp-app-container"),
            ("#cmp-app-container:is(div)", "tag_id_to_is"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless("section#cookie-bar.visible"),
            ("#cookie-bar:is(section).visible", "tag_id_to_is"),
        )

    def test_hex_underscore_and_not_comma_rewrites(self) -> None:
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless(r"#\5f CookieText"),
            ("#_CookieText", "hex_underscore"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless(r"#\5f _accept_cookie"),
            ("#__accept_cookie", "hex_underscore"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless(".ad-area:not(.ad-box, .text-ad)"),
            (".ad-area:not(.ad-box):not(.text-ad)", "not_comma"),
        )
        self.assertEqual(
            bbl.rewrite_cosmetic_selector_lossless(
                ".ad-placeholder:not(#detect, #detect_ad_empire, .adsbox)"
            ),
            (".ad-placeholder:not(#detect):not(#detect_ad_empire):not(.adsbox)", "not_comma"),
        )

    def test_unrewritable_complex_rules_stay_intact(self) -> None:
        for sel in (
            'a[href*=".adglare.net/"]',
            '[id^="google_ads_iframe_"]',
            "[data-ad-cls]",
            "AD-SLOT",
            r"#js\.cookie\.banner",
            "div.a, div.b",
            "header > #notify-bar",
        ):
            self.assertEqual(bbl.rewrite_cosmetic_selector_lossless(sel), (None, None), sel)

    def test_header_and_modified_notice_survive_while_body_comments_strip(self) -> None:
        raw = [
            "[Adblock Plus 2.0]",
            "! Title: EasyList",
            "! Homepage: https://easylist.to/",
            "! Licence: https://easylist.to/pages/licence.html",
            "!",
            "!-----------------------General advert blocking filters-----------------------!",
            "! Body comment to drop",
            "",
            "||ads.example.com^",
            "||ads.example.com^",
            "@@||x.com^$generichide",
            "##article.cookie-banner",
            "##div#cmp-app-container",
            r"###\5f CookieText",
            "##.ad-area:not(.ad-box, .text-ad)",
            "tumblr.com#@#div#cmp-app-container",
            "example.com#@#.ad-area:not(.ad-box, .text-ad)",
            "example.com##+js(set, foo, bar)",
            "##[data-ad-cls]",
        ]
        out, stats = bbl.optimize_list_lines(
            raw,
            upstream_url="https://easylist.to/easylist/easylist.txt",
            rev="63b9d3c5f4cdd59e26d76815da7adb9902d7e2e1",
        )
        self.assertEqual(stats["header_lines_preserved"], 5)
        self.assertEqual(stats["comments_or_blanks_stripped"], 3)
        self.assertEqual(stats["duplicates_stripped"], 1)
        self.assertEqual(stats["tag_class_to_is"], 1)
        self.assertEqual(stats["tag_id_to_is"], 1)
        self.assertEqual(stats["hex_underscore"], 1)
        self.assertEqual(stats["not_comma"], 1)
        self.assertEqual(stats["exceptions_mirrored"], 2)

        # Leading header block survives verbatim at the top.
        self.assertEqual(
            out[:5],
            [
                "[Adblock Plus 2.0]",
                "! Title: EasyList",
                "! Homepage: https://easylist.to/",
                "! Licence: https://easylist.to/pages/licence.html",
                "!",
            ],
        )
        # Modification notice immediately follows the header block.
        self.assertEqual(
            out[5],
            "! Modified by Ravel (rew1): non-header comments/duplicates removed, "
            "4 generic hide rules rewritten to equivalent selectors; "
            "original: https://easylist.to/easylist/easylist.txt@63b9d3c5f4cdd59e26d76815da7adb9902d7e2e1",
        )
        # Section banner and body comment are stripped.
        self.assertNotIn("! Body comment to drop", out)
        self.assertFalse(any("General advert blocking filters" in line for line in out))

        # Rewrites and mirrored exceptions are present.
        self.assertIn("||ads.example.com^", out)
        self.assertIn("@@||x.com^$generichide", out)
        self.assertIn("##.cookie-banner:is(article)", out)
        self.assertIn("###cmp-app-container:is(div)", out)
        self.assertIn("###_CookieText", out)
        self.assertIn("##.ad-area:not(.ad-box):not(.text-ad)", out)
        self.assertIn("tumblr.com#@#div#cmp-app-container", out)
        self.assertIn("tumblr.com#@##cmp-app-container:is(div)", out)
        self.assertIn("example.com#@#.ad-area:not(.ad-box, .text-ad)", out)
        self.assertIn("example.com#@#.ad-area:not(.ad-box):not(.text-ad)", out)
        self.assertIn("example.com##+js(set, foo, bar)", out)
        self.assertIn("##[data-ad-cls]", out)
        self.assertNotIn("##article.cookie-banner", out)
        self.assertNotIn("##div#cmp-app-container", out)

    def test_modified_notice_when_zero_rules_rewritten(self) -> None:
        raw = [
            "[Adblock Plus 1.1]",
            "! Title: EasyPrivacy",
            "! Licence: https://easylist.to/pages/licence.html",
            "!-----------------General tracking systems-----------------!",
            "||tracker.example.com^",
        ]
        out, stats = bbl.optimize_list_lines(
            raw,
            upstream_url="https://easylist.to/easylist/easyprivacy.txt",
            rev="63b9d3c5f4cdd59e26d76815da7adb9902d7e2e1",
        )
        self.assertEqual(stats["header_lines_preserved"], 3)
        self.assertEqual(out[:3], raw[:3])
        self.assertEqual(
            out[3],
            "! Modified by Ravel (rew1): non-header comments/duplicates removed; "
            "original: https://easylist.to/easylist/easyprivacy.txt@63b9d3c5f4cdd59e26d76815da7adb9902d7e2e1",
        )
        self.assertEqual(out[4:], ["||tracker.example.com^"])

    def test_notice_files_document_modifications(self) -> None:
        for rel in (
            "packaging/content-blocking/NOTICE.txt",
            "shell/qml/licenses/easylist.txt",
        ):
            text = (REPO_ROOT / rel).read_text(encoding="utf-8")
            self.assertNotIn("unmodified", text.lower(), rel)
            self.assertIn("modified", text.lower(), rel)

    def test_build_lists_records_optimized_sha256_and_preserves_headers(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            src = root / "src"
            src.mkdir()
            out = root / "out"
            pin_lists = []
            for lid, name, fname, url in (
                ("easyList", "EasyList", "easyList.txt", "https://easylist.to/easylist/easylist.txt"),
                ("easyPrivacy", "EasyPrivacy", "easyPrivacy.txt", "https://easylist.to/easylist/easyprivacy.txt"),
                ("easyListCookie", "EasyList Cookie List", "easyListCookie.txt", "https://secure.fanboy.co.nz/fanboy-cookiemonster.txt"),
            ):
                lines = [
                    "[Adblock Plus 2.0]",
                    f"! Title: {name}",
                    "! Last modified: %timestamp%",
                    "! Homepage: https://easylist.to/",
                    "! Licence: https://easylist.to/pages/licence.html",
                    "!-----------------------Section-----------------------!",
                    "##article.cookie-banner",
                ] + [f"||rule-{i}.example.com^" for i in range(1005)]
                (src / f"{lid}.template").write_text("\n".join(lines) + "\n", encoding="utf-8")
                pin_lists.append(
                    {
                        "id": lid,
                        "name": name,
                        "template": f"{lid}.template",
                        "filename": fname,
                        "upstream_url": url,
                        "license": "GPL-3.0-or-later OR CC-BY-SA-3.0",
                    }
                )
            pin_path = root / "pin.json"
            pin_path.write_text(
                json.dumps(
                    {
                        "repo": "easylist/easylist",
                        "rev": "63b9d3c5f4cdd59e26d76815da7adb9902d7e2e1",
                        "commit_date": "2026-12-18T05:16:21Z",
                        "src_hash": "sha256-test",
                        "lists": pin_lists,
                    }
                ),
                encoding="utf-8",
            )
            bbl.build_lists(src, pin_path, REPO_ROOT / "packaging/content-blocking", out)
            manifest = json.loads((out / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["rev"], "63b9d3c5f4cdd59e26d76815da7adb9902d7e2e1:rew1")
            for entry in manifest["lists"]:
                shipped = (out / entry["filename"]).read_bytes()
                self.assertEqual(entry["optimized_sha256"], hashlib.sha256(shipped).hexdigest())
                self.assertEqual(entry["optimized_bytes"], len(shipped))
                text_lines = shipped.decode("utf-8").splitlines()
                self.assertEqual(text_lines[0], "[Adblock Plus 2.0]")
                self.assertTrue(text_lines[1].startswith("! Title: "))
                self.assertTrue(
                    any(line.startswith("! Modified by Ravel (rew1): ") for line in text_lines[:10])
                )
                self.assertIn("##.cookie-banner:is(article)", text_lines)
                self.assertNotIn("##article.cookie-banner", text_lines)


if __name__ == "__main__":
    unittest.main()
