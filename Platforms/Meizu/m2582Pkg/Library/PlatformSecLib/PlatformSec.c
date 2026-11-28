/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Base.h>
#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/PlatformSecLib.h>

extern UINT64  gSecEntryArg0;
extern UINT64  gM2582EmbeddedPayload[2];

// Match the permanently reserved Kernel region in MemoryMapLib.
#define KERNEL_REGION_BASE  0xA8000000
#define KERNEL_REGION_END   0xB8000000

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
//     are reset), which the mainline workspace measured as well.
//
STATIC
VOID
WriteInitrdAddress (
  IN VOID    *Property,
  IN INT32   Length,
  IN UINT64  Address
  )
{
  if (Length == sizeof (UINT64)) {
    UINT64  Cells = CpuToFdt64 (Address);
    CopyMem (Property, &Cells, sizeof (Cells));
  } else {
    UINT32  Cell = CpuToFdt32 ((UINT32)Address);
    CopyMem (Property, &Cell, sizeof (Cell));
  }
}

VOID
PlatformInitialize (VOID)
{
  VOID    *Fdt;
  INT32   Chosen;
  VOID    *StartProperty;
  VOID    *EndProperty;
  INT32   StartLength;
  INT32   EndLength;
  UINT64  Start;
  UINT64  End;

  Start = gM2582EmbeddedPayload[0];
  End   = gM2582EmbeddedPayload[1];
  if ((Start < KERNEL_REGION_BASE) || (End > KERNEL_REGION_END) ||
      (End <= Start) || (End - Start < 24) ||
      (CompareMem ((CONST VOID *)(UINTN)Start, "UNXNFAT1", 8) != 0)) {
    return;
  }

  Fdt = (VOID *)(UINTN)gSecEntryArg0;
  if ((Fdt == NULL) || (((UINTN)Fdt & 3) != 0) || (FdtCheckHeader (Fdt) != 0)) {
    return;
  }

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    return;
  }

  StartProperty = (VOID *)FdtGetProp (Fdt, Chosen, "linux,initrd-start", &StartLength);
  EndProperty   = (VOID *)FdtGetProp (Fdt, Chosen, "linux,initrd-end", &EndLength);
  if ((StartProperty == NULL) || (EndProperty == NULL) ||
      ((StartLength != sizeof (UINT32)) && (StartLength != sizeof (UINT64))) ||
      ((EndLength != sizeof (UINT32)) && (EndLength != sizeof (UINT64)))) {
    return;
  }

  WriteInitrdAddress (StartProperty, StartLength, Start);
  WriteInitrdAddress (EndProperty, EndLength, End);
}
