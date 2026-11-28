//
// Copyright (c) 2012-2013, ARM Limited. All rights reserved.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

ASM_FUNC (PlatformAssemblyInitialize)
  // The common SEC entry preserves x21-x23 through its cache setup.
  ldr   x9, =0x4D32353832524431  // M2582RD1
  cmp   x23, x9
  b.ne  1f
  adr   x9, ASM_PFX (gM2582EmbeddedPayload)
  stp   x21, x22, [x9]
1:
  ret

  .align 3
  .global ASM_PFX (gM2582EmbeddedPayload)
ASM_PFX (gM2582EmbeddedPayload):
  .quad 0, 0
