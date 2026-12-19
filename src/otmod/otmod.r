/* os9lives -- resource fork for the Open Transport module
 *
 * This file exists because of a measured result, not a preference.
 *
 * `OpenTransportKernel.h` says a PCI card driver is "both an NDRV and an OT
 * STREAMS driver: same file". That is how Apple's AirPort Driver is built --
 * one file of type 'ndrv' whose cfrg holds OTModl$radio alongside the rest. We
 * built it that way, and Open Transport could not load the module: with a port
 * registered, OTOpenEndpoint("bcmwl") returned -3201, which is
 * E2OSStatus(ENOENT) -- the Code Fragment Manager had no such fragment.
 *
 * Adding the 'ndrv' libKind extension that the AirPort driver carries did not
 * change it. Repackaging the identical PEF as a file of type 'shlb' did: the
 * open then reached the driver and hung waiting for the DLPI reply our stub
 * never sends, which is exactly what a successful load looks like from outside.
 *
 * So the fragments of an Extensions file of type 'ndrv' are not registered with
 * CFM under their names, and a 'shlb' file's are. Apple's other wireless-ish
 * example, "Apple Enet DLPI Support", is a 'shlb' for precisely this reason and
 * keeps its NDRV in a separate file. This follows that packaging.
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
			kImportLibraryCFrag,
			kDataForkCFragLocator,
			kZeroOffset,
			kWholeFork,
			/* kOTModulePrefix + the port's fModuleName, which the scanner
			 * registers as "radio". OT composes this name itself; if the two
			 * ever disagree the symptom is the ENOENT above. */
			"OTModl$radio",

			/* libKind matching the container, as Apple Enet DLPI Support does
			 * for OTModl$USBEnet. */
			'shlb',
			"",
			"",
			"",
			"radio"
		}
	}
};
