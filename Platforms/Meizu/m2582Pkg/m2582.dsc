##
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = m2582
  PLATFORM_GUID                  = 6C1D2E4A-9B37-4F58-8A21-3D5E7C9B0F42
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/m2582Pkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = m2582Pkg/m2582.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0

  #
  # 0 = Mu drivers only. The previous stage's display keeps scanning out, so
  #     the boot manager is visible without any vendor hardware driver.
  # 1 = also load the stock vendor hardware drivers (SMEM, clocks, RPMh, UFS,
  #     USB, charger, ...). Their initialization currently blanks the panel.
  #
  M2582_VENDOR_HW                = 0
!ifndef M2582_BOOT_GUARD
  DEFINE M2582_BOOT_GUARD         = 0
!endif

  #
  # BonitoPkg (the SM8735 platform package) does not branch on SOC_TYPE, but
  # QcomPkg.dsc.inc expects the symbol; 0 keeps the generic path.
  #
  SOC_TYPE                       = 0

!include BonitoPkg/BonitoPkg.dsc.inc

!if ($(USE_CUSTOM_DISPLAY_DRIVER) == 1) && ($(M2582_VENDOR_HW) == 0)
  !error The stock DisplayDxe chain needs M2582_VENDOR_HW = 1
!endif

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA760D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Meizu"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Meizu 22"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"m2582"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"Meizu_22_m2582"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"Meizu 22"

  #
  # Simple Frame Buffer
  #
  # [measured] The M2582 panel (vtdr6130a) is 1200x2670. Without this the DEBUG
  # frame-buffer log draws nothing after SEC clears "Display Reserved", leaving a
  # black screen. ABL's scan-out stride is assumed equal to the width (4800 B);
  # the mainline driver confirms width*4, and this stays unverified until the
  # first firmware boot.
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1200
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2670
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32
  # [measured 2026-11-29] 4, raised from 2 because the log was too small to read in a photo of the
  # panel. This is FB_SCALE in FrameBufferSerialPortLib, and the kernel's printf goes through that
  # library, so it governs the boot log and the panic text alike. DarwinBoot's own diagnostic renderer
  # draws the same lines at Scale 4 (DarwinBoot.c DiagDraw), which is why at 2 the text looked doubled:
  # two renderers, two cell sizes. At 4 the two cell sizes coincide (24 px wide, ~56 px line).
  # 1200x2670 at 24x56 gives 50 columns and about 47 lines; the log wraps, so the newest lines show.
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferFontScale|4
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferDelay|0

!if $(TARGET) == DEBUG
  gAdvLoggerPkgTokenSpaceGuid.PcdAdvancedLoggerPages|32
  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDeviceModel|"m2582"
  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDebugLevel|0x80000000
!endif

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"
!if $(M2582_VENDOR_HW) == 0
  # Intermittent stall right after "MMU: enabled" (int-103 photos): PlatformPeim scanned the stock UEFI's leftover FD window and
  # called into its scheduler protocol. Without the stock vendor drivers nothing reads those HOBs.
  gQcomPkgTokenSpaceGuid.PcdBuildXblHobs|FALSE
!endif

[LibraryClasses]
!if $(TARGET) == DEBUG
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf
  AdvancedLoggerAccessLib|AdvLoggerPkg/Library/AdvancedLoggerAccessLib/AdvancedLoggerAccessLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLibNull/AdvancedLoggerHdwPortLibNull.inf
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  QrEncoderLib|MsGraphicsPkg/Library/QrEncoderLib/QrEncoderLib.inf
!endif
!if $(M2582_BOOT_GUARD) == 1
  PlatformSecLib|m2582Pkg/Library/M2582PlatformSecLib/M2582PlatformSecLib.inf
!endif
  #
  # Memory Libraries
  #
  MemoryMapLib|m2582Pkg/Library/MemoryMapLib/MemoryMapLib.inf
!if $(M2582_VENDOR_HW) == 0
!if $(M2582_BOOT_GUARD) == 0
  PlatformSecLib|m2582Pkg/Library/PlatformSecLib/PlatformSecLib.inf
!endif
!endif

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|m2582Pkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf

[Components]
!if $(TARGET) == DEBUG
  UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
!endif
!if $(M2582_BOOT_GUARD) == 1
  m2582Pkg/Drivers/M2582BootGuardDxe/M2582BootGuardDxe.inf
!endif
  #
  # ACPI Tables
  #
  UniXNUPkg/Application/UniXNU/UniXNU.inf {
!if $(TARGET) == DEBUG
    <LibraryClasses>
      DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
!endif
  }
  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf
  m2582Pkg/Drivers/M2582DisplayDepexDxe/M2582DisplayDepexDxe.inf
  m2582Pkg/Drivers/M2582GopLogDxe/M2582GopLogDxe.inf
  m2582Pkg/Drivers/M2582BootMemoryDxe/M2582BootMemoryDxe.inf {
!if $(TARGET) == DEBUG
    <LibraryClasses>
      DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
!endif
  }
  UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf {
!if $(TARGET) == DEBUG
    <LibraryClasses>
      DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
!endif
  }
  m2582Pkg/Drivers/M2582KeyInputDxe/M2582KeyInputDxe.inf
  m2582Pkg/Drivers/M2582UfsSnapshotDxe/M2582UfsSnapshotDxe.inf {
!if $(TARGET) == DEBUG
    <LibraryClasses>
      DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
!endif
  }
  DarwinBootPkg/Driver/DarwinBoot.inf {
    <BuildOptions>
      *_CLANGPDB_AARCH64_CC_FLAGS = -D M2582_DARWIN_TEXT_CONSOLE
!if $(TARGET) == DEBUG
    <LibraryClasses>
      DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
!endif
  }

[LibraryClasses]
  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf
  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf

!if $(TARGET) == DEBUG
[LibraryClasses.common.DXE_CORE]
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.inf
!endif
