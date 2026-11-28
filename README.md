# UniXNU UEFI port for the Meizu 22 (M2582 / SM8735 "tuna")

This repository holds **only what the Meizu 22 adds** to [uefi-sheng](https://github.com/UniXNU/uefi-sheng),
the Mu-Silicium firmware tree that every Qualcomm device in the UniXNU family builds from.

It is deliberately **not a fork**: a fork would suggest this project maintains a divergent branch of
uefi-sheng, which it does not. The firmware tree is checked out from upstream at the commit pinned in
[`upstream.toml`](upstream.toml) and this repository is laid over it.

```sh
git clone https://github.com/UniXNU/uefi-sheng
git -C uefi-sheng checkout "$(grep -oE '[0-9a-f]{40}' upstream.toml)"
git -C uefi-sheng submodule update --init --depth 1    # Binaries/: the vendor blobs
scripts/apply-overlay.sh uefi-sheng
```

`apply-overlay.sh` copies the platform package and build configuration in, applies the `BootShim`
patch, and borrows the RAW files the `Binaries` submodule does not carry for this board.

## What is here

| Path | Contents |
|---|---|
| `Platforms/Meizu/m2582Pkg/` | the platform package: DSC/FDF, the module list, the board's memory map, the SEC/DXE drivers (boot memory, key input, GOP log, display depex, paint bands) |
| `Resources/Configs/m2582.toml` | firmware volume base/size and the boot image parameters (v4 header, no kernel compression) |
| `patches/BootShim.S.patch` | the shim must tolerate a loader that already placed the image at the firmware volume base |
| `upstream.toml` | the uefi-sheng commit this overlay is written against |
| `scripts/apply-overlay.sh` | materialises a buildable tree |

## Build

The firmware volume builds with EDK2's CLANGPDB toolchain, on Linux or macOS:

```sh
# in the UniXNU core checkout, with the device repository passed as the board
./unixnu build firmware --uefi ../uefi-sheng
```

The result is `Build/m2582Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd`, exactly 3 MiB. It is packed into
the Android boot image's kernel field by `unixnu bootimg`; the device's ABL then executes it from the
`boot` partition. Nothing outside that partition can be replaced — the boot chain is signed.

## Board facts the package encodes

| Item | Value | Where it comes from |
|---|---|---|
| Firmware volume | `0xA7100000`, 3 MiB | free DRAM window between the WLAN MSA region and the XBL ramdump region |
| Framebuffer | `0xFC800000`, 1200×2670, stride 4800 | the ABL splash region, which survives into the firmware |
| RAM | 16 GiB, largest 2 MiB-aligned window `0x8C0000000` + `0x32A200000` | the device's own memory description |
| GIC | distributor `0x17100000`, redistributors `0x17180000` (stride `0x40000`) | SoC DTSI |
| Boot image | v4 header, kernel offsets `0x8000` / `0x01000000`, `text_offset` 0 | measured on this board's ABL |

The firmware paints a solid colour band for each bring-up stage it reaches, because this board has
no reachable serial console and pstore cannot carry a marker across a reboot. See
`Platforms/Meizu/m2582Pkg/Include/M2582Paint.h`.
