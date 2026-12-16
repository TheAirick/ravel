//! `ravel launchers` (RAV-60): opt-in hookup of the plain-text recipes in
//! `integrations/launchers/` into a desktop launcher's user config.
//!
//! Nothing is written until the user runs `ravel launchers connect <name>`. Every file Ravel
//! writes carries a header line ("… Installed by: ravel launchers connect <name> [ravel:<hash>]")
//! whose hash covers the rest of the file, so Ravel can tell its own untouched files from files
//! the user wrote or changed:
//!
//! - `connect` is idempotent: an identical file is left alone; Ravel's own older file is replaced;
//!   anything else (the user's own file, or Ravel's file the user edited, or a symlink) is first
//!   moved aside to `<file>.before-ravel-<time>` (or `<file>.ravel-edited-<time>`).
//! - `disconnect` removes exactly the files Ravel wrote and still recognises, keeps a file the user
//!   edited as `<file>.ravel-edited-<time>`, never touches a file Ravel didn't write, and puts back
//!   the user's file that `connect` moved aside.
//!
//! The recipes are embedded in the `ravel` binary (a few KB), so no data directory is needed.

use serde::Serialize;
use std::env;
use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};
use thiserror::Error;

#[cfg(unix)]
use std::os::unix::fs::PermissionsExt;

/// The phrase that marks a Ravel-written file (followed by the launcher id and the hash token).
pub const MARKER: &str = "Installed by: ravel launchers connect";
const TOKEN_PREFIX: &str = " [ravel:";
const HEADER_SCAN_LINES: usize = 8;
const BACKUP_BEFORE: &str = ".before-ravel-";
const BACKUP_EDITED: &str = ".ravel-edited-";

/// Where a recipe file goes.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Base {
    /// `$XDG_DATA_HOME` (default `~/.local/share`).
    Data,
    /// `$XDG_CONFIG_HOME` (default `~/.config`).
    Config,
}

#[derive(Debug, Clone, Copy)]
struct RecipeFile {
    base: Base,
    /// Path under `base`.
    rel: &'static str,
    source: &'static str,
    executable: bool,
    /// Shared by several recipes (the generic dmenu script): removed only when no other
    /// connected recipe still uses it.
    shared: bool,
}

#[derive(Debug, Clone, Copy)]
struct Recipe {
    id: &'static str,
    name: &'static str,
    binaries: &'static [&'static str],
    plugs_in: &'static str,
    files: &'static [RecipeFile],
    /// Directories Ravel made for this recipe, removed (innermost first) when left empty.
    owned_dirs: &'static [(Base, &'static str)],
    how_to_open: &'static str,
    notes: &'static [&'static str],
}

const LAUNCHERS_DIR: &str = "ravel/launchers";

const SRC_DMENU: &str = include_str!("../../../integrations/launchers/dmenu/ravel-dmenu");
const SRC_DESKTOP: &str = include_str!("../../../integrations/launchers/dmenu/ravel-tabs.desktop");
const SRC_FUZZEL: &str = include_str!("../../../integrations/launchers/fuzzel/ravel-fuzzel");
const SRC_WOFI: &str = include_str!("../../../integrations/launchers/wofi/ravel-wofi");
const SRC_TOFI: &str = include_str!("../../../integrations/launchers/tofi/ravel-tofi");
const SRC_BEMENU: &str = include_str!("../../../integrations/launchers/bemenu/ravel-bemenu");
const SRC_ANYRUN: &str = include_str!("../../../integrations/launchers/anyrun/ravel-anyrun");
const SRC_ROFI: &str = include_str!("../../../integrations/launchers/rofi/ravel-rofi");
const SRC_WALKER: &str = include_str!("../../../integrations/launchers/walker/ravel.lua");
const SRC_VICINAE: &str = include_str!("../../../integrations/launchers/vicinae/ravel-vicinae");
const SRC_VICINAE_SCRIPT: &str =
    include_str!("../../../integrations/launchers/vicinae/ravel-tabs.sh");
const SRC_KRUNNER: &str = include_str!("../../../integrations/launchers/krunner/ravel-krunner");
const SRC_KRUNNER_DESKTOP: &str =
    include_str!("../../../integrations/launchers/krunner/ravel.desktop");
const SRC_KRUNNER_SERVICE: &str =
    include_str!("../../../integrations/launchers/krunner/org.ravelbrowser.krunner.service");
const SRC_ULAUNCHER_MANIFEST: &str =
    include_str!("../../../integrations/launchers/ulauncher/manifest.json");
const SRC_ULAUNCHER_MAIN: &str = include_str!("../../../integrations/launchers/ulauncher/main.py");
const SRC_ULAUNCHER_ICON: &str =
    include_str!("../../../integrations/launchers/ulauncher/images/icon.svg");

const fn data(rel: &'static str, source: &'static str, executable: bool) -> RecipeFile {
    RecipeFile {
        base: Base::Data,
        rel,
        source,
        executable,
        shared: false,
    }
}

const DMENU_SHARED: RecipeFile = RecipeFile {
    base: Base::Data,
    rel: "ravel/launchers/ravel-dmenu",
    source: SRC_DMENU,
    executable: true,
    shared: true,
};

// `~/.local/share/ravel` is Ravel's own data directory: removed only if it is empty.
const OWN_LAUNCHERS_DIR: &[(Base, &str)] = &[(Base::Data, LAUNCHERS_DIR), (Base::Data, "ravel")];

const DMENU_HOW: &str = "Bind @LAUNCHERS_DIR@/ravel-@LAUNCHER@ to a key in your compositor, or pick \"Ravel Tabs\" in @LAUNCHER_NAME@'s app list.";

macro_rules! dmenu_recipe {
    ($id:literal, $name:literal, $bin:literal, $src:expr, $how:literal) => {
        Recipe {
            id: $id,
            name: $name,
            binaries: &[$bin],
            plugs_in: $how,
            files: &[
                DMENU_SHARED,
                data(concat!("ravel/launchers/ravel-", $id), $src, true),
                data(
                    concat!("applications/ravel-tabs-", $id, ".desktop"),
                    SRC_DESKTOP,
                    false,
                ),
            ],
            owned_dirs: OWN_LAUNCHERS_DIR,
            how_to_open: DMENU_HOW,
            notes: &[],
        }
    };
}

