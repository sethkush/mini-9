/* os9lives -- resource fork for the Open Transport port scanner
 *
 * The important part of this file is the cfrg *extension*, not the fragment
 * name. How OT discovers a port scanner was read straight out of Apple's
 * "Apple Enet DLPI Support": its scanner fragment is named
 * OTKrnl$USBOTPortScanner, which matches no constant in any header, but it
 * carries a cfrg extension (kind 0x30ee) whose bytes are
 *
 *     'otan'  "OTKrnl$pScnr"  ""  ""  "USB/Enet OTPortScanner"
 *
 * that is, libKind = kOTCFMClass ('otan', from OpenTransport.h) and
 * interfaceID = kOTPortScannerInterfaceID (kOTKernelPrefix "pScnr", from
 * OpenTransportKernel.h -- which says this is "what you need to add to your
 * export file for the interfaceID = clause"). So the interfaceID is the
 * declaration OT keys on; the fragment name is only convention, and we follow
 * the convention anyway.
 *
 * Emitting the extension needs the extended cfrg entry, which Rez only offers
 * when cfrg_RezTemplateVersion is 1 -- hence the #define before the #include,
 * which must stay in that order.
 */

#define cfrg_RezTemplateVersion 1
#include "CodeFragments.r"

resource 'cfrg' (0) {
	{
		extendedEntry {
			kPowerPCCFragArch,
			kIsCompleteCFrag,
			kNoVersionNum,
			kNoVersionNum,
			kDefaultStackSize,
			kNoAppSubFolder,
			/* Same counter-intuitive usage as the driver: shipping drivers and
			 * Apple's own scanner both use kImportLibraryCFrag. */
			kImportLibraryCFrag,
			kDataForkCFragLocator,
			kZeroOffset,
			kWholeFork,
			"OTKrnl$bcmwlPortScanner",

			/* libKind, then the four qualifier strings. Apple's uses the first
			 * for the interface ID and the last for a human-readable name,
			 * leaving the middle two empty. */
			'otan',
			"OTKrnl$pScnr",
			"",
			"",
			"os9lives BCM43xx OTPortScanner"
		}
	}
};
