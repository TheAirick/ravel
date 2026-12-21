#!/usr/bin/env python3
"""Unit tests for RAV-163 lossless cosmetic rule rewrites in scripts/build-block-lists.py."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import sys
import unittest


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

    def test_optimize_list_lines_mirrors_exceptions_and_strips_noise(self) -> None:
        raw = [
            "[Adblock Plus 2.0]",
            "! Comment line",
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
        out, stats = bbl.optimize_list_lines(raw)
        self.assertEqual(stats["comments_or_blanks_stripped"], 3)
        self.assertEqual(stats["duplicates_stripped"], 1)
        self.assertEqual(stats["tag_class_to_is"], 1)
        self.assertEqual(stats["tag_id_to_is"], 1)
        self.assertEqual(stats["hex_underscore"], 1)
        self.assertEqual(stats["not_comma"], 1)
        self.assertEqual(stats["exceptions_mirrored"], 2)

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


if __name__ == "__main__":
    unittest.main()
