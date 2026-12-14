# Eval-only check for the Home-Manager module: runs under `nix flake check --no-build`
# against minimal stand-ins for the Home-Manager options it sets. Builds nothing.
{ pkgs, module }:
let
  inherit (pkgs) lib;
  stubs = {
    options = {
      assertions = lib.mkOption { type = lib.types.listOf lib.types.unspecified; default = [ ]; };
      home.packages = lib.mkOption { type = lib.types.listOf lib.types.package; default = [ ]; };
      xdg.configFile = lib.mkOption { type = lib.types.attrsOf lib.types.attrs; default = { }; };
      xdg.mimeApps = lib.mkOption { type = lib.types.attrs; default = { }; };
      systemd.user.services = lib.mkOption { type = lib.types.attrsOf lib.types.attrs; default = { }; };
    };
  };
  eval =
    extra:
    (lib.evalModules {
      modules = [
        stubs
        module
        { _module.args.pkgs = pkgs; }
        extra
      ];
    }).config;
  full = eval {
    programs.ravel = {
      enable = true;
      appIcon = "vapor";
      settings = {
        theme.mode = "dark";
        automation.enabled = true;
      };
      theme.colors.accent = "#7AA2F7";
      boosts."news.ycombinator.com" = "body { max-width: 900px; }";
      defaultBrowser = true;
      enableDaemon = true;
    };
  };
  broken = eval {
    programs.ravel = {
      enable = true;
      enableDaemon = true;
      boosts."Not A Domain" = "";
    };
  };
  failed = cfg: map (a: a.message) (lib.filter (a: !a.assertion) cfg.assertions);
  expect = cond: msg: lib.assertMsg cond "home-manager-module check: ${msg}";
in
assert expect (failed full == [ ]) "valid config raised: ${toString (failed full)}";
assert expect (
  lib.attrNames full.xdg.configFile == [
    "ravel/boosts/news.ycombinator.com.css"
    "ravel/config.toml"
    "ravel/theme.toml"
  ]
) "unexpected xdg.configFile entries: ${toString (lib.attrNames full.xdg.configFile)}";
assert expect (lib.hasSuffix "/bin/raveld run" full.systemd.user.services.raveld.Service.ExecStart) "raveld ExecStart";
assert expect (
  full.xdg.mimeApps.defaultApplications."x-scheme-handler/https" == [ "com.ravelbrowser.ravel.desktop" ]
) "defaultBrowser mime mapping";
assert expect (lib.length (failed broken) == 2) "expected 2 failed assertions, got: ${toString (failed broken)}";
pkgs.runCommand "ravel-home-manager-module-check" { } ''
  echo ok > "$out"
''