const RECIPES: &[Recipe] = &[
    Recipe {
        id: "walker",
        name: "Walker",
        binaries: &["walker", "elephant"],
        plugs_in: "Elephant Lua menu (Walker's provider system): ~/.config/elephant/menus/ravel.lua",
        files: &[RecipeFile {
            base: Base::Config,
            rel: "elephant/menus/ravel.lua",
            source: SRC_WALKER,
            executable: false,
            shared: false,
        }],
        owned_dirs: &[],
        how_to_open: "walker --provider menus:ravel (restart Elephant once so it sees the new menu: systemctl --user restart elephant, or omarchy-restart-walker on Omarchy)",
        notes: &[],
    },
    Recipe {
        id: "rofi",
        name: "Rofi",
        binaries: &["rofi"],
        plugs_in: "script mode (rofi -show ravel), or dmenu mode with --dmenu; X11 and Wayland",
        files: &[
            DMENU_SHARED,
            data("ravel/launchers/ravel-rofi", SRC_ROFI, true),
            data("applications/ravel-tabs-rofi.desktop", SRC_DESKTOP, false),
        ],
        owned_dirs: OWN_LAUNCHERS_DIR,
        how_to_open: DMENU_HOW,
        notes: &[],
    },
    dmenu_recipe!(
        "fuzzel",
        "Fuzzel",
        "fuzzel",
        SRC_FUZZEL,
        "dmenu mode (fuzzel --dmenu) through the shared ravel-dmenu script"
    ),
    dmenu_recipe!(
        "wofi",
        "Wofi",
        "wofi",
        SRC_WOFI,
        "dmenu mode (wofi --dmenu) through the shared ravel-dmenu script"
    ),
    Recipe {
        id: "vicinae",
        name: "Vicinae",
        binaries: &["vicinae"],
        plugs_in: "a script command (\"Ravel Tabs\") that opens Vicinae's dmenu mode through the shared ravel-dmenu script",
        files: &[
            DMENU_SHARED,
            data("ravel/launchers/ravel-vicinae", SRC_VICINAE, true),
            data("vicinae/scripts/ravel-tabs.sh", SRC_VICINAE_SCRIPT, true),
        ],
        owned_dirs: OWN_LAUNCHERS_DIR,
        how_to_open: "Run \"Ravel Tabs\" in Vicinae (use \"Reload Script Directories\" once), or bind @LAUNCHERS_DIR@/ravel-vicinae to a key.",
        notes: &[],
    },
    Recipe {
        id: "krunner",
        name: "KRunner",
        binaries: &["krunner"],
        plugs_in: "D-Bus runner (org.kde.krunner1), started on demand by D-Bus",
        files: &[
            data("ravel/launchers/ravel-krunner", SRC_KRUNNER, true),
            data("krunner/dbusplugins/ravel.desktop", SRC_KRUNNER_DESKTOP, false),
            data(
                "dbus-1/services/org.ravelbrowser.krunner.service",
                SRC_KRUNNER_SERVICE,
                false,
            ),
        ],
        owned_dirs: OWN_LAUNCHERS_DIR,
        how_to_open: "Type two or more letters in KRunner (Alt+Space). If Ravel doesn't show up yet, restart KRunner once: kquitapp6 krunner",
        notes: &["Needs python3 with dbus-python and PyGObject (python3-dbus, python3-gi; on Arch: python-dbus, python-gobject)."],
    },
    Recipe {
        id: "ulauncher",
        name: "Ulauncher",
        binaries: &["ulauncher"],
        plugs_in: "Python extension (extension API 2): ~/.local/share/ulauncher/extensions/com.ravelbrowser.tabs",
        files: &[
            data(
                "ulauncher/extensions/com.ravelbrowser.tabs/manifest.json",
                SRC_ULAUNCHER_MANIFEST,
                false,
            ),
            data(
                "ulauncher/extensions/com.ravelbrowser.tabs/main.py",
                SRC_ULAUNCHER_MAIN,
                false,
            ),
            data(
                "ulauncher/extensions/com.ravelbrowser.tabs/images/icon.svg",
                SRC_ULAUNCHER_ICON,
                false,
            ),
        ],
        owned_dirs: &[
            (Base::Data, "ulauncher/extensions/com.ravelbrowser.tabs/images"),
            (Base::Data, "ulauncher/extensions/com.ravelbrowser.tabs"),
        ],
        how_to_open: "Restart Ulauncher once, then type \"rt \" and a few letters.",
        notes: &[],
    },
    dmenu_recipe!(
        "tofi",
        "Tofi",
        "tofi",
        SRC_TOFI,
        "dmenu mode (reads stdin) through the shared ravel-dmenu script"
    ),
    dmenu_recipe!(
        "bemenu",
        "bemenu",
        "bemenu",
        SRC_BEMENU,
        "dmenu mode (reads stdin) through the shared ravel-dmenu script"
    ),
    dmenu_recipe!(
        "anyrun",
        "Anyrun",
        "anyrun",
        SRC_ANYRUN,
        "Anyrun's bundled stdin plugin (libstdin.so) through the shared ravel-dmenu script"
    ),
];

/// Launchers that need no recipe (they speak palette.sock themselves).
const BUILT_IN: &[(&str, &str, &str)] = &[(
    "runic",
    "Runic Palette",
    "RunicOS's Runic Palette reads palette.sock itself (see integrations/launchers/runic/README.md); there is nothing to connect.",
)];

/// Errors from `ravel launchers`.
#[derive(Debug, Error)]
pub enum LaunchersError {
    #[error("unknown launcher '{0}' (choose one of: {1})")]
    Unknown(String, String),
    #[error("{0}")]
    NothingToConnect(String),
    #[error("HOME is not set, so Ravel doesn't know where your launcher's config lives")]
    NoHome,
    #[error("{path}: {source}")]
    Io {
        path: PathBuf,
        #[source]
        source: io::Error,
    },
    #[error("{0} is a directory, not a file; leaving it alone")]
    NotAFile(PathBuf),
}

