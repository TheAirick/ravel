# Home-Manager module for Ravel — exported as homeModules.{default,ravel} and homeManagerModules.{default,ravel}.
# Distro-agnostic: only writes the user's own XDG config files; never touches system state.
self:
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.programs.ravel;
  tomlFormat = pkgs.formats.toml { };
  system = pkgs.stdenv.hostPlatform.system;
  defaultPackage = self.packages.${system}.ravel or null;

  # Rust config schema is deny_unknown_fields, so `raveld --check-config` catches typos at switch time.
  raveldFor = pkg: if pkg ? rust then pkg.rust else pkg;

  mergedSettings = lib.recursiveUpdate cfg.settings (
    lib.optionalAttrs (cfg.appIcon != null) { appearance.app_icon = cfg.appIcon; }
  );

  generatedConfig = tomlFormat.generate "ravel-config.toml" mergedSettings;

  checkedConfig =
    if cfg.checkConfig then
      pkgs.runCommand "ravel-config-checked.toml" { nativeBuildInputs = [ (raveldFor cfg.package) ]; } ''
        raveld --check-config --config ${generatedConfig}
        cp ${generatedConfig} "$out"
      ''
    else
      generatedConfig;

  label = "[a-z0-9]([a-z0-9-]*[a-z0-9])?";
  domainRegex = "${label}([.]${label})*";
in
{
  options.programs.ravel = {
    enable = lib.mkEnableOption "Ravel, a web browser composed for Linux";

    package = lib.mkOption {
      type = lib.types.nullOr lib.types.package;
      default = defaultPackage;
      defaultText = lib.literalExpression "ravel.packages.\${pkgs.stdenv.hostPlatform.system}.ravel";
      description = "Ravel package to install. Set to null to manage config only.";
    };

    settings = lib.mkOption {
      inherit (tomlFormat) type;
      default = { };
      example = lib.literalExpression ''
        {
          theme = { mode = "dark"; accent = "#7AA2F7"; };
          sidebar = { side = "left"; density = "compact"; };
          lifecycle = { enabled = true; freeze_after = "5m"; };
          automation.enabled = false;
        }
      '';
      description = ''
        Files in /nix/store are world-readable, including by sandboxed graphics and video helpers.
        Keep secrets out of these settings.
        Written to {file}`$XDG_CONFIG_HOME/ravel/config.toml`. Sections and keys match Ravel's
        config.toml exactly ([chrome], [sidebar], [window], [theme], [appearance], ...).
        When set, the file is a read-only Nix store link and changes made in Ravel's Settings
        page only last for the current session.
      '';
    };

    appIcon = lib.mkOption {
      type = lib.types.nullOr (lib.types.enum [ "carbon" "vapor" "slate" "indigo" ]);
      default = null;
      description = "Shortcut for settings.appearance.app_icon.";
    };

    checkConfig = lib.mkOption {
      type = lib.types.bool;
      default = cfg.package != null;
      defaultText = lib.literalExpression "config.programs.ravel.package != null";
      description = "Validate the generated config.toml with `raveld --check-config` at build time.";
    };

    theme = lib.mkOption {
      type = lib.types.nullOr tomlFormat.type;
      default = null;
      example = lib.literalExpression ''{ colors = { mode = "dark"; accent = "#7AA2F7"; glass = "#1a1b26"; }; }'';
      description = "Written to {file}`$XDG_CONFIG_HOME/ravel/theme.toml` when non-null.";
    };

    boosts = lib.mkOption {
      type = lib.types.attrsOf lib.types.lines;
      default = { };
      example = lib.literalExpression ''{ "news.ycombinator.com" = "body { max-width: 900px; margin: auto; }"; }'';
      description = "Files in /nix/store are world-readable, including by sandboxed graphics and video helpers. Keep secrets out of boosts. Per-site CSS written to {file}`$XDG_CONFIG_HOME/ravel/boosts/<domain>.css`.";
    };

    defaultBrowser = lib.mkOption {
      type = lib.types.bool;
      default = false;
      description = "Make Ravel the default handler for http and https links via xdg.mimeApps.";
    };

    enableDaemon = lib.mkOption {
      type = lib.types.bool;
      default = false;
      description = ''
        Run raveld (the opt-in local automation socket) as a systemd user service.
        Requires settings.automation.enabled = true; raveld exits at once otherwise.
      '';
    };
  };

  config = lib.mkIf cfg.enable {
    assertions = [
      {
        assertion = !cfg.enableDaemon || (cfg.settings.automation.enabled or false);
        message = "programs.ravel.enableDaemon requires programs.ravel.settings.automation.enabled = true.";
      }
      {
        assertion = !cfg.enableDaemon || cfg.package != null;
        message = "programs.ravel.enableDaemon requires programs.ravel.package.";
      }
      {
        assertion = lib.all (d: builtins.match domainRegex d != null) (lib.attrNames cfg.boosts);
        message = "programs.ravel.boosts keys must be lowercase domains such as \"example.com\".";
      }
      {
        assertion = !(cfg.appIcon != null && (cfg.settings.appearance.app_icon or cfg.appIcon) != cfg.appIcon);
        message = "Set either programs.ravel.appIcon or settings.appearance.app_icon, not both with different values.";
      }
    ];

    home.packages = lib.optional (cfg.package != null) cfg.package;

    xdg.configFile =
      lib.optionalAttrs (mergedSettings != { }) { "ravel/config.toml".source = checkedConfig; }
      // lib.optionalAttrs (cfg.theme != null) {
        "ravel/theme.toml".source = tomlFormat.generate "ravel-theme.toml" cfg.theme;
      }
      // lib.mapAttrs' (domain: css: lib.nameValuePair "ravel/boosts/${domain}.css" { text = css; }) cfg.boosts;

    xdg.mimeApps = lib.mkIf cfg.defaultBrowser {
      enable = true;
      defaultApplications = {
        "x-scheme-handler/http" = [ "com.ravelbrowser.ravel.desktop" ];
        "x-scheme-handler/https" = [ "com.ravelbrowser.ravel.desktop" ];
      };
    };

    systemd.user.services.raveld = lib.mkIf cfg.enableDaemon {
      Unit = {
        Description = "Ravel local automation daemon (opt-in)";
        Documentation = [ "https://ravelbrowser.com" ];
        PartOf = [ "graphical-session.target" ];
        After = [ "graphical-session.target" ];
        X-Restart-Triggers = lib.optional (mergedSettings != { }) "${checkedConfig}";
      };
      Service = {
        UMask = "0077";
        NoNewPrivileges = true;
        RestrictSUIDSGID = true;
        LockPersonality = true;
        RestrictRealtime = true;
        SystemCallArchitectures = "native";
        ExecStart = "${lib.getExe' cfg.package "raveld"} run";
        Restart = "on-failure";
        RestartSec = 2;
      };
      Install.WantedBy = [ "graphical-session.target" ];
    };
  };
}
