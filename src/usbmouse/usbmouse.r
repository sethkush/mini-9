/* os9lives -- the USB mouse driver's resources. Like every disk-based driver
 * fragment, it needs a 'cfrg' naming the PEF in the data fork (see
 * src/ndrv/driver.r). */
#include "CodeFragments.r"
#include "MacTypes.r"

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
		"OS9LivesUSBMouse"
	}
};

resource 'vers' (1) {
	0x01, 0x00, release, 0x00, verUS, "1.0",
	"1.0, os9lives USB mouse (Gtech): right button = control-click"
};
