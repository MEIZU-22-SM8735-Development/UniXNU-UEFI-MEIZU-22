/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Base.h>
#include <Uefi.h>
#include <Library/PlatformSecLib.h>
#include <Library/ArmSmmuDetachLib.h>
#include <Library/MemoryMapLib.h>
#include "../../Include/M2582Paint.h"

//
// SEC stage for the Meizu 22 (M2582 / SM8735).
//
// The memory map is the static SoC-level map from the sibling SM8735 board package: every
// reservation it names (0x81A00000 xbl-dtlog, 0x81C00000 aop, 0x81CE4000 uefi-log, 0x81D00000
// smem, 0xFC800000 splash, ...) matches this board's captured memory description.
//
// Two things the inherited code did are deliberately not done here:
//
//   ArmSmmuDetach(): it writes the apps-SMMU stream matching registers. With a Gunyah hypervisor
//     present those writes are not the AP's to make -- measured, the firmware dies inside it (the
//     end-of-function colour band never appeared). Nothing in the console milestone needs the MDP
//     streams detached; revisit when a display or GPU component needs the SMMU.
//
//   ramoops logging: pstore cannot carry a marker across a reboot on this board (the managed zones
//     are reset), which the mainline workspace measured as well. The colour bands are the channel.
//
VOID
PlatformInitialize ()
{
  // Band 0: SEC reached PlatformInitialize (before any MMU setup).
  M2582PaintBand (0, M2582_COLOR_RED);

  // Band 1: SEC is done and about to hand over to PEI/DXE.
  M2582PaintBand (1, M2582_COLOR_GREEN);
}
