/** @file
  Read-only UFS and USB handoff snapshots for UniXNU's Tools menu (M2582 / SM8735).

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
#include <Library/TimerLib.h>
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

// tuna-usb.dtsi, gcc-tuna.c, gdsc.c and dwc3-qcom.c in the M2582 Linux tree.
#define M2582_USB_GCC                  (M2582_GCC_BASE + 0x39000ULL)
#define M2582_USB_PHY_GCC              (M2582_GCC_BASE + 0x50000ULL)
#define M2582_USB_IFACE_CBCR           (M2582_USB_GCC + 0x90ULL)
#define M2582_QUSB2PHY_BCR             0x00112000ULL
#define M2582_TCSR_USB2_CLKREF         0x01FBF004ULL
#define M2582_TCSR_UFS_CLKREF          0x01FBF008ULL
#define M2582_TCSR_USB3_CLKREF         0x01FBF010ULL
#define M2582_TCSR_DYN_EN_DIS          0x01FC6000ULL
#define M2582_EUD_BASE                 0x088E0000ULL
#define M2582_EUSB2_ENABLE             0x088E2000ULL
#define M2582_EUSB2_BASE               0x088E3000ULL
#define M2582_QMP_BASE                 0x088E8000ULL
#define M2582_EUD_DETECT_REG           0x0C278000ULL
#define M2582_DWC3_BASE                0x0A600000ULL
#define M2582_SPMI_CORE                0x0C400000ULL
#define M2582_SPMI_OBSRVR              0x0C440000ULL
#define M2582_SPMI_CHNLS               0x0C500000ULL
#define M2582_APPS_RSC_DRV2            0x17A20000ULL
#define DWC3_GCTL                      0xC110U
#define DWC3_GSNPSID                    0xC120U
#define DWC3_GHWPARAMS1                 0xC144U
#define DWC3_VER_NUMBER                 0xC1A0U
#define DWC3_GUSB2PHYCFG0               0xC200U
#define DWC3_GUSB3PIPECTL0              0xC2C0U
#define DWC3_GEVNTSIZ(n)                (0xC408U + 0x10U * (n))
#define DWC3_GEVNTCOUNT(n)              (0xC40CU + 0x10U * (n))
#define DWC3_DCFG                       0xC700U
#define DWC3_DCTL                       0xC704U
#define DWC3_DSTS                       0xC70CU
#define DWC3_DALEPENA                   0xC720U
#define USB_QSCRATCH_GENERAL_CFG        0xF8808U
#define USB_QSCRATCH_HS_PHY_CTRL        0xF8810U
#define M2582_USB_SMMU_SID              0x40U

// GCC USB30_PRIM block, offsets verified against linux/drivers/clk/qcom/gcc-tuna.c
// and linux/drivers/usb/dwc3/dwc3-msm-core.c:dwc3_msm_link_clk_reset().
#define M2582_USB_BCR                   (M2582_USB_GCC + 0x00ULL)  // GCC_USB30_PRIM_BCR (reset id 0x14)
#define M2582_USB_GDSCR                 (M2582_USB_GCC + 0x04ULL)  // GCC_USB30_PRIM_GDSC
#define M2582_USB_CORE_CBCR             (M2582_USB_GCC + 0x18ULL)  // core_clk  (0x82)
#define M2582_USB_SLEEP_CBCR            (M2582_USB_GCC + 0x28ULL)  // sleep_clk (0x87)
#define M2582_USB_UTMI_CBCR             (M2582_USB_GCC + 0x2CULL)  // utmi_clk  (0x84, mock UTMI)
#define M2582_USB_PIPE_MUX              (M2582_USB_GCC + 0x70ULL)  // pipe clk mux, 0 = wrapper src
#define M2582_USB_AGGR_CBCR             (M2582_USB_GCC + 0x94ULL)  // bus_aggr_clk (0x08)

// RPMh VRM resources (vendor-ref/cmd_db_dump.txt).
#define M2582_VRM_LDOB3                 0x40500U  // pmxr2230_l3, 0.88 V, eUSB2/QMP vdd, no proxy-supply
#define M2582_VRM_LDOB2                 0x40D00U  // pmxr2230_l2, 0.88 V, vdd_refgen (proxy)
#define M2582_VRM_LDOB4                 0x40E00U  // pmxr2230_l4, 1.20 V, vdda12 (proxy)
#define M2582_VRM_LDOB7                 0x41B00U  // pmxr2230_l7, 1.80 V, repeater vdd18
#define M2582_VRM_LDOB17                0x42800U  // pmxr2230_l17, 3.00 V, repeater vdd3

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

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUsbSnapshotPlugin;
STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUsbIfaceProbePlugin;
STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUsbBringupPlugin;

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
  (*Count)++;
}

STATIC
VOID
FormatUsbContext (
  IN OUT SNAP_LINE  *Lines,
  IN OUT UINTN      *Count,
  IN     UINT32     Idr1,
  IN     UINT32     Bank,
  IN     UINT32     VisibleStreams
  )
{
  UINT32  Pages;
  UINT64  Context;
  UINT32  Cbar;

  Pages = 2U << ((Idr1 >> 28) & 7U);
  if (((Idr1 & BIT31) != 0) || (Pages > 128U) || (Bank >= (Idr1 & 0xFFU))) {
    AddLine (Lines, Count, mWarnColor, "USB context skipped: unknown geometry");
    return;
  }

  Context = SMMU_CB_OFFSET (Pages, Bank);
  if ((Context >= M2582_SMMU_SIZE) ||
      !IsMmioMapped (M2582_SMMU_BASE + Context, 0x1000) ||
      !IsMmioMapped (M2582_SMMU_BASE + 0x1000, 0x1000)) {
    AddLine (Lines, Count, mWarnColor, "USB context skipped: unmapped");
    return;
  }

  Context += M2582_SMMU_BASE;
  Cbar = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBAR (Bank));
  AddLine (Lines, Count, mFgColor, "CB%u: visible streams=%u CBAR=%08x CBA2R=%08x",
    Bank, VisibleStreams, Cbar, MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBA2R (Bank)));
  AddLine (Lines, Count, mFgColor, "SCTLR=%08x FSR=%08x TCR=%08x TCR2=%08x",
    MmioRead32 (Context), MmioRead32 (Context + 0x58), MmioRead32 (Context + 0x30), MmioRead32 (Context + 0x10));
  AddLine (Lines, Count, mFgColor, "TTBR0=%08x:%08x",
    MmioRead32 (Context + 0x24), MmioRead32 (Context + 0x20));
}

STATIC
VOID
FormatUsbSmmu (
  IN OUT SNAP_LINE  *Lines,
  IN OUT UINTN      *Count
  )
{
  UINT32   Scr0;
  UINT32   Idr0;
  UINT32   Idr1;
  UINT32   Slots;
  UINT32   ScanSlots;
  UINT32   Matches;
  UINT32   UsbBank;
  UINT32   BankUsers[128];
  BOOLEAN  Extended;

  if (!IsMmioMapped (M2582_SMMU_BASE, 0x1000)) {
    AddLine (Lines, Count, mWarnColor, "SMMU skipped: unmapped");
    return;
  }

  Scr0 = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_SCR0);
  Idr0 = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR0);
  Idr1 = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR1);
  Slots = Idr0 & 0xFFU;
  Extended = (Scr0 & BIT3) != 0;
  AddLine (Lines, Count, mFgColor, "SMMU: sCR0=%08x IDR0=%08x IDR1=%08x IDR2=%08x",
    Scr0, Idr0, Idr1, MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR2));

  if (((Idr0 & BIT27) == 0) || (Slots == 0) || (Extended && ((Idr0 & BIT8) == 0))) {
    AddLine (Lines, Count, mWarnColor, "USB SID scan skipped: unknown stream table");
    return;
  }

  // The MMU advertises extra groups that some hypervisors cannot emulate.
  // Keep the scan inside the architected range, as the existing UFS tool does.
  ScanSlots = MIN (Slots, 128U);
  ZeroMem (BankUsers, sizeof (BankUsers));
  Matches = 0;
  UsbBank = MAX_UINT32;
  for (UINT32 Slot = 0; Slot < ScanSlots; Slot++) {
    UINT32   Smr        = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_SMR (Slot));
    UINT32   S2cr       = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_S2CR (Slot));
    UINT32   Bits       = Extended ? 0xFFFFU : 0x7FFFU;
    UINT32   Mask       = (Smr >> 16) & Bits;
    UINT32   Bank       = S2cr & 0xFFU;
    BOOLEAN  Translated = ((S2cr >> 16) & 3U) == 0;

    if ((Extended ? S2cr & BIT10 : Smr & BIT31) == 0) {
      continue;
    }

    if (Translated && (Bank < ARRAY_SIZE (BankUsers))) {
      BankUsers[Bank]++;
    }

    if ((((Smr ^ M2582_USB_SMMU_SID) & Bits) & ~Mask) == 0) {
      Matches++;
      AddLine (Lines, Count, mFgColor, "SID 0x40: slot=%u SMR=%08x S2CR=%08x", Slot, Smr, S2cr);
      if (Translated && (Mask == 0)) {
        UsbBank = Bank;
      }
    }
  }

  AddLine (Lines, Count, mFgColor, "SID 0x40: %u match(es) in first %u of %u slots", Matches, ScanSlots, Slots);
  if ((Matches == 1) && (UsbBank < ARRAY_SIZE (BankUsers))) {
    FormatUsbContext (Lines, Count, Idr1, UsbBank, BankUsers[UsbBank]);
  }
}

STATIC
VOID
FormatDwc3 (
  IN OUT SNAP_LINE  *Lines,
  IN OUT UINTN      *Count
  )
{
  UINT32  Id;
  UINT32  EventSlots;
  UINT32  ActiveEvents;

  Id = MmioRead32 (M2582_DWC3_BASE + DWC3_GSNPSID);
  AddLine (Lines, Count, mFgColor, "GSNPSID=%08x", Id);
  switch (Id >> 16) {
    case 0x3331:
    case 0x3332:
      AddLine (Lines, Count, mFgColor, "VER_NUMBER=%08x", MmioRead32 (M2582_DWC3_BASE + DWC3_VER_NUMBER));
      break;
    case 0x5533:
      break;
    default:
      AddLine (Lines, Count, mWarnColor, "DWC3 registers skipped: unknown GSNPSID");
      return;
  }

  AddLine (Lines, Count, mFgColor, "GCTL=%08x DCFG=%08x DCTL=%08x DSTS=%08x",
    MmioRead32 (M2582_DWC3_BASE + DWC3_GCTL), MmioRead32 (M2582_DWC3_BASE + DWC3_DCFG),
    MmioRead32 (M2582_DWC3_BASE + DWC3_DCTL), MmioRead32 (M2582_DWC3_BASE + DWC3_DSTS));
  EventSlots = (MmioRead32 (M2582_DWC3_BASE + DWC3_GHWPARAMS1) >> 15) & 0x3FU;
  AddLine (Lines, Count, mFgColor, "DALEPENA=%08x event slots=%u",
    MmioRead32 (M2582_DWC3_BASE + DWC3_DALEPENA), EventSlots);
  if ((EventSlots > 0) && (EventSlots <= 32)) {
    ActiveEvents = 0;
    for (UINT32 Slot = 0; Slot < EventSlots; Slot++) {
      UINT32 Size = MmioRead32 (M2582_DWC3_BASE + DWC3_GEVNTSIZ (Slot));
      UINT32 Pending = MmioRead32 (M2582_DWC3_BASE + DWC3_GEVNTCOUNT (Slot));
      if (((Size & 0xFFFFU) != 0) || ((Pending & 0xFFFCU) != 0)) {
        ActiveEvents++;
        AddLine (Lines, Count, mWarnColor, "event slot %u: size=%08x pending=%08x", Slot, Size, Pending);
      }
    }

    AddLine (Lines, Count, mFgColor, "event slots with size or pending bytes: %u", ActiveEvents);
  }
  AddLine (Lines, Count, mFgColor, "GUSB2PHYCFG0=%08x GUSB3PIPECTL0=%08x",
    MmioRead32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0), MmioRead32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0));
  if (IsMmioMapped (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, 12)) {
    AddLine (Lines, Count, mFgColor, "QSCRATCH GENERAL_CFG=%08x HS_PHY_CTRL=%08x",
      MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG), MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL));
  }
}

STATIC
UINTN
FormatUsbSnapshot (
  OUT SNAP_LINE  *Lines,
  IN  BOOLEAN    ProbeIface
  )
{
  UINTN    Count;
  UINT32   Bcr;
  UINT32   UsbCfg;
  UINT32   Core;
  UINT32   Iface;
  UINT32   Aggre;
  UINT32   Utmi;
  UINT32   Sleep;
  UINT32   Pipe;
  BOOLEAN  ClockVote;

  Count = 0;
  AddLine (Lines, &Count, mTitleColor, ProbeIface ? "M2582 USB Interface Clock Probe" : "M2582 USB Handoff Snapshot (read-only)");
  FormatUsbSmmu (Lines, &Count);

  if (!IsMmioMapped (M2582_USB_GCC, 0x1000) || !IsMmioMapped (M2582_USB_PHY_GCC, 0x1000)) {
    AddLine (Lines, &Count, mWarnColor, "DWC3 skipped: GCC unmapped");
    return Count;
  }

  Bcr    = MmioRead32 (M2582_USB_GCC);
  UsbCfg = MmioRead32 (M2582_USB_GCC + 0x08);
  Core   = MmioRead32 (M2582_USB_GCC + 0x18);
  Iface  = MmioRead32 (M2582_USB_IFACE_CBCR);
  Aggre  = MmioRead32 (M2582_USB_GCC + 0x94);
  Utmi   = MmioRead32 (M2582_USB_GCC + 0x2C);
  Sleep  = MmioRead32 (M2582_USB_GCC + 0x28);
  Pipe   = MmioRead32 (M2582_USB_GCC + 0x6C);
  AddLine (Lines, &Count, mFgColor, "USB BCR=%08x GDSC=%08x CFG=%08x", Bcr, MmioRead32 (M2582_USB_GCC + 4), UsbCfg);
  AddLine (Lines, &Count, mFgColor, "PHY GDSC=%08x CFG=%08x",
    MmioRead32 (M2582_USB_PHY_GCC + 0x18), MmioRead32 (M2582_USB_PHY_GCC + 0x1C));
  AddLine (Lines, &Count, mFgColor, "CBCR: core=%08x iface=%08x aggre=%08x", Core, Iface, Aggre);
  AddLine (Lines, &Count, mFgColor, "CBCR: utmi=%08x sleep=%08x pipe=%08x", Utmi, Sleep, Pipe);

  // Require live core and bus clocks. A mapped MMIO range alone is insufficient.
  if (((UsbCfg & BIT16) == 0) || ((Bcr & BIT0) != 0) || ((Core & BIT31) != 0) ||
      !IsMmioMapped (M2582_DWC3_BASE + 0xC000, 0x1000)) {
    AddLine (Lines, &Count, mWarnColor, "DWC3 skipped: power, reset, core clock or MMIO gate");
    return Count;
  }

  // On tuna this is a voted branch. Add a local vote only when the initial
  // snapshot shows the branch stopped and this client holds no vote.
  ClockVote = ProbeIface && ((Iface & (BIT31 | BIT0)) == BIT31);
  if (ClockVote) {
    MmioOr32 (M2582_USB_IFACE_CBCR, BIT0);
    for (UINT32 Attempt = 0; Attempt < 100; Attempt++) {
      Iface = MmioRead32 (M2582_USB_IFACE_CBCR);
      if ((Iface & BIT31) == 0) {
        break;
      }

      MicroSecondDelay (10);
    }

    AddLine (Lines, &Count, mFgColor, "iface after temporary vote=%08x", Iface);
  }

  if ((Iface & BIT31) == 0) {
    FormatDwc3 (Lines, &Count);
  } else {
    AddLine (Lines, &Count, mWarnColor, "DWC3 skipped: interface clock stopped");
  }

  if (ClockVote) {
    MmioAnd32 (M2582_USB_IFACE_CBCR, (UINT32)~BIT0);
    Iface = MmioRead32 (M2582_USB_IFACE_CBCR);
    AddLine (Lines, &Count, (Iface & BIT0) == 0 ? mOkColor : mErrColor,
      "iface vote restore: CBCR=%08x", Iface);
  }

  return Count;
}

STATIC
VOID
CacheCleanRange (
  IN CONST VOID  *Buffer,
  IN UINTN       Bytes
  )
{
  UINTN  Addr;
  UINTN  End;

  Addr = ((UINTN)Buffer) & ~(UINTN)63U;
  End  = ((UINTN)Buffer) + Bytes;
  for (; Addr < End; Addr += 64U) {
    __asm__ volatile ("dc cvac, %0" : : "r" (Addr) : "memory");
  }
  __asm__ volatile ("dsb sy" : : : "memory");
}

// TryDwc3Reset()/TryGctlAndDctlReset() removed: see the note in FormatUsbBringupProbe.

STATIC
INT32
QcomScmIoCall (
  IN  UINT32  FnId,
  IN  UINT32  ArgInfo,
  IN  UINT64  Arg0,
  IN  UINT64  Arg1,
  OUT UINT64  *Out1 OPTIONAL
  )
{
  register UINT64  X0 __asm__ ("x0") = FnId;
  register UINT64  X1 __asm__ ("x1") = ArgInfo;
  register UINT64  X2 __asm__ ("x2") = Arg0;
  register UINT64  X3 __asm__ ("x3") = Arg1;
  register UINT64  X4 __asm__ ("x4") = 0;
  register UINT64  X5 __asm__ ("x5") = 0;
  register UINT64  X6 __asm__ ("x6") = 0;
  register UINT64  X7 __asm__ ("x7") = 0;

  __asm__ volatile (
    "smc #0"
    : "+r" (X0), "+r" (X1), "+r" (X2), "+r" (X3), "+r" (X4), "+r" (X5), "+r" (X6), "+r" (X7)
    :
    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
    );
  if (Out1 != NULL) {
    *Out1 = X1;
  }

  return (INT32)(INT64)X0;
}

STATIC
INT32
QcomScmIoRead (
  IN  UINT64  PhysAddr,
  OUT UINT32  *Val
  )
{
  UINT64  Out = 0;
  INT32   Ret = QcomScmIoCall (0xC2000501U, 1U, PhysAddr, 0ULL, &Out);

  if (Ret == -1) {
    Ret = QcomScmIoCall (0x82000501U, 1U, PhysAddr, 0ULL, &Out);
  }

  *Val = (UINT32)Out;
  return Ret;
}

// Removed: QcomScmIoWrite(). Every SCM IO write on this platform returns -2 (the
// hypervisor denies it), so the eUSB2 "eud_enable" register is poked directly instead,
// exactly like the mainline driver does with writel().

STATIC
VOID
Eusb2PollBit (
  IN UINTN    Offset,
  IN UINT32   Mask,
  IN BOOLEAN  WantSet
  )
{
  UINT32  Us;
  UINT32  Val;

  for (Us = 0; Us < 1000U; Us++) {
    Val = MmioRead32 (M2582_EUSB2_BASE + Offset);
    if (WantSet ? ((Val & Mask) == Mask) : ((Val & Mask) == 0)) {
      return;
    }

    MicroSecondDelay (1);
  }
}

STATIC
UINT32
InitM2582Eusb2Phy (
  VOID
  )
{
  UINT32  I;

  // Replay mainline Meizu 22 (phy-snps-eusb2.c) 38.4 MHz sequence.
  if (IsMmioMapped (M2582_TCSR_USB2_CLKREF, 4)) {
    MmioOr32 (M2582_TCSR_USB2_CLKREF, BIT0);
  }

  if (IsMmioMapped (M2582_QUSB2PHY_BCR, 4)) {
    MmioOr32 (M2582_QUSB2PHY_BCR, BIT0);
    MicroSecondDelay (120);
    MmioAnd32 (M2582_QUSB2PHY_BCR, (UINT32)~BIT0);
    MicroSecondDelay (20);
  }

  MmioOr32 (M2582_EUSB2_BASE + 0x94U, BIT1);
  Eusb2PollBit (0x94U, BIT1, TRUE);
  MmioOr32 (M2582_EUSB2_BASE + 0x50U, BIT1);
  Eusb2PollBit (0x50U, BIT1, TRUE);
  MicroSecondDelay (43000);

  MmioOr32 (M2582_EUSB2_BASE + 0x54U, 0x09U);
  Eusb2PollBit (0x54U, 0x09U, TRUE);
  MmioOr32 (M2582_EUSB2_BASE + 0x130U, BIT2);
  Eusb2PollBit (0x130U, BIT2, TRUE);
  MmioAnd32 (M2582_EUSB2_BASE + 0x98U, (UINT32)~BIT6);
  Eusb2PollBit (0x98U, BIT6, FALSE);
  MmioOr32 (M2582_EUSB2_BASE + 0xB8U, BIT0);
  Eusb2PollBit (0xB8U, BIT0, TRUE);

  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x54U, (UINT32)~0x8FU, 0x40U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x5CU, 0xC8C8C8C8U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x60U, 0x00000000U);
  {
    UINT8  V58 = (UINT8)(MmioRead32 (M2582_EUSB2_BASE + 0x58U) | 0x02U);
    MmioWrite32 (M2582_EUSB2_BASE + 0x58U, (UINT32)V58 * 0x01010101U);
  }

  MmioOr32 (M2582_EUSB2_BASE + 0x68U, BIT5);
  Eusb2PollBit (0x68U, BIT5, TRUE);
  MmioOr32 (M2582_EUSB2_BASE + 0x68U, BIT0);
  Eusb2PollBit (0x68U, BIT0, TRUE);
  MmioOr32 (M2582_EUSB2_BASE + 0x6CU, BIT4);
  Eusb2PollBit (0x6CU, BIT4, TRUE);
  MmioAnd32 (M2582_EUSB2_BASE + 0x70U, (UINT32)~0x07U);
  MmioOr32 (M2582_EUSB2_BASE + 0x6CU, BIT6);
  Eusb2PollBit (0x6CU, BIT6, TRUE);

  MmioOr32 (M2582_EUSB2_BASE + 0x64U, 0x0CU);
  MmioOr32 (M2582_EUSB2_BASE + 0x3CU, BIT0);
  MmioAnd32 (M2582_EUSB2_BASE + 0x50U, (UINT32)~BIT1);
  MmioAnd32 (M2582_EUSB2_BASE + 0x64U, (UINT32)~0x0AU);

  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x7CU, (UINT32)~0x07U, 0x48U);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x78U, (UINT32)~0xC0U, 0x18U);

  MmioOr32 (M2582_EUSB2_BASE + 0x94U, BIT1);
  MmioOr32 (M2582_EUSB2_BASE + 0x50U, BIT1);
  MmioOr32 (M2582_EUSB2_BASE + 0x54U, 0x09U);
  MmioOr32 (M2582_EUSB2_BASE + 0x130U, BIT2);
  MmioAnd32 (M2582_EUSB2_BASE + 0x98U, (UINT32)~BIT6);
  MmioOr32 (M2582_EUSB2_BASE + 0xB8U, BIT0);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x54U, (UINT32)~0x8FU, 0x40U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x5CU, 0xC8C8C8C8U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x60U, 0x00000000U);

  MmioWrite32 (M2582_EUSB2_BASE + 0x54U, 0x4B4B4B4BU);
  MmioWrite32 (M2582_EUSB2_BASE + 0x58U, 0x00000000U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x64U, 0x17171717U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x68U, 0x21212121U);

  MmioAnd32 (M2582_EUSB2_BASE + 0x58U, (UINT32)~0xFEU);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x68U, 0U, (8U << 2) | 1U);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x6CU, (UINT32)~0xDFU, 0x50U);
  MmioAnd32 (M2582_EUSB2_BASE + 0x70U, (UINT32)~0x07U);
  MmioOr32 (M2582_EUSB2_BASE + 0x64U, BIT4 | BIT3 | BIT2);
  MmioAnd32 (M2582_EUSB2_BASE + 0x7CU, (UINT32)~0x7FU);
  MmioAnd32 (M2582_EUSB2_BASE + 0x78U, (UINT32)~0xF8U);
  MmioOr32 (M2582_EUSB2_BASE + 0x3CU, BIT0);
  MmioOr32 (M2582_EUSB2_BASE + 0x54U, BIT1);
  MmioAnd32 (M2582_EUSB2_BASE + 0x54U, (UINT32)~BIT2);
  MmioAnd32 (M2582_EUSB2_BASE + 0x50U, (UINT32)~BIT1);
  MmioAnd32 (M2582_EUSB2_BASE + 0x64U, (UINT32)~BIT3);
  MmioAnd32 (M2582_EUSB2_BASE + 0x94U, (UINT32)~BIT1);

  for (I = 0; I < 1000U; I++) {
    if ((MmioRead32 (M2582_EUSB2_BASE + 0x14U) & BIT6) != 0) {
      break;
    }

    MicroSecondDelay (100);
  }

  MmioOr32 (M2582_EUSB2_BASE + 0x54U, 0x09U);
  MmioWrite32 (M2582_EUSB2_BASE + 0x58U, 0x00U);

  // Final control state as left by qcom_snps_eusb2_hsphy_init(), which is the known-good
  // Linux stack on this board. The vendor transcript above ends by *clearing* 0x50 bit1
  // (UTMI_CTRL5.POR) and 0x94 bit1 (CFG0.CMN_CTRL_OVERRIDE_EN); mainline sets both after
  // the transcript. If POR stays low the USB2 transceiver never leaves power-on reset,
  // which would leave the controller healthy but the D+ pull-up off the wire.
  MmioOr32 (M2582_EUSB2_BASE + 0x94U, BIT1);
  MmioOr32 (M2582_EUSB2_BASE + 0x50U, BIT1);
  MmioOr32 (M2582_EUSB2_BASE + 0x130U, BIT2);
  MmioAnd32 (M2582_EUSB2_BASE + 0x98U, (UINT32)~BIT6);
  MmioOr32 (M2582_EUSB2_BASE + 0xB8U, BIT0);
  MmioOr32 (M2582_EUSB2_BASE + 0x54U, BIT0 | BIT3);
  return MmioRead32 (M2582_EUSB2_BASE + 0x14U);
}

/**
  The vendor's msm_eusb2_phy_notify_connect(): two APB-mailbox writes to internal PHY
  register 5, first 0xc0 then 0x00, issued at connect time. Mailbox protocol (from the
  vendor module's disassembly):

    0x130  command   1 = prepare, 3 = execute write, 0 = done
    0x138  address   internal PHY register
    0x13c  write data
    0x134  status    0x144  read data

  Each write is a byte field in bits [7:0] of the 32-bit register.
**/
STATIC
VOID
M2582Eusb2ApbWrite (
  IN UINT8  Address,
  IN UINT8  Value
  )
{
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x130U, (UINT32)~0xFFU, 1U);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x138U, (UINT32)~0xFFU, Address);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x13CU, (UINT32)~0xFFU, Value);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x130U, (UINT32)~0xFFU, 3U);
  MmioAndThenOr32 (M2582_EUSB2_BASE + 0x130U, (UINT32)~0xFFU, 0U);
}

