//! Rules for text that users enter and others see.

use unicode_normalization::UnicodeNormalization;

const MAX_NAME_CHARS: usize = 32;
const MAX_REASON_CHARS: usize = 200;
const MAX_MESSAGE_CHARS: usize = 2000;
const MAX_FILE_NAME_CHARS: usize = 255;

/// What the web interface calls the console of the server in the audit log.
const CONSOLE_NAMES: [&str; 2] = ["Server console", "Serverkonsole"];
/// What the client calls a message to everybody from those in charge.
const ANNOUNCEMENT_NAMES: [&str; 2] = ["Announcement", "Durchsage"];

/// Names end up in terminals and user lists, so anything that could alter how
/// surrounding text is displayed is refused.
pub fn valid_name(name: &str) -> bool {
    !name.is_empty()
        && name.trim() == name
        && name.chars().count() <= MAX_NAME_CHARS
        && !name.chars().any(|c| invisible(c) || blank(c))
}

/// Names are the same if they only differ in case, in how their characters are drawn, in how
/// these are put together (NFKC), or in their spaces.
pub fn name_key(name: &str) -> String {
    let drawn_alike = name.chars().filter(|c| !matches!(c, '\u{FE00}'..='\u{FE0F}'));
    // The same letter can be one character, or a plain one and its accent, or a wide one.
    let lower = drawn_alike.nfkc().collect::<String>().to_lowercase();
    // Again, as some letters come apart in lower case.
    let key: String = lower.nfkc().collect();
    key.split_whitespace().collect::<Vec<_>>().join(" ")
}

/// A name with ordinary spaces instead of others, which look the same.
pub fn plain_spaces(name: &str) -> String {
    name.trim().chars().map(|c| if other_space(c) { ' ' } else { c }).collect()
}

/// Whether it looks like the console of the server in the audit log. Not even an account may.
pub fn console_name(name: &str) -> bool {
    is_one_of(name, &CONSOLE_NAMES)
}

/// Whether it looks like the console or an announcement, which nobody can take for themselves.
pub fn system_name(name: &str) -> bool {
    console_name(name) || is_one_of(name, &ANNOUNCEMENT_NAMES)
}

fn is_one_of(name: &str, names: &[&str]) -> bool {
    let key = name_key(name);
    names.iter().any(|n| name_key(n) == key)
}

pub fn clean_reason(reason: &str) -> String {
    reason
        .chars()
        .filter(|c| !invisible(*c))
        .take(MAX_REASON_CHARS)
        .collect::<String>()
        .trim()
        .into()
}

/// Text messages may have several lines, and emoji that consist of joined characters.
/// `None` if nothing is left or if it is too long.
pub fn clean_message(text: &str) -> Option<String> {
    let text: String = text
        .chars()
        .filter(|c| matches!(c, '\n' | '\t' | '\u{200C}'..='\u{200F}') || !invisible(*c))
        .collect();
    let text = text.trim();
    (!text.is_empty() && text.chars().count() <= MAX_MESSAGE_CHARS).then(|| text.to_owned())
}

/// A file name without folders. `None` if nothing is left or if it is too long. Receivers
/// still have to make it safe for their own system.
pub fn clean_file_name(name: &str) -> Option<String> {
    let name: String = name
        .chars()
        .filter(|c| !invisible(*c))
        .map(|c| if matches!(c, '/' | '\\') { '_' } else { c })
        .collect();
    let name = name.trim().trim_start_matches('.').trim();
    (!name.is_empty() && name.chars().count() <= MAX_FILE_NAME_CHARS).then(|| name.to_owned())
}

fn invisible(c: char) -> bool {
    c.is_control()
        || matches!(c, '\u{200B}'..='\u{200F}' | '\u{2028}'..='\u{202E}'
            | '\u{2060}'..='\u{206F}' | '\u{FEFF}')
}

/// Spaces that look like the ordinary one, or nearly.
fn other_space(c: char) -> bool {
    c.is_whitespace() && c != ' ' && !invisible(c)
}

