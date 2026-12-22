{
  description = "Shitcraft 2.0 dev shell (NixOS): nix develop -c cmake --preset debug";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = f: nixpkgs.lib.genAttrs systems (s: f nixpkgs.legacyPackages.${s});
    in {
      devShells = forAll (pkgs: {
        default = pkgs.mkShell {
          # Nix's default hardening injects _FORTIFY_SOURCE etc.: it breaks -O0 -Werror builds and
          # changes codegen. The project's CMake flags are the only ones we want.
          hardeningDisable = [ "all" ];
          nativeBuildInputs = with pkgs; [ cmake ninja pkg-config gdb ];
          buildInputs = with pkgs; [ sdl3 libGL ];
          # Allow the -march=native determinism/bench variants (the wrapper strips it otherwise).
          shellHook = "unset NIX_ENFORCE_NO_NATIVE";
          # GL/EGL drivers come from the system: /run/opengl-driver (hardware.graphics).
        };
      });
    };
}
