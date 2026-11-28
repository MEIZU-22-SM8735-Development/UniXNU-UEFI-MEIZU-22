  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/EnvDxe/EnvDxe.inf
!endif

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/m2582/QcomPkg/Drivers/TzDxe/ScmDxeCompat.inf
  INF Binaries/m2582/QcomPkg/Drivers/TzDxe/TzDxeLA.inf
!endif

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf
!if $(M2582_BOOT_GUARD) == 1
  INF m2582Pkg/Drivers/M2582BootGuardDxe/M2582BootGuardDxe.inf
!endif

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/IPCCDxe/IPCCDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/GLinkDxe/GLinkDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/ProjectInfoDxe/ProjectInfoDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf
!endif

  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF m2582Pkg/Drivers/M2582BootMemoryDxe/M2582BootMemoryDxe.inf
  INF UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf
!if $(TARGET) == DEBUG
  INF UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
!endif
  INF m2582Pkg/Drivers/M2582UfsSnapshotDxe/M2582UfsSnapshotDxe.inf
  # The XNU loader is part of the firmware: a driver loaded from a volume is
  # refused by the image verification of this build.
  INF DarwinBootPkg/Driver/DarwinBoot.inf
  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
!endif
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/RscDxe/RscDxe.inf
!endif

  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF m2582Pkg/Drivers/M2582KeyInputDxe/M2582KeyInputDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

  # Headless until stock m2582 framebuffer data is available.
!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

  # USE_CUSTOM_DISPLAY_DRIVER = 1: stock m2582 display chain (board DEPEX glue,
  # unchanged vendor DisplayDxe with the N81A panel data from RAW.inc).
  # Otherwise SimpleFbDxe publishes a GOP on the frame buffer the previous
  # stage left scanning out.
!endif
!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1
  INF m2582Pkg/Drivers/M2582GopLogDxe/M2582GopLogDxe.inf
  INF m2582Pkg/Drivers/M2582DisplayDepexDxe/M2582DisplayDepexDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/DisplayDxe/DisplayDxe.inf
!else
  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
!endif

  # Headless until stock m2582 framebuffer data is available.

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/m2582/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/TsensDxe/TsensDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/LimitsDxe/LimitsDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/XhciPciEmulationDxe/XhciPciEmulationDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/XhciDxe/XhciDxe.inf
!endif

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

!if $(M2582_VENDOR_HW) == 1
  INF Binaries/m2582/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/UCDxe/UCDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/RNGDxe/RngDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/m2582/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
!endif
