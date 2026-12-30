/// Sanitizes untrusted page text for safe multiline terminal output by stripping
/// ANSI/OSC/CSI escape sequences and all C0 (except `\n` and `\t`), DEL (`0x7F`),
/// and C1 (`0x80..=0x9F`) control characters.
#[must_use]
pub fn sanitize_terminal_multiline(input: &str) -> String {
    sanitize_terminal_text(input, true)
}

/// Sanitizes untrusted page text for safe single-line terminal fields (`title`,
/// `name`, `href`, `value`, `url`), stripping escape sequences and all C0/DEL/C1
/// control characters while folding `\n`, `\r`, and `\t` to spaces.
#[must_use]
pub fn sanitize_terminal_single_line(input: &str) -> String {
    sanitize_terminal_text(input, false)
}

fn sanitize_terminal_text(input: &str, keep_newlines_and_tabs: bool) -> String {
    let mut out = String::with_capacity(input.len());
    let mut chars = input.chars().peekable();

    while let Some(c) = chars.next() {
        match c {
            // 7-bit ESC introducer: strip CSI, OSC, DCS/PM/APC/SOS, or 2-byte ESC sequence.
            '\u{001B}' => match chars.peek().copied() {
                Some('[') => {
                    chars.next();
                    consume_csi_sequence(&mut chars);
                }
                Some(']') | Some('P') | Some('X') | Some('^') | Some('_') => {
                    chars.next();
                    consume_string_escape_sequence(&mut chars);
                }
                Some(next) if (' '..='~').contains(&next) => {
                    chars.next();
                }
                _ => {}
            },
            // 8-bit C1 CSI (`0x9B`)
            '\u{009B}' => {
                consume_csi_sequence(&mut chars);
            }
            // 8-bit C1 DCS (`0x90`), SOS (`0x98`), OSC (`0x9D`), PM (`0x9E`), APC (`0x9F`)
            '\u{0090}' | '\u{0098}' | '\u{009D}' | '\u{009E}' | '\u{009F}' => {
                consume_string_escape_sequence(&mut chars);
            }
            '\n' | '\t' => {
                if keep_newlines_and_tabs {
                    out.push(c);
                } else {
                    out.push(' ');
                }
            }
            '\r' => {
                if !keep_newlines_and_tabs {
                    out.push(' ');
                }
            }
            '\u{2028}' | '\u{2029}' => out.push(' '),
            // Strip all remaining C0, DEL, C1 control characters and zero-width/bidi/tag characters.
            '\u{0000}'..='\u{001F}'
            | '\u{007F}'..='\u{009F}'
            | '\u{00AD}'
            | '\u{061C}'
            | '\u{FE00}'..='\u{FE0F}'
            | '\u{E0100}'..='\u{E01EF}'
            | '\u{200B}'..='\u{200F}'
            | '\u{202A}'..='\u{202E}'
            | '\u{2060}'..='\u{2064}'
            | '\u{2066}'..='\u{2069}'
            | '\u{FEFF}'
            | '\u{E0000}'..='\u{E007F}' => {}
            normal => out.push(normal),
        }
    }

    out
}

fn consume_csi_sequence(chars: &mut std::iter::Peekable<std::str::Chars<'_>>) {
    for ch in chars.by_ref() {
        let cp = ch as u32;
        if (0x40..=0x7E).contains(&cp) {
            break;
        }
    }
}

fn consume_string_escape_sequence(chars: &mut std::iter::Peekable<std::str::Chars<'_>>) {
    while let Some(ch) = chars.next() {
        match ch {
            '\u{0007}' | '\u{009C}' => break,
            '\u{001B}' if chars.peek() == Some(&'\\') => {
                chars.next();
                break;
            }
            _ => {}
        }
    }
}

#[test]
fn untrusted_unicode_cannot_split_terminal_rows() {
    assert_eq!(
        sanitize_terminal_single_line(
            "a\u{2028}b\u{2029}c\u{00ad}\u{061c}\u{202e}\u{fe0f}\u{e0100}\x1b[31m"
        ),
        "a b c"
    );
}