STATIC
VOID
M2582Eusb2NotifyConnect (
  VOID
  )
{
  M2582Eusb2ApbWrite (5U, 0xC0U);
  M2582Eusb2ApbWrite (5U, 0x00U);
}

STATIC
UINT32
InitM2582QmpUsb3Phy (
  IN UINT32  TypecCtrl
  )
{
  STATIC CONST struct {
    UINT16  Off;
    UINT8   Val;
  } QmpTbl[] = {
    {0x0000, 0xc0}, {0x0004, 0x01}, {0x0010, 0x02}, {0x0014, 0x16},
    {0x0018, 0x36}, {0x001c, 0x04}, {0x0020, 0x16}, {0x0024, 0x41},
    {0x0028, 0x41}, {0x002c, 0x00}, {0x0030, 0x55}, {0x0034, 0x75},
    {0x0038, 0x01}, {0x003c, 0x01}, {0x0048, 0x25}, {0x004c, 0x02},
    {0x0050, 0x5c}, {0x0054, 0x0f}, {0x0058, 0x5c}, {0x005c, 0x0f},
    {0x0060, 0xc0}, {0x0064, 0x01}, {0x0070, 0x02}, {0x0074, 0x16},
    {0x0078, 0x36}, {0x0080, 0x08}, {0x0084, 0x1a}, {0x0088, 0x41},
    {0x008c, 0x00}, {0x0090, 0x55}, {0x0094, 0x75}, {0x0098, 0x01},
    {0x00a8, 0x25}, {0x00ac, 0x02}, {0x00bc, 0x0a}, {0x00c0, 0x01},
    {0x00cc, 0x62}, {0x00d0, 0x02}, {0x00e8, 0x0c}, {0x0110, 0x1a},
    {0x0124, 0x14}, {0x0140, 0x04}, {0x0170, 0x20}, {0x0174, 0x16},
    {0x01a4, 0xb6}, {0x01a8, 0x4b}, {0x01ac, 0x37}, {0x01b4, 0x0c},
    {0x0234, 0x00}, {0x0238, 0x00}, {0x023c, 0x1f}, {0x0240, 0x09},
    {0x0284, 0xf5}, {0x028c, 0x3f}, {0x0290, 0x3f}, {0x0294, 0x5f},
    {0x02a4, 0x12}, {0x02e4, 0x21}, {0x0408, 0x0a}, {0x0414, 0x06},
    {0x0430, 0x2f}, {0x0434, 0x7f}, {0x043c, 0xff}, {0x0440, 0x0f},
    {0x0444, 0x99}, {0x044c, 0x08}, {0x0450, 0x08}, {0x0454, 0x00},
    {0x0458, 0x0a}, {0x0460, 0xa0}, {0x04d4, 0x54}, {0x04d8, 0x0f},
    {0x04dc, 0x13}, {0x04ec, 0x0f}, {0x04f0, 0x4a}, {0x04f4, 0x0a},
    {0x04f8, 0x07}, {0x04fc, 0x00}, {0x0510, 0x47}, {0x051c, 0x04},
    {0x0524, 0x0e}, {0x055c, 0x3f}, {0x0560, 0xbf}, {0x0564, 0xff},
    {0x0568, 0xdf}, {0x056c, 0xed}, {0x0570, 0xdc}, {0x0574, 0x5c},
    {0x0578, 0x9c}, {0x057c, 0x1d}, {0x0580, 0x09}, {0x05a0, 0x04},
    {0x05a4, 0x38}, {0x05a8, 0x0c}, {0x05b0, 0x10}, {0x05e4, 0x14},
    {0x05f8, 0x08}, {0x0634, 0x00}, {0x0638, 0x00}, {0x063c, 0x1f},
    {0x0640, 0x09}, {0x0684, 0xf5}, {0x068c, 0x3f}, {0x0690, 0x3f},
    {0x0694, 0x5f}, {0x06a4, 0x12}, {0x06e4, 0x05}, {0x0808, 0x0a},
    {0x0814, 0x06}, {0x0830, 0x2f}, {0x0834, 0x7f}, {0x083c, 0xff},
    {0x0840, 0x0f}, {0x0844, 0x99}, {0x084c, 0x08}, {0x0850, 0x08},
    {0x0854, 0x00}, {0x0858, 0x0a}, {0x0860, 0xa0}, {0x08d4, 0x54},
    {0x08d8, 0x0f}, {0x08dc, 0x13}, {0x08ec, 0x0f}, {0x08f0, 0x4a},
    {0x08f4, 0x0a}, {0x08f8, 0x07}, {0x08fc, 0x00}, {0x0910, 0x47},
    {0x091c, 0x04}, {0x0924, 0x0e}, {0x095c, 0xbf}, {0x0960, 0xbf},
    {0x0964, 0xbf}, {0x0968, 0xdf}, {0x096c, 0xfd}, {0x0970, 0xdc},
    {0x0974, 0x5c}, {0x0978, 0x9c}, {0x097c, 0x1d}, {0x0980, 0x09},
    {0x09a0, 0x04}, {0x09a4, 0x38}, {0x09a8, 0x0c}, {0x09b0, 0x10},
    {0x09e4, 0x14}, {0x09f8, 0x08}, {0x0cc4, 0xc4}, {0x0cc8, 0x89},
    {0x0ccc, 0x20}, {0x0cd8, 0x13}, {0x0cdc, 0x21}, {0x0d88, 0x99},
    {0x0d90, 0xe7}, {0x0d94, 0x03}, {0x0db0, 0x0a}, {0x0dc0, 0x88},
    {0x0dc4, 0x13}, {0x0dd0, 0x0c}, {0x0ddc, 0x4b}, {0x0dec, 0x10},
    {0x0f00, 0x68}, {0x0f18, 0xf8}, {0x0f3c, 0x07}, {0x0f40, 0x40},
    {0x0f44, 0x00},
  };
  UINTN  I;

  // Order mirrors phy-qcom-qmp-combo.c:qmp_combo_com_init():
  //   SW_PWRDN (com+0x08) -> RESET_OVRD_CTRL (com+0x1c) = all four -> TCSR refs
  //   -> TYPEC_CTRL -> PHY_MODE_CTRL -> clear USB3 reset bits -> SWI_CTRL -> COM SW_RESET
  MmioOr32 (M2582_QMP_BASE + 0x08U, BIT0);
  MmioOr32 (M2582_QMP_BASE + 0x1C40U, BIT0);
  MmioAnd32 (M2582_QMP_BASE + 0x04U, (UINT32)~BIT0);
  MmioOr32 (M2582_QMP_BASE + 0x1CU, 0x0FU);
  MmioWrite32 (M2582_QMP_BASE + 0x10U, TypecCtrl);
  MmioWrite32 (M2582_QMP_BASE + 0x00U, 0x03U);
  // qmp_combo_com_init() USB3DP path: assert all four reset-override bits, then release all
  // four. PHY_MODE_CTRL above says USB3|DP, so leaving the DP pair (bits 0,1) asserted --
  // which is what a USB3_ONLY subset would do -- contradicts the mode and stalls the COM
  // reset state machine, which is what keeps the PIPE clock from starting. The factory
  // reads 0x1c = 0x00 here, so release all four.
  MmioWrite32 (M2582_QMP_BASE + 0x1CU, 0x00U);
  MmioAnd32 (M2582_QMP_BASE + 0x0CU, (UINT32)~0x03U);
  MmioAnd32 (M2582_QMP_BASE + 0x04U, (UINT32)~BIT0);
  MmioOr32 (M2582_QMP_BASE + 0x08U, BIT0);
  MmioOr32 (M2582_QMP_BASE + 0x1C40U, BIT0);
  // Clear the AON toggle enables on the pcs_aon window (com_init does this for v6+ PHYs).
  MmioAnd32 (M2582_QMP_BASE + 0x1E00U, (UINT32)~BIT0);

  for (I = 0; I < ARRAY_SIZE (QmpTbl); I++) {
    MmioWrite32 (M2582_QMP_BASE + 0x1000U + QmpTbl[I].Off, QmpTbl[I].Val);
  }

  MicroSecondDelay (15);
  MmioAnd32 (M2582_QMP_BASE + 0x1C00U, (UINT32)~BIT0);
  MmioOr32 (M2582_QMP_BASE + 0x04U, BIT0);
  MicroSecondDelay (2);
  MmioAnd32 (M2582_QMP_BASE + 0x04U, (UINT32)~BIT0);
  MmioOr32 (M2582_QMP_BASE + 0x1C44U, BIT0 | BIT1);
  MmioOr32 (M2582_QMP_BASE + 0x1F08U, 0x03E0U);

  for (I = 0; I < 5000U; I++) {
    if ((MmioRead32 (M2582_QMP_BASE + 0x1C14U) & BIT6) == 0) {
      break;
    }

    MicroSecondDelay (20);
  }

  return MmioRead32 (M2582_QMP_BASE + 0x1C14U);
}

