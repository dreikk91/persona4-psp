/* KUBridge import stub for kuKernelCall (NID from pspdev/psp-cfw-sdk src/KUBridge/KUBridge.S).
 * Under OFW or PPSSPP without ARK, the import stays unlinked; the probe checks before calling. */
	.set noreorder

#include "pspimport.s"

	IMPORT_START "KUBridge",0x40090000
	IMPORT_FUNC  "KUBridge",0x9060F69D,kuKernelCall
