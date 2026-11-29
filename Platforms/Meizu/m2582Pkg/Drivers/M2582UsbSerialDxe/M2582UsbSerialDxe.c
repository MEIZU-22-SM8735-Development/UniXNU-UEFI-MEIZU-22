/** @file
  M2582 / SM8735 USB CDC-ACM serial console for UEFI.

  This is the same DWC3 device-mode core that the XNU driver (QcomXnuUsbDebug) uses --
  usb/Dwc3.c is vendored verbatim from it and only talks to the controller through the
  struct dwc3_platform callbacks. The point of running it under UEFI first is the
  iteration loop: a firmware change is a two-minute flash, while a kernel change needs a
  macOS CI round trip.

  Layout of the two halves:

    M2582UsbBringup.c   PHYs, PMIC rails, clocks. Everything below the controller.
    this file           controller bring-up, DMA arena, and a polled console.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Dwc3.h"
#include "Dwc3Regs.h"
#include "M2582UsbBringup.h"

// tuna-usb.dtsi: "core_base" of ssusb@a600000.
#define M2582_DWC3_BASE  0x0A600000ULL

// The device side must not use DCTL.CSFTRST on this part; see Dwc3.c.
#define DWC3_SKIP_CSFTRST 1

STATIC struct dwc3  *mUsbDev;
STATIC EFI_EVENT     mUsbPollEvent;
STATIC BOOLEAN       mUsbWasDtr;
STATIC UINT32        mUsbTicks;
STATIC UINT32        mUsbBeat;

STATIC
UINT32
UsbRead32 (
  IN VOID      *Cookie,
  IN UINT32    Offset
  )
{
  return MmioRead32 (M2582_DWC3_BASE + Offset);
}

STATIC
VOID
UsbWrite32 (
  IN VOID      *Cookie,
  IN UINT32    Offset,
  IN UINT32    Value
  )
{
  MmioWrite32 (M2582_DWC3_BASE + Offset, Value);
}

STATIC
VOID
UsbDelayUs (
  IN VOID      *Cookie,
  IN UINT32    Microseconds
  )
{
  MicroSecondDelay (Microseconds);
}

STATIC
VOID
UsbDmaSync (
  IN VOID                        *Cookie,
  IN VOID                        *Cpu,
  IN UINTN                       Bytes,
  IN enum dwc3_sync_direction    Direction
  )
{
  UINTN  Address;
  UINTN  End;

  // EDK2 runs with the MMU on and caches enabled, so the DMA arena has to be cleaned to
  // the point of coherency before the controller reads it, and invalidated before we read
  // what the controller wrote.
  Address = ((UINTN)Cpu) & ~(UINTN)63U;
  End     = ((UINTN)Cpu) + Bytes;
  for (; Address < End; Address += 64U) {
    if (Direction == DWC3_TO_DEVICE) {
      __asm__ volatile ("dc cvac, %0" : : "r" (Address) : "memory");
    } else {
      __asm__ volatile ("dc ivac, %0" : : "r" (Address) : "memory");
    }
  }

  __asm__ volatile ("dsb sy" : : : "memory");
}

STATIC
VOID
UsbBarrier (
  IN VOID  *Cookie
  )
{
  __asm__ volatile ("dsb sy" : : : "memory");
}

STATIC
VOID
UsbTrace (
  IN VOID               *Cookie,
  IN enum dwc3_trace    Event,
  IN UINT32             A,
  IN UINT32             B
  )
{
  DEBUG ((DEBUG_ERROR, "M2582Usb: dwc3 trace %u a=%08x b=%08x\n", (UINT32)Event, A, B));
}

STATIC CONST struct dwc3_platform  mUsbPlatform = {
  NULL,
  UsbRead32,
  UsbWrite32,
  UsbDelayUs,
  UsbDmaSync,
  UsbBarrier,
  UsbTrace
};

/**
  Poll the controller and echo anything the host sends, so a terminal on the host both
  proves that bulk transfers work and gives a way to type at the firmware.
**/
STATIC
VOID
UsbPump (
  VOID
  )
{
  STATIC CONST CHAR8  Banner[] = "\r\nM2582 UEFI USB CDC-ACM ready\r\n";
  UINT8               Buffer[64];
  UINTN               Got;
  struct dwc3_snapshot  Snap;

  if (mUsbDev == NULL) {
    return;
  }

  (VOID)dwc3_poll (mUsbDev, 64);

  // Echo, so a terminal on the host proves both directions work.
  for (;;) {
    Got = dwc3_read (mUsbDev, Buffer, sizeof (Buffer));
    if (Got == 0) {
      break;
    }

    (VOID)dwc3_queue (mUsbDev, Buffer, Got);
  }

  //
  // Nothing is transmitted until the host opens the port and asserts DTR, so the greeting
  // is queued on the rising edge rather than once at start-up. A heartbeat keeps the
  // channel observably alive afterwards.
  //
  dwc3_snapshot (mUsbDev, &Snap);
  mUsbTicks++;
  if (Snap.dtr != 0 && !mUsbWasDtr) {
    (VOID)dwc3_queue (mUsbDev, Banner, sizeof (Banner) - 1);
  }

  mUsbWasDtr = Snap.dtr != 0;

  if ((Snap.dtr != 0) && ((mUsbTicks % 3000U) == 0U) && (dwc3_queued (mUsbDev) == 0)) {
    CHAR8  Line[48];
    UINTN  Length;

    Length = AsciiSPrint (Line, sizeof (Line), "alive %u\r\n", mUsbBeat++);
    (VOID)dwc3_queue (mUsbDev, Line, Length);
  }
}

