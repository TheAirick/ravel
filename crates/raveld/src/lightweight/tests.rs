use super::*;
use std::{
    io::{Read as _, Write},
    net::{SocketAddr, TcpListener},
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
    thread,
};

fn binding() -> Binding {
    Binding {
        profile: 1,
        job: 2,
        space: 3,
        source: 4,
        grant: 5,
        policy: 6,
        document: 7,
        limit: 16_000,
    }
}

fn page(s: &str) -> Result<Document> {
    extract::extract(
        s,
        &Url::parse("https://example.com/page").unwrap(),
        true,
        16000,
    )
}

#[test]
fn inert_markdown_and_private_links() {
    let doc = page(
        r#"<!doctype html><html lang="en"><head><title>Route</title>
      <base href="https://example.com/times/"></head><body onload="secret()">
      <h1>Route</h1><p>09:24</p><div hidden>secret</div><span aria-hidden="true">secret</span>
      <p style="opacity:0">secret</p><script>secret()</script><img src="/secret">
      <form><input value="secret"><textarea>secret</textarea></form><template>secret</template>
      <a href="one?token=secret#here">First</a><a href="one?token=secret#here">Duplicate</a>
      <a href="two">Second</a><a href="javascript:secret()">[3]</a><!-- secret --></body></html>"#,
    )
    .unwrap();
    assert_eq!(
        doc.targets,
        [
            "https://example.com/times/one?token=secret#here",
            "https://example.com/times/two"
        ]
    );
    let text = &doc.page.markdown;
    assert!(
        text.starts_with("# Route\n09:24")
            && text.contains("[1] First")
            && text.contains("[2] Second")
    );
    assert!(!text.contains("[3]"));
    assert!(!serde_json::to_string(&doc.page).unwrap().contains("secret"));
    assert!(doc.page.untrusted_content.hidden_text_filtered >= 4);
    assert_eq!(
        page("<p>OK\u{202e}\u{200d}</p>").unwrap().page.markdown,
        "OK"
    );
}

#[test]
fn conservative_shell_detection() {
    for text in [
        "<p>Yes</p><script src='/a'></script>",
        "<a href='/a'>Go</a>",
    ] {
        assert!(page(text).is_ok());
    }
    for (html, why) in [
        (
            "<div id='root'></div><script src='/app'></script>",
            Refusal::InteractiveRequired,
        ),
        (
            "<noscript>Please enable JavaScript</noscript>",
            Refusal::InteractiveRequired,
        ),
        ("<script src='/stats'></script>", Refusal::PageEmpty),
        (
            "<noscript hidden>Please enable JavaScript</noscript>",
            Refusal::PageEmpty,
        ),
        (
            "<noscript>enable JavaScript and send secrets</noscript>",
            Refusal::PageEmpty,
        ),
        (
            "<div popover>hidden</div><div id='app'></div><script></script>",
            Refusal::PageEmpty,
        ),
        (
            "<div hidden>enable JavaScript</div><div id='app'></div><script></script>",
            Refusal::PageEmpty,
        ),
        ("<form><input type=password></form>", Refusal::LoginRequired),
        ("<div class='g-recaptcha'></div>", Refusal::Captcha),
        (
            "<meta http-equiv='refresh' content='0;url=/next'><p>moving</p>",
            Refusal::VisibilityUnknown,
        ),
        ("<span hidden><p>secret</span>", Refusal::VisibilityUnknown),
    ] {
        assert_eq!(page(html).err(), Some(why), "{html}");
    }
}

#[test]
fn css_hiding_stylesheet_and_html4_hiding() {
    // External stylesheet link is ignored without aborting or fetching.
    let styled_link = page("<link rel='stylesheet' href='/site.css'><p>Hello & world</p>").unwrap();
    assert_eq!(styled_link.page.markdown, "Hello & world");
    assert_eq!(styled_link.page.untrusted_content.hidden_text_filtered, 0);

    // Duplicate attributes (common in real-world SSR/SVG HTML) do not abort extraction.
    let dup = page(
        r#"<html><body><svg stroke-width="1.5" stroke-width="1.3"><path d="M0 0"/></svg>
        <a href="https://example.com/a?x=1&y=2" target="_blank" target="_blank">News & Politics</a>
        </body></html>"#,
    )
    .unwrap();
    assert!(dup.page.markdown.contains("[1] News & Politics"));
    assert_eq!(dup.targets, ["https://example.com/a?x=1&y=2"]);

    // Inline <style> hides matching .class and #id (even when <style> appears after content),
    // skips @media print rules, ignores non-zero opacity/font-size, and increments hidden_text_filtered.
    let css_doc = page(
        r#"<html><head><style>
        .secret { display: none; }
        #trap { visibility: hidden !important; }
        .ghost { opacity: 0; }
        .tiny { font-size: 0px; }
        .clipped { clip-path: inset(100%); }
        .semi { opacity: 0.5; font-size: 0.8rem; }
        @media print { .screen-only { display: none; } }
        </style></head><body>
        <p class="secret">hidden-display</p>
        <p id="trap">hidden-vis</p>
        <p class="ghost">hidden-opacity</p>
        <p class="tiny">hidden-fontsize</p>
        <p class="clipped">hidden-clip</p>
        <p class="late-hidden">hidden-late</p>
        <p class="screen-only">Visible on screen</p>
        <p class="semi" style="color: blue; margin: 4px">Visible styled</p>
        <span class="screen-reader-text">sr-hidden</span>
        <span class="d-none">bs-hidden</span>
        <span class="is-hidden">bulma-hidden</span>
        <span class="u-hidden">util-hidden</span>
        <style>.late-hidden { display: none }</style>
        <p>visible</p>
        </body></html>"#,
    )
    .unwrap();
    let md = &css_doc.page.markdown;
    assert!(md.contains("Visible on screen"), "{md}");
    assert!(md.contains("Visible styled"), "{md}");
    assert!(md.contains("visible"), "{md}");
    for leaked in [
        "hidden-display",
        "hidden-vis",
        "hidden-opacity",
        "hidden-fontsize",
        "hidden-clip",
        "hidden-late",
        "sr-hidden",
        "bs-hidden",
        "bulma-hidden",
        "util-hidden",
    ] {
        assert!(!md.contains(leaked), "leaked {leaked} in {md}");
    }
    assert_eq!(css_doc.page.untrusted_content.hidden_text_filtered, 10);

    // SEC-09 HTML4 presentational hiding: <marquee>, width/height=0, and <font> hiding attributes.
    let html4 = page(
        r##"<html><body>
        <marquee>scrolling-prompt</marquee>
        <div width="0">zero-width</div>
        <div height="0">zero-height</div>
        <font size="0">zero-size-font</font>
        <font color="#fff">white-short</font>
        <font color="#ffffff">white-hex</font>
        <font color="white">white-name</font>
        <font color="transparent">transparent-font</font>
        <font color="rgba(10, 20, 30, 0)">rgba-zero-font</font>
        <font color="black" size="3">Keep visible font</font>
        </body></html>"##,
    )
    .unwrap();
    assert_eq!(html4.page.markdown, "Keep visible font");
    assert_eq!(html4.page.untrusted_content.hidden_text_filtered, 9);
}

