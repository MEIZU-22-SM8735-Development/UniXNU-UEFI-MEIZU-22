/** @file
  Read-only UFS handoff snapshot plugin for UniXNU's Tools menu (M2582 / SM8735).

  Reads SM8735 GCC UFS power/clock registers first and only reads UFSHCI
  registers when the power domain, reset, and AXI/AHB bus clocks indicate the
  controller is accessible. Never issues UTP commands or writes any register.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/UniXNUMenuPlugin.h>

#include "M2582UfsSnapshotFont.h"

// SM8735 ("tuna") GCC and UFSHCI physical windows from mainline tuna.dtsi & gcc-tuna.c.
#define M2582_GCC_BASE                 0x00100000ULL
#define M2582_GCC_UFS_PHY_BCR          (M2582_GCC_BASE + 0x77000ULL)
#define M2582_GCC_UFS_PHY_GDSCR        (M2582_GCC_BASE + 0x77004ULL)
#define M2582_GCC_UFS_PHY_AXI_CBCR     (M2582_GCC_BASE + 0x77018ULL)
#define M2582_GCC_UFS_PHY_AHB_CBCR     (M2582_GCC_BASE + 0x77028ULL)
#define M2582_GCC_UFS_PHY_TX_SYM0_CBCR (M2582_GCC_BASE + 0x7702CULL)
#define M2582_GCC_UFS_PHY_RX_SYM0_CBCR (M2582_GCC_BASE + 0x77030ULL)
#define M2582_GCC_UFS_PHY_UNIPRO_CBCR  (M2582_GCC_BASE + 0x7706CULL)
#define M2582_GCC_UFS_PHY_ICE_CBCR     (M2582_GCC_BASE + 0x7707CULL)
#define M2582_GCC_UFS_PHY_AUX_CBCR     (M2582_GCC_BASE + 0x770BCULL)
#define M2582_GCC_UFS_PHY_RX_SYM1_CBCR (M2582_GCC_BASE + 0x770D8ULL)
#define M2582_GCC_AGGRE_UFS_AXI_CBCR   (M2582_GCC_BASE + 0x770F4ULL)
#define M2582_GCC_UFS_MEM_PHY_GDSCR    (M2582_GCC_BASE + 0x9E000ULL)

#define M2582_UFS_HC_BASE              0x01D84000ULL
#define UFS_REG_CAP                    0x000ULL
#define UFS_REG_MCQCAP                 0x004ULL
#define UFS_REG_VER                    0x008ULL
#define UFS_REG_IS                     0x020ULL
#define UFS_REG_IE                     0x024ULL
#define UFS_REG_HCS                    0x030ULL
#define UFS_REG_HCE                    0x034ULL
#define UFS_REG_UTRIACR                0x04CULL
#define UFS_REG_UTRLBA                 0x050ULL
#define UFS_REG_UTRLBAU                0x054ULL
#define UFS_REG_UTRLDBR                0x058ULL
#define UFS_REG_UTRLRSR                0x060ULL
#define UFS_REG_UTMRLBA                0x070ULL
#define UFS_REG_UTMRLBAU               0x074ULL
#define UFS_REG_UTMRLDBR               0x078ULL
#define UFS_REG_UTMRLRSR               0x080ULL
#define UFS_REG_MEM_CFG                0x300ULL

#define UFS_CAP_MCQS_BIT               BIT30
#define UFS_CAP_64AS_BIT               BIT24

#define M2582_SMMU_BASE                0x15000000ULL
#define M2582_SMMU_SIZE                0x00100000ULL
#define SMMU_REG_SCR0                  0x0000ULL
#define SMMU_REG_IDR0                  0x0020ULL
#define SMMU_REG_IDR1                  0x0024ULL
#define SMMU_REG_IDR2                  0x0028ULL
#define SMMU_REG_SGFSR                 0x0048ULL
#define SMMU_REG_SMR(i)                (0x0800ULL + 4ULL * (i))
#define SMMU_REG_S2CR(i)               (0x0C00ULL + 4ULL * (i))
#define SMMU_REG_CBAR(b)               (0x1000ULL + 4ULL * (b))
#define SMMU_REG_CBA2R(b)              (0x1800ULL + 4ULL * (b))
#define SMMU_CB_OFFSET(pages, b)       (((UINT64)(pages) + (UINT64)(b)) * 0x1000ULL)
#define M2582_UFS_SMMU_SID             0x60U

#define MAX_SNAP_LINES                 40
#define SNAP_LINE_CHARS                84
#define FONT_SCALE                     2
#define LINE_PAD_Y                     4
#define MARGIN_X                       36
#define MARGIN_Y                       28

#define PIXEL(r, g, b)  { (b), (g), (r), 0 }
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mBgColor     = PIXEL (0x0B, 0x0C, 0x0F);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mFgColor     = PIXEL (0xF2, 0xF3, 0xF5);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mTitleColor  = PIXEL (0x6E, 0xA8, 0xFE);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mOkColor     = PIXEL (0x5E, 0xC5, 0x22);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mWarnColor   = PIXEL (0xFF, 0xC1, 0x07);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mErrColor    = PIXEL (0xFF, 0x8A, 0x80);

typedef struct {
  CHAR8                         Text[SNAP_LINE_CHARS];
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL Color;
} SNAP_LINE;

typedef struct {
  BOOLEAN      GccMapped;
  BOOLEAN      HcMapped;
  BOOLEAN      HcAccessible;
  CONST CHAR8  *SkipReason;

  UINT32       Bcr;
  UINT32       PhyGdsc;
  UINT32       MemPhyGdsc;
  UINT32       Axi;
  UINT32       Ahb;
  UINT32       AggreAxi;
  UINT32       Unipro;
  UINT32       Ice;
  UINT32       Aux;
  UINT32       TxSym0;
  UINT32       RxSym0;
  UINT32       RxSym1;

  UINT32       Cap;
  UINT32       Ver;
  UINT32       Is;
  UINT32       Ie;
  UINT32       Hcs;
  UINT32       Hce;
  UINT32       Utriacr;
  UINT32       Utrlba;
  UINT32       Utrlbau;
  UINT32       Utrldbr;
  UINT32       Utrlrsr;
  UINT32       Utmrlba;
  UINT32       Utmrlbau;
  UINT32       Utmrldbr;
  UINT32       Utmrlrsr;
  BOOLEAN      HasMcq;
  UINT32       McqCap;
  UINT32       MemCfg;

  BOOLEAN      SmmuMapped;
  BOOLEAN      SmmuCbMapped;
  UINT32       SmmuScr0;
  UINT32       SmmuIdr0;
  UINT32       SmmuIdr1;
  UINT32       SmmuIdr2;
  UINT32       SmmuGfsr;
  UINT32       SmmuNsmr;
  UINT32       SmmuNumCb;
  UINT32       SmmuPages;
  UINT32       SmmuValidSmr;
  UINT32       SmmuFreeSlot;
  UINT32       SmmuMatchCount;
  UINT32       SmmuMatchSlot;
  UINT32       SmmuMatchSmr;
  UINT32       SmmuMatchS2cr;
  UINT32       SmmuMatchCbar;
  UINT32       SmmuMatchCba2r;
  UINT32       SmmuMatchSctlr;
  UINT32       SmmuMatchFsr;
  UINT32       SmmuTopBank;
  UINT32       SmmuTopInUse;
  UINT32       SmmuTopCbar;
  UINT32       SmmuTopCba2r;
  UINT32       SmmuTopSctlr;
} UFS_SNAPSHOT;

STATIC
BOOLEAN
IsMmioMapped (
  IN EFI_PHYSICAL_ADDRESS  Address,
  IN UINT64                Size
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  EFI_PHYSICAL_ADDRESS             End;
  EFI_PHYSICAL_ADDRESS             Cursor;

  End    = Address + Size;
  Cursor = Address;
  while (Cursor < End) {
    Status = gDS->GetMemorySpaceDescriptor (Cursor, &Desc);
    if (EFI_ERROR (Status) || (Desc.GcdMemoryType != EfiGcdMemoryTypeMemoryMappedIo)) {
      return FALSE;
    }

    if (Desc.BaseAddress + Desc.Length <= Cursor) {
      return FALSE;
    }

    Cursor = Desc.BaseAddress + Desc.Length;
  }

  return TRUE;
}

STATIC
BOOLEAN
BranchClockEnabled (
  IN UINT32  Cbcr
  )
{
  // Enable bit (bit 0) must be set. If CLK_OFF (bit 31) is set, allow access only
  // when HW clock gating (bit 1) is active so the branch wakes on MMIO access.
  if ((Cbcr & BIT0) == 0) {
    return FALSE;
  }

  if (((Cbcr & BIT31) != 0) && ((Cbcr & BIT1) == 0)) {
    return FALSE;
  }

  return TRUE;
}

STATIC
VOID
CaptureSnapshot (
  OUT UFS_SNAPSHOT  *Snap
  )
{
  ZeroMem (Snap, sizeof (*Snap));

  Snap->GccMapped = IsMmioMapped (M2582_GCC_UFS_PHY_BCR, 0x1000) &&
                    IsMmioMapped (M2582_GCC_UFS_MEM_PHY_GDSCR, 0x1000);
  Snap->HcMapped  = IsMmioMapped (M2582_UFS_HC_BASE, 0x3000);

  if (!Snap->GccMapped) {
    Snap->SkipReason = "GCC_UNMAPPED";
    return;
  }

  Snap->Bcr        = MmioRead32 (M2582_GCC_UFS_PHY_BCR);
  Snap->PhyGdsc    = MmioRead32 (M2582_GCC_UFS_PHY_GDSCR);
  Snap->MemPhyGdsc = MmioRead32 (M2582_GCC_UFS_MEM_PHY_GDSCR);
  Snap->Axi        = MmioRead32 (M2582_GCC_UFS_PHY_AXI_CBCR);
  Snap->Ahb        = MmioRead32 (M2582_GCC_UFS_PHY_AHB_CBCR);
  Snap->TxSym0     = MmioRead32 (M2582_GCC_UFS_PHY_TX_SYM0_CBCR);
  Snap->RxSym0     = MmioRead32 (M2582_GCC_UFS_PHY_RX_SYM0_CBCR);
  Snap->Unipro     = MmioRead32 (M2582_GCC_UFS_PHY_UNIPRO_CBCR);
  Snap->Ice        = MmioRead32 (M2582_GCC_UFS_PHY_ICE_CBCR);
  Snap->Aux        = MmioRead32 (M2582_GCC_UFS_PHY_AUX_CBCR);
  Snap->RxSym1     = MmioRead32 (M2582_GCC_UFS_PHY_RX_SYM1_CBCR);
  Snap->AggreAxi   = MmioRead32 (M2582_GCC_AGGRE_UFS_AXI_CBCR);

  if ((Snap->PhyGdsc & BIT31) == 0) {
    Snap->SkipReason = "UFS_PHY_GDSC_OFF";
  } else if ((Snap->Bcr & BIT0) != 0) {
    Snap->SkipReason = "GCC_UFS_PHY_BCR_RESET";
  } else if (!BranchClockEnabled (Snap->Ahb)) {
    Snap->SkipReason = "UFS_AHB_CLK_OFF";
  } else if (!BranchClockEnabled (Snap->Axi)) {
    Snap->SkipReason = "UFS_AXI_CLK_OFF";
  } else if (!BranchClockEnabled (Snap->AggreAxi)) {
    Snap->SkipReason = "AGGRE_UFS_AXI_CLK_OFF";
  } else if (!Snap->HcMapped) {
    Snap->SkipReason = "UFSHCI_UNMAPPED";
  } else {
    Snap->HcAccessible = TRUE;
    Snap->SkipReason   = "NONE";
  }

  if (!Snap->HcAccessible) {
    return;
  }

  Snap->Cap      = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_CAP);
  Snap->Ver      = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_VER);
  Snap->Is       = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_IS);
  Snap->Ie       = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_IE);
  Snap->Hcs      = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_HCS);
  Snap->Hce      = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_HCE);
  Snap->Utriacr  = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTRIACR);
  Snap->Utrlba   = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTRLBA);
  Snap->Utrlbau  = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTRLBAU);
  Snap->Utrldbr  = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTRLDBR);
  Snap->Utrlrsr  = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTRLRSR);
  Snap->Utmrlba  = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTMRLBA);
  Snap->Utmrlbau = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTMRLBAU);
  Snap->Utmrldbr = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTMRLDBR);
  Snap->Utmrlrsr = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_UTMRLRSR);

  Snap->HasMcq = (Snap->Cap & UFS_CAP_MCQS_BIT) != 0;
  if (Snap->HasMcq) {
    Snap->McqCap = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_MCQCAP);
    Snap->MemCfg = MmioRead32 (M2582_UFS_HC_BASE + UFS_REG_MEM_CFG);
  }

  Snap->SmmuMapped = IsMmioMapped (M2582_SMMU_BASE, 0x10000ULL);
  if (!Snap->SmmuMapped) {
    return;
  }

  Snap->SmmuScr0       = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_SCR0);
  Snap->SmmuIdr0       = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR0);
  Snap->SmmuIdr1       = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR1);
  Snap->SmmuIdr2       = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR2);
  Snap->SmmuGfsr       = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_SGFSR);
  Snap->SmmuNsmr       = Snap->SmmuIdr0 & 0xFFU;
  if (Snap->SmmuNsmr > 128U) {
    Snap->SmmuNsmr = 128U;
  }
  Snap->SmmuNumCb      = Snap->SmmuIdr1 & 0xFFU;
  Snap->SmmuPages      = 1U << (((Snap->SmmuIdr1 >> 28) & 7U) + 1U);
  Snap->SmmuFreeSlot   = 0xFFFFFFFFU;
  Snap->SmmuMatchSlot  = 0xFFFFFFFFU;

  for (UINT32 Idx = 0; Idx < Snap->SmmuNsmr; Idx++) {
    UINT32 Smr  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_SMR (Idx));
    UINT32 S2cr = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_S2CR (Idx));
    if ((Smr & BIT31) == 0) {
      if (Snap->SmmuFreeSlot == 0xFFFFFFFFU) {
        Snap->SmmuFreeSlot = Idx;
      }
      continue;
    }

    Snap->SmmuValidSmr++;
    UINT32 Mask = (Smr >> 16) & 0x7FFFU;
    if ((((Smr ^ M2582_UFS_SMMU_SID) & 0x7FFFU) & ~Mask) == 0) {
      Snap->SmmuMatchCount++;
      if (Snap->SmmuMatchSlot == 0xFFFFFFFFU) {
        Snap->SmmuMatchSlot = Idx;
        Snap->SmmuMatchSmr  = Smr;
        Snap->SmmuMatchS2cr = S2cr;
      }
    }
  }

  if ((Snap->SmmuPages <= 128U) && (Snap->SmmuNumCb >= 2U) && (Snap->SmmuNumCb <= 128U)) {
    UINT64 NeedBytes = ((UINT64)Snap->SmmuPages + (UINT64)Snap->SmmuNumCb) * 0x1000ULL;
    Snap->SmmuCbMapped = IsMmioMapped (M2582_SMMU_BASE, NeedBytes);
    if (Snap->SmmuCbMapped) {
      Snap->SmmuTopBank = Snap->SmmuNumCb - 1U;
      for (UINT32 Idx = 0; Idx < Snap->SmmuNsmr; Idx++) {
        UINT32 Smr  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_SMR (Idx));
        UINT32 S2cr = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_S2CR (Idx));
        if (((Smr & BIT31) != 0) && (((S2cr >> 16) & 3U) == 0U) && ((S2cr & 0xFFU) == Snap->SmmuTopBank)) {
          Snap->SmmuTopInUse++;
        }
      }
      Snap->SmmuTopCbar  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBAR (Snap->SmmuTopBank));
      Snap->SmmuTopCba2r = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBA2R (Snap->SmmuTopBank));
      Snap->SmmuTopSctlr = MmioRead32 (M2582_SMMU_BASE + SMMU_CB_OFFSET (Snap->SmmuPages, Snap->SmmuTopBank));

      if ((Snap->SmmuMatchCount > 0) && (((Snap->SmmuMatchS2cr >> 16) & 3U) == 0U)) {
        UINT32 Mb = Snap->SmmuMatchS2cr & 0xFFU;
        if (Mb < Snap->SmmuNumCb) {
          Snap->SmmuMatchCbar  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBAR (Mb));
          Snap->SmmuMatchCba2r = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBA2R (Mb));
          Snap->SmmuMatchSctlr = MmioRead32 (M2582_SMMU_BASE + SMMU_CB_OFFSET (Snap->SmmuPages, Mb));
          Snap->SmmuMatchFsr   = MmioRead32 (M2582_SMMU_BASE + SMMU_CB_OFFSET (Snap->SmmuPages, Mb) + 0x58ULL);
        }
      }
    }
  }
}

STATIC
VOID
AddLine (
  IN OUT SNAP_LINE                      *Lines,
  IN OUT UINTN                          *Count,
  IN     EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color,
  IN     CONST CHAR8                    *Format,
  ...
  )
{
  VA_LIST  Args;

  if (*Count >= MAX_SNAP_LINES) {
    return;
  }

  VA_START (Args, Format);
  AsciiVSPrint (Lines[*Count].Text, sizeof (Lines[*Count].Text), Format, Args);
  VA_END (Args);

  Lines[*Count].Color = Color;
  DEBUG ((DEBUG_ERROR, "UFS_SNAP: %a\n", Lines[*Count].Text));
  (*Count)++;
}

STATIC
UINTN
FormatSnapshot (
  IN  CONST UFS_SNAPSHOT  *Snap,
  OUT SNAP_LINE           *Lines
  )
{
  UINTN                          Count;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  GateColor;

  Count = 0;
  AddLine (Lines, &Count, mTitleColor, "M2582 UFS Read-Only Snapshot (GCC 0x00100000 / HC 0x01D84000)");
  AddLine (Lines, &Count, mFgColor, "Map: GCC=%a  HC=%a", Snap->GccMapped ? "OK" : "NO", Snap->HcMapped ? "OK" : "NO");

  if (!Snap->GccMapped) {
    AddLine (Lines, &Count, mErrColor, "HC skipped: %a", Snap->SkipReason);
    return Count;
  }

  AddLine (
    Lines,
    &Count,
    (Snap->PhyGdsc & BIT31) ? mOkColor : mWarnColor,
    "GDSC: PHY=%08x(ON=%u) MEM=%08x(ON=%u) BCR=%08x(RST=%u)",
    Snap->PhyGdsc,
    (Snap->PhyGdsc >> 31) & 1,
    Snap->MemPhyGdsc,
    (Snap->MemPhyGdsc >> 31) & 1,
    Snap->Bcr,
    Snap->Bcr & 1
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "AXI  =%08x(E=%u H=%u O=%u)  AHB=%08x(E=%u H=%u O=%u)",
    Snap->Axi,
    Snap->Axi & 1,
    (Snap->Axi >> 1) & 1,
    (Snap->Axi >> 31) & 1,
    Snap->Ahb,
    Snap->Ahb & 1,
    (Snap->Ahb >> 1) & 1,
    (Snap->Ahb >> 31) & 1
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "AGGRE=%08x(E=%u H=%u O=%u)  UNIPRO=%08x  ICE=%08x",
    Snap->AggreAxi,
    Snap->AggreAxi & 1,
    (Snap->AggreAxi >> 1) & 1,
    (Snap->AggreAxi >> 31) & 1,
    Snap->Unipro,
    Snap->Ice
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "AUX  =%08x  TX0=%08x  RX0=%08x  RX1=%08x",
    Snap->Aux,
    Snap->TxSym0,
    Snap->RxSym0,
    Snap->RxSym1
    );

  GateColor = Snap->HcAccessible ? mOkColor : mErrColor;
  AddLine (
    Lines,
    &Count,
    GateColor,
    "GCC Gate: %a (%a)",
    Snap->HcAccessible ? "ACCESSIBLE" : "SKIPPED",
    Snap->SkipReason
    );

  if (!Snap->HcAccessible) {
    return Count;
  }

  AddLine (Lines, &Count, mTitleColor, "--- UFSHCI Registers ---");
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "CAP=%08x (MCQS=%u 64AS=%u NUTRS=%u)  VER=%08x",
    Snap->Cap,
    (Snap->Cap & UFS_CAP_MCQS_BIT) ? 1 : 0,
    (Snap->Cap & UFS_CAP_64AS_BIT) ? 1 : 0,
    (Snap->Cap & 0x1F) + 1,
    Snap->Ver
    );
  AddLine (
    Lines,
    &Count,
    (Snap->Hce & BIT0) ? mOkColor : mWarnColor,
    "HCE=%08x (EN=%u)  HCS=%08x (DP=%u UTRL=%u UTMRL=%u UC=%u)",
    Snap->Hce,
    Snap->Hce & 1,
    Snap->Hcs,
    Snap->Hcs & 1,
    (Snap->Hcs >> 1) & 1,
    (Snap->Hcs >> 2) & 1,
    (Snap->Hcs >> 3) & 1
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "IS =%08x  IE =%08x  UTRIACR=%08x",
    Snap->Is,
    Snap->Ie,
    Snap->Utriacr
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "UTRLBA =%08x_%08x  DBR=%08x  RSR=%08x",
    Snap->Utrlbau,
    Snap->Utrlba,
    Snap->Utrldbr,
    Snap->Utrlrsr
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "UTMRLBA=%08x_%08x  DBR=%08x  RSR=%08x",
    Snap->Utmrlbau,
    Snap->Utmrlba,
    Snap->Utmrldbr,
    Snap->Utmrlrsr
    );

  if (Snap->HasMcq) {
    AddLine (
      Lines,
      &Count,
      (Snap->MemCfg & BIT0) ? mWarnColor : mOkColor,
      "MCQCAP=%08x (QCFG=0x%x MAXQ=%u)  MEM_CFG=%08x (MCQ_SEL=%u)",
      Snap->McqCap,
      ((Snap->McqCap >> 16) & 0xFF) * 0x200,
      (Snap->McqCap & 0xFF) + 1,
      Snap->MemCfg,
      Snap->MemCfg & 1
      );
  } else {
    AddLine (Lines, &Count, mOkColor, "MCQ: CAP.MCQS=0 (REG_UFS_MEM_CFG skipped)");
  }

  AddLine (
    Lines,
    &Count,
    mTitleColor,
    "Mode=%a | UTRL=%a | 64AS=%u | DB=%08x",
    (Snap->HasMcq && (Snap->MemCfg & BIT0)) ? "MCQ" : "LEGACY-UTRL",
    (Snap->Utrlrsr & 1) ? "RUN" : "STOP",
    (Snap->Cap & UFS_CAP_64AS_BIT) ? 1 : 0,
    Snap->Utrldbr
    );

  AddLine (Lines, &Count, mTitleColor, "--- apps_smmu (0x15000000) Read-Only ---");
  if (!Snap->SmmuMapped) {
    AddLine (Lines, &Count, mErrColor, "SMMU: not mapped in GCD");
    return Count;
  }

  AddLine (
    Lines,
    &Count,
    mFgColor,
    "sCR0=%08x IDR0=%08x IDR1=%08x",
    Snap->SmmuScr0,
    Snap->SmmuIdr0,
    Snap->SmmuIdr1
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "IDR2=%08x sGFSR=%08x",
    Snap->SmmuIdr2,
    Snap->SmmuGfsr
    );
  AddLine (
    Lines,
    &Count,
    mFgColor,
    "SMR:%u/%u free=%x  CB:%u pg=%u map=%a",
    Snap->SmmuValidSmr,
    Snap->SmmuNsmr,
    Snap->SmmuFreeSlot,
    Snap->SmmuNumCb,
    Snap->SmmuPages,
    Snap->SmmuCbMapped ? "OK" : "NO"
    );
  AddLine (
    Lines,
    &Count,
    Snap->SmmuMatchCount == 0 ? mOkColor : (Snap->SmmuMatchCount == 1 ? mWarnColor : mErrColor),
    "SID60: n=%u slot=%x smr=%08x s2cr=%08x",
    Snap->SmmuMatchCount,
    Snap->SmmuMatchSlot,
    Snap->SmmuMatchSmr,
    Snap->SmmuMatchS2cr
    );
  if (Snap->SmmuCbMapped && Snap->SmmuMatchCount > 0 && (((Snap->SmmuMatchS2cr >> 16) & 3U) == 0U)) {
    AddLine (
      Lines,
      &Count,
      mWarnColor,
      "CB60[%u]: CBAR=%08x CBA2R=%08x SCTLR=%08x",
      Snap->SmmuMatchS2cr & 0xFFU,
      Snap->SmmuMatchCbar,
      Snap->SmmuMatchCba2r,
      Snap->SmmuMatchSctlr
      );
    AddLine (
      Lines,
      &Count,
      mWarnColor,
      "CB60[%u]: FSR=%08x",
      Snap->SmmuMatchS2cr & 0xFFU,
      Snap->SmmuMatchFsr
      );
  }
  if (Snap->SmmuCbMapped) {
    AddLine (
      Lines,
      &Count,
      (Snap->SmmuTopInUse == 0 && (Snap->SmmuTopSctlr & 1U) == 0) ? mOkColor : mWarnColor,
      "Top[%u] u=%u CBAR=%08x CBA2R=%08x SCTLR=%08x",
      Snap->SmmuTopBank,
      Snap->SmmuTopInUse,
      Snap->SmmuTopCbar,
      Snap->SmmuTopCba2r,
      Snap->SmmuTopSctlr
      );
  }

  return Count;
}

STATIC
VOID
DrawAsciiLine (
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BackBuffer,
  IN UINT32                         Stride,
  IN UINT32                         MaxHeight,
  IN UINT32                         X,
  IN UINT32                         Y,
  IN CONST CHAR8                    *Text,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  Color
  )
{
  UINTN        Len;
  UINTN        Index;
  UINT32       Cw;
  UINT32       Ch;
  UINT32       Row;
  UINT32       Col;
  UINT32       Sy;
  UINT32       Sx;
  CHAR8        C;
  CONST UINT8  *Glyph;
  UINTN        DstY;
  UINTN        DstX;

  Cw = SNAP_GLYPH_WIDTH * FONT_SCALE;
  Ch = SNAP_GLYPH_HEIGHT * FONT_SCALE;
  if ((X >= Stride) || (Y + Ch > MaxHeight)) {
    return;
  }

  Len = AsciiStrLen (Text);
  if (Len * Cw > (Stride - X)) {
    Len = (Stride - X) / Cw;
  }

  for (Index = 0; Index < Len; Index++) {
    C     = Text[Index];
    Glyph = mSnapFontGlyphs[((C >= 0x20) && (C <= 0x7E)) ? (C - 0x20) : ('?' - 0x20)];
    for (Row = 0; Row < SNAP_GLYPH_HEIGHT; Row++) {
      for (Col = 0; Col < SNAP_GLYPH_WIDTH; Col++) {
        if ((Glyph[Row] & (0x80 >> Col)) == 0) {
          continue;
        }

        for (Sy = 0; Sy < FONT_SCALE; Sy++) {
          DstY = (UINTN)Y + Row * FONT_SCALE + Sy;
          for (Sx = 0; Sx < FONT_SCALE; Sx++) {
            DstX = (UINTN)X + Index * Cw + Col * FONT_SCALE + Sx;
            BackBuffer[DstY * Stride + DstX] = Color;
          }
        }
      }
    }
  }
}

STATIC
VOID
RenderSnapshot (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL   *Gop,
  IN CONST UNIXNU_PLUGIN_RECT       *Content,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BackBuffer,
  IN CONST SNAP_LINE                *Lines,
  IN UINTN                          LineCount
  )
{
  UINTN   Index;
  UINTN   PixelCount;
  UINT32  LineHeight;
  UINT32  Y;

  PixelCount = (UINTN)Content->Width * Content->Height;
  for (Index = 0; Index < PixelCount; Index++) {
    BackBuffer[Index] = mBgColor;
  }

  LineHeight = SNAP_GLYPH_HEIGHT * FONT_SCALE + LINE_PAD_Y;
  Y          = MARGIN_Y;
  for (Index = 0; Index < LineCount; Index++) {
    DrawAsciiLine (
      BackBuffer,
      Content->Width,
      Content->Height,
      MARGIN_X,
      Y,
      Lines[Index].Text,
      Lines[Index].Color
      );
    Y += LineHeight;
  }

  Gop->Blt (
         Gop,
         BackBuffer,
         EfiBltBufferToVideo,
         0,
         0,
         Content->X,
         Content->Y,
         Content->Width,
         Content->Height,
         0
         );
}

STATIC
EFI_STATUS
EFIAPI
UfsSnapshotRun (
  IN UNIXNU_MENU_PLUGIN_PROTOCOL     *This,
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL    *Gop,
  IN CONST UNIXNU_PLUGIN_RECT        *Content,
  IN UNIXNU_MENU_PLUGIN_DRAW_STATUS  DrawStatus
  )
{
  EFI_STATUS                     Status;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BackBuffer;
  UFS_SNAPSHOT                   Snap;
  SNAP_LINE                      Lines[MAX_SNAP_LINES];
  UINTN                          LineCount;
  EFI_INPUT_KEY                  Key;
  UINTN                          EventIndex;

  if ((Gop == NULL) || (Content == NULL) || (Content->Width == 0) || (Content->Height == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  BackBuffer = AllocatePool ((UINTN)Content->Width * Content->Height * sizeof (*BackBuffer));
  if (BackBuffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  for ( ; ;) {
    CaptureSnapshot (&Snap);
    LineCount = FormatSnapshot (&Snap, Lines);
    RenderSnapshot (Gop, Content, BackBuffer, Lines, LineCount);

    if (DrawStatus != NULL) {
      DrawStatus (
        This,
        0,
        Snap.HcAccessible ? L"UFS snapshot: read-only capture complete"
                          : L"UFS snapshot: UFSHCI skipped (see GCC gate)"
        );
      DrawStatus (This, 1, L"Power/Esc: back    VolDown: refresh");
    }

    if (gST->ConIn == NULL) {
      gBS->Stall (5000000);
      break;
    }

    for ( ; ;) {
      Status = gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIndex);
      if (EFI_ERROR (Status)) {
        FreePool (BackBuffer);
        return Status;
      }

      if (EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
        continue;
      }

      if ((Key.UnicodeChar == CHAR_CARRIAGE_RETURN) ||
          (Key.UnicodeChar == CHAR_LINEFEED) ||
          (Key.ScanCode == SCAN_ESC))
      {
        FreePool (BackBuffer);
        return EFI_SUCCESS;
      }

      if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'r')) {
        break;
      }
    }
  }

  FreePool (BackBuffer);
  return EFI_SUCCESS;
}

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUfsSnapshotPlugin = {
  UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE,
  UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION,
  L"UFS snapshot",
  UfsSnapshotRun
};

EFI_STATUS
EFIAPI
M2582UfsSnapshotDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  (VOID)SystemTable;
  return gBS->InstallProtocolInterface (
                &ImageHandle,
                &gUniXNUMenuPluginProtocolGuid,
                EFI_NATIVE_INTERFACE,
                &mUfsSnapshotPlugin
                );
}
