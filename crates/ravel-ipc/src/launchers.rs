use crate::config::{PaletteConfig, PaletteProviderMode};
use crate::protocol::DetectedLauncher;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};

#[cfg(unix)]
use std::os::unix::fs::PermissionsExt;

struct LauncherSpec {
    id: &'static str,
    name: &'static str,
    binaries: &'static [&'static str],
    command_snippet: &'static str,
    adapter_doc: &'static str,
}

const LAUNCHER_SPECS: &[LauncherSpec] = &[
    LauncherSpec {
        id: "runic",
        name: "Runic Palette",
        binaries: &["runic", "runic-palette"],
        command_snippet: "ravel palette list --json",
        adapter_doc: "# Runic Palette provider\n# List items (JSON, <10ms):\nravel palette list --json\n# Execute selected item:\nravel palette exec <item_id>",
    },
    LauncherSpec {
        id: "walker",
        name: "Walker (Omarchy)",
        binaries: &["walker"],
        command_snippet: "ravel launchers connect -- walker",
        adapter_doc: "# Walker (Omarchy) launcher setup\nravel launchers connect -- walker",
    },
    LauncherSpec {
        id: "vicinae",
        name: "Vicinae",
        binaries: &["vicinae"],
        command_snippet: "ravel launchers connect -- vicinae",
        adapter_doc: "# Vicinae launcher setup\nravel launchers connect -- vicinae",
    },
    LauncherSpec {
        id: "fuzzel",
        name: "Fuzzel",
        binaries: &["fuzzel"],
        command_snippet: "ravel launchers connect -- fuzzel",
        adapter_doc: "# Fuzzel launcher setup\nravel launchers connect -- fuzzel",
    },
    LauncherSpec {
        id: "rofi",
        name: "Rofi",
        binaries: &["rofi"],
        command_snippet: "ravel launchers connect -- rofi",
        adapter_doc: "# Rofi launcher setup\nravel launchers connect -- rofi",
    },
    LauncherSpec {
        id: "wofi",
        name: "Wofi",
        binaries: &["wofi"],
        command_snippet: "ravel launchers connect -- wofi",
        adapter_doc: "# Wofi launcher setup\nravel launchers connect -- wofi",
    },
    LauncherSpec {
        id: "krunner",
        name: "KRunner",
        binaries: &["krunner"],
        command_snippet: "ravel palette list --json",
        adapter_doc: "# KRunner D-Bus runner / helper command\n# Query live Ravel items (JSON, <10ms):\nravel palette list --json\n# Execute selected item:\nravel palette exec <item_id>",
    },
    LauncherSpec {
        id: "tofi",
        name: "Tofi",
        binaries: &["tofi"],
        command_snippet: "ravel launchers connect -- tofi",
        adapter_doc: "# Tofi launcher setup\nravel launchers connect -- tofi",
    },
    LauncherSpec {
        id: "anyrun",
        name: "Anyrun",
        binaries: &["anyrun"],
        command_snippet: "ravel launchers connect -- anyrun",
        adapter_doc: "# Anyrun launcher setup\nravel launchers connect -- anyrun",
    },
];

/// Returns all supported external Linux launcher IDs in priority order.
#[must_use]
pub fn supported_launcher_ids() -> Vec<&'static str> {
    LAUNCHER_SPECS.iter().map(|s| s.id).collect()
}

/// Returns the plain-English display name for a supported launcher ID.
#[must_use]
pub fn launcher_display_name(id: &str) -> Option<&'static str> {
    LAUNCHER_SPECS.iter().find(|s| s.id == id).map(|s| s.name)
}

/// Returns the 1-line command snippet for a supported launcher ID.
#[must_use]
pub fn launcher_command_snippet(id: &str) -> Option<&'static str> {
    LAUNCHER_SPECS
        .iter()
        .find(|s| s.id == id)
        .map(|s| s.command_snippet)
}

/// Returns ready-to-paste adapter instructions for a supported launcher ID.
#[must_use]
pub fn launcher_adapter_snippet(id: &str) -> Option<&'static str> {
    LAUNCHER_SPECS
        .iter()
        .find(|s| s.id == id)
        .map(|s| s.adapter_doc)
}

/// Discovers installed external Linux launchers by scanning `$PATH` (zero subprocesses).
#[must_use]
pub fn discover_launchers() -> Vec<DetectedLauncher> {
    let path_dirs: Vec<PathBuf> = env::var_os("PATH")
        .map(|raw| env::split_paths(&raw).collect())
        .unwrap_or_default();
    discover_launchers_in_dirs(&path_dirs)
}

/// Pure, deterministic PATH scanner for installed external Linux launchers.
/// Preserves clean non-canonical paths (never dereferences NixOS symlinks into `/nix/store`).
#[must_use]
pub fn discover_launchers_in_dirs(path_dirs: &[PathBuf]) -> Vec<DetectedLauncher> {
    let mut found = Vec::new();
    for spec in LAUNCHER_SPECS {
        let mut program = None;
        for bin in spec.binaries {
            if let Some(p) = find_executable_in_dirs(bin, path_dirs) {
                program = Some(p);
                break;
            }
        }
        if let Some(program) = program {
            found.push(DetectedLauncher {
                id: spec.id.to_owned(),
                name: spec.name.to_owned(),
                program,
                command_snippet: spec.command_snippet.to_owned(),
            });
        }
    }
    found
}