STATIC
VOID
EFIAPI
UsbPollTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UsbPump ();
}

STATIC
VOID
EFIAPI
UsbExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  struct dwc3  *Dev;
  INT32        Result;
  UINT32       Pending;

  Dev     = mUsbDev;
  mUsbDev = NULL;
  if (Dev == NULL) {
    return;
  }

  // Leave the clocks, PHY and VBUS live. XNU requires a halted controller
  // before reprogramming the inherited DMA context bank.
  Result = dwc3_stop (Dev);
  if (Result != 0) {
    DEBUG ((DEBUG_ERROR, "M2582Usb: DMA stop at ExitBootServices failed: %d\n", Result));
    return;
  }

  // dwc3_init clears all rings, then enables only ring 0. The inherited DMA
  // checks in XNU require zero ring size and zero pending events.
  MmioWrite32 (M2582_DWC3_BASE + DWC3_GEVNTSIZ (0), BIT31);
  Pending = MmioRead32 (M2582_DWC3_BASE + DWC3_GEVNTCOUNT (0)) & DWC3_GEVNTCOUNT_MASK;
  MmioWrite32 (M2582_DWC3_BASE + DWC3_GEVNTCOUNT (0), Pending);
  MmioWrite32 (M2582_DWC3_BASE + DWC3_GEVNTADRLO (0), 0);
  MmioWrite32 (M2582_DWC3_BASE + DWC3_GEVNTADRHI (0), 0);
  UsbBarrier (NULL);
}

