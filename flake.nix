{
  description = "NRViewer — low-latency HDR capture viewer with NR and MFG";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      system = "x86_64-linux";
      # The VFX wheel and DLSS runtime are NVIDIA-proprietary; this local
      # package intentionally opts into them rather than making the user edit
      # their system config.
      pkgs = import nixpkgs {
        inherit system;
        config.allowUnfree = true;
      };
      lib = pkgs.lib;
      dlss-sdk = pkgs.callPackage ./nix/dlss-sdk.nix { };
      vfx-sdk = pkgs.callPackage ./nix/vfx-sdk.nix { };
      package = pkgs.callPackage ./nix/package.nix { inherit dlss-sdk vfx-sdk; };
    in
    {
      packages.${system} = {
        default = package;
        nrviewer = package;
      };

      apps.${system}.default = {
        type = "app";
        program = "${package}/bin/nrviewer";
        meta.description = "NRViewer capture/GPU preflight";
      };

      devShells.${system}.default = pkgs.mkShell {
        packages = with pkgs; [
          cmake
          ninja
          pkg-config
          gcc
          gdb
          vulkan-headers
          vulkan-loader
          vulkan-tools
          tomlplusplus
          linuxHeaders
          v4l-utils
          wayland
          wayland-protocols
          wayland-scanner
          libffi
          alsa-lib
          cairo
          dlss-sdk
          vfx-sdk
          shaderc
          python3
          nixfmt
        ];

        CMAKE_PREFIX_PATH = lib.concatStringsSep ":" [
          "${pkgs.vulkan-headers}"
          "${pkgs.vulkan-loader}"
          "${pkgs.tomlplusplus}"
          "${pkgs.linuxHeaders}"
          "${pkgs.wayland}"
          "${pkgs.wayland-protocols}"
        ];
        NRVIEWER_LINUX_HEADERS = "${pkgs.linuxHeaders}/include";
        NRVIEWER_NGX_INCLUDE_DIR = "${dlss-sdk}/include";
        NRVIEWER_NGX_LIBRARY = "${dlss-sdk}/lib/Linux_x86_64/libnvsdk_ngx.a";
        NRVIEWER_NGX_RUNTIME_DIR = "${dlss-sdk}/lib/Linux_x86_64/rel";
        NRVIEWER_VFX_LIB_DIR = "${vfx-sdk}/lib";
        WAYLAND_PROTOCOLS_DIR = "${pkgs.wayland-protocols}/share/wayland-protocols";

        shellHook = ''
          export LD_LIBRARY_PATH="/run/opengl-driver/lib''${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
          echo "NRViewer dev shell"
          echo "  cmake -S . -B build -G Ninja"
          echo "  cmake --build build"
          echo "  ./build/nrviewer --help"
        '';
      };

      checks.${system}.default = package;

      formatter.${system} = pkgs.nixfmt;
    };
}