/// Computes `(effective_provider, builtin_palette_active)` with exact C++ `RavelConfig` parity.
#[must_use]
pub fn resolve_effective_palette_provider(
    palette_cfg: &PaletteConfig,
    detected: &[DetectedLauncher],
) -> (String, bool) {
    let effective = match palette_cfg.provider {
        PaletteProviderMode::Auto => detected
            .first()
            .map(|l| l.id.clone())
            .unwrap_or_else(|| "builtin".to_owned()),
        other => other.as_str().to_owned(),
    };
    let builtin_active = effective == "builtin"
        || (effective != "none" && !palette_cfg.disable_builtin_when_external);
    (effective, builtin_active)
}

fn find_executable_in_dirs(binary: &str, path_dirs: &[PathBuf]) -> Option<String> {
    for dir in path_dirs {
        if dir.as_os_str().is_empty() {
            continue;
        }
        let candidate = dir.join(binary);
        if is_executable_file(&candidate) {
            return Some(candidate.to_string_lossy().into_owned());
        }
    }
    None
}

fn is_executable_file(path: &Path) -> bool {
    let Ok(meta) = fs::metadata(path) else {
        return false;
    };
    if !meta.is_file() {
        return false;
    }
    #[cfg(unix)]
    {
        (meta.permissions().mode() & 0o111) != 0
    }
    #[cfg(not(unix))]
    {
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn make_exec(dir: &Path, name: &str) {
        let p = dir.join(name);
        fs::write(&p, "#!/bin/sh\nexit 0\n").expect("write stub");
        #[cfg(unix)]
        fs::set_permissions(&p, fs::Permissions::from_mode(0o755)).expect("chmod +x");
    }

    #[test]
    fn discovers_all_nine_launchers_in_priority_order_and_preserves_symlinks() {
        let tmp = tempfile::tempdir().expect("tempdir");
        let bin_dir = tmp.path().join("bin");
        let store_dir = tmp.path().join("store");
        fs::create_dir_all(&bin_dir).expect("mkdir bin");
        fs::create_dir_all(&store_dir).expect("mkdir store");

        for name in [
            "anyrun", "tofi", "krunner", "wofi", "rofi", "vicinae", "walker", "runic",
        ] {
            make_exec(&bin_dir, name);
        }

        let real_fuzzel = store_dir.join("fuzzel-wrapped");
        fs::write(&real_fuzzel, "#!/bin/sh\nexit 0\n").expect("write fuzzel");
        #[cfg(unix)]
        fs::set_permissions(&real_fuzzel, fs::Permissions::from_mode(0o755)).expect("chmod");
        let link_fuzzel = bin_dir.join("fuzzel");
        #[cfg(unix)]
        std::os::unix::fs::symlink(&real_fuzzel, &link_fuzzel).expect("symlink fuzzel");

        let found = discover_launchers_in_dirs(std::slice::from_ref(&bin_dir));
        let ids: Vec<&str> = found.iter().map(|l| l.id.as_str()).collect();
        assert_eq!(
            ids,
            vec![
                "runic", "walker", "vicinae", "fuzzel", "rofi", "wofi", "krunner", "tofi", "anyrun"
            ]
        );
        assert_eq!(found[3].program, link_fuzzel.to_string_lossy());
    }

    #[test]
    fn launcher_setup_uses_a_single_literal_argument() {
        for id in [
            "walker", "vicinae", "fuzzel", "rofi", "wofi", "tofi", "anyrun",
        ] {
            let command = format!("ravel launchers connect -- {id}");
            assert_eq!(launcher_command_snippet(id), Some(command.as_str()));
            assert_eq!(
                launcher_adapter_snippet(id).unwrap().lines().last(),
                Some(command.as_str())
            );
        }
    }

    #[test]
    fn resolves_effective_provider_and_builtin_auto_disable() {
        let detected = vec![DetectedLauncher {
            id: "walker".to_owned(),
            name: "Walker (Omarchy)".to_owned(),
            program: "/usr/bin/walker".to_owned(),
            command_snippet: launcher_command_snippet("walker").unwrap().to_owned(),
        }];

        let mut cfg = PaletteConfig::default();
        assert_eq!(
            resolve_effective_palette_provider(&cfg, &detected),
            ("builtin".to_owned(), true)
        );

        cfg.provider = PaletteProviderMode::Auto;
        assert_eq!(
            resolve_effective_palette_provider(&cfg, &detected),
            ("walker".to_owned(), false)
        );

        cfg.disable_builtin_when_external = false;
        assert_eq!(
            resolve_effective_palette_provider(&cfg, &detected),
            ("walker".to_owned(), true)
        );

        cfg.provider = PaletteProviderMode::None;
        assert_eq!(
            resolve_effective_palette_provider(&cfg, &detected),
            ("none".to_owned(), false)
        );
    }
}