STATIC
INTN
RpmhSendVrm (
  IN UINT32  Addr,
  IN UINT32  Mv,
  IN UINT32  Mode,
  IN UINT32  Enable
  )
{
  UINT32  RscId;
  UINT32  Major;
  UINT64  TcsBase;
  UINT32  CmdStride;
  UINT32  OffIrqEn;
  UINT32  OffIrqSts;
  UINT32  OffIrqClr;
  UINT32  OffCtrl;
  UINT32  OffCmdEn;
  UINT32  OffMsgId;
  UINT32  OffAddr;
  UINT32  OffData;
  UINT32  OffCmdSts;
  UINT32  OrigIrqEn;
  UINT32  Us;
  UINT32  Val;
  INTN    Rc;

  if (!IsMmioMapped (M2582_APPS_RSC_DRV2, 0x2000)) {
    return -1;
  }

  RscId   = MmioRead32 (M2582_APPS_RSC_DRV2);
  Major   = (RscId >> 16) & 0xFFU;
  TcsBase = M2582_APPS_RSC_DRV2 + 0xD00ULL;
  if (Major >= 3U) {
    CmdStride = 24U;
    OffIrqEn  = 0x00U;
    OffIrqSts = 0x04U;
    OffIrqClr = 0x08U;
    OffCtrl   = 0x24U;
    OffCmdEn  = 0x2CU;
    OffMsgId  = 0x34U;
    OffAddr   = 0x38U;
    OffData   = 0x3CU;
    OffCmdSts = 0x40U;
  } else {
    CmdStride = 20U;
    OffIrqEn  = 0x00U;
    OffIrqSts = 0x04U;
    OffIrqClr = 0x08U;
    OffCtrl   = 0x14U;
    OffCmdEn  = 0x1CU;
    OffMsgId  = 0x30U;
    OffAddr   = 0x34U;
    OffData   = 0x38U;
    OffCmdSts = 0x3CU;
  }

  OrigIrqEn = MmioRead32 (TcsBase + OffIrqEn);
  MmioWrite32 (TcsBase + OffIrqEn, OrigIrqEn | BIT0);
  MmioWrite32 (TcsBase + OffIrqClr, BIT0);

  MmioAnd32 (TcsBase + OffCtrl, (UINT32)~BIT24);
  for (Us = 0; Us < 1000U && (MmioRead32 (TcsBase + OffCtrl) & BIT24); Us++) MicroSecondDelay (1);
  MmioAnd32 (TcsBase + OffCtrl, (UINT32)~BIT16);
  for (Us = 0; Us < 1000U && (MmioRead32 (TcsBase + OffCtrl) & BIT16); Us++) MicroSecondDelay (1);

  MmioWrite32 (TcsBase + OffMsgId + CmdStride * 0U, 0x00010108U);
  MmioWrite32 (TcsBase + OffAddr  + CmdStride * 0U, Addr + 0x00U);
  MmioWrite32 (TcsBase + OffData  + CmdStride * 0U, Mv);
  MmioWrite32 (TcsBase + OffMsgId + CmdStride * 1U, 0x00010108U);
  MmioWrite32 (TcsBase + OffAddr  + CmdStride * 1U, Addr + 0x08U);
  MmioWrite32 (TcsBase + OffData  + CmdStride * 1U, Mode);
  MmioWrite32 (TcsBase + OffMsgId + CmdStride * 2U, 0x00010108U);
  MmioWrite32 (TcsBase + OffAddr  + CmdStride * 2U, Addr + 0x04U);
  MmioWrite32 (TcsBase + OffData  + CmdStride * 2U, Enable);
  MmioWrite32 (TcsBase + OffCmdEn, 0x07U);
  __asm__ volatile ("dsb sy" : : : "memory");

  MmioWrite32 (TcsBase + OffCtrl, BIT16);
  for (Us = 0; Us < 1000U && ((MmioRead32 (TcsBase + OffCtrl) & BIT16) == 0); Us++) MicroSecondDelay (1);
  MmioWrite32 (TcsBase + OffCtrl, BIT16 | BIT24);

  Rc = -2;
  for (Us = 0; Us < 20000U; Us++) {
    UINT32  Sts = MmioRead32 (TcsBase + OffCmdSts + CmdStride * 2U);
    UINT32  Irq = MmioRead32 (TcsBase + OffIrqSts);
    if (((Sts & BIT16) != 0) || ((Irq & BIT0) != 0)) {
      Rc = 0;
      break;
    }

    MicroSecondDelay (1);
  }

  Val = MmioRead32 (TcsBase + OffCtrl) & (UINT32)~BIT24;
  MmioWrite32 (TcsBase + OffCtrl, Val);
  Val &= (UINT32)~BIT16;
  MmioWrite32 (TcsBase + OffCtrl, Val);
  MmioWrite32 (TcsBase + OffCmdEn, 0U);
  MmioWrite32 (TcsBase + OffIrqClr, BIT0);
  MmioWrite32 (TcsBase + OffIrqEn, OrigIrqEn);
  return Rc;
}