fn io_err(path: &Path) -> impl FnOnce(io::Error) -> LaunchersError + '_ {
    move |source| LaunchersError::Io {
        path: path.to_path_buf(),
        source,
    }
}

/// The user's directories the recipes are written into.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LauncherDirs {
    pub home: PathBuf,
    pub config_home: PathBuf,
    pub data_home: PathBuf,
    /// `$PATH` directories, to see which launchers are installed.
    pub path: Vec<PathBuf>,
}

impl LauncherDirs {
    /// Reads `HOME`, `XDG_CONFIG_HOME`, `XDG_DATA_HOME` and `PATH` (relative XDG values are
    /// ignored, as the XDG spec says).
    pub fn from_env() -> Result<Self, LaunchersError> {
        let home = env::var_os("HOME")
            .map(PathBuf::from)
            .filter(|p| p.is_absolute())
            .ok_or(LaunchersError::NoHome)?;
        let xdg = |var: &str, fallback: &str| {
            env::var_os(var)
                .map(PathBuf::from)
                .filter(|p| p.is_absolute())
                .unwrap_or_else(|| home.join(fallback))
        };
        Ok(Self {
            config_home: xdg("XDG_CONFIG_HOME", ".config"),
            data_home: xdg("XDG_DATA_HOME", ".local/share"),
            path: env::var_os("PATH")
                .map(|raw| env::split_paths(&raw).collect())
                .unwrap_or_default(),
            home,
        })
    }

    fn base(&self, base: Base) -> &Path {
        match base {
            Base::Data => &self.data_home,
            Base::Config => &self.config_home,
        }
    }

    fn launchers_dir(&self) -> PathBuf {
        self.data_home.join(LAUNCHERS_DIR)
    }

    /// `~/…` for paths under HOME, for messages.
    #[must_use]
    pub fn pretty(&self, path: &Path) -> String {
        match path.strip_prefix(&self.home) {
            Ok(rest) => format!("~/{}", rest.display()),
            Err(_) => path.display().to_string(),
        }
    }
}

// ---- headers and hashes -------------------------------------------------------------------------

fn fnv1a64(data: &[u8]) -> u64 {
    let mut hash: u64 = 0xcbf2_9ce4_8422_2325;
    for byte in data {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x0000_0100_0000_01b3);
    }
    hash
}

/// Byte offset where the hash token goes: after the marker and the launcher id that follows it.
fn token_position(content: &str) -> Option<usize> {
    let mut offset = 0;
    for line in content.split_inclusive('\n').take(HEADER_SCAN_LINES) {
        if let Some(idx) = line.find(MARKER) {
            let mut pos = offset + idx + MARKER.len();
            let rest = &content[pos..];
            if let Some(word) = rest.strip_prefix(' ') {
                let len = word
                    .bytes()
                    .take_while(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || *b == b'-')
                    .count();
                if len > 0 {
                    pos += 1 + len;
                }
            }
            return Some(pos);
        }
        offset += line.len();
    }
    None
}

/// Puts the `[ravel:<hash>]` token into a recipe's header line.
fn stamp(content: &str) -> String {
    let pos = token_position(content).expect("every recipe file has a Ravel header");
    let token = format!("{TOKEN_PREFIX}{:016x}]", fnv1a64(content.as_bytes()));
    let mut out = String::with_capacity(content.len() + token.len());
    out.push_str(&content[..pos]);
    out.push_str(&token);
    out.push_str(&content[pos..]);
    out
}

/// Who a file on disk belongs to.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum FileState {
    /// Not there.
    Missing,
    /// Ravel's file, exactly what `connect` writes now.
    Current,
    /// Ravel's file, untouched, from an older recipe.
    Outdated,
    /// Ravel's file that someone changed since.
    Edited,
    /// Not written by Ravel (or a symlink, or not readable as text).
    NotRavels,
}

fn classify(path: &Path, desired: &str) -> Result<FileState, LaunchersError> {
    let meta = match fs::symlink_metadata(path) {
        Ok(meta) => meta,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(FileState::Missing),
        Err(err) => return Err(io_err(path)(err)),
    };
    if meta.is_dir() {
        return Err(LaunchersError::NotAFile(path.to_path_buf()));
    }
    if !meta.is_file() {
        return Ok(FileState::NotRavels);
    }
    let bytes = fs::read(path).map_err(io_err(path))?;
    let Ok(text) = String::from_utf8(bytes) else {
        return Ok(FileState::NotRavels);
    };
    if text == desired {
        return Ok(FileState::Current);
    }
    let Some(pos) = token_position(&text) else {
        return Ok(FileState::NotRavels);
    };
    let rest = &text[pos..];
    let Some(after) = rest.strip_prefix(TOKEN_PREFIX) else {
        return Ok(FileState::NotRavels);
    };
    let hex: String = after.chars().take(16).collect();
    if hex.len() != 16
        || !hex.bytes().all(|b| b.is_ascii_hexdigit())
        || after.as_bytes().get(16) != Some(&b']')
    {
        return Ok(FileState::NotRavels);
    }
    let token_len = TOKEN_PREFIX.len() + 17;
    let mut body = String::with_capacity(text.len());
    body.push_str(&text[..pos]);
    body.push_str(&text[pos + token_len..]);
    if format!("{:016x}", fnv1a64(body.as_bytes())) == hex {
        Ok(FileState::Outdated)
    } else {
        Ok(FileState::Edited)
    }
}

// ---- the recipes, resolved for one user ---------------------------------------------------------

fn find_recipe(name: &str) -> Result<&'static Recipe, LaunchersError> {
    let id = name.trim().to_ascii_lowercase();
    if let Some(recipe) = RECIPES.iter().find(|r| r.id == id) {
        return Ok(recipe);
    }
    if let Some((_, _, why)) = BUILT_IN.iter().find(|(bid, _, _)| *bid == id) {
        return Err(LaunchersError::NothingToConnect((*why).to_owned()));
    }
    Err(LaunchersError::Unknown(
        name.to_owned(),
        launcher_ids().join(", "),
    ))
}