EFI_STATUS
EFIAPI
M2582UsbSerialDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                Status;
  EFI_EVENT                 ExitEvent;
  EFI_PHYSICAL_ADDRESS      DmaAddress;
  struct dwc3_identity      Identity;
  VOID                      *Context;
  VOID                      *Dma;
  UINTN                     ContextBytes;

  Status = M2582UsbColdStart ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "M2582Usb: cold start failed %r\n", Status));
    return Status;
  }

  ContextBytes = dwc3_context_bytes ();
  Context      = AllocateZeroPool (ContextBytes);
  if (Context == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  UsbExitBootServices,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &ExitEvent
                  );
  if (EFI_ERROR (Status)) {
    FreePool (Context);
    return Status;
  }

  Status = gBS->CreateEvent (
                  EVT_TIMER | EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  UsbPollTimer,
                  NULL,
                  &mUsbPollEvent
                  );
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (ExitEvent);
    FreePool (Context);
    return Status;
  }

  // Boot-services pages can be reused after exit. Keep the arena reserved
  // even if a transfer cannot be stopped or the controller fails to halt.
  Status = gBS->AllocatePages (
                  AllocateAnyPages,
                  EfiReservedMemoryType,
                  EFI_SIZE_TO_PAGES (DWC3_DMA_BYTES),
                  &DmaAddress
                  );
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mUsbPollEvent);
    gBS->CloseEvent (ExitEvent);
    FreePool (Context);
    return Status;
  }

  Dma = (VOID *)(UINTN)DmaAddress;
  ZeroMem (Dma, DWC3_DMA_BYTES);

  Identity.vid          = 0x1209;
  Identity.pid          = 0x316D;
  Identity.manufacturer = "UniXNU";
  Identity.product      = "Meizu 22 XNU Debug";
  Identity.serial       = "M2582XNU";

  DEBUG ((DEBUG_ERROR,
    "M2582Usb: gsnpsid=%08x hwparams1=%08x hwparams3=%08x dma=%08x ctx=%u\n",
    MmioRead32 (M2582_DWC3_BASE + 0xC120U),
    MmioRead32 (M2582_DWC3_BASE + 0xC144U),
    MmioRead32 (M2582_DWC3_BASE + 0xC14CU),
    (UINT32)(UINTN)Dma,
    (UINT32)ContextBytes));

  // The USB SMMU leaves this stream on its inherited bypass route (see QcomXnuUsbDebug's
  // QUD_INHERITED_ROUTE), so the device address of the arena is its physical address.
  Status = (EFI_STATUS)dwc3_init (
                          Context,
                          ContextBytes,
                          &mUsbPlatform,
                          &Identity,
                          Dma,
                          (UINT64)(UINTN)Dma,
                          DWC3_DMA_BYTES
                          );
  if (Status != 0) {
    DEBUG ((DEBUG_ERROR, "M2582Usb: dwc3_init -> %d\n", (INT32)Status));
    gBS->CloseEvent (mUsbPollEvent);
    gBS->CloseEvent (ExitEvent);
    FreePool (Context);
    return EFI_DEVICE_ERROR;
  }

  Status = (EFI_STATUS)dwc3_start ((struct dwc3 *)Context);
  if (Status != 0) {
    DEBUG ((DEBUG_ERROR, "M2582Usb: dwc3_start -> %d\n", (INT32)Status));
    gBS->CloseEvent (mUsbPollEvent);
    gBS->CloseEvent (ExitEvent);
    FreePool (Context);
    return EFI_DEVICE_ERROR;
  }

  mUsbDev = (struct dwc3 *)Context;
  UsbPump ();

  //
  // Service the enumeration window synchronously. The host resets the port and asks for the
  // device descriptor immediately after RunStop goes high, so the first second has to be
  // polled without relying on timer events (they only run once TPL drops back to CALLBACK).
  //
  {
    UINTN            Round;
    struct dwc3_snapshot  Snap;

    for (Round = 0; Round < 1000U; Round++) {
      UsbPump ();
      MicroSecondDelay (1000);
    }

    dwc3_snapshot (mUsbDev, &Snap);
    DEBUG ((DEBUG_ERROR,
      "M2582Usb: 1s self-test events=%u cmds=%u last=%08x dsts=%08x dctl=%08x "
      "cfg=%u evtcnt=%u gevnt=%08x\\n",
      Snap.events, Snap.commands, Snap.last_event, Snap.dsts, Snap.dctl,
      Snap.configured, Snap.event_count,
      MmioRead32 (M2582_DWC3_BASE + 0xC40CU)));

    // SMMU view: is stream 0x40 routed to CB3, and is CB3 enabled at all?
    {
      UINT32  Idr1   = MmioRead32 (0x15000000ULL + 0x24U);
      UINT32  Pages  = 2U << ((Idr1 >> 28) & 7U);
      UINT64  Cb     = 0x15000000ULL + ((UINT64)Pages + 3ULL) * 0x1000ULL;

      DEBUG ((DEBUG_ERROR,
        "M2582Usb: smmu idr0=%08x idr1=%08x smr3=%08x s2cr3=%08x cbar3=%08x sctlr=%08x ttbr0=%016lx\\n",
        MmioRead32 (0x15000000ULL),
        Idr1,
        MmioRead32 (0x15000000ULL + 0x800U + 12U),
        MmioRead32 (0x15000000ULL + 0xC00U + 12U),
        MmioRead32 (0x15000000ULL + 0x1000U + 12U),
        MmioRead32 (Cb + 0x00U),
        (UINT64)MmioRead64 (Cb + 0x20U)));
    }
  }

  // Keep the console alive for as long as the firmware runs.
  Status = gBS->SetTimer (mUsbPollEvent, TimerPeriodic, 10000);  // 1 ms in 100 ns units
  if (EFI_ERROR (Status)) {
    // Keep the exit notification registered even when polling cannot start.
    gBS->CloseEvent (mUsbPollEvent);
    DEBUG ((DEBUG_ERROR, "M2582Usb: CDC-ACM polling failed: %r\n", Status));
    return EFI_SUCCESS;
  }

  DEBUG ((DEBUG_INFO, "M2582Usb: CDC-ACM up, polling every 1 ms\n"));
  return EFI_SUCCESS;
}
