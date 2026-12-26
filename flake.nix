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

      # Extracted official musl 1.2.6 tree (archive SHA256 d585fd3b613c66151fc3249e8ed44f77020cb5e6c1e635a616d3f9f82460512a).
      muslSource = pkgs.fetchzip {
        urls = [
          "https://musl.libc.org/releases/musl-1.2.6.tar.gz"
          "https://sources.buildroot.net/musl/musl-1.2.6.tar.gz"
        ];
        hash = "sha256-vcI36q0+leXQBuGms1Uf0IF6U4KLGmW3Yz2t7cpNw5k=";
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
        cmakeFlags = [
          "-DCMAKE_INSTALL_PREFIX=${builtins.placeholder "out"}"
          "-DCMAKE_INSTALL_LIBDIR=lib"
          "-DBUILD_TESTING=OFF"
          "-DHYPRIMATE_COMPOSITORS=hyprland"
          "-DHYPRIMATE_FETCH_WASM_SDKS=OFF"
          "-DFETCHCONTENT_SOURCE_DIR_MUSL=${muslSource}"
          "-DWASMTIME_ROOT=${wasmtime51Capi}"
          # The checker needs the compositor ELF, not its launcher.
          "-DHYPRLAND_EXECUTABLE=${hyprlandElf}"
        ];

        ninjaFlags = [ "hyprimate-distribution" ];

        installPhase = ''
          runHook preInstall
          cmake --install . --prefix "$out"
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
