{
  lib,
  stdenvNoCC,
  fetchurl,
  unzip,
}:

# The official Linux wheel bundles the VFX 1.3 runtime and the VFG model.
# It is proprietary NVIDIA software; this derivation only makes it available
# to the local wrapper and does not relicense it.
stdenvNoCC.mkDerivation (finalAttrs: {
  pname = "nvidia-vfx-sdk";
  version = "1.3.0.0";

  src = fetchurl {
    url = "https://pypi.nvidia.com/nvidia-vfx/nvidia_vfx-0.2.0.0-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl";
    hash = "sha256-AlKGant5im+SyFQ0Q9iPcW6MW7xqfd13onVHKNran6g=";
  };

  nativeBuildInputs = [ unzip ];
  dontPatchELF = true;

  unpackPhase = ''
    mkdir source
    unzip -q "$src" -d source
  '';
  sourceRoot = "source";

  installPhase = ''
    runHook preInstall
    mkdir -p "$out/lib" "$out/share/licenses/nvidia-vfx"
    cp -a nvvfx/libs/. "$out/lib/"
    # The wheel carries a pinned libcudart for the VFG runtime.
    cp -a nvidia_vfx.libs/. "$out/lib/"
    cp -a nvidia_vfx-0.2.0.0.dist-info/licenses/. "$out/share/licenses/nvidia-vfx/"
    runHook postInstall
  '';

  meta = {
    description = "NVIDIA Video Effects SDK runtime and Video Frame Generation model";
    homepage = "https://catalog.ngc.nvidia.com/orgs/nvidia/collections/nvvfxvideoframegeneration";
    license = lib.licenses.unfree;
    platforms = lib.platforms.linux;
  };
})