/// Every launcher `ravel launchers connect` knows, most popular first.
#[must_use]
pub fn launcher_ids() -> Vec<&'static str> {
    RECIPES.iter().map(|r| r.id).collect()
}

fn fill(template: &str, recipe: &Recipe, dirs: &LauncherDirs) -> String {
    template
        .replace("@LAUNCHERS_DIR@", &dirs.launchers_dir().to_string_lossy())
        .replace("@LAUNCHER_NAME@", recipe.name)
        .replace("@LAUNCHER@", recipe.id)
}

fn target(file: &RecipeFile, dirs: &LauncherDirs) -> PathBuf {
    dirs.base(file.base).join(file.rel)
}

fn desired(file: &RecipeFile, recipe: &Recipe, dirs: &LauncherDirs) -> String {
    stamp(&fill(file.source, recipe, dirs))
}

fn installed(recipe: &Recipe, dirs: &LauncherDirs) -> Option<String> {
    for bin in recipe.binaries {
        for dir in &dirs.path {
            if dir.as_os_str().is_empty() {
                continue;
            }
            let candidate = dir.join(bin);
            let Ok(meta) = fs::metadata(&candidate) else {
                continue;
            };
            #[cfg(unix)]
            let exec = meta.is_file() && meta.permissions().mode() & 0o111 != 0;
            #[cfg(not(unix))]
            let exec = meta.is_file();
            if exec {
                return Some(candidate.to_string_lossy().into_owned());
            }
        }
    }
    None
}

// ---- reports ------------------------------------------------------------------------------------

/// One file in a report.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct FileReport {
    pub path: String,
    pub state: FileState,
    /// What `connect`/`disconnect` did: written, updated, unchanged, removed, kept, moved_aside,
    /// restored, still_used, or (status) nothing.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub action: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub backup: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub restored_from: Option<String>,
}

/// The overall state of one launcher's hookup.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Hookup {
    NotConnected,
    Connected,
    /// Ravel's files are there but older: `connect` updates them.
    Outdated,
    /// Ravel's files are there but changed by the user.
    Edited,
    /// Some files are missing or not Ravel's.
    Partial,
    /// Needs no recipe (Runic Palette).
    BuiltIn,
}

impl Hookup {
    fn label(self) -> &'static str {
        match self {
            Self::NotConnected => "not connected",
            Self::Connected => "connected",
            Self::Outdated => "connected (older recipe; connect again to update)",
            Self::Edited => "connected (changed by you)",
            Self::Partial => "partly connected (connect again to repair)",
            Self::BuiltIn => "built in",
        }
    }
}

/// `ravel launchers status` / `connect` / `disconnect` result for one launcher.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct LauncherReport {
    pub launcher: String,
    pub name: String,
    pub installed: Option<String>,
    pub hookup: Hookup,
    pub plugs_in: String,
    pub how_to_open: String,
    pub notes: Vec<String>,
    pub files: Vec<FileReport>,
    /// connect/disconnect only: whether anything on disk changed.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub changed: Option<bool>,
}

fn hookup_of(states: &[(bool, FileState)]) -> Hookup {
    // Shared files alone don't make a launcher connected.
    let own: Vec<FileState> = states
        .iter()
        .filter(|(shared, _)| !shared)
        .map(|(_, s)| *s)
        .collect();
    if own
        .iter()
        .all(|s| matches!(s, FileState::Missing | FileState::NotRavels))
    {
        return Hookup::NotConnected;
    }
    let all: Vec<FileState> = states.iter().map(|(_, s)| *s).collect();
    if all
        .iter()
        .any(|s| matches!(s, FileState::Missing | FileState::NotRavels))
    {
        return Hookup::Partial;
    }
    if all.contains(&FileState::Edited) {
        return Hookup::Edited;
    }
    if all.contains(&FileState::Outdated) {
        return Hookup::Outdated;
    }
    Hookup::Connected
}

fn report_for(recipe: &Recipe, dirs: &LauncherDirs) -> Result<LauncherReport, LaunchersError> {
    let mut files = Vec::new();
    let mut states = Vec::new();
    for file in recipe.files {
        let path = target(file, dirs);
        let state = classify(&path, &desired(file, recipe, dirs))?;
        states.push((file.shared, state));
        files.push(FileReport {
            path: path.to_string_lossy().into_owned(),
            state,
            action: None,
            backup: None,
            restored_from: None,
        });
    }
    Ok(LauncherReport {
        launcher: recipe.id.to_owned(),
        name: recipe.name.to_owned(),
        installed: installed(recipe, dirs),
        hookup: hookup_of(&states),
        plugs_in: recipe.plugs_in.to_owned(),
        how_to_open: fill(recipe.how_to_open, recipe, dirs),
        notes: recipe.notes.iter().map(|n| (*n).to_owned()).collect(),
        files,
        changed: None,
    })
}

/// `ravel launchers status`: every launcher, whether it is installed and connected.
pub fn status(dirs: &LauncherDirs) -> Result<Vec<LauncherReport>, LaunchersError> {
    let mut out = Vec::new();
    for recipe in RECIPES {
        out.push(report_for(recipe, dirs)?);
    }
    for (id, name, why) in BUILT_IN {
        out.push(LauncherReport {
            launcher: (*id).to_owned(),
            name: (*name).to_owned(),
            installed: None,
            hookup: Hookup::BuiltIn,
            plugs_in: "palette.sock (newline-delimited JSON), no recipe".to_owned(),
            how_to_open: String::new(),
            notes: vec![(*why).to_owned()],
            files: Vec::new(),
            changed: None,
        });
    }
    Ok(out)
}

// ---- writing and removing -----------------------------------------------------------------------

fn unix_time() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

fn with_suffix(path: &Path, suffix: &str) -> PathBuf {
    let mut name = path.file_name().unwrap_or_default().to_os_string();
    name.push(suffix);
    path.with_file_name(name)
}

