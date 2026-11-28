// SPDX-License-Identifier: BSD-3-Clause
#ifndef M2582_MEMORY_MAP_H
#define M2582_MEMORY_MAP_H

// SEC calls this before constructing the MMU tables and resource HOBs.
VOID M2582PrepareMemoryMap (IN CONST VOID *Fdt);

#endif