/// Characters that show nothing, with which a name could look like another or like none. Texts
/// may have them: some emoji and languages need them.
fn blank(c: char) -> bool {
    matches!(c, '\u{AD}' | '\u{34F}' | '\u{61C}' | '\u{115F}' | '\u{1160}' | '\u{17B4}' | '\u{17B5}'
        | '\u{180B}'..='\u{180F}' | '\u{2800}' | '\u{3164}' | '\u{FFA0}' | '\u{FFF0}'..='\u{FFFB}'
        | '\u{1BCA0}'..='\u{1BCA3}' | '\u{1D173}'..='\u{1D17A}' | '\u{E0000}'..='\u{E0FFF}')
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names() {
        for good in ["Mick", "Jörg 2", "日本", "\u{2764}\u{FE0F}"] {
            assert!(valid_name(good), "{good}");
        }
        for bad in ["", " a", "a\nb", "\u{1b}[31mred", "evil\u{202E}txt", &"x".repeat(33)] {
            assert!(!valid_name(bad), "{bad:?}");
        }
        for bad in ["Ad\u{AD}min", "\u{3164}", "Admin\u{E0041}", "\u{2800}"] {
            assert!(!valid_name(bad), "{bad:?}");
        }
        for space in ['\u{A0}', '\u{2009}', '\u{202F}', '\u{3000}'] {
            let name = format!("Max{space}Muster");
            assert_eq!(plain_spaces(&name), "Max Muster");
        }
        // What was refused before is not made valid by that.
        assert!(!valid_name(&plain_spaces("a\u{2028}b")) && !valid_name(&plain_spaces("a\nb")));
    }

    #[test]
    fn names_that_look_the_same_are_the_same() {
        assert_eq!(name_key(" Admin\u{FE0F} "), "admin");
        assert_ne!(name_key("Admin"), name_key("Adnin"));
        assert_eq!(name_key("J\u{FC}rgen"), name_key("JU\u{308}RGEN"));
        for (one, other) in [
            ("Jörg", "JO\u{308}RG"),
            ("Admin", "Ａｄｍｉｎ"),
            ("Admin", "𝐀𝐝𝐦𝐢𝐧"),
            ("Max Muster", "max\u{A0}muster"),
            ("Max Muster", "Max  Muster"),
            ("İrem", "I\u{307}rem"),
        ] {
            assert_eq!(name_key(one), name_key(other), "{one} {other}");
        }
        for (one, other) in [("Jörg", "Jorg"), ("Max Muster", "MaxMuster"), ("日本", "日木")] {
            assert_ne!(name_key(one), name_key(other), "{one} {other}");
        }
    }

    #[test]
    fn names_of_the_system() {
        for name in ["Announcement", "DURCHSAGE", "server\u{A0}console", "Serverkonsole"] {
            assert!(system_name(name), "{name}");
        }
        assert!(console_name("Server Console") && !console_name("Durchsage"));
        assert!(!system_name("Server") && !system_name("Durchsager"));
    }

    #[test]
    fn file_names() {
        assert_eq!(clean_file_name("../etc/passwd").unwrap(), "_etc_passwd");
        assert_eq!(clean_file_name("bericht\u{202E}fdp.exe").unwrap(), "berichtfdp.exe");
        assert_eq!(clean_file_name("C:\\x\\y.txt").unwrap(), "C:_x_y.txt");
        for bad in ["", " ", "..", &"x".repeat(256)] {
            assert!(clean_file_name(bad).is_none(), "{bad:?}");
        }
    }

    #[test]
    fn messages() {
        assert_eq!(clean_message(" a\r\nb\u{1b}[31m\u{202E} ").unwrap(), "a\nb[31m");
        let family = "\u{1F469}\u{200D}\u{1F467}";
        assert_eq!(clean_message(family).unwrap(), family);
        assert_eq!(clean_message(&"ü".repeat(2000)).unwrap().chars().count(), 2000);
        for bad in ["", " \n ", "\u{202E}", &"x".repeat(2001)] {
            assert_eq!(clean_message(bad), None, "{bad:?}");
        }
    }

    #[test]
    fn reasons() {
        assert_eq!(clean_reason(" too\u{1b} loud\n"), "too loud");
        assert_eq!(clean_reason(&"x".repeat(999)).len(), MAX_REASON_CHARS);
    }
}