/// Moves `path` aside to `<path><kind><time>` (never over an existing file).
fn move_aside(path: &Path, kind: &str) -> Result<PathBuf, LaunchersError> {
    let stamp = unix_time();
    let mut candidate = with_suffix(path, &format!("{kind}{stamp}"));
    let mut n = 1;
    while fs::symlink_metadata(&candidate).is_ok() {
        candidate = with_suffix(path, &format!("{kind}{stamp}-{n}"));
        n += 1;
    }
    fs::rename(path, &candidate).map_err(io_err(path))?;
    Ok(candidate)
}

/// Writes through a temporary file in the same directory and a rename, so a launcher never reads
/// half a file and an interrupted connect leaves the old file in place.
fn write_atomic(path: &Path, content: &str, executable: bool) -> Result<(), LaunchersError> {
    let parent = path.parent().unwrap_or(Path::new("."));
    fs::create_dir_all(parent).map_err(io_err(parent))?;
    let tmp = with_suffix(path, &format!(".ravel-tmp-{}", std::process::id()));
    let result = (|| {
        let mut f = fs::File::create(&tmp)?;
        f.write_all(content.as_bytes())?;
        f.sync_all()?;
        #[cfg(unix)]
        fs::set_permissions(
            &tmp,
            fs::Permissions::from_mode(if executable { 0o755 } else { 0o644 }),
        )?;
        fs::rename(&tmp, path)
    })();
    if let Err(err) = result {
        let _ = fs::remove_file(&tmp);
        return Err(io_err(path)(err));
    }
    Ok(())
}

/// The newest `<path>.before-ravel-<time>` backup, if any.
fn newest_before_backup(path: &Path) -> Option<PathBuf> {
    let parent = path.parent()?;
    let prefix = format!(
        "{}{BACKUP_BEFORE}",
        path.file_name()?.to_string_lossy().into_owned()
    );
    let mut best: Option<(Vec<u64>, PathBuf)> = None;
    for entry in fs::read_dir(parent).ok()?.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        let Some(rest) = name.strip_prefix(&prefix) else {
            continue;
        };
        let key: Option<Vec<u64>> = rest.split('-').map(|p| p.parse().ok()).collect();
        let Some(key) = key else { continue };
        if best.as_ref().is_none_or(|(k, _)| key > *k) {
            best = Some((key, entry.path()));
        }
    }
    best.map(|(_, p)| p)
}

/// `ravel launchers connect <name>`.
pub fn connect(name: &str, dirs: &LauncherDirs) -> Result<LauncherReport, LaunchersError> {
    let recipe = find_recipe(name)?;
    let mut changed = false;
    let mut files = Vec::new();
    for file in recipe.files {
        let path = target(file, dirs);
        let want = desired(file, recipe, dirs);
        let state = classify(&path, &want)?;
        let mut backup = None;
        let action = match state {
            FileState::Current => "unchanged",
            FileState::Missing => {
                write_atomic(&path, &want, file.executable)?;
                "written"
            }
            FileState::Outdated => {
                write_atomic(&path, &want, file.executable)?;
                "updated"
            }
            FileState::Edited | FileState::NotRavels => {
                let kind = if state == FileState::Edited {
                    BACKUP_EDITED
                } else {
                    BACKUP_BEFORE
                };
                let moved = move_aside(&path, kind)?;
                backup = Some(moved.to_string_lossy().into_owned());
                write_atomic(&path, &want, file.executable)?;
                "written"
            }
        };
        changed |= action != "unchanged";
        files.push(FileReport {
            path: path.to_string_lossy().into_owned(),
            state: classify(&path, &want)?,
            action: Some(action.to_owned()),
            backup,
            restored_from: None,
        });
    }
    let mut report = report_for(recipe, dirs)?;
    report.files = files;
    report.changed = Some(changed);
    Ok(report)
}

/// True when another connected recipe still uses this shared file.
fn shared_still_used(file: &RecipeFile, except: &Recipe, dirs: &LauncherDirs) -> bool {
    RECIPES.iter().filter(|r| r.id != except.id).any(|other| {
        other.files.iter().any(|f| f.shared && f.rel == file.rel)
            && other.files.iter().filter(|f| !f.shared).any(|f| {
                matches!(
                    classify(&target(f, dirs), &desired(f, other, dirs)),
                    Ok(FileState::Current | FileState::Outdated | FileState::Edited)
                )
            })
    })
}

/// `ravel launchers disconnect <name>`.
pub fn disconnect(name: &str, dirs: &LauncherDirs) -> Result<LauncherReport, LaunchersError> {
    let recipe = find_recipe(name)?;
    let mut changed = false;
    let mut files = Vec::new();
    for file in recipe.files {
        let path = target(file, dirs);
        let want = desired(file, recipe, dirs);
        let state = classify(&path, &want)?;
        let mut backup = None;
        let mut restored_from = None;
        let mut action = match state {
            FileState::Missing => "nothing",
            FileState::NotRavels => "kept",
            _ if file.shared && shared_still_used(file, recipe, dirs) => "still_used",
            FileState::Current | FileState::Outdated => {
                fs::remove_file(&path).map_err(io_err(&path))?;
                "removed"
            }
            FileState::Edited => {
                let moved = move_aside(&path, BACKUP_EDITED)?;
                backup = Some(moved.to_string_lossy().into_owned());
                "moved_aside"
            }
        };
        if matches!(action, "removed" | "moved_aside") {
            if let Some(old) = newest_before_backup(&path) {
                fs::rename(&old, &path).map_err(io_err(&old))?;
                restored_from = Some(old.to_string_lossy().into_owned());
                action = if action == "removed" {
                    "restored"
                } else {
                    action
                };
            }
        }
        changed |= !matches!(action, "nothing" | "kept" | "still_used");
        files.push(FileReport {
            path: path.to_string_lossy().into_owned(),
            state: classify(&path, &want)?,
            action: Some(action.to_owned()),
            backup,
            restored_from,
        });
    }
    for (base, rel) in recipe.owned_dirs {
        // Only removes an empty directory (remove_dir fails otherwise).
        let _ = fs::remove_dir(dirs.base(*base).join(rel));
    }
    let mut report = report_for(recipe, dirs)?;
    report.files = files;
    report.changed = Some(changed);
    Ok(report)
}

