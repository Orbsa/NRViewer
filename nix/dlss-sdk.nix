{ lib, stdenv, fetchzip }:

stdenv.mkDerivation {
  pname = "nvidia-dlss-sdk";
  version = "310.9.16";

  src = fetchzip {
    url = "https://github.com/NVIDIA/DLSS/archive/9981c6350dc58c0ce21f024fd65e31e851c31689.tar.gz";
    hash = "sha256-20+I/5rGrtBpJzkOMUftcGTO9Do/pwD46fgRALAiUmI=";
  };

  dontBuild = true;
  dontPatchELF = true;
  dontStrip = true;

  installPhase = ''
    runHook preInstall
    mkdir -p $out
    cp -r include $out/include
    mkdir -p $out/lib/Linux_x86_64/rel
    cp lib/Linux_x86_64/libnvsdk_ngx.a $out/lib/Linux_x86_64/
    cp lib/Linux_x86_64/rel/libnvidia-ngx-dlssg.so.310.9.16 \
      $out/lib/Linux_x86_64/rel/
    runHook postInstall
  '';

  meta = {
    description = "NVIDIA DLSS SDK headers and Linux NGX runtime";
    platforms = lib.platforms.linux;
  };
}
