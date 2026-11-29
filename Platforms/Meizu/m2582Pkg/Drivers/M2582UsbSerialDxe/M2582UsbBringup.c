/** @file
  M2582 / SM8735 USB cold start for the UniXNU handoff.

  The board's USB controller is dead at handoff: ABL hands over the QMP PHY in reset,
  the eUSB2 reference gates off and the PMIC rail that feeds both PHYs is not voted, so
  every PHY register reads back zero. This driver is the firmware half of the split --
  it makes the PHYs and clocks live and leaves the DWC3 controller to XNU's
  QcomXnuUsbDebug driver.

  Every step here is measured on hardware. The sequence reaches High Speed enumeration
  (the host logs "new high-speed USB device number N") and then stops at
  "device descriptor read/64, error -110" only because nothing answers EP0 yet.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

// tuna-usb.dtsi, gcc-tuna.c, gdsc.c and dwc3-qcom.c in the M2582 Linux tree.
#define M2582_GCC_BASE                 0x00100000ULL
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

/**
  Bring the USB PHYs and clocks up and leave them running.

  @retval EFI_SUCCESS   The PHYs and clocks are live.
  @retval EFI_DEVICE_ERROR  The RPMh window is not mapped, so nothing can be voted.
**/
EFI_STATUS
M2582UsbColdStart (
  VOID
  )
{
  STATIC CONST struct {
    UINT8  Reg;
    UINT8  Val;
  } RptrTbl[] = {
    { 0x50, 0x00 }, { 0x51, 0x0e }, { 0x52, 0x01 }, { 0x53, 0x07 },
    { 0x54, 0x03 }, { 0x55, 0x03 }, { 0x56, 0x00 }, { 0x57, 0x07 },
    { 0x58, 0x02 }, { 0x59, 0x03 }, { 0x5a, 0x01 }, { 0x5b, 0x02 },
  };

  INT32   RptrApid;
  INTN    R3;
  INTN    R2;
  INTN    R4;
  INTN    R7;
  INTN    R17;
  UINT8   Status;
  UINTN   I;
  UINT32  QmpStatus;

  if (!IsMmioMapped (M2582_APPS_RSC_DRV2, 0x2000)) {
    DEBUG ((DEBUG_ERROR, "M2582Usb: RPMh window unmapped\n"));
    return EFI_DEVICE_ERROR;
  }

  //
  // 1. RPMh rails. LDOB3 is the eUSB2/QMP digital core rail and the only one of the
  //    five without a proxy-supply in live-fdt.dts, so nothing else keeps it alive.
  //    Without it the eUSB2 register file reads all zeros and rejects writes.
  //
  R3  = RpmhSendVrm (M2582_VRM_LDOB3,  880U,  7U, 1U);
  R2  = RpmhSendVrm (M2582_VRM_LDOB2,  880U,  7U, 1U);
  R4  = RpmhSendVrm (M2582_VRM_LDOB4,  1200U, 7U, 1U);
  R7  = RpmhSendVrm (M2582_VRM_LDOB7,  1800U, 7U, 1U);
  R17 = RpmhSendVrm (M2582_VRM_LDOB17, 3000U, 7U, 1U);
  DEBUG ((DEBUG_ERROR, "M2582Usb: rpmh b3=%d b2=%d b4=%d b7=%d b17=%d\n",
    (INT32)R3, (INT32)R2, (INT32)R4, (INT32)R7, (INT32)R17));

  //
  // The votes are acknowledged before the rails have actually settled; the eUSB2 register
  // file only becomes writable once LDOB3 is really up.
  //
  MicroSecondDelay (20000);

  //
  // 2. PMIH010X eUSB2 repeater: enable it, program its twelve tuning registers
  //    (pmih010x_init_tbl, identical to the factory qcom,param-override-seq) and put
  //    it in device mode as eusb2_repeater_set_mode(PHY_MODE_USB_DEVICE) does.
  //
  RptrApid = SpmiFindApid (0x7FDU);
  Status   = 0xDE;
  if (RptrApid >= 0) {
    (VOID)SpmiWrite8 (RptrApid, 0x46U, 0x80U);
    for (I = 0; I < ARRAY_SIZE (RptrTbl); I++) {
      (VOID)SpmiWrite8 (RptrApid, RptrTbl[I].Reg, RptrTbl[I].Val);
    }

    (VOID)SpmiWrite8 (RptrApid, 0xE8U, 0x00U);
    (VOID)SpmiWrite8 (RptrApid, 0xEDU, 0x00U);
    (VOID)SpmiRead8 (RptrApid, 0x08U, &Status);
    DEBUG ((DEBUG_ERROR, "M2582Usb: repeater apid=%d status=%02x\n", RptrApid, Status));
  } else {
    DEBUG ((DEBUG_ERROR, "M2582Usb: repeater not found (%d)\n", RptrApid));
  }

  //
  // 3. GCC first: pipe clock mux onto the wrapper source (dwc3-msm-core.c forces
  //    0x39070 = 0), aux / com_aux / pipe branches on, TCSR reference gates open.
  //    This has to happen BEFORE the QMP PHY is initialised: without its reference clock
  //    the QMP PLL never locks, PCS_STATUS keeps bit 6 (PHYSTATUS) set and the PIPE clock
  //    stays halted at 00000001|bit31 -- measured, this was the whole reason dwc3_init's
  //    command path had no clock.
  //
  MmioAnd32 (M2582_USB_PIPE_MUX, (UINT32)~0x03U);
  MmioOr32 (M2582_USB_GCC + 0x64U, BIT0);
  MmioOr32 (M2582_USB_GCC + 0x68U, BIT0);
  MmioOr32 (M2582_USB_GCC + 0x6CU, BIT0);
  if (IsMmioMapped (M2582_TCSR_USB2_CLKREF, 0x14)) {
    MmioOr32 (M2582_TCSR_USB2_CLKREF, BIT0);
    MmioOr32 (M2582_TCSR_USB3_CLKREF, BIT0);
  }

  //
  // 3b. QMP PHY reset: the factory does two assert/deassert pulses of 100-150 us
  //     (phy-qcom-qmp-combo.c:qmp_combo_com_init()) and leaves the resets released.
  //     ABL hands the PHY over asserted, so the trailing release is the part that
  //     matters.
  //
  {
    UINTN  Pulse;

    MmioAnd32 (M2582_QUSB2PHY_BCR, (UINT32)~BIT0);
    for (Pulse = 0; Pulse < 2U; Pulse++) {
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

  //
  // 4. QMP USB3/DP PHY. Needed only for the PIPE clock that drives the DWC3; SuperSpeed
  //    never trains on this board.
  //
  QmpStatus = InitM2582QmpUsb3Phy (0x02U);
  DEBUG ((DEBUG_ERROR, "M2582Usb: qmp pcs_status=%08x pipe=%08x\n",
    QmpStatus, MmioRead32 (M2582_USB_GCC + 0x6CU)));

  //
  // 5. eUSB2 PHY: replay the vendor sequence, which leaves the register file in the
  //    state a working factory device shows (08=01010101 0c=20202020 54=4b4b4b4b
  //    5c=c8c8c8c8), then clear the one decisive bit.
  //
  (VOID)InitM2582Eusb2Phy ();
  //
  //    Measured with an in-boot control: clearing 0x50 bit 1 makes the eUSB2 PHY drive
  //    the link -- DSTS.USBLNKST then walks ON/DISCONNECT/RESUME, SOFFN advances and the
  //    host enumerates. With the bit set the link sits in SE0 (USBLNKST = 4) forever and
  //    the host never sees the device. Mainline sets this bit, so its UTMI_CTRL5.POR name
  //    does not describe what it does on this part.
  //
  MmioAnd32 (M2582_EUSB2_BASE + 0x50U, (UINT32)~BIT1);
  DEBUG ((DEBUG_ERROR, "M2582Usb: eusb2 08=%08x 0c=%08x 54=%08x 5c=%08x\n",
    MmioRead32 (M2582_EUSB2_BASE + 0x08U),
    MmioRead32 (M2582_EUSB2_BASE + 0x0CU),
    MmioRead32 (M2582_EUSB2_BASE + 0x54U),
    MmioRead32 (M2582_EUSB2_BASE + 0x5CU)));

  //
  // 6. The asynchronous block reset from dwc3_msm_link_clk_reset(): clocks off, pulse
  //    GCC_USB30_PRIM_BCR, clocks back on. This is what leaves the core in a known
  //    state. DCTL.CSFTRST must NOT be used afterwards -- on this part it reads back as
  //    1 forever and a plain write of 0 is ignored.
  //
  M2582UsbLinkClkReset ();

  //
  // 6b. GCTL.CORESOFTRESET, held for 100 ms. Measured: this part needs the long hold --
  //     the same sequence with a 2 us hold fails five times out of five -- and every
  //     probe variant that reached enumeration had it. DCTL.CSFTRST is NOT used anywhere
  //     (it never clears), so this is the only core-level reset besides the block reset
  //     above.
  //
  MmioOr32 (M2582_DWC3_BASE + DWC3_GCTL, BIT11);
  MicroSecondDelay (100000);
  MmioAnd32 (M2582_DWC3_BASE + DWC3_GCTL, (UINT32)~BIT11);
  MicroSecondDelay (1000);

  //
  // 7. QSCRATCH: select the PIPE clock and force VBUS/session valid so the PHY presents
  //    a device. The DWC3 controller is deliberately left alone; XNU initialises it.
  //
  MmioAnd32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG, (UINT32)~(BIT0 | BIT3));
  MmioOr32 (M2582_DWC3_BASE + USB_QSCRATCH_HS_PHY_CTRL, BIT20 | BIT28);

  DEBUG ((DEBUG_ERROR, "M2582Usb: cold start done utmi=%08x pipe=%08x gen=%08x\n",
    MmioRead32 (M2582_USB_UTMI_CBCR), MmioRead32 (M2582_USB_GCC + 0x6CU),
    MmioRead32 (M2582_DWC3_BASE + USB_QSCRATCH_GENERAL_CFG)));

  return EFI_SUCCESS;
}