// ---- text output --------------------------------------------------------------------------------

/// Plain-text `ravel launchers status`.
#[must_use]
pub fn format_status(reports: &[LauncherReport], dirs: &LauncherDirs) -> String {
    let mut out = String::from("Launcher    Installed  Hookup\n");
    for r in reports {
        let installed = match (&r.installed, r.hookup) {
            (_, Hookup::BuiltIn) => "-",
            (Some(_), _) => "yes",
            (None, _) => "no",
        };
        out.push_str(&format!(
            "{:<11} {:<10} {}\n",
            r.launcher,
            installed,
            r.hookup.label()
        ));
    }
    out.push_str("\nConnect one with: ravel launchers connect <launcher>  (nothing is written until you do)\n");
    let connected: Vec<&LauncherReport> = reports
        .iter()
        .filter(|r| !matches!(r.hookup, Hookup::NotConnected | Hookup::BuiltIn))
        .collect();
    for r in connected {
        out.push_str(&format!(
            "\n{}: {}\n  Open it: {}\n",
            r.name, r.plugs_in, r.how_to_open
        ));
        for f in &r.files {
            if f.state != FileState::Current {
                out.push_str(&format!(
                    "  {} ({})\n",
                    dirs.pretty(Path::new(&f.path)),
                    state_label(f.state)
                ));
            }
        }
    }
    out.trim_end().to_owned()
}

fn state_label(state: FileState) -> &'static str {
    match state {
        FileState::Missing => "missing",
        FileState::Current => "Ravel's",
        FileState::Outdated => "Ravel's, older recipe",
        FileState::Edited => "Ravel's, changed by you",
        FileState::NotRavels => "not Ravel's",
    }
}