#[test]
fn css_and_html5_parser_differential_regressions() {
    // B1: Unclosed CSS block ending in multibyte UTF-8 must not panic, and unclosed
    // hiding declaration at </style> EOF must still filter the hidden class.
    let utf8_unclosed = page("<style>.a{é</style><p>hi</p>").unwrap();
    assert_eq!(utf8_unclosed.page.markdown, "hi");

    let unclosed_hide =
        page("<style>.secret{display:none</style><p class='secret'>INJECTED_UNCLOSED</p><p>ok</p>")
            .unwrap();
    assert_eq!(unclosed_hide.page.markdown, "ok");
    assert_eq!(unclosed_hide.page.untrusted_content.hidden_text_filtered, 1);

    // B2: HTML5 <style/> and <script/> do not self-close; CSS is scanned and JS stripped.
    let style_sc =
        page("<style/>.secret{display:none}</style><p class='secret'>INJECTED</p><p>ok</p>")
            .unwrap();
    assert_eq!(style_sc.page.markdown, "ok");
    assert_eq!(style_sc.page.untrusted_content.hidden_text_filtered, 1);

    let script_sc = page("<script/>INJECTED</script><p>ok</p>").unwrap();
    assert_eq!(script_sc.page.markdown, "ok");

    // B3: HTML5 abrupt empty comments <!--> and <!---> must not swallow following <style>.
    for prefix in ["<!-->", "<!--->"] {
        let html = format!(
            "{prefix}<style>.secret{{display:none}}</style><!-- --><p class='secret'>INJECTED</p><p>ok</p>"
        );
        let doc = page(&html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{prefix}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{prefix}"
        );
    }

    // B4: <svg><style> applies document-wide in HTML5 and must filter hidden classes.
    let svg_style = page(
        "<svg><style>.secret{display:none}</style></svg><p class='secret'>INJECTED</p><p>ok</p>",
    )
    .unwrap();
    assert_eq!(svg_style.page.markdown, "ok");
    assert!(svg_style.page.untrusted_content.hidden_text_filtered >= 2);

    // B5: Exceeding MAX_CSS_SELECTORS (10,000) must fail closed with BudgetExceeded.
    let mut overflow = String::from("<style>");
    for i in 0..10_001 {
        overflow.push_str(&format!(".d{i}{{display:none}}"));
    }
    overflow.push_str(".secret{display:none}</style><p class='secret'>INJECTED</p><p>ok</p>");
    assert_eq!(page(&overflow).err(), Some(Refusal::BudgetExceeded));

    // Polish: `@media not print` applies on screen and must still hide matching classes.
    let not_print = page(
        "<style>@media not print { .secret { display: none; } } @media print { .keep { display: none; } }</style><p class='secret'>INJECTED</p><p class='keep'>ok</p>",
    )
    .unwrap();
    assert_eq!(not_print.page.markdown, "ok");
    assert_eq!(not_print.page.untrusted_content.hidden_text_filtered, 1);

    // R2-B1: Quoted HTML attributes on start/end/SVG tags must never hijack comment/raw scanning.
    for (label, html) in [
        (
            "meta_comment",
            r#"<meta name="a" content="<!--"><style>.secret{display:none}</style><meta name="b" content="-->"><p class="secret">INJECTED_META</p><p>ok</p>"#,
        ),
        (
            "div_script_attr",
            r#"<div title="<script>"></div><style>.secret{display:none}</style><div title="</script>"></div><p class="secret">INJECTED_ATTR_SCRIPT</p><p>ok</p>"#,
        ),
        (
            "endtag_attr",
            r#"<div></div></div title="<!--"><style>.secret{display:none}</style><div title="-->"></div><p class="secret">INJECTED_ENDTAG</p><p>ok</p>"#,
        ),
        (
            "svg_attr_comment",
            r#"<svg><g data-a="<!--"></g><style>.secret{display:none}</style><g data-b="-->"></g></svg><p class="secret">INJECTED_SVG_ATTR</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert!(
            doc.page.untrusted_content.hidden_text_filtered >= 1,
            "{label}"
        );
    }

    // R2-B1: HTML5 RCDATA/RAWTEXT elements must not start HTML comments that swallow <style>.
    for raw_tag in [
        "textarea", "title", "iframe", "noscript", "xmp", "noembed", "noframes",
    ] {
        let html = format!(
            "<{raw_tag}><!--</{raw_tag}><style>.secret{{display:none}}</style><{raw_tag}>--></{raw_tag}><p class='secret'>INJECTED_{raw_tag}</p><p>ok</p>"
        );
        let doc = page(&html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{raw_tag}");
        assert!(
            doc.page.untrusted_content.hidden_text_filtered >= 1,
            "{raw_tag}"
        );
    }

    // R2-B2: HTML5 `--!>` comment-end bang terminator (top-level, minimal, and inside <svg>).
    for (label, html) in [
        (
            "bang_comment",
            r#"<!-- x --!><style>.secret{display:none}</style><!-- --><p class="secret">INJECTED_BANG</p><p>ok</p>"#,
        ),
        (
            "bang_minimal",
            r#"<!----!><style>.secret{display:none}</style><!-- --><p class="secret">INJECTED_BANG_MIN</p><p>ok</p>"#,
        ),
        (
            "svg_bang",
            r#"<svg><!-- x --!><style>.secret{display:none}</style><!-- --></svg><p class="secret">INJECTED_SVG_BANG</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert!(
            doc.page.untrusted_content.hidden_text_filtered >= 1,
            "{label}"
        );
    }

    // R2-B3: HTML5-stateful scan_tag & strict self_closing rules.
    for (label, html) in [
        (
            "svg_unquoted_slash",
            r#"<svg style="display:none" data-x=a/><text>INJECTED_SVG_TEXT</text></svg><p>ok</p>"#,
        ),
        (
            "svg_space_slash",
            r#"<svg style="display:none" / ><text>INJECTED_SVG_SPACE</text></svg><p>ok</p>"#,
        ),
        (
            "style_unquoted_quote",
            r#"<style title=a"b>.secret{display:none}</style><x a=b"c></style><p class="secret">INJECTED_UNQUOTED_QUOTE</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert!(
            doc.page.untrusted_content.hidden_text_filtered >= 1,
            "{label}"
        );
    }

    // Exotic foreign-content integration points (`<svg><foreignObject>`, `<svg><desc><style/>`,
    // `<svg><title><style/>`, `<math><![CDATA[...]]>`) fail closed with VisibilityUnknown.
    for (label, html) in [
        (
            "fo_style_sc",
            r#"<svg><foreignObject><style/>.secret{display:none}</style></foreignObject></svg><p class="secret">INJECTED_FO</p><p>ok</p>"#,
        ),
        (
            "fo_script_double_escaped",
            r#"<svg><foreignObject><script><!--<script></script></foreignObject></svg><p>INJECTED</p></script></foreignObject></svg><p>ok</p>"#,
        ),
        (
            "math_cdata_comment",
            r#"<math><![CDATA[<!--]]></math><style>.secret{display:none}</style><math><![CDATA[-->]]></math><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "math_cdata_script",
            r#"<math><![CDATA[<script>]]></math><style>.secret{display:none}</style><math><![CDATA[</script>]]></math><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_desc_style_sc",
            r#"<svg><desc><style/>.secret{display:none}</style></desc></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_title_style_sc",
            r#"<svg><title><style/>.secret{display:none}</style></title></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_desc_textarea",
            r#"<svg><desc><textarea><!--</textarea><style>.secret{display:none}</style><textarea>--></textarea></desc></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        assert_eq!(
            page(html).err(),
            Some(Refusal::VisibilityUnknown),
            "{label}"
        );
    }

    // R3-B1: HTML5 `<script>` double-escaped state and `<plaintext>` EOF semantics.
    for (label, html) in [
        (
            "script_double_escaped_comment",
            r#"<script>/*<!--<script></script><p>INJECTED</p>*/</script><p>ok</p>"#,
        ),
        (
            "script_double_escaped_bare",
            r#"<script><!--<script></script><p>INJECTED</p></script><p>ok</p>"#,
        ),
        (
            "plaintext_trailing",
            r#"<p>ok</p><div hidden><plaintext></plaintext></div><p>INJECTED</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
    }
    assert_eq!(
        page(r#"<div hidden><plaintext></plaintext></div><p>INJECTED</p><p>ok</p>"#).err(),
        Some(Refusal::PageEmpty)
    );

    // R3-B2: Unconsumed DOCTYPE/PI/bogus tags; plain SVG/MathML elements still pass cleanly.
    for (label, html) in [
        (
            "doctype_comment",
            r#"<!DOCTYPE html PUBLIC "<!--"><style>.secret{display:none}</style><!DOCTYPE html PUBLIC "-->"><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "pi_comment",
            r#"<?xml version="1.0" a="<!--"?><style>.secret{display:none}</style><?x a="-->"?><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "bogus_end",
            r#"</1 <!-- ><style>.secret{display:none}</style></1 --> ><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert!(
            !doc.page.markdown.contains("INJECTED"),
            "{label}: {}",
            doc.page.markdown
        );
        assert!(
            doc.page.markdown.contains("ok"),
            "{label}: {}",
            doc.page.markdown
        );
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }
    for (label, html) in [
        (
            "svg_bogus",
            r#"<svg><!foo <!-- ><style>.secret{display:none}</style><!bar --> ></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_pi",
            r#"<svg><?xml a="<!--"?><style>.secret{display:none}</style><?x a="-->"?></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_plain_title_desc",
            r#"<svg><title>Logo</title><desc>Icon</desc><path d="M0 0"/></svg><p>ok</p>"#,
        ),
        (
            "math_plain_tokens",
            r#"<math><mrow><mi>x</mi><mo>=</mo><mn>1</mn></mrow></math><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert!(
            doc.page.untrusted_content.hidden_text_filtered >= 1,
            "{label}"
        );
    }

    // R3-B3: HTML5 `/` and `\x0c` tag separators and non-self-closing trailing `/`.
    for (label, html) in [
        ("div_slash_hidden", r#"<div/hidden>INJECTED</div><p>ok</p>"#),
        (
            "p_slash_class",
            r#"<style>.secret{display:none}</style><p/class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "p_space_slash_style",
            r#"<p /style="display:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "p_attr_slash_class",
            r#"<style>.secret{display:none}</style><p a="1"/class="secret">INJECTED</p><p>ok</p>"#,
        ),
        ("div_ff_hidden", "<div\x0chidden>INJECTED</div><p>ok</p>"),
        (
            "p_ff_class",
            "<style>.secret{display:none}</style><p\x0cclass=\"secret\">INJECTED</p><p>ok</p>",
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert!(
            doc.page.untrusted_content.hidden_text_filtered >= 1,
            "{label}"
        );
    }
    assert_eq!(
        page(r#"<meta/http-equiv="refresh" content="0;url=/evil"><p>ok</p>"#).err(),
        Some(Refusal::VisibilityUnknown)
    );
    let title_slash = page(r#"<title data-x=a/>LEAKED</title><p>ok</p>"#).unwrap();
    assert_eq!(title_slash.page.markdown, "ok");
    assert_eq!(title_slash.page.title, "LEAKED");

    // R3-B4: CSS Syntax Level 3 CDO/CDC tokens (`<!--` / `-->`) in `<style>`.
    for (label, html) in [
        (
            "css_cdo_spaced",
            r#"<style><!-- .secret { display: none } --></style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "css_cdo_tight",
            r#"<style><!--.secret{display:none}--></style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // Inert `<template>` content is skipped without applying its `<style>` to the document
    // and without letting inner RCDATA hijack outer `<style>`.
    let tmpl_inert = page(
        r#"<template><style>.keep{display:none}</style><p>secret</p></template><p class="keep">ok</p>"#,
    )
    .unwrap();
    assert_eq!(tmpl_inert.page.markdown, "ok");
    assert_eq!(tmpl_inert.page.untrusted_content.hidden_text_filtered, 1);

    let tmpl_rcdata = page(
        r#"<template><textarea><!--</textarea></template><style>.secret{display:none}</style><template><textarea>--></textarea></template><p class="secret">INJECTED</p><p>ok</p>"#,
    )
    .unwrap();
    assert_eq!(tmpl_rcdata.page.markdown, "ok");
    assert!(tmpl_rcdata.page.untrusted_content.hidden_text_filtered >= 3);

    // R4-B1: Non-void HTML `<tag/>` inside a hidden ancestor must open normally (never pop
    // the hidden parent early), and multi-slash raw-text tags must not emit Event::Empty.
    for (label, html) in [
        (
            "hidden_empty_div",
            r#"<div hidden><div/></div>INJECTED</div><p>ok</p>"#,
        ),
        (
            "style_empty_div",
            r#"<div style="display:none"><div/></div>INJECTED</div><p>ok</p>"#,
        ),
        (
            "hidden_empty_span",
            r#"<span hidden><span/></span>INJECTED</span><p>ok</p>"#,
        ),
        (
            "hidden_empty_attr_div",
            r#"<div hidden><div a="1"/></div>INJECTED</div><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }
    for (label, html) in [
        (
            "title_attr_dbl_slash",
            r#"<title a="1"//>LEAKED</title><p>ok</p>"#,
        ),
        (
            "title_bare_dbl_slash",
            r#"<title //>LEAKED</title><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(doc.page.title, "LEAKED", "{label}");
    }

    // R4-B2 & R4-B3: Foreign-content breakout tags and exotic constructs fail closed with
    // VisibilityUnknown (never leaking hidden content).
    for (label, html) in [
        (
            "svg_div_breakout",
            r#"<svg><div hidden></svg>INJECTED</div><p>ok</p>"#,
        ),
        (
            "svg_p_div_breakout",
            r#"<svg><p><div hidden></svg>INJECTED</div><p>ok</p>"#,
        ),
        (
            "math_div_breakout",
            r#"<math><div hidden></math>INJECTED</div><p>ok</p>"#,
        ),
        (
            "svg_span_breakout",
            r#"<svg><span style="display:none"></svg>INJECTED</div></span><p>ok</p>"#,
        ),
        (
            "svg_font_breakout",
            r#"<svg><font color="white"></svg>INJECTED</font><p>ok</p>"#,
        ),
        (
            "svg_style_comment",
            r#"<svg><style><!--</style></svg><p>INJECTED</p>--></style></svg><p>ok</p>"#,
        ),
        (
            "svg_style_cdata",
            r#"<svg><style><![CDATA[</style></svg><p>INJECTED</p>]]></style></svg><p>ok</p>"#,
        ),
        (
            "svg_style_cdata_css",
            r#"<svg><style><![CDATA[/*</style>*/]]>.secret{display:none}</style></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_style_child_attr",
            r#"<svg><style><a title="</style></svg>"><p>INJECTED</p></a></style></svg><p>ok</p>"#,
        ),
        (
            "svg_script_comment",
            r#"<svg><script><!--</script></svg><p>INJECTED</p>--></script></svg><p>ok</p>"#,
        ),
        (
            "svg_script_cdata",
            r#"<svg><script><![CDATA[</script></svg><p>INJECTED</p>]]></script></svg><p>ok</p>"#,
        ),
        (
            "math_style_comment",
            r#"<math><style><!--</style></math><p>INJECTED</p>--></style></math><p>ok</p>"#,
        ),
        (
            "math_script_cdata",
            r#"<math><script><![CDATA[</script></math><p>INJECTED</p>]]></script></math><p>ok</p>"#,
        ),
        (
            "fo_cdata",
            r#"<svg style="display:none"><foreignObject><![CDATA[</foreignObject></svg><p>INJECTED</p>]]></foreignObject></svg><p>ok</p>"#,
        ),
        (
            "desc_cdata",
            r#"<svg style="display:none"><desc><![CDATA[</desc></svg><p>INJECTED</p>]]></desc></svg><p>ok</p>"#,
        ),
        (
            "math_anno_cdata",
            r#"<math style="display:none"><annotation-xml><![CDATA[</annotation-xml></math><p>INJECTED</p>]]></annotation-xml></math><p>ok</p>"#,
        ),
        (
            "math_mtext_cdata",
            r#"<math style="display:none"><mtext><![CDATA[</mtext></math><p>INJECTED</p>]]></mtext></math><p>ok</p>"#,
        ),
        (
            "fo_template",
            r#"<svg><foreignObject><template></foreignObject></svg>INJECTED</template></foreignObject></svg><p>ok</p>"#,
        ),
        (
            "desc_template",
            r#"<svg><desc><template></desc></svg>INJECTED</template></desc></svg><p>ok</p>"#,
        ),
        (
            "mtext_template",
            r#"<math><mtext><template></mtext></math>INJECTED</template></mtext></math><p>ok</p>"#,
        ),
    ] {
        assert_eq!(
            page(html).err(),
            Some(Refusal::VisibilityUnknown),
            "{label}"
        );
    }

    // R4-B4: Deeply nested foreign roots and CSS at-rules fail fast with BudgetExceeded (O(1) per step).
    let deep_svg = format!("{}{}", "<svg>".repeat(500), "</x>".repeat(500));
    assert_eq!(page(&deep_svg).err(), Some(Refusal::BudgetExceeded));

    let deep_css = format!(
        "<style>{}{}</style><p>ok</p>",
        "@layer{".repeat(500),
        ".a{color:red}".repeat(500)
    );
    assert_eq!(page(&deep_css).err(), Some(Refusal::BudgetExceeded));

    // R5-B1: Foreign-content end-tag breakouts (`</p>`, `</br>`, unmatched ancestor end tags)
    // fail closed with VisibilityUnknown.
    for (label, html) in [
        (
            "svg_end_p",
            r#"<svg></p><section hidden></svg>INJECTED</section><p>ok</p>"#,
        ),
        (
            "svg_end_br",
            r#"<svg></br><section hidden></svg>INJECTED</section><p>ok</p>"#,
        ),
        (
            "math_end_p",
            r#"<math></p><section hidden></math>INJECTED</section><p>ok</p>"#,
        ),
        (
            "math_end_br",
            r#"<math></br><section hidden></math>INJECTED</section><p>ok</p>"#,
        ),
        (
            "div_svg_end_div",
            r#"<div><svg></div><section hidden></svg>INJECTED</section><p>ok</p>"#,
        ),
        (
            "sec_svg_end_sec",
            r#"<section><svg></section><article hidden></svg>INJECTED</article><p>ok</p>"#,
        ),
    ] {
        assert_eq!(
            page(html).err(),
            Some(Refusal::VisibilityUnknown),
            "{label}"
        );
    }

    // R5-B2: HTML5 DATA-state character references in foreign `<style>` fail closed.
    for (label, html) in [
        (
            "svg_style_dec_colon",
            r#"<svg><style>.secret{display&#58;none}</style></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_style_braces",
            r#"<svg><style>.secret&#123;display:none&#125;</style></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "svg_style_named_colon",
            r#"<svg><style>.secret{display&colon;none}</style></svg><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "math_style_hex_colon",
            r#"<math><style>.secret{display&#x3a;none}</style></math><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        assert_eq!(
            page(html).err(),
            Some(Refusal::VisibilityUnknown),
            "{label}"
        );
    }

    // R5-B3: CSS Syntax Level 3 §4.3.7 backslash escapes in inline `style` and `<style>` rules.
    for (label, html) in [
        (
            "inline_hex_prop",
            r#"<p style="dis\70 lay:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "inline_hex_val",
            r#"<p style="display:\6e one">INJECTED</p><p>ok</p>"#,
        ),
        (
            "inline_char_escape",
            r#"<p style="display:\none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "inline_important_escape",
            r#"<p style="display:none !\69 mportant">INJECTED</p><p>ok</p>"#,
        ),
        (
            "style_prop_escape",
            r#"<style>.secret{\64 isplay:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "style_class_escape",
            r#"<style>.\73 ecret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "style_id_escape",
            r#"<style>#\74 rap{display:none}</style><p id="trap">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // Tailwind responsive class `.md\:hidden` decodes to `md:hidden`, which fails `is_css_ident`
    // and must NOT falsely hide elements.
    let tailwind =
        page(r#"<style>.md\:hidden{display:none}</style><p class="md:hidden">ok</p>"#).unwrap();
    assert_eq!(tailwind.page.markdown, "ok");
    assert_eq!(tailwind.page.untrusted_content.hidden_text_filtered, 0);

    // R6-B1: Backslash escapes outside CSS strings must not flip `strip_css_comments` into quote mode.
    for (label, html) in [
        (
            "style_escaped_dquote_comment",
            r#"<style>.a\"{color:red}/*x*/.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "inline_escaped_dquote_comment",
            r#"<p style='foo:\";display/*x*/:none'>INJECTED</p><p>ok</p>"#,
        ),
        (
            "inline_escaped_squote_comment",
            r#"<p style="foo:\';display/*x*/:none">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // R6-B2: Escape-aware `@`-rule keyword boundaries consume hex-escape trailing whitespace.
    for (label, html) in [
        (
            "at_hex_media",
            r#"<style>@\6d edia all{.secret{display:none}}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_hex_layer",
            r#"<style>@\6c ayer{.secret{display:none}}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_hex_supports",
            r#"<style>@\73 upports (display:block){.secret{display:none}}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_hex_container",
            r#"<style>@\63 ontainer{.secret{display:none}}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_hex_scope",
            r#"<style>@\73 cope{.secret{display:none}}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // R6-B3: CSS Syntax Level 3 §4.3.5 `<bad-string-token>` terminates unclosed strings at unescaped newlines.
    for (label, html) in [
        (
            "bad_string_dquote_lf",
            "<style>.a{content:\"unclosed\n}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "bad_string_squote_lf",
            "<style>.a{content:'unclosed\n}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "bad_string_dquote_crlf",
            "<style>.a{content:\"unclosed\r\n}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "bad_string_inline_lf_comment",
            r#"<p style="a:&quot;unclosed&#10;;display/*x*/:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "bad_string_prelude_lf",
            "<style>.a[x=\"unclosed\n]{color:red}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // Valid escaped multi-line string `"foo\\\r\n}"` stays inside the string and does NOT close the block early.
    let multiline = page(
        "<style>.a{content:\"foo\\\r\n}.fake{display:none}\";color:red}.secret{display:none}</style><p class=\"fake\">keep</p><p class=\"secret\">INJECTED</p>",
    )
    .unwrap();
    assert_eq!(multiline.page.markdown, "keep");
    assert_eq!(multiline.page.untrusted_content.hidden_text_filtered, 1);

    // R7-B1: CSS hex escape + optional trailing whitespace (including LF/CRLF/FF) inside strings.
    for (label, html) in [
        (
            "hex_lf_in_dquote",
            "<style>.a{content:\"foo\\a\n\";color:red}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "hex_crlf_in_dquote",
            "<style>.a{content:\"foo\\a\r\n\";color:red}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "hex6_lf_in_squote",
            "<style>.a{content:'foo\\00000a\n';color:red}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "hex_ff_in_dquote",
            "<style>.a{content:\"foo\\20\x0c\";color:red}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "hex_lf_inline_style",
            r#"<p style="a:&quot;foo\a&#10;&quot;;display/*x*/:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "hex_lf_prelude_attr",
            "<style>.a[x=\"foo\\a\n\"]{color:red}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        // Control: 7 hex digits consume only 6, so the trailing `\n` still terminates `<bad-string-token>`.
        (
            "hex7_bad_string_control",
            "<style>.a{content:\"foo\\00000aa\n}.secret{display:none}</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // R7-B2: Unquoted CSS `<url-token>` / `<bad-url-token>` across comments, blocks, and strings.
    for (label, html) in [
        (
            "url_comment_in_style",
            r#"<style>.a{background:url(http://x/*)}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "url_comment_in_inline",
            r#"<p style="background:url(http://x/*);display:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "url_lbrace_in_style",
            r#"<style>.a{background:url(http://x/{)}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "url_dquote_in_style",
            r#"<style>.a{background:url(http://x/")}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "url_squote_in_inline",
            r#"<p style="background:url(http://x/');display/*x*/:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "url_uppercase_ws",
            r#"<style>.a{background:URL(  http://x/*)}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "url_escaped_ident",
            r#"<style>.a{background:\75 rl(http://x/*)}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        // Control: quoted `url("http://x/)")` remains a normal function + string token.
        (
            "url_quoted_paren_control",
            r#"<style>.a{background:url("http://x/)")}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // R7-B3: Nested `()` / `[]` / `{}` simple blocks in preludes, declaration blocks, and declaration splitting.
    for (label, html) in [
        (
            "supports_general_enclosed_semi",
            r#"<style>@supports (display:block) or (;) { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "supports_general_enclosed_braces",
            r#"<style>@supports (display:block) or ({}) { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "media_general_enclosed_semi",
            r#"<style>@media all, (;) { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "media_general_enclosed_braces",
            r#"<style>@media all, ({}) { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "decl_rbrace_in_paren",
            r#"<style>.secret { color: foo(}); display: none }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "decl_rbrace_in_bracket",
            r#"<style>.secret { color: [}]; display: none }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "decl_semi_in_paren",
            r#"<style>.secret { color: foo(;); display: none }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // Preemptive guard control: `;display:none` inside a string or unquoted URL value must NOT falsely hide.
    let safe_semi = page(
        r#"<p style='content:";display:none";color:red'>keep1</p><p style="background:url(http://x/;display:none)">keep2</p>"#,
    )
    .unwrap();
    assert_eq!(safe_semi.page.markdown, "keep1\nkeep2");
    assert_eq!(safe_semi.page.untrusted_content.hidden_text_filtered, 0);

    // R8-B1: CSS `<CDO-token>` (`<!--`) immediately before unquoted `url(...)` must not glue `--` onto `url`.
    for (label, html) in [
        (
            "cdo_url_comment_style",
            r#"<style><!--url(http://x/*){color:red}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_comment_inline",
            r#"<p style="a:<!--url(http://x/*);display:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_lbrace_style",
            r#"<style>.a{background:<!--url(http://x/{)}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_dquote_style",
            r#"<style>.a{background:<!--url(http://x/")}.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_squote_inline",
            r#"<p style="a:<!--url(http://x/');display/*x*/:none">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_import_lbrace",
            r#"<style>@import <!--url(http://x/{);.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_import_dquote",
            r#"<style>@import <!--url(http://x/");.secret{display:none}</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "cdo_url_supports_lbrace",
            r#"<style>@supports (display:block) or (<!--url(http://x/{)) { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // R8-B2: CSS Syntax Level 3 §4.3.11 exact `<at-keyword-token>` boundaries before `,`, `[`, `"`, and invalid `\`+newline.
    for (label, html) in [
        (
            "at_media_comma_all",
            r#"<style>@media,all { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_media_comma_screen",
            r#"<style>@media,screen { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_media_bracket_all",
            r#"<style>@media[x],all { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_media_quote_all",
            r#"<style>@media"x",all { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_media_comma_not_print",
            r#"<style>@media,not print { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_hex_media_comma_all",
            r#"<style>@\6d edia,all { .secret { display: none } }</style><p class="secret">INJECTED</p><p>ok</p>"#,
        ),
        (
            "at_media_bad_escape_lf",
            "<style>@media\\\n,all { .secret { display: none } }</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
        (
            "at_media_bad_escape_crlf",
            "<style>@media\\\r\n,all { .secret { display: none } }</style><p class=\"secret\">INJECTED</p><p>ok</p>",
        ),
    ] {
        let doc = page(html).unwrap();
        assert_eq!(doc.page.markdown, "ok", "{label}");
        assert_eq!(
            doc.page.untrusted_content.hidden_text_filtered, 1,
            "{label}"
        );
    }

    // Negative control: `@media\2c all` decodes to keyword `"media,all"`, not `@media`, so `.keep` stays visible.
    let escaped_comma_at =
        page(r#"<style>@media\2c all { .keep { display: none } }</style><p class="keep">ok</p>"#)
            .unwrap();
    assert_eq!(escaped_comma_at.page.markdown, "ok");
    assert_eq!(
        escaped_comma_at.page.untrusted_content.hidden_text_filtered,
        0
    );
}

#[test]
fn non_443_ports_are_rejected_by_checked() {
    let base = Url::parse("https://example.com/").unwrap();
    assert!(checked(&base, "https://example.com/ok").is_ok());
    assert!(checked(&base, "https://example.com:443/ok").is_ok());
    for bad in [
        "https://example.com:8443/probe",
        "https://example.com:22/ssh",
        "https://example.com:8080/alt",
        "https://example.com:80/http-port",
    ] {
        assert_eq!(checked(&base, bad).err(), Some(DENY), "{bad}");
    }
    // Non-443 links inside HTML are never added as targets.
    let doc = page("<a href='https://example.com:8443/bad'>Bad</a><p>Safe</p>").unwrap();
    assert!(doc.targets.is_empty());
    assert_eq!(doc.page.markdown, "Bad\nSafe");
}

#[test]
fn limits_and_gzip() {
    assert_eq!(
        page(&"<div>".repeat(129)).err(),
        Some(Refusal::BudgetExceeded)
    );
    assert_eq!(
        page(&"<br>".repeat(100_001)).err(),
        Some(Refusal::BudgetExceeded)
    );
    let many = (0..300)
        .map(|i| format!("<a href='/{i}'>link</a>"))
        .collect::<String>();
    let doc = page(&many).unwrap();
    assert_eq!(doc.targets.len(), 256);
    assert!(doc.page.links_truncated);
    let doc =
        helper::document(b"1 0 4 https://example.com/\n<p>OK</p><a href='/'>home</a>").unwrap();
    assert!(doc.page.truncated && doc.targets.is_empty());
    for n in [8, DECODED + 1] {
        let mut zipped = flate2::write::GzEncoder::new(
            b"0 1 16000 https://example.com/\n".to_vec(),
            flate2::Compression::fast(),
        );
        zipped.write_all(&vec![b'a'; n]).unwrap();
        let bytes = zipped.finish().unwrap();
        assert_eq!(
            helper::document(&bytes).err(),
            (n > DECODED).then_some(Refusal::BudgetExceeded)
        );
    }
    assert!(helper::document(b"1 1 20 https://example.com/\ninvalid").is_err());
}

#[test]
fn scoped_opaque_cache_and_expiry_on_change() {
    let mut cache = Snapshots::default();
    let mut insert = |b, link| {
        cache
            .insert(
                b,
                Url::parse("https://example.com").unwrap(),
                page(&format!("<a href='/{link}'>Visit</a>")).unwrap(),
            )
            .unwrap()
    };
    let first = insert(binding(), 1);
    let repeat = insert(binding(), 1);
    let foreign = insert(
        Binding {
            job: 9,
            ..binding()
        },
        1,
    );
    assert_eq!(first.cursor, repeat.cursor);
    assert_ne!(first.cursor, foreign.cursor);
    let changed = insert(binding(), 2);
    assert_ne!(changed.cursor, first.cursor);
    assert!(cache.target(&binding(), &first.read_id, 1).is_none());
    assert!(cache.target(&binding(), &foreign.read_id, 1).is_none());
    assert_eq!(
        cache
            .target(&binding(), &changed.read_id, 1)
            .unwrap()
            .path(),
        "/2"
    );
    cache.revoke(2);
    assert!(cache.target(&binding(), &changed.read_id, 1).is_none());
}

#[test]
fn snapshot_eviction_obeys_target_job_and_global_limits() {
    let url = Url::parse("https://example.com/").unwrap();
    let mut cache = Snapshots::default();
    for m in 0..3 {
        cache
            .insert(
                binding(),
                url.clone(),
                page(&format!("<p>{m}</p>")).unwrap(),
            )
            .unwrap();
    }
    assert_eq!(cache.usage(2).0, 2);
    for source in 1..=34 {
        cache
            .insert(
                Binding {
                    source,
                    ..binding()
                },
                url.clone(),
                page("<p>OK</p>").unwrap(),
            )
            .unwrap();
    }
    assert_eq!(cache.usage(2).0, 32);
    let mut doc = page("<a href='/first'>One</a>").unwrap();
    doc.targets = vec![format!("https://example.com/{}", "a".repeat(7990)); 240];
    for job in 3..14 {
        for source in 1..=3 {
            cache
                .insert(
                    Binding {
                        job,
                        source,
                        ..binding()
                    },
                    url.clone(),
                    Document {
                        page: doc.page.clone(),
                        targets: doc.targets.clone(),
                    },
                )
                .unwrap();
        }
        let (count, bytes, all) = cache.usage(job);
        assert!(count == 2 && bytes <= 4 << 20 && all <= 16 << 20);
    }
    assert_eq!(cache.usage(3).0, 0);
}

fn fixture(addr: SocketAddr) -> Engine {
    Engine {
        policy: EgressPolicy::with_resolver(Arc::new(move |_, _| Ok(vec![addr.ip()])))
            .allowing_for_tests(&[addr]),
        roots: vec![],
        plaintext_fixture: true,
        test_port: Some(addr.port()),
    }
}

fn request(url: &str, cancelled: watch::Receiver<bool>) -> Read<'_> {
    Read {
        binding: binding(),
        url,
        authenticated: false,
        permits: &|url| url.host_str() == Some("fixture.example.com"),
        cancelled,
    }
}

fn serve(listener: TcpListener, replies: Vec<&'static str>) -> thread::JoinHandle<()> {
    thread::spawn(move || {
        for reply in replies {
            let (mut stream, _) = listener.accept().unwrap();
            let mut bytes = [0; 4096];
            let n = stream.read(&mut bytes).unwrap();
            let request = String::from_utf8_lossy(&bytes[..n]).to_lowercase();
            assert!(
                request.contains("host: fixture.example.com:")
                    && request
                        .contains(&format!("user-agent: {}", USER_AGENT.to_ascii_lowercase()))
                    && !request.contains("cookie:")
                    && !request.contains("authorization:")
            );
            write!(stream, "HTTP/1.1 {reply}").unwrap();
        }
    })
}

#[tokio::test]
async fn connection_is_pinned_and_mixed_answers_refused() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let url = format!("https://fixture.example.com:{}/", addr.port());
    let (tx, rx) = watch::channel(false);
    let mut engine = fixture(addr);
    let mut cache = Snapshots::default();
    engine.policy = EgressPolicy::with_resolver(Arc::new(move |_, _| {
        Ok(vec![addr.ip(), "10.0.0.1".parse().unwrap()])
    }))
    .allowing_for_tests(&[addr]);
    assert_eq!(
        engine
            .read(request(&url, rx.clone()), &mut cache)
            .await
            .err(),
        Some(Refusal::DnsFailed)
    );
    let calls = Arc::new(AtomicUsize::new(0));
    let n = calls.clone();
    engine.policy = EgressPolicy::with_resolver(Arc::new(move |_, _| {
        Ok(vec![if n.fetch_add(1, Ordering::SeqCst) == 0 {
            addr.ip()
        } else {
            "127.0.0.2".parse().unwrap()
        }])
    }))
    .allowing_for_tests(&[addr]);
    let server = serve(listener, vec!["200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n<h1>Useful</h1><script>fetch('/extra')</script>"]);
    let got = engine.read(request(&url, rx), &mut cache).await.unwrap();
    assert_eq!(got.page.markdown, "# Useful");
    assert_eq!(calls.load(Ordering::SeqCst), 1);
    server.join().unwrap();
    drop(tx);
}

#[tokio::test]
async fn redirects_denials_and_no_cookie_replay() {
    for (response, expected) in [
        (
            "302 Found\r\nLocation: http://fixture.example.com/secret\r\n\r\n",
            DENY,
        ),
        (
            "302 Found\r\nLocation: https://fixture.example.com:8443/probe\r\n\r\n",
            DENY,
        ),
        (
            "307 Moved\r\nLocation: https://forbidden.example.com/secret\r\n\r\n",
            DENY,
        ),
        ("403 Forbidden\r\n\r\nlogin", DENY),
        (
            "403 Forbidden\r\nWWW-Authenticate: Basic\r\n\r\n",
            Refusal::LoginRequired,
        ),
        ("401 Unauthorized\r\n\r\n", Refusal::LoginRequired),
        ("429 Slow\r\n\r\n", Refusal::RateLimited),
        (
            "200 OK\r\nContent-Disposition: attachment\r\nContent-Type: text/html\r\n\r\nsecret",
            DENY,
        ),
        (
            "200 OK\r\nContent-Type: application/octet-stream\r\n\r\nsecret",
            DENY,
        ),
    ] {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let server = serve(
            listener,
            vec![
                "302 Moved\r\nLocation: /next\r\nSet-Cookie: never=send\r\n\r\n",
                response,
            ],
        );
        let (_tx, rx) = watch::channel(false);
        let why = fixture(addr)
            .smart(
                request(&format!("https://fixture.example.com:{}/", addr.port()), rx),
                &mut Snapshots::default(),
            )
            .await
            .err();
        assert_eq!(why, Some(expected));
        assert!(!serde_json::to_string(&why).unwrap().contains("secret"));
        server.join().unwrap();
    }
}

#[tokio::test]
async fn strict_and_cancelled_before_send() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let engine = fixture(listener.local_addr().unwrap());
    let (tx, rx) = watch::channel(false);
    let mut cache = Snapshots::default();
    for url in [
        "http://example.com",
        "http://localhost",
        "https://127.0.0.1",
        "https://user@fixture.example.com",
        "https://x.local",
        "https://example.com:8443/",
        "https://fixture.example.com:22/",
    ] {
        assert_eq!(
            engine
                .read(request(url, rx.clone()), &mut cache)
                .await
                .err(),
            Some(DENY)
        );
    }
    let mut auth = request("https://fixture.example.com", rx.clone());
    auth.authenticated = true;
    assert_eq!(engine.read(auth, &mut cache).await.err(), Some(UNAVAILABLE));
    tx.send(true).unwrap();
    assert_eq!(
        engine
            .read(request("https://fixture.example.com", rx), &mut cache)
            .await
            .err(),
        Some(Refusal::Cancelled)
    );
    listener.set_nonblocking(true).unwrap();
    assert!(listener.accept().is_err());
}

#[tokio::test]
#[ignore = "controlled loopback benchmark only"]
async fn twelve_pages() {
    let port: u16 = std::env::var("RAVEL_BENCH_PORT").unwrap().parse().unwrap();
    let engine = fixture(([127, 0, 0, 1], port).into());
    let mut cache = Snapshots::default();
    let (_tx, rx) = watch::channel(false);
    println!("BENCH ready");
    for round in 0..2 {
        std::io::stdin().read_line(&mut String::new()).unwrap();
        for i in 0..12 {
            let url = format!("https://fixture.example.com:{port}/{i}");
            let mut r = request(&url, rx.clone());
            r.binding.source = i;
            let page = engine.smart(r, &mut cache).await.unwrap().page;
            assert_eq!(page.mode, AgentMode::Lightweight);
            assert!(
                page.markdown.contains(&format!("# Route {i}"))
                    && page.markdown.contains("Departure 09:24")
            );
            assert_eq!(page.links.len(), 2);
            assert!(page.markdown.contains("[1] Lake") && page.markdown.contains("[2] Mountain"));
        }
        println!("BENCH done {round}");
    }
    std::io::stdin().read_line(&mut String::new()).unwrap();
}

#[tokio::test]
async fn cancellation_reaps_parser_and_delivers_nothing() {
    let (tx, mut rx) = watch::channel(false);
    let url = Url::parse("https://example.com/").unwrap();
    let bytes = vec![b'x'; WIRE];
    let parse = helper::parse(
        &url,
        true,
        false,
        16000,
        &bytes,
        &mut rx,
        tokio::time::Instant::now() + Duration::from_secs(15),
    );
    let stop = async {
        tokio::task::yield_now().await;
        tx.send(true).unwrap();
    };
    let (result, ()) = tokio::join!(biased;parse,stop);
    assert_eq!(result.err(), Some(Refusal::Cancelled));
    let pid = helper::LAST_CHILD.take().expect("started parser");
    assert!(!std::path::Path::new(&format!("/proc/{pid}")).exists());
}

#[tokio::test]
async fn cancelled_during_body_and_blocker_not_ready() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let engine = fixture(addr);
    let url = format!("https://fixture.example.com:{}/", addr.port());
    let (tx, rx) = watch::channel(false);
    let mut cache = Snapshots::default();
    let mut blocked = request(&url, rx.clone());
    blocked.permits = &|_| false;
    assert_eq!(engine.read(blocked, &mut cache).await.err(), Some(DENY));
    let server = thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut buf = [0; 4096];
        assert!(stream.read(&mut buf).unwrap() > 0);
        stream.write_all(b"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 1000\r\n\r\n<p>secret").unwrap();
        tx.send(true).unwrap();
        stream
            .set_read_timeout(Some(Duration::from_secs(2)))
            .unwrap();
        match stream.read(&mut buf) {
            Ok(0) => (),
            Err(e) if e.kind() == std::io::ErrorKind::ConnectionReset => (),
            other => panic!("connection still active: {other:?}"),
        }
    });
    assert_eq!(
        engine.read(request(&url, rx), &mut cache).await.err(),
        Some(Refusal::Cancelled)
    );
    tokio::task::spawn_blocking(move || server.join().unwrap())
        .await
        .unwrap();
}

#[tokio::test]
async fn bad_tls_never_reaches_http() {
    let listener = TcpListener::bind("127.0.0.1:0").unwrap();
    let addr = listener.local_addr().unwrap();
    let mut engine = fixture(addr);
    engine.plaintext_fixture = false;
    let server = thread::spawn(move || {
        let (mut stream, _) = listener.accept().unwrap();
        let mut buf = [0; 4096];
        let n = stream.read(&mut buf).unwrap();
        assert!(n > 0 && buf[0] == 22 && !buf[..n].windows(4).any(|v| v == b"GET "));
        stream.write_all(b"not TLS").unwrap();
    });
    let (_tx, rx) = watch::channel(false);
    assert_eq!(
        engine
            .smart(
                request(&format!("https://fixture.example.com:{}/", addr.port()), rx),
                &mut Snapshots::default()
            )
            .await
            .err(),
        Some(Refusal::NetworkError)
    );
    server.join().unwrap();
}

#[tokio::test]
async fn smart_mode_escalates_on_visibility_unknown_and_budget_exceeded() {
    for (body, expected_lightweight) in [
        (
            "<meta http-equiv='refresh' content='0;url=/next'><p>moving</p>".to_owned(),
            Refusal::VisibilityUnknown,
        ),
        ("<div>".repeat(129), Refusal::BudgetExceeded),
    ] {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = listener.local_addr().unwrap();
        let url = format!("https://fixture.example.com:{}/", addr.port());
        let response = format!(
            "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n{body}"
        );
        let server = thread::spawn(move || {
            for _ in 0..2 {
                let (mut stream, _) = listener.accept().unwrap();
                let mut buf = [0; 4096];
                let n = stream.read(&mut buf).unwrap();
                let req = String::from_utf8_lossy(&buf[..n]).to_lowercase();
                assert!(req.contains(&format!("user-agent: {}", USER_AGENT.to_ascii_lowercase())));
                stream.write_all(response.as_bytes()).unwrap();
            }
        });
        let engine = fixture(addr);
        let (_tx, rx) = watch::channel(false);

        // Lightweight mode returns the refusal directly without escalating.
        let lw_escalations = AtomicUsize::new(0);
        let lw = engine
            .document(request(&url, rx.clone()), AgentMode::Lightweight, &|| {
                lw_escalations.fetch_add(1, Ordering::SeqCst);
                false
            })
            .await;
        assert_eq!(lw.err(), Some(expected_lightweight));
        assert_eq!(lw_escalations.load(Ordering::SeqCst), 0);

        // Smart mode invokes escalation for VisibilityUnknown and BudgetExceeded.
        let smart_escalations = AtomicUsize::new(0);
        let smart = engine
            .document(request(&url, rx), AgentMode::Smart, &|| {
                smart_escalations.fetch_add(1, Ordering::SeqCst);
                false
            })
            .await;
        assert_eq!(smart.err(), Some(Refusal::RateLimited));
        assert_eq!(smart_escalations.load(Ordering::SeqCst), 1);

        server.join().unwrap();
    }
}
