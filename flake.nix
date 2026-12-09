{
  description = "turbomost, a Mattermost client for the terminal";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      systems = [
        "x86_64-linux"
        "aarch64-linux"
        "x86_64-darwin"
        "aarch64-darwin"
      ];
      lib = nixpkgs.lib;
      forAllSystems = f: lib.genAttrs systems (system: f nixpkgs.legacyPackages.${system});

      # A flake has no .git to ask, so the version comes from the newest section
      # of CHANGELOG.md and the date of the commit, as nixpkgs names a build of a
      # commit: 1.0.1-unstable-2026-12-09.
      release = lib.removePrefix "## " (
        lib.findFirst (line: builtins.match "## [0-9.]+" line != null) "## 0" (
          lib.splitString "\n" (builtins.readFile ./CHANGELOG.md)
        )
      );
      date = self.lastModifiedDate or "19700101000000";
      version = "${release}-unstable-${builtins.substring 0 4 date}-${builtins.substring 4 2 date}-${builtins.substring 6 2 date}";
    in
    {
      packages = forAllSystems (pkgs: rec {
        # The recipe kept for nixpkgs, with this tree as its source. Its
        # @VERSION@ and @HASH@ only name the release archive, which is not
        # fetched here.
        turbomost = (pkgs.callPackage ./packaging/nix/package.nix.in { }).overrideAttrs {
          inherit version;
          src = self;
          # The program takes its version from meson.build, not from this one.
          doInstallCheck = false;
          passthru = { };
        };
        default = turbomost;
      });

      devShells = forAllSystems (pkgs: {
        default = pkgs.mkShell {
          inputsFrom = [ self.packages.${pkgs.stdenv.hostPlatform.system}.turbomost ];
        };
      });
    };
}