/// Plain-text result of `connect` / `disconnect`.
#[must_use]
pub fn format_change(report: &LauncherReport, dirs: &LauncherDirs, connecting: bool) -> String {
    let mut out = String::new();
    let changed = report.changed.unwrap_or(false);
    out.push_str(&match (connecting, changed) {
        (true, true) => format!("Connected {}.\n", report.name),
        (true, false) => format!("{} was already connected; nothing changed.\n", report.name),
        (false, true) => format!("Disconnected {}.\n", report.name),
        (false, false) => format!("{} wasn't connected; nothing changed.\n", report.name),
    });
    for f in &report.files {
        let path = dirs.pretty(Path::new(&f.path));
        let line = match f.action.as_deref().unwrap_or("nothing") {
            "written" => format!("  wrote      {path}"),
            "updated" => format!("  updated    {path}"),
            "unchanged" => format!("  unchanged  {path}"),
            "removed" => format!("  removed    {path}"),
            "restored" => format!("  removed    {path}, and put your earlier file back"),
            "moved_aside" => format!("  moved      {path} aside (you had changed it)"),
            "kept" => format!("  kept       {path} (not written by Ravel)"),
            "still_used" => format!("  kept       {path} (another connected launcher uses it)"),
            _ => continue,
        };
        out.push_str(&line);
        out.push('\n');
        if let Some(b) = &f.backup {
            out.push_str(&format!(
                "             your copy is saved as {}\n",
                dirs.pretty(Path::new(b))
            ));
        }
    }
    if connecting {
        if report.installed.is_none() {
            out.push_str(&format!(
                "{} isn't installed (not found on PATH); the recipe is ready for when it is.\n",
                report.name
            ));
        }
        out.push_str(&format!("Open it: {}\n", report.how_to_open));
        for n in &report.notes {
            out.push_str(&format!("Note: {n}\n"));
        }
    }
    out.trim_end().to_owned()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn dirs(root: &Path) -> LauncherDirs {
        LauncherDirs {
            home: root.to_path_buf(),
            config_home: root.join(".config"),
            data_home: root.join(".local/share"),
            path: Vec::new(),
        }
    }

    /// Every file under `root`, with its bytes, sorted.
    fn snapshot(root: &Path) -> Vec<(String, Vec<u8>)> {
        let mut out = Vec::new();
        let mut stack = vec![root.to_path_buf()];
        while let Some(dir) = stack.pop() {
            for entry in fs::read_dir(&dir).expect("read_dir").flatten() {
                let p = entry.path();
                let meta = fs::symlink_metadata(&p).expect("meta");
                if meta.is_dir() {
                    stack.push(p);
                } else {
                    let rel = p.strip_prefix(root).unwrap().to_string_lossy().into_owned();
                    out.push((rel, fs::read(&p).unwrap_or_default()));
                }
            }
        }
        out.sort();
        out
    }

    fn dir_list(root: &Path) -> Vec<String> {
        let mut out = Vec::new();
        let mut stack = vec![root.to_path_buf()];
        while let Some(dir) = stack.pop() {
            for entry in fs::read_dir(&dir).expect("read_dir").flatten() {
                let p = entry.path();
                if p.is_dir() {
                    out.push(p.strip_prefix(root).unwrap().to_string_lossy().into_owned());
                    stack.push(p);
                }
            }
        }
        out.sort();
        out
    }

    #[test]
    fn every_recipe_file_has_a_header_and_the_whole_set_stays_small() {
        let mut total = 0;
        let mut seen = std::collections::HashSet::new();
        for recipe in RECIPES {
            for file in recipe.files {
                assert!(
                    token_position(file.source).is_some(),
                    "{} {} has no Ravel header",
                    recipe.id,
                    file.rel
                );
                if seen.insert(file.source.as_ptr()) {
                    total += file.source.len();
                }
            }
        }
        assert!(total < 50 * 1024, "recipes are {total} bytes, over 50 KB");
    }

    #[test]
    fn stamp_and_classify_round_trip() {
        let src = "#!/bin/sh\n# Ravel launcher recipe (x). Installed by: ravel launchers connect fuzzel\necho hi\n";
        let stamped = stamp(src);
        assert!(stamped.contains("connect fuzzel [ravel:"), "{stamped}");
        let tmp = tempfile::tempdir().unwrap();
        let p = tmp.path().join("f");
        fs::write(&p, &stamped).unwrap();
        assert_eq!(classify(&p, &stamped).unwrap(), FileState::Current);
        assert_eq!(
            classify(&p, "something newer").unwrap(),
            FileState::Outdated
        );
        fs::write(&p, stamped.replace("echo hi", "echo mine")).unwrap();
        assert_eq!(classify(&p, &stamped).unwrap(), FileState::Edited);
        fs::write(&p, src).unwrap();
        assert_eq!(classify(&p, &stamped).unwrap(), FileState::NotRavels);
        // The shared script's header has no launcher id after the marker.
        assert!(stamp(SRC_DMENU).contains("ravel launchers connect [ravel:"));
        // JSON stays valid.
        let manifest = stamp(SRC_ULAUNCHER_MANIFEST);
        let parsed: serde_json::Value = serde_json::from_str(&manifest).expect("manifest JSON");
        assert!(parsed["_ravel"].as_str().unwrap().contains("[ravel:"));
    }

    #[test]
    fn connect_writes_every_recipe_and_disconnect_removes_exactly_that() {
        for id in launcher_ids() {
            let tmp = tempfile::tempdir().unwrap();
            let d = dirs(tmp.path());
            // Some unrelated files of the user's that must survive untouched.
            fs::create_dir_all(d.config_home.join("elephant/menus")).unwrap();
            fs::write(
                d.config_home.join("elephant/menus/mine.toml"),
                "name = \"mine\"\n",
            )
            .unwrap();
            fs::create_dir_all(d.data_home.join("applications")).unwrap();
            fs::write(
                d.data_home.join("applications/app.desktop"),
                "[Desktop Entry]\n",
            )
            .unwrap();
            let before = snapshot(tmp.path());
            let dirs_before = dir_list(tmp.path());

            let report = connect(id, &d).unwrap();
            assert_eq!(report.changed, Some(true), "{id}");
            assert_eq!(report.hookup, Hookup::Connected, "{id}");
            for f in &report.files {
                assert_eq!(f.action.as_deref(), Some("written"), "{id} {}", f.path);
                let text = fs::read_to_string(&f.path).unwrap();
                assert!(text.contains("[ravel:"), "{id} {}", f.path);
                assert!(
                    !text.contains("@LAUNCHER"),
                    "{id}: placeholder left in {}",
                    f.path
                );
                #[cfg(unix)]
                {
                    let mode = fs::metadata(&f.path).unwrap().permissions().mode() & 0o777;
                    assert!(
                        mode == 0o755 || mode == 0o644,
                        "{id} {} mode {mode:o}",
                        f.path
                    );
                }
            }

            // Idempotent: a second connect changes nothing, byte for byte.
            let after_first = snapshot(tmp.path());
            let again = connect(id, &d).unwrap();
            assert_eq!(again.changed, Some(false), "{id}");
            assert!(again
                .files
                .iter()
                .all(|f| f.action.as_deref() == Some("unchanged")));
            assert_eq!(snapshot(tmp.path()), after_first, "{id}");

            let status_all = status(&d).unwrap();
            let me = status_all.iter().find(|r| r.launcher == id).unwrap();
            assert_eq!(me.hookup, Hookup::Connected);

            // Exact removal: back to the very same files and directories.
            let gone = disconnect(id, &d).unwrap();
            assert_eq!(gone.changed, Some(true), "{id}");
            assert_eq!(gone.hookup, Hookup::NotConnected, "{id}");
            assert_eq!(snapshot(tmp.path()), before, "{id}");
            // Only generic parents (e.g. ~/.local/share/krunner) may stay; never Ravel-named ones.
            let left: Vec<String> = dir_list(tmp.path())
                .into_iter()
                .filter(|p| !dirs_before.contains(p) && p.contains("ravel"))
                .collect();
            assert!(
                left.is_empty(),
                "{id}: Ravel directories left behind: {left:?}"
            );
            assert!(!d.data_home.join(LAUNCHERS_DIR).exists(), "{id}");

            // Disconnect again: nothing to do.
            let twice = disconnect(id, &d).unwrap();
            assert_eq!(twice.changed, Some(false));
        }
    }

    #[test]
    fn connect_backs_up_the_users_own_file_and_disconnect_puts_it_back() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        let menu = d.config_home.join("elephant/menus/ravel.lua");
        fs::create_dir_all(menu.parent().unwrap()).unwrap();
        fs::write(&menu, "-- my own ravel menu\n").unwrap();

        let report = connect("walker", &d).unwrap();
        let backup = PathBuf::from(report.files[0].backup.clone().expect("backed up"));
        assert!(backup.to_string_lossy().contains(".before-ravel-"));
        assert_eq!(
            fs::read_to_string(&backup).unwrap(),
            "-- my own ravel menu\n"
        );
        assert!(fs::read_to_string(&menu).unwrap().contains("[ravel:"));

        let gone = disconnect("walker", &d).unwrap();
        assert_eq!(gone.files[0].action.as_deref(), Some("restored"));
        assert_eq!(fs::read_to_string(&menu).unwrap(), "-- my own ravel menu\n");
        assert!(!backup.exists());
    }

    #[test]
    fn a_file_the_user_edited_is_never_lost() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        connect("fuzzel", &d).unwrap();
        let wrapper = d.data_home.join("ravel/launchers/ravel-fuzzel");
        let edited = fs::read_to_string(&wrapper)
            .unwrap()
            .replace("--prompt", "--lines 20 --prompt");
        fs::write(&wrapper, &edited).unwrap();
        let st = status(&d).unwrap();
        assert_eq!(
            st.iter().find(|r| r.launcher == "fuzzel").unwrap().hookup,
            Hookup::Edited
        );

        // connect again: the edited copy is saved before Ravel's file goes back.
        let again = connect("fuzzel", &d).unwrap();
        let f = again
            .files
            .iter()
            .find(|f| f.path.ends_with("ravel-fuzzel"))
            .unwrap();
        let saved = PathBuf::from(f.backup.clone().expect("edited copy saved"));
        assert!(saved.to_string_lossy().contains(".ravel-edited-"));
        assert_eq!(fs::read_to_string(&saved).unwrap(), edited);

        // disconnect with an edited file: it is moved aside, not deleted.
        fs::write(&wrapper, &edited).unwrap();
        let gone = disconnect("fuzzel", &d).unwrap();
        let f = gone
            .files
            .iter()
            .find(|f| f.path.ends_with("ravel-fuzzel"))
            .unwrap();
        assert_eq!(f.action.as_deref(), Some("moved_aside"));
        let kept = PathBuf::from(f.backup.clone().unwrap());
        assert_eq!(fs::read_to_string(kept).unwrap(), edited);
        assert!(!wrapper.exists());
    }

    #[test]
    fn disconnect_never_touches_a_file_ravel_did_not_write() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        let svc = d
            .data_home
            .join("dbus-1/services/org.ravelbrowser.krunner.service");
        fs::create_dir_all(svc.parent().unwrap()).unwrap();
        fs::write(
            &svc,
            "[D-BUS Service]\nName=org.ravelbrowser.krunner\nExec=/opt/mine\n",
        )
        .unwrap();
        let gone = disconnect("krunner", &d).unwrap();
        assert_eq!(gone.changed, Some(false));
        let f = gone
            .files
            .iter()
            .find(|f| f.path.ends_with(".service"))
            .unwrap();
        assert_eq!(f.action.as_deref(), Some("kept"));
        assert!(fs::read_to_string(&svc).unwrap().contains("/opt/mine"));
    }

    #[cfg(unix)]
    #[test]
    fn a_symlinked_config_is_moved_aside_not_followed() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        let real = tmp.path().join("dotfiles-ravel.lua");
        fs::write(&real, "-- managed elsewhere\n").unwrap();
        let menu = d.config_home.join("elephant/menus/ravel.lua");
        fs::create_dir_all(menu.parent().unwrap()).unwrap();
        std::os::unix::fs::symlink(&real, &menu).unwrap();
        let report = connect("walker", &d).unwrap();
        assert!(report.files[0].backup.is_some());
        assert_eq!(fs::read_to_string(&real).unwrap(), "-- managed elsewhere\n");
        disconnect("walker", &d).unwrap();
        assert!(fs::symlink_metadata(&menu)
            .unwrap()
            .file_type()
            .is_symlink());
        assert_eq!(fs::read_to_string(&menu).unwrap(), "-- managed elsewhere\n");
    }

    #[test]
    fn the_shared_dmenu_script_stays_while_another_launcher_uses_it() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        connect("fuzzel", &d).unwrap();
        connect("wofi", &d).unwrap();
        let shared = d.data_home.join("ravel/launchers/ravel-dmenu");
        let gone = disconnect("fuzzel", &d).unwrap();
        let f = gone
            .files
            .iter()
            .find(|f| f.path.ends_with("ravel-dmenu"))
            .unwrap();
        assert_eq!(f.action.as_deref(), Some("still_used"));
        assert!(shared.exists());
        disconnect("wofi", &d).unwrap();
        assert!(!shared.exists());
        assert!(!d.data_home.join(LAUNCHERS_DIR).exists());
    }

    #[test]
    fn an_older_recipe_is_updated_without_a_backup() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        let menu = d.config_home.join("elephant/menus/ravel.lua");
        fs::create_dir_all(menu.parent().unwrap()).unwrap();
        let old = stamp("-- Ravel launcher recipe (walker). Installed by: ravel launchers connect walker\nName = \"ravel\"\n");
        fs::write(&menu, &old).unwrap();
        assert_eq!(status(&d).unwrap()[0].hookup, Hookup::Outdated);
        let report = connect("walker", &d).unwrap();
        assert_eq!(report.files[0].action.as_deref(), Some("updated"));
        assert!(report.files[0].backup.is_none());
        let siblings = fs::read_dir(menu.parent().unwrap()).unwrap().count();
        assert_eq!(siblings, 1);
    }

    #[test]
    fn unknown_and_built_in_launchers_write_nothing() {
        let tmp = tempfile::tempdir().unwrap();
        let d = dirs(tmp.path());
        assert!(matches!(
            connect("nope", &d),
            Err(LaunchersError::Unknown(..))
        ));
        assert!(matches!(
            connect("runic", &d),
            Err(LaunchersError::NothingToConnect(_))
        ));
        assert!(fs::read_dir(tmp.path()).unwrap().next().is_none());
        // Names are matched case-insensitively.
        assert!(connect("  Fuzzel ", &d).is_ok());
    }

    #[test]
    fn status_reports_installed_launchers_from_path_and_writes_nothing() {
        let tmp = tempfile::tempdir().unwrap();
        let bin = tmp.path().join("bin");
        fs::create_dir_all(&bin).unwrap();
        let fuzzel = bin.join("fuzzel");
        fs::write(&fuzzel, "#!/bin/sh\n").unwrap();
        #[cfg(unix)]
        fs::set_permissions(&fuzzel, fs::Permissions::from_mode(0o755)).unwrap();
        let mut d = dirs(&tmp.path().join("home"));
        d.path = vec![bin];
        let st = status(&d).unwrap();
        let f = st.iter().find(|r| r.launcher == "fuzzel").unwrap();
        assert_eq!(
            f.installed.as_deref(),
            Some(fuzzel.to_string_lossy().as_ref())
        );
        assert_eq!(f.hookup, Hookup::NotConnected);
        assert!(st
            .iter()
            .find(|r| r.launcher == "wofi")
            .unwrap()
            .installed
            .is_none());
        assert!(!tmp.path().join("home").exists());
        let text = format_status(&st, &d);
        assert!(
            text.contains("fuzzel      yes        not connected"),
            "{text}"
        );
    }
}