STATIC
INT32
SpmiFindApid (
  IN UINT16  Ppid
  )
{
  UINT32  Ver;
  UINT32  Apids;
  UINT32  I;

  if (!IsMmioMapped (M2582_SPMI_CORE, 0x3000) ||
      !IsMmioMapped (M2582_SPMI_OBSRVR, 0x8000)) {
    return -1;
  }

  Ver = MmioRead32 (M2582_SPMI_CORE);
  if (Ver < 0x70000000U || Ver >= 0x80000000U) {
    return -2;
  }

  Apids = MmioRead32 (M2582_SPMI_CORE + 4U) & 0x7FFU;
  if (Apids == 0U || Apids > 1024U) {
    return -3;
  }

  for (I = 0; I < Apids; I++) {
    UINT32  Map = MmioRead32 (M2582_SPMI_CORE + 0x2000U + 4ULL * I);
    if (Map != 0U && (((Map >> 8) & 0xFFFU) == Ppid)) {
      return (INT32)I;
    }
  }

  return -4;
}

STATIC
INTN
SpmiRead8 (
  IN  INT32  Apid,
  IN  UINT8  Reg,
  OUT UINT8  *Out
  )
{
  UINT64  Ch = M2582_SPMI_OBSRVR + 0x20ULL * (UINT32)Apid;
  UINT32  N;

  MmioWrite32 (Ch + 0x00U, (1U << 27) | ((UINT32)Reg << 4));
  for (N = 0; N < 10000U; N++) {
    UINT32  S = MmioRead32 (Ch + 0x08U);
    if (S & BIT0) {
      if (S & 0x0EU) {
        return -2;
      }

      *Out = (UINT8)MmioRead32 (Ch + 0x18U);
      return 0;
    }
  }

  return -1;
}

