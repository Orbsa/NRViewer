{
  lib,
  stdenv,
  cmake,
  ninja,
  pkg-config,
  makeWrapper,
  python3,
  libffi,
  shaderc,
  wayland,
  wayland-protocols,
  wayland-scanner,
  alsa-lib,
  cairo,
  vulkan-headers,
  vulkan-loader,
  tomlplusplus,
  linuxHeaders,
  dlss-sdk,
  vfx-sdk,
}:

stdenv.mkDerivation (finalAttrs: {
  pname = "nrviewer";
  version = "0.1.0";

  src = lib.cleanSourceWith {
    src = ../.;
    filter =
      path: _type:
      let
        base = builtins.baseNameOf path;
      in
      !(builtins.elem base [
        "result"
        "build"
        "build-debug"
        ".direnv"
        "compile_commands.json"
      ]);
  };

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
    makeWrapper
    python3
    shaderc
    wayland-scanner
  ];

  buildInputs = [
    vulkan-headers
    vulkan-loader
    tomlplusplus
    linuxHeaders
    wayland
    wayland-protocols
    libffi
    alsa-lib
    cairo
    dlss-sdk
    vfx-sdk
  ];

  cmakeFlags = [
    "-G"
    "Ninja"
    "-DCMAKE_BUILD_TYPE=Release"
    "-DNRVIEWER_LINUX_HEADERS=${linuxHeaders}/include"
    "-DVulkan_INCLUDE_DIR=${vulkan-headers}/include"
    "-DVulkan_LIBRARY=${vulkan-loader}/lib/libvulkan.so"
    "-DCMAKE_PREFIX_PATH=${tomlplusplus}"
    "-DWAYLAND_PROTOCOLS_DIR=${wayland-protocols}/share/wayland-protocols"
    "-DWAYLAND_SCANNER=${lib.getBin wayland-scanner}/bin/wayland-scanner"
    "-DGLSL_COMPILER=${lib.getBin shaderc}/bin/glslc"
    "-DNRVIEWER_NGX_INCLUDE_DIR=${dlss-sdk}/include"
    "-DNRVIEWER_NGX_LIBRARY=${dlss-sdk}/lib/Linux_x86_64/libnvsdk_ngx.a"
    "-DNRVIEWER_NGX_RUNTIME_DIR=${dlss-sdk}/lib/Linux_x86_64/rel"
    "-DNRVIEWER_VFX_LIB_DIR=${vfx-sdk}/lib"
  ];

  doCheck = false;

  postFixup = ''
    wrapProgram $out/bin/nrviewer \
      --prefix LD_LIBRARY_PATH : /run/opengl-driver/lib \
      --prefix LD_LIBRARY_PATH : ${vfx-sdk}/lib
  '';

  meta = {
    description = "Low-latency HDR capture viewer for the Elgato 4K60 Pro MK.2";
    platforms = lib.platforms.linux;
    mainProgram = "nrviewer";
  };
})
