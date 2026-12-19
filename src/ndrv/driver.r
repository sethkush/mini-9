/* os9lives -- resource fork for the BCM43xx native driver
 *
 * A PEF in a file of type 'ndrv' is NOT enough to be a disk-based native
 * driver. This was established the hard way: the driver was installed with a
 * correct data fork and file type, and the Mac OS driver loader ignored it
 * completely -- it never appeared in the "Devices" node's
 * ExtFolderDriversDetailed property, which is the loader's own record of the
 * drivers it found in the Extensions folder.
 *
 * Every real 'ndrv' file on an OS 9 install has a resource fork; ours was the
 * only one with an empty one. What the loader needs is a 'cfrg' resource
 * telling the Code Fragment Manager that the data fork holds a code fragment.
 *
 * The field values below are not guessed. They were read back out of Apple's
 * and third-party shipping drivers ("Apple Enet", "AirPort Driver",
 * "Nomad II USB Driver", "iPod FireWire Enabler"), all of which use:
 *
 *     arch  = pwpc
 *     usage = 0  (kImportLibraryCFrag)   <- NOT kDropInAdditionCFrag
 *     where = 1  (kDataForkCFragLocator)
 *     offset = 0, length = 0 (kWholeFork) for a single-fragment file
 *
 * kImportLibraryCFrag is counter-intuitive for something that is not a library,
 * but it is what shipping drivers do, and the driver loader -- not the
 * application launcher -- is what consumes this.
 */

#include "CodeFragments.r"

resource 'cfrg' (0) {
	{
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
		/* Just the driver's own name now.
		 *
		 * This fragment used to be called "OTModl$bcmwl", on the reading of
		 * OpenTransportKernel.h -- and of Apple's AirPort Driver -- that a PCI
		 * driver is one file that is both an NDRV and an OT module. Open
		 * Transport could never load it from here: see src/otmod/otmod.r for
		 * the experiment that showed why, and where the OT module lives now.
		 * Keeping the OTModl$ name on a fragment OT cannot reach would only be
		 * a second fragment competing for the name. */
		"BCM43xxDriver"
	}
};