STATIC
INTN
SpmiWrite8 (
  IN INT32  Apid,
  IN UINT8  Reg,
  IN UINT8  Val
  )
{
  UINT64  Ch = M2582_SPMI_CHNLS + 0x1000ULL * (UINT32)Apid;
  UINT32  N;

  if (!IsMmioMapped (Ch, 0x1000)) {
    return -3;
  }

  MmioWrite32 (Ch + 0x10U, Val);
  MmioWrite32 (Ch + 0x00U, ((UINT32)Reg << 4));
  for (N = 0; N < 10000U; N++) {
    UINT32  S = MmioRead32 (Ch + 0x08U);
    if (S & BIT0) {
      return (S & 0x0EU) ? -2 : 0;
    }
  }

  return -1;
}

// TryGctlAndDctlReset() removed: DCTL.CSFTRST is not clearable on this part (the bit is
// driven by the core's internal reset state machine) and the asynchronous block reset in
// M2582UsbLinkClkReset() already leaves the core usable, with DCTL reading 0x80000000.

/**
  Port of dwc3_msm_link_clk_reset() from linux/drivers/usb/dwc3/dwc3-msm-core.c.

  Probe #4 and #5 never did a controller-level block reset: they only did
  GCTL.CORESOFTRESET + DCTL.CSFTRST. dwc3-msm considers the asynchronous block
  reset mandatory for this core before CSFRST will self-clear, and it is also
  the only path that re-enables utmi_clk / sleep_clk in the documented order.
**/
STATIC
VOID
M2582UsbLinkClkReset (
  VOID
  )
{
  UINT32  Wait;

  // assert: clocks off in this order, then the asynchronous block reset
  MmioAnd32 (M2582_USB_UTMI_CBCR, (UINT32)~BIT0);
  MmioAnd32 (M2582_USB_SLEEP_CBCR, (UINT32)~BIT0);
  MmioAnd32 (M2582_USB_CORE_CBCR, (UINT32)~BIT0);
  MmioAnd32 (M2582_USB_IFACE_CBCR, (UINT32)~BIT0);
  MmioOr32 (M2582_USB_BCR, BIT0);
  MicroSecondDelay (1000);

  // deassert: reset release, then clocks back in the reverse order
  MmioAnd32 (M2582_USB_BCR, (UINT32)~BIT0);
  MmioOr32 (M2582_USB_IFACE_CBCR, BIT0);
  MmioOr32 (M2582_USB_CORE_CBCR, BIT0);
  MmioOr32 (M2582_USB_SLEEP_CBCR, BIT0);
  MmioOr32 (M2582_USB_UTMI_CBCR, BIT0);
  MicroSecondDelay (10000);

  for (Wait = 0; Wait < 100U; Wait++) {
    if ((MmioRead32 (M2582_USB_CORE_CBCR) & BIT31) == 0) {
      break;
    }

    MicroSecondDelay (100);
  }
}

typedef struct {
  BOOLEAN               Active;
  BOOLEAN               IfaceVoted;
  BOOLEAN               UtmiSwitched;
  BOOLEAN               RunStopSet;
  UINT32                SavedGctl;
  UINT32                SavedGenCfg;
  UINT32                SavedPhyCfg;
  UINT32                SavedPipeCtl;
  UINT32                SavedHsPhyCtrl;
  UINT32                SavedDcfg;
} USB_BRINGUP_STATE;

STATIC
VOID
CleanupUsbBringup (
  IN OUT USB_BRINGUP_STATE  *State
  )
{
  UINT32  Us;

  if (!State->Active) {
    return;
  }

  if (State->RunStopSet) {
    MmioAnd32 (M2582_DWC3_BASE + DWC3_DCTL, (UINT32)~BIT31);
    for (Us = 0; Us < 10000U; Us++) {
      if (((MmioRead32 (M2582_DWC3_BASE + DWC3_DCTL) & BIT31) == 0) &&
          ((MmioRead32 (M2582_DWC3_BASE + DWC3_DSTS) & BIT22) != 0)) {
        break;
      }

      MicroSecondDelay (1);
    }

    MmioWrite32 (M2582_DWC3_BASE + DWC3_DCFG, State->SavedDcfg);
    MmioWrite32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL, State->SavedHsPhyCtrl);
    MmioWrite32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0, State->SavedPhyCfg);
    MmioWrite32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0, State->SavedPipeCtl);
    MmioWrite32 (M2582_DWC3_BASE + DWC3_GCTL, State->SavedGctl);
    State->RunStopSet = FALSE;
  }

  if (State->UtmiSwitched) {
    MmioOr32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, BIT8);
    MicroSecondDelay (5);
    MmioWrite32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, State->SavedGenCfg | BIT8);
    MicroSecondDelay (5);
    MmioWrite32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, State->SavedGenCfg);
    MmioWrite32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0, State->SavedPipeCtl);
    MmioWrite32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0, State->SavedPhyCfg);
    MmioWrite32 (M2582_DWC3_BASE + DWC3_GCTL, State->SavedGctl);
    State->UtmiSwitched = FALSE;
  }

  if (State->IfaceVoted) {
    MmioAnd32 (M2582_USB_IFACE_CBCR, (UINT32)~BIT0);
    State->IfaceVoted = FALSE;
  }

  State->Active = FALSE;
}

