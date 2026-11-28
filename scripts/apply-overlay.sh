#!/usr/bin/env bash
# Overlay the Meizu 22 (M2582) platform package onto a uefi-sheng checkout.
#
# This repository is not a fork of uefi-sheng: it holds only what this board adds. The build
# materialises the firmware tree by checking out upstream at the commit in upstream.toml and
# running this script.
#
# usage: scripts/apply-overlay.sh <uefi-sheng checkout>
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
TREE=${1:?usage: apply-overlay.sh <uefi-sheng checkout>}

# edk2 lives under Mu_Basecore/ in this tree; Platforms/ and BootShim/ are uefi-sheng's own.
if [ ! -d "$TREE/Platforms" ] || [ ! -d "$TREE/Mu_Basecore/MdePkg" ] || [ ! -d "$TREE/BootShim" ]; then
  echo "$TREE is not a uefi-sheng checkout" >&2
  exit 1
fi

# 1. The platform package and the board's build configuration.
mkdir -p "$TREE/Platforms/Meizu" "$TREE/Resources/Configs"
cp -a "$HERE/Platforms/Meizu/m2582Pkg" "$TREE/Platforms/Meizu/"
cp -a "$HERE/Resources/Configs/m2582.toml" "$TREE/Resources/Configs/"

# 2. BootShim: upstream compares the payload address against the firmware volume base, which is
#    wrong when the loader hovers the image to that base itself (a 3 MiB overlapping copy that
#    destroys the volume). The patch makes both load behaviours work.
if git -C "$TREE" apply --check "$HERE/patches/BootShim.S.patch" 2>/dev/null; then
  git -C "$TREE" apply "$HERE/patches/BootShim.S.patch"
  echo "BootShim.S: patched"
else
  echo "BootShim.S: patch does not apply -- already patched, or upstream moved" >&2
  git -C "$TREE" apply --check --reverse "$HERE/patches/BootShim.S.patch" 2>/dev/null || exit 1
fi

# 3. The RAW files (SecParti.cfg, the panel XMLs) live in the Binaries submodule, which has no
#    m2582 directory. They are byte-identical to the SM8735 reference device's, so borrow them.
if [ ! -d "$TREE/Binaries/m2582/RawFiles" ]; then
  [ -d "$TREE/Binaries/onyx/RawFiles" ] || {
    echo "Binaries submodule is missing; check out uefi-sheng with submodules" >&2
    exit 1
  }
  mkdir -p "$TREE/Binaries/m2582"
  cp -a "$TREE/Binaries/onyx/RawFiles" "$TREE/Binaries/m2582/"
  echo "Binaries/m2582/RawFiles: borrowed from onyx"
fi

echo "overlay applied to $TREE"
