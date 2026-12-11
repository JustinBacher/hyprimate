{
  description = "Hyprimate animation plugin for Hyprland";

  inputs = {
    hyprland.url = "github:hyprwm/Hyprland/v0.57.2";
    nixpkgs.follows = "hyprland/nixpkgs";
  };

  outputs = { hyprland, nixpkgs, ... }:
    let
      system = "x86_64-linux";
      pkgs = import nixpkgs { inherit system; };
      # The pinned nixpkgs contains Wasmtime 50, while the production runtime requires
      # its shared C API at 51 and the build-time WASI SDK at 25.0.
      wasiSdk = pkgs.stdenvNoCC.mkDerivation {
        pname = "wasi-sdk";
        version = "25.0";
        src = pkgs.fetchurl {
          url = "https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-25/wasi-sdk-25.0-x86_64-linux.tar.gz";
          hash = "sha256-UmQN3hNZm/EnqVSZ5h1tZAJWEZRW0a+Il6tnJbzz2Jw=";
        };
        dontUnpack = true;
        dontBuild = true;
        dontStrip = true;
        nativeBuildInputs = [ pkgs.autoPatchelfHook pkgs.gnutar pkgs.gzip ];
        buildInputs = with pkgs; [
          stdenv.cc.cc.lib
          zlib
          zstd
          libxml2
          libffi
          ncurses
          libedit
        ];
        installPhase = ''
          runHook preInstall
          mkdir -p "$out"
          tar -xzf "$src" --strip-components=1 -C "$out"
          runHook postInstall
        '';
      };

      wasmtime51 = pkgs.wasmtime.overrideAttrs (_: {
        version = "51.0.0";
        src = pkgs.fetchFromGitHub {
          owner = "bytecodealliance";
          repo = "wasmtime";
          tag = "v51.0.0";
          hash = "sha256-hROwfTF1d8GqrTBiyzC6CZjGf4T2GlEAV8r7LJgXzlg=";
          fetchSubmodules = true;
        };
        cargoHash = "sha256-58vWC7dGupYs+RUBD6dYxIIuki1CHkNm4t65lu2EC18=";
      });

      wasmtime51Capi = pkgs.symlinkJoin {
        name = "wasmtime-51-c-api";
        paths = [ wasmtime51.dev wasmtime51.lib ];
      };

      host = hyprland.packages.${system}.hyprland;
      hyprlandElf = "${host}/bin/.Hyprland-wrapped";
      hyprimateHyprland = host.stdenv.mkDerivation {
        pname = "hyprimate";
        version = "0.1.0";
        src = ./.;
        strictDeps = true;

        nativeBuildInputs = [
          pkgs.cmake
          pkgs.ninja
          pkgs.pkg-config
          pkgs.binutils
          pkgs.python3
          (pkgs.lib.getBin pkgs.glibc)
          wasiSdk
        ];

        buildInputs = [
          host
          pkgs.libpng
          pkgs.nlohmann_json
          pkgs.libGL
          pkgs.lua5_5
          wasmtime51.lib
        ] ++ host.buildInputs;


        cmakeBuildType = "RelWithDebInfo";
        WASI_SDK_PATH = "${wasiSdk}";
        WASMTIME_ROOT = "${wasmtime51Capi}";
        cmakeFlags = [
          "-DCMAKE_INSTALL_PREFIX=${builtins.placeholder "out"}"
          "-DBUILD_TESTING=OFF"
          "-DHYPRIMATE_COMPOSITORS=hyprland"
          "-DWASMTIME_ROOT=${wasmtime51Capi}"
          # Keep the joined SDK build-only: linking through it retains the dev output.
          "-DWASMTIME_LIBRARY=${wasmtime51.lib}/lib/libwasmtime.so"
          # The checker needs the compositor ELF, not its launcher.
          "-DHYPRLAND_EXECUTABLE=${hyprlandElf}"
          "-DHYPRIMATE_SPRITE_DIR=${builtins.placeholder "out"}/share/hyprimate/sprites"
        ];

        ninjaFlags = [ "hyprimate" ];

        installPhase = ''
          runHook preInstall
          cmake --install . --prefix "$out"
          install -Dm755 hyprimate.so "$out/lib/hyprimate.so"
          mkdir -p "$out/share/hyprimate/sprites"
          install -Dm644 -t "$out/share/hyprimate/sprites" \
            ../src/window/swarm/sprites/{bird,cat,spider}.png
          install -Dm644 -t "$out/share/licenses/hyprimate" \
            ../LICENSE ../NOTICE ../THIRD_PARTY_NOTICES.md ../CREDITS.md
          runHook postInstall
        '';

      };

      compositorPackages = {
        hyprland = hyprimateHyprland;
      };
      packagedCompositors = builtins.attrValues compositorPackages;
      defaultPackage =
        if packagedCompositors == [] then
          throw "No compositor packages available"
        else if builtins.length packagedCompositors == 1 then
          builtins.head packagedCompositors
        else
          pkgs.buildEnv {
            name = "hyprimate";
            paths = packagedCompositors;
            ignoreCollisions = false;
          };
    in
    {
      packages.${system} = {
        hyprimate-hyprland = compositorPackages.hyprland;
        hyprimate = compositorPackages.hyprland;
        default = defaultPackage;
      };

      devShells.${system}.default = (pkgs.mkShell.override { stdenv = host.stdenv; }) {
        inputsFrom = [ hyprimateHyprland ];
        packages = [ host pkgs.jq pkgs.python3 wasiSdk wasmtime51Capi ];
        WASI_SDK_PATH = "${wasiSdk}";
        WASMTIME_ROOT = "${wasmtime51Capi}";
        HYPRIMATE_HYPRLAND_ELF = hyprlandElf;
        HYPRIMATE_HYPRLAND_BIN = "${host}/bin";
      };
    };
}