STATIC
UINTN
FormatUsbBringupProbe (
  OUT SNAP_LINE          *Lines,
  IN OUT USB_BRINGUP_STATE  *State
  )
{
  UINTN                 Count;
  UINT32                Iface;
  UINT32                Idr1;
  UINT32                Idr2;
  UINT32                Pages;
  UINT64                Cb;
  UINT32                SavedCbar;
  UINT32                SavedCba2r;
  UINT32                SavedSctlr;
  UINT32                SavedTcr;
  UINT32                SavedTcr2;
  UINT64                SavedTtbr0;
  UINT64                SavedTtbr1;
  UINT32                SavedMair0;
  EFI_PHYSICAL_ADDRESS  PtPages;
  EFI_PHYSICAL_ADDRESS  DmaPages;
  EFI_STATUS            AllocStatus;
  UINT64                *Pt;
  UINT32                Asid;
  UINT32                SyncWait;
  UINT32                EnableSctlr;
  UINT32                EnableFsr;
  BOOLEAN               Cb3Ok;

  Count = 0;
  AddLine (Lines, &Count, mTitleColor, "M2582 USB Bringup Probe (CB3 + Reset + Pullup)");

  if (State->RunStopSet) {
    AddLine (Lines, &Count, mOkColor, "Live DSTS=%08x DCTL=%08x HS_PHY_CTRL=%08x",
      MmioRead32 (M2582_DWC3_BASE + DWC3_DSTS),
      MmioRead32 (M2582_DWC3_BASE + DWC3_DCTL),
      MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL));
    AddLine (Lines, &Count, mFgColor, "GENERAL_CFG=%08x GUSB2PHYCFG0=%08x iface=%08x",
      MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG),
      MmioRead32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0),
      MmioRead32 (M2582_USB_IFACE_CBCR));
    return Count;
  }

  if (!IsMmioMapped (M2582_USB_GCC, 0x1000) ||
      !IsMmioMapped (M2582_DWC3_BASE + 0xC000, 0x1000) ||
      !IsMmioMapped (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, 12) ||
      !IsMmioMapped (M2582_SMMU_BASE, 0x1000)) {
    AddLine (Lines, &Count, mErrColor, "Missing MMIO map for GCC/DWC3/QSCRATCH/SMMU");
    return Count;
  }

  Idr1  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR1);
  Idr2  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_IDR2);
  Pages = 2U << ((Idr1 >> 28) & 7U);
  Cb    = M2582_SMMU_BASE + SMMU_CB_OFFSET (Pages, 3U);
  if (!IsMmioMapped (Cb, 0x1000) || !IsMmioMapped (M2582_SMMU_BASE + 0x1000, 0x1000)) {
    AddLine (Lines, &Count, mErrColor, "CB3 unmapped");
    return Count;
  }

  // 1. Read CB3 including TTBR1, then test CB3 write + TLBSYNC + SCTLR.M=1 + restore.
  SavedCbar  = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBAR (3));
  SavedCba2r = MmioRead32 (M2582_SMMU_BASE + SMMU_REG_CBA2R (3));
  SavedSctlr = MmioRead32 (Cb + 0x00);
  SavedTcr2  = MmioRead32 (Cb + 0x10);
  SavedTtbr0 = MmioRead64 (Cb + 0x20);
  SavedTtbr1 = MmioRead64 (Cb + 0x28);
  SavedTcr   = MmioRead32 (Cb + 0x30);
  SavedMair0 = MmioRead32 (Cb + 0x38);
  AddLine (Lines, &Count, mFgColor, "CB3 init: TTBR0=%016lx TTBR1=%016lx SCTLR=%08x",
    SavedTtbr0, SavedTtbr1, SavedSctlr);
  AddLine (Lines, &Count, mFgColor, "CB3 init: CBAR=%08x CBA2R=%08x TCR=%08x TCR2=%08x",
    SavedCbar, SavedCba2r, SavedTcr, SavedTcr2);

  Cb3Ok = FALSE;
  PtPages = 0xFFFFFFFFULL;
  DmaPages = 0xFFFFFFFFULL;
  AllocStatus = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, 3, &PtPages);
  if (!EFI_ERROR (AllocStatus)) {
    AllocStatus = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, 8, &DmaPages);
  }

  if (EFI_ERROR (AllocStatus) || ((SavedSctlr & 1U) != 0) || (SavedTtbr0 != 0) || (SavedTtbr1 != 0)) {
    AddLine (Lines, &Count, mErrColor, "CB3 precheck skipped: alloc=%r sctlr=%08x", AllocStatus, SavedSctlr);
  } else {
    Pt = (UINT64 *)(UINTN)PtPages;
    ZeroMem (Pt, 3 * 4096U);
    Pt[(0x90000000ULL >> 30) & 511U]  = (PtPages + 4096ULL) | 3ULL;
    Pt[512 + ((0x90000000ULL >> 21) & 511U)] = (PtPages + 8192ULL) | 3ULL;
    for (UINT32 I = 0; I < 8U; I++) {
      Pt[1024 + I] = (DmaPages + 4096ULL * I) | 0x0060000000000F43ULL;
    }
    CacheCleanRange (Pt, 3 * 4096U);

    Asid = 0xFF00U;
    MmioWrite32 (Cb + 0x10, (SavedTcr2 & ~0x38017U) | 0x38010U | (Idr2 & 15U));
    MmioWrite32 (Cb + 0x30, 0x803520U);
    MmioWrite64 (Cb + 0x20, PtPages | ((UINT64)Asid << 48));
    MmioWrite64 (Cb + 0x28, (UINT64)Asid << 48);
    MmioWrite32 (Cb + 0x38, 0xFFU);
    __asm__ volatile ("dsb sy" : : : "memory");
    MmioWrite32 (Cb + 0x610, Asid);
    MmioWrite32 (Cb + 0x7F0, 0xFFFFFFFFU);
    for (SyncWait = 0; SyncWait < 1000U; SyncWait++) {
      if ((MmioRead32 (Cb + 0x7F4) & 1U) == 0) {
        break;
      }

      MicroSecondDelay (1);
    }

    MmioWrite32 (Cb + 0x00, 0x27U);
    __asm__ volatile ("dsb sy" : : : "memory");
    EnableSctlr = MmioRead32 (Cb + 0x00);
    EnableFsr   = MmioRead32 (Cb + 0x58);
    Cb3Ok = (SyncWait < 1000U) && ((EnableSctlr & 1U) != 0) && ((EnableFsr & 0xC00001FEU) == 0);
    AddLine (Lines, &Count, Cb3Ok ? mOkColor : mErrColor,
      "CB3 test: sync=%u us SCTLR=%08x FSR=%08x TTBR0=%016lx",
      SyncWait, EnableSctlr, EnableFsr, MmioRead64 (Cb + 0x20));

    // Restore CB3 cleanly
    MmioWrite32 (Cb + 0x00, 0);
    __asm__ volatile ("dsb sy" : : : "memory");
    MmioWrite32 (Cb + 0x610, Asid);
    MmioWrite32 (Cb + 0x7F0, 0xFFFFFFFFU);
    for (SyncWait = 0; SyncWait < 1000U; SyncWait++) {
      if ((MmioRead32 (Cb + 0x7F4) & 1U) == 0) {
        break;
      }

      MicroSecondDelay (1);
    }

    MmioWrite32 (Cb + 0x10, SavedTcr2);
    MmioWrite32 (Cb + 0x30, SavedTcr);
    MmioWrite64 (Cb + 0x20, SavedTtbr0);
    MmioWrite64 (Cb + 0x28, SavedTtbr1);
    MmioWrite32 (Cb + 0x38, SavedMair0);
    MmioWrite32 (Cb + 0x00, SavedSctlr);
    __asm__ volatile ("dsb sy" : : : "memory");
    AddLine (Lines, &Count, mOkColor, "CB3 restored: SCTLR=%08x TTBR0=%016lx",
      MmioRead32 (Cb + 0x00), MmioRead64 (Cb + 0x20));
  }

  if (PtPages != 0) {
    gBS->FreePages (PtPages, 3);
  }

  if (DmaPages != 0) {
    gBS->FreePages (DmaPages, 8);
  }

  // 2. Vote GCC iface clock ON
  State->Active = TRUE;
  Iface = MmioRead32 (M2582_USB_IFACE_CBCR);
  if ((Iface & (BIT31 | BIT0)) == BIT31) {
    MmioOr32 (M2582_USB_IFACE_CBCR, BIT0);
    State->IfaceVoted = TRUE;
    for (UINT32 Attempt = 0; Attempt < 100U; Attempt++) {
      Iface = MmioRead32 (M2582_USB_IFACE_CBCR);
      if ((Iface & BIT31) == 0) {
        break;
      }

      MicroSecondDelay (10);
    }
  }

  AddLine (Lines, &Count, (Iface & BIT31) == 0 ? mOkColor : mErrColor, "GCC iface=%08x", Iface);
  if ((Iface & BIT31) != 0) {
    return Count;
  }

  // 3. Inspect TCSR / GCC PHY / USB clocks / QMP / eUSB2 / DWC3 before writes
  State->SavedGctl      = MmioRead32 (M2582_DWC3_BASE + DWC3_GCTL);
  State->SavedGenCfg    = MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG);
  State->SavedPhyCfg    = MmioRead32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0);
  State->SavedPipeCtl   = MmioRead32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0);
  State->SavedHsPhyCtrl = MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL);
  State->SavedDcfg      = MmioRead32 (M2582_DWC3_BASE + DWC3_DCFG);

  if (IsMmioMapped (M2582_TCSR_DYN_EN_DIS, 4) && IsMmioMapped (M2582_TCSR_USB2_CLKREF, 0x14)) {
    AddLine (Lines, &Count, mFgColor, "TCSR: dyn=%08x u2=%08x ufs=%08x u3=%08x",
      MmioRead32 (M2582_TCSR_DYN_EN_DIS),
      MmioRead32 (M2582_TCSR_USB2_CLKREF),
      MmioRead32 (M2582_TCSR_UFS_CLKREF),
      MmioRead32 (M2582_TCSR_USB3_CLKREF));
  }

  AddLine (Lines, &Count, mFgColor, "PHY_GCC: qbcr=%08x pbcr=%08x dpbcr=%08x pgdsc=%08x",
    MmioRead32 (M2582_QUSB2PHY_BCR),
    MmioRead32 (M2582_USB_PHY_GCC),
    MmioRead32 (M2582_USB_PHY_GCC + 0x08U),
    MmioRead32 (M2582_USB_PHY_GCC + 0x18U));
  AddLine (Lines, &Count, mFgColor, "USB_CLK: aux=%08x caux=%08x pipe=%08x pmux=%08x",
    MmioRead32 (M2582_USB_GCC + 0x64U),
    MmioRead32 (M2582_USB_GCC + 0x68U),
    MmioRead32 (M2582_USB_GCC + 0x6CU),
    MmioRead32 (M2582_USB_GCC + 0x70U));

  // Enable RPMh USB PHY voltage rails. LDOB3 (0.88 V) is the eUSB2/QMP vdd and is the only
  // one of the five without a proxy-supply in live-fdt.dts, i.e. nothing keeps it alive for
  // us -- it has to be voted explicitly. LDOB2/LDOB4 are vdd_refgen/vdda12 (proxy kept),
  // LDOB7/LDOB17 are the PMIH010X repeater's 1.8 V / 3.0 V rails.
  if (IsMmioMapped (M2582_APPS_RSC_DRV2, 0x2000)) {
    INTN  R3  = RpmhSendVrm (M2582_VRM_LDOB3,  880U,  7U, 1U);
    INTN  R2  = RpmhSendVrm (M2582_VRM_LDOB2,  880U,  7U, 1U);
    INTN  R4  = RpmhSendVrm (M2582_VRM_LDOB4,  1200U, 7U, 1U);
    INTN  R7  = RpmhSendVrm (M2582_VRM_LDOB7,  1800U, 7U, 1U);
    INTN  R17 = RpmhSendVrm (M2582_VRM_LDOB17, 3000U, 7U, 1U);
    AddLine (Lines, &Count, ((R3 == 0) && (R7 == 0)) ? mOkColor : mErrColor,
      "RPMh: id=%08x b3=%d b2=%d b4=%d b7=%d b17=%d",
      MmioRead32 (M2582_APPS_RSC_DRV2),
      (INT32)R3, (INT32)R2, (INT32)R4, (INT32)R7, (INT32)R17);
  }

  {
    INT32  RptrApid = SpmiFindApid (0x7FDU);
    UINT8  RSts = 0, REn = 0;
    UINTN  Wrote = 0;
    if (RptrApid >= 0) {
      // pmih010x_init_tbl[] in phy-qcom-eusb2-repeater.c; identical to
      // qcom,param-override-seq in live-fdt.dts line 9661.
      STATIC CONST struct {
        UINT8  Reg;
        UINT8  Val;
      } RptrTbl[] = {
        { 0x50, 0x00 }, { 0x51, 0x0e }, { 0x52, 0x01 }, { 0x53, 0x07 },
        { 0x54, 0x03 }, { 0x55, 0x03 }, { 0x56, 0x00 }, { 0x57, 0x07 },
        { 0x58, 0x02 }, { 0x59, 0x03 }, { 0x5a, 0x01 }, { 0x5b, 0x02 },
      };
      UINTN  K;

      (VOID)SpmiRead8 (RptrApid, 0x08U, &RSts);
      (VOID)SpmiRead8 (RptrApid, 0x46U, &REn);
      if ((REn & 0x80U) == 0) {
        (VOID)SpmiWrite8 (RptrApid, 0x46U, 0x80U);
      }

      for (K = 0; K < ARRAY_SIZE (RptrTbl); K++) {
        if (SpmiWrite8 (RptrApid, RptrTbl[K].Reg, RptrTbl[K].Val) == 0) {
          Wrote++;
        }
      }

      (VOID)SpmiRead8 (RptrApid, 0x08U, &RSts);
      (VOID)SpmiRead8 (RptrApid, 0x46U, &REn);
    }

    AddLine (Lines, &Count, (RSts & 0x80U) ? mOkColor : mWarnColor,
      "Rptr: apid=%d tbl=%u/12 sts=%02x en=%02x eud_det=%08x",
      RptrApid, (UINT32)Wrote, RSts, REn,
      IsMmioMapped (M2582_EUD_DETECT_REG, 4) ? MmioRead32 (M2582_EUD_DETECT_REG) : 0xDEADU);
  }

  // Bring up every GCC branch the DWC3 reset FSM needs, and report each one. Probe #4/#5
  // never looked at utmi_clk/sleep_clk/core_clk, which is exactly where a missing clock
  // would hide: without utmi_clk the UTMI clock domain is dead and DCTL.CSFTRST can never
  // self-clear, no matter which PHY mux QSCRATCH selects.
  {
    UINT32  MstBefore = MmioRead32 (M2582_USB_CORE_CBCR);
    UINT32  SlpBefore = MmioRead32 (M2582_USB_SLEEP_CBCR);
    UINT32  UtmiBefore = MmioRead32 (M2582_USB_UTMI_CBCR);
    UINT32  AggBefore = MmioRead32 (M2582_USB_AGGR_CBCR);

    MmioAnd32 (M2582_USB_GDSCR, (UINT32)~BIT30);
    MmioOr32 (M2582_USB_AGGR_CBCR, BIT0);
    MmioOr32 (M2582_USB_IFACE_CBCR, BIT0);
    MmioOr32 (M2582_USB_CORE_CBCR, BIT0);
    MmioOr32 (M2582_USB_SLEEP_CBCR, BIT0);
    MmioOr32 (M2582_USB_UTMI_CBCR, BIT0);
    MicroSecondDelay (200);

    AddLine (Lines, &Count, ((MmioRead32 (M2582_USB_CORE_CBCR) & BIT31) == 0) ? mOkColor : mWarnColor,
      "GCC clk: mst %08x->%08x slp %08x->%08x",
      MstBefore, MmioRead32 (M2582_USB_CORE_CBCR),
      SlpBefore, MmioRead32 (M2582_USB_SLEEP_CBCR));
    AddLine (Lines, &Count, ((MmioRead32 (M2582_USB_UTMI_CBCR) & BIT31) == 0) ? mOkColor : mErrColor,
      "GCC clk: utmi %08x->%08x agg %08x->%08x",
      UtmiBefore, MmioRead32 (M2582_USB_UTMI_CBCR),
      AggBefore, MmioRead32 (M2582_USB_AGGR_CBCR));
  }

  // Enable USB3 PHY aux / com_aux / pipe mux(=0) / pipe clocks + TCSR clkrefs
  MmioAnd32 (M2582_USB_PIPE_MUX, (UINT32)~0x03U);
  MmioOr32 (M2582_USB_GCC + 0x64U, BIT0);
  MmioOr32 (M2582_USB_GCC + 0x68U, BIT0);
  MmioOr32 (M2582_USB_GCC + 0x6CU, BIT0);
  if (IsMmioMapped (M2582_TCSR_USB2_CLKREF, 0x14)) {
    MmioOr32 (M2582_TCSR_USB2_CLKREF, BIT0);
    MmioOr32 (M2582_TCSR_USB3_CLKREF, BIT0);
  }

  // QMP PHY reset: factory does two assert/deassert pulses of 100-150 us and leaves the
  // resets deasserted (phy-qcom-qmp-combo.c:qmp_combo_com_init()). ABL hands the PHY over
  // asserted, so the trailing deassert is the part that actually matters.
  {
    UINTN  Pulse;

    MmioAnd32 (M2582_QUSB2PHY_BCR, (UINT32)~BIT0);
    for (Pulse = 0; Pulse < 2; Pulse++) {
      MmioOr32 (M2582_USB_PHY_GCC, BIT0);
      MmioOr32 (M2582_USB_PHY_GCC + 0x04U, BIT0);
      MmioOr32 (M2582_USB_PHY_GCC + 0x08U, BIT0);
      MicroSecondDelay (150);
      MmioAnd32 (M2582_USB_PHY_GCC, (UINT32)~BIT0);
      MmioAnd32 (M2582_USB_PHY_GCC + 0x04U, (UINT32)~BIT0);
      MmioAnd32 (M2582_USB_PHY_GCC + 0x08U, (UINT32)~BIT0);
      MicroSecondDelay (150);
    }
  }

  {
    UINT32  ScmVal = 0;
    INT32   ScmRd  = QcomScmIoRead (M2582_EUSB2_ENABLE, &ScmVal);
    AddLine (Lines, &Count, (ScmRd == 0) ? mOkColor : mWarnColor,
      "SCM EUD0: rd=%d val=%08x csr=%08x sw=%08x",
      ScmRd, ScmVal,
      IsMmioMapped (M2582_EUD_BASE + 0x1000U, 0x1000) ? MmioRead32 (M2582_EUD_BASE + 0x1014U) : 0xDEADU,
      IsMmioMapped (M2582_EUD_BASE + 0x1000U, 0x1000) ? MmioRead32 (M2582_EUD_BASE + 0x1018U) : 0xDEADU);
  }

  AddLine (Lines, &Count, mFgColor, "GCC3: mst=%08x agg=%08x gdsc=%08x aux=%08x",
    MmioRead32 (M2582_USB_GCC + 0x18U),
    MmioRead32 (M2582_USB_GCC + 0x94U),
    MmioRead32 (M2582_USB_GCC + 0x04U),
    MmioRead32 (M2582_USB_GCC + 0x74U));

  if (IsMmioMapped (M2582_QMP_BASE, 0x3000)) {
    UINT32  Qmp2 = InitM2582QmpUsb3Phy (0x02U);
    UINT32  Qmp3 = ((Qmp2 & BIT6) != 0) ? InitM2582QmpUsb3Phy (0x03U) : Qmp2;

    AddLine (Lines, &Count, ((Qmp3 & BIT6) == 0) ? mOkColor : mWarnColor,
      "QMP post: t2=%08x t3=%08x c19=%08x c00=%08x",
      Qmp2, Qmp3, MmioRead32 (M2582_QMP_BASE + 0x1CU), MmioRead32 (M2582_QMP_BASE + 0x00U));
  }

  if (IsMmioMapped (M2582_EUSB2_BASE, 0x200)) {
    UINT32  EudBefore = IsMmioMapped (M2582_EUSB2_ENABLE, 4) ? MmioRead32 (M2582_EUSB2_ENABLE) : 0xDEADU;
    UINT32  EudAfter  = EudBefore;

    // The vendor's very first action is msm_eusb2_phy_power(phy, 1), which writes 1 to
    // eud_enable_reg (0x088E2000) before any PHY register is touched; the mainline port
    // reproduces it with a plain writel(). An SCM write to this address returns -2 (TZ
    // denies it) so use a direct register write, which is what Linux does.
    if (IsMmioMapped (M2582_EUSB2_ENABLE, 4) && ((EudBefore & 1U) == 0U)) {
      MmioWrite32 (M2582_EUSB2_ENABLE, 1U);
      MicroSecondDelay (10);
      EudAfter = MmioRead32 (M2582_EUSB2_ENABLE);
    }

    (VOID)InitM2582Eusb2Phy ();

    // Real health markers for this PHY. 0x14 bit 6 is NOT one: the factory device reads
    // 0x14 = 0 while USB works (docs/notes/usb-fixed-2026-10-02.md section 6), so use the
    // replicated register file instead -- 0x08 = 0x01010101 (PHY_ENABLE) and
    // 0x0c = 0x20202020 (PLL_INT_CNTRL = 8) are what a working PHY reads back.
    {
      UINT32  R08 = MmioRead32 (M2582_EUSB2_BASE + 0x08U);
      UINT32  R0C = MmioRead32 (M2582_EUSB2_BASE + 0x0CU);
      UINT32  R14 = MmioRead32 (M2582_EUSB2_BASE + 0x14U);
      UINT32  R54 = MmioRead32 (M2582_EUSB2_BASE + 0x54U);
      UINT32  R5C = MmioRead32 (M2582_EUSB2_BASE + 0x5CU);
      UINT32  R60 = MmioRead32 (M2582_EUSB2_BASE + 0x60U);
      UINT32  R68 = MmioRead32 (M2582_EUSB2_BASE + 0x68U);
      BOOLEAN PhyOk = (R08 == 0x01010101U) && (R0C == 0x20202020U) && (R54 == 0x4B4B4B4BU);

      AddLine (Lines, &Count, PhyOk ? mOkColor : mErrColor,
        "eUSB2 %a eu=%08x->%08x 14=%08x",
        PhyOk ? "OK" : "DEAD", EudBefore, EudAfter, R14);
      AddLine (Lines, &Count, PhyOk ? mOkColor : mErrColor,
        "eUSB2 08=%08x 0c=%08x 54=%08x", R08, R0C, R54);
      AddLine (Lines, &Count, PhyOk ? mFgColor : mErrColor,
        "eUSB2 50=%08x 94=%08x 5c=%08x 60=%08x 68=%08x",
        MmioRead32 (M2582_EUSB2_BASE + 0x50U),
        MmioRead32 (M2582_EUSB2_BASE + 0x94U), R5C, R60, R68);
    }
  }

  // One shot, five candidates. DCTL.CSFTRST cannot be cleared once it is asserted -- the
  // bit is driven by the core's internal reset state machine, and a plain write of 0 is
  // ignored -- so every variant that never touches it has to run first. Each candidate
  // rebuilds the PHY side from scratch, because the eUSB2 / QMP start-up is the part that
  // has been observed to differ from boot to boot.
  {
    // Measured on hardware: with DCTL.CSFTRST left alone the core reads back a clean
    // DCTL = 0x80000000 (RunStop only), so the controller never needed that reset step --
    // the asynchronous block reset already did the job. Every variant below therefore
    // skips CSFTRST and varies only the PHY side, because all five earlier variants
    // reported DSTS.USBLNKST = 4 (SE0/reset) for the whole sample window, i.e. the eUSB2
    // PHY is not driving the link at all.
    // WINNING CONFIGURATION (measured 2026-11-29 13:21, host enumerated at High Speed):
    //   eUSB2 0x50 bit1 (UTMI_CTRL5.POR) cleared, PIPE clock, no DCTL.CSFTRST.
    // The A..E matrix that found this showed that clearing bit 0x50.1 is the single
    // decisive step -- without it DSTS.USBLNKST stays 4 (SE0) and SOFFN never moves -- and
    // that the vendor notify_connect() APB writes (0x138=5 / 0x13c=0xc0) are NOT needed.
    // W repeats the winning set; X flips the one bit back as an in-boot control.
    STATIC CONST struct {
      CHAR8    Name;
      BOOLEAN  ApbConnect;  // vendor notify_connect() APB writes
      BOOLEAN  PorOff;      // clear 0x50 bit1 (UTMI_CTRL5.POR) -- the decisive bit
      BOOLEAN  VbusEdge;    // drop and re-raise VBUS_VALID / SESSVLD_SEL
      BOOLEAN  SleepM;      // 0x88e3000 + 0x3c bit0: PHY suspend
    } Cands[] = {
      { 'W', FALSE, TRUE,  FALSE, FALSE },
      { 'X', FALSE, FALSE, FALSE, FALSE },
    };
    UINTN  Ci;

    for (Ci = 0; Ci < ARRAY_SIZE (Cands); Ci++) {
      UINT32   LnkSeen = 0;
      UINT32   First;
      UINT32   Last;
      UINT32   Round;
      BOOLEAN  Ok;

      // --- PHY side, from scratch ---------------------------------------------------
      (VOID)RpmhSendVrm (M2582_VRM_LDOB3, 880U, 7U, 1U);
      (VOID)InitM2582Eusb2Phy ();
      (VOID)InitM2582QmpUsb3Phy (0x02U);

      // PHY-side variants, applied after the normal eUSB2 sequence.
      MmioAndThenOr32 (M2582_EUSB2_BASE + 0x3CU, (UINT32)~BIT0,
        Cands[Ci].SleepM ? BIT0 : 0U);
      if (Cands[Ci].PorOff) {
        MmioAnd32 (M2582_EUSB2_BASE + 0x50U, (UINT32)~BIT1);
      }

      if (Cands[Ci].ApbConnect) {
        M2582Eusb2NotifyConnect ();
      }

      M2582UsbLinkClkReset ();
      MmioOr32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0, BIT31);
      MmioOr32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0, BIT31);
      MicroSecondDelay (20);
      MmioAnd32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0, (UINT32)~BIT31);
      MmioAnd32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0, (UINT32)~BIT31);
      MicroSecondDelay (200);

      MmioAnd32 (M2582_DWC3_BASE + DWC3_GUSB3PIPECTL0, (UINT32)~BIT17);
      MmioAnd32 (M2582_DWC3_BASE + DWC3_GUSB2PHYCFG0, (UINT32)~(BIT6 | BIT8));
      // PIPE clock selection. The UTMI path was measured to hang DCTL.CSFTRST and is not
      // used any more, so this is fixed rather than a candidate dimension.
      MmioAnd32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, (UINT32)~(BIT0 | BIT3));

      MicroSecondDelay (2000);

      // GCTL.CORESOFTRESET with the long hold this part needs, then (optionally) CSFTRST.
      MmioOr32 (M2582_DWC3_BASE + DWC3_GCTL, BIT11);
      MicroSecondDelay (100000);
      MmioAnd32 (M2582_DWC3_BASE + DWC3_GCTL, (UINT32)~BIT11);
      MicroSecondDelay (1000);

      Ok = (MmioRead32 (M2582_DWC3_BASE + DWC3_DCTL) & BIT30) == 0;

      // --- pull-up -------------------------------------------------------------------
      if (Cands[Ci].VbusEdge) {
        MmioAnd32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL, (UINT32)~(BIT20 | BIT28));
        MicroSecondDelay (20000);
      }

      MmioOr32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL, BIT20 | BIT28);
      MmioWrite32 (M2582_DWC3_BASE + DWC3_DCFG, (State->SavedDcfg & ~7U));
      MmioAnd32 (M2582_DWC3_BASE + DWC3_DCTL, (UINT32)~BIT29);
      MmioOr32 (M2582_DWC3_BASE + DWC3_DCTL, BIT31);
      State->RunStopSet = TRUE;

      // DSTS: speed[2:0] is 0 for High Speed, so watch USBLNKST[21:18] (0 = ON, 4 = RESET)
      // and SOFFN[16:3] instead. Either one moving means the host is driving the bus.
      First = MmioRead32 (M2582_DWC3_BASE + DWC3_DSTS);
      Last  = First;
      for (Round = 0; Round < 2000U; Round++) {
        Last = MmioRead32 (M2582_DWC3_BASE + DWC3_DSTS);
        LnkSeen |= 1U << ((Last >> 18) & 0xFU);
        MicroSecondDelay (200);
      }

      AddLine (Lines, &Count,
        ((LnkSeen != 0x1U) || (((Last >> 3) & 0x3FFFU) != ((First >> 3) & 0x3FFFU)))
          ? mOkColor : (Ok ? mWarnColor : mErrColor),
        "%c apb=%u por=%u DCTL=%08x lnk=%02x sof=%u->%u 134=%08x",
        Cands[Ci].Name, Cands[Ci].ApbConnect ? 1U : 0U, Cands[Ci].PorOff ? 1U : 0U,
        MmioRead32 (M2582_DWC3_BASE + DWC3_DCTL), LnkSeen,
        (First >> 3) & 0x3FFFU, (Last >> 3) & 0x3FFFU,
        MmioRead32 (M2582_EUSB2_BASE + 0x134U));
    }
  }

  return Count;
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
SnapshotRun (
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
  BOOLEAN                        IsUsb;
  BOOLEAN                        ProbeIface;
  BOOLEAN                        ProbeBringup;
  USB_BRINGUP_STATE              BringupState;

  if ((Gop == NULL) || (Content == NULL) || (Content->Width == 0) || (Content->Height == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  BackBuffer = AllocatePool ((UINTN)Content->Width * Content->Height * sizeof (*BackBuffer));
  if (BackBuffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  ZeroMem (&BringupState, sizeof (BringupState));
  ProbeBringup = (This == &mUsbBringupPlugin);
  ProbeIface   = (This == &mUsbIfaceProbePlugin);
  IsUsb        = ProbeIface || (This == &mUsbSnapshotPlugin);
  for ( ; ;) {
    if (ProbeBringup) {
      LineCount = FormatUsbBringupProbe (Lines, &BringupState);
    } else if (IsUsb) {
      LineCount = FormatUsbSnapshot (Lines, ProbeIface);
    } else {
      CaptureSnapshot (&Snap);
      LineCount = FormatSnapshot (&Snap, Lines);
    }

    for (UINTN Index = 0; Index < LineCount; Index++) {
      DEBUG ((DEBUG_ERROR, "%a_SNAP: %a\n", (IsUsb || ProbeBringup) ? "USB" : "UFS", Lines[Index].Text));
    }

    RenderSnapshot (Gop, Content, BackBuffer, Lines, LineCount);

    if (DrawStatus != NULL) {
      if (ProbeBringup) {
        DrawStatus (This, 0, BringupState.RunStopSet
          ? L"USB bringup: CB3 + reset + pullup active (check host dmesg)"
          : L"USB bringup probe complete");
      } else if (IsUsb) {
        DrawStatus (This, 0, ProbeIface ? L"USB interface clock probe complete"
                                        : L"USB snapshot: read-only capture complete");
      } else {
        DrawStatus (This, 0, Snap.HcAccessible ? L"UFS snapshot: read-only capture complete"
                                              : L"UFS snapshot: UFSHCI skipped (see GCC gate)");
      }
      DrawStatus (This, 1, L"Power/Esc: back    VolDown: refresh");
    }

    if (gST->ConIn == NULL) {
      gBS->Stall (5000000);
      break;
    }

    for ( ; ;) {
      Status = gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &EventIndex);
      if (EFI_ERROR (Status)) {
        CleanupUsbBringup (&BringupState);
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
        CleanupUsbBringup (&BringupState);
        FreePool (BackBuffer);
        return EFI_SUCCESS;
      }

      if ((Key.ScanCode == SCAN_DOWN) || (Key.UnicodeChar == L'r')) {
        break;
      }
    }
  }

  CleanupUsbBringup (&BringupState);
  FreePool (BackBuffer);
  return EFI_SUCCESS;
}

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUfsSnapshotPlugin = {
  UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE,
  UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION,
  L"UFS snapshot",
  SnapshotRun
};

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUsbSnapshotPlugin = {
  UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE,
  UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION,
  L"USB snapshot",
  SnapshotRun
};

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUsbIfaceProbePlugin = {
  UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE,
  UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION,
  L"USB iface clock probe",
  SnapshotRun
};

STATIC UNIXNU_MENU_PLUGIN_PROTOCOL  mUsbBringupPlugin = {
  UNIXNU_MENU_PLUGIN_PROTOCOL_SIGNATURE,
  UNIXNU_MENU_PLUGIN_PROTOCOL_VERSION,
  L"USB bringup probe",
  SnapshotRun
};

EFI_STATUS
EFIAPI
M2582UfsSnapshotDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_HANDLE  UsbHandle;
  EFI_HANDLE  UsbIfaceHandle;
  EFI_HANDLE  UsbBringupHandle;

  (VOID)SystemTable;
  Status = gBS->InstallProtocolInterface (
                &ImageHandle,
                &gUniXNUMenuPluginProtocolGuid,
                EFI_NATIVE_INTERFACE,
                &mUfsSnapshotPlugin
                );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  UsbHandle = NULL;
  Status = gBS->InstallProtocolInterface (
                  &UsbHandle,
                  &gUniXNUMenuPluginProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &mUsbSnapshotPlugin
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "USB_SNAP: menu registration failed: %r\n", Status));
  }

  UsbIfaceHandle = NULL;
  Status = gBS->InstallProtocolInterface (
                  &UsbIfaceHandle,
                  &gUniXNUMenuPluginProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &mUsbIfaceProbePlugin
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "USB_SNAP: iface probe registration failed: %r\n", Status));
  }

  UsbBringupHandle = NULL;
  Status = gBS->InstallProtocolInterface (
                  &UsbBringupHandle,
                  &gUniXNUMenuPluginProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &mUsbBringupPlugin
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "USB_SNAP: bringup probe registration failed: %r\n", Status));
  }

  return EFI_SUCCESS;
}
