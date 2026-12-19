/* os9lives -- the AirPort control strip module's resources. A native module:
 * Control Strip loads the fragment named here and calls its main entry. */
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
		"os9lives AirPort Strip"
	}
};

resource 'vers' (1) {
	0x01, 0x00, development, 0x01, verUS, "1.0d1",
	"1.0d1, os9lives: AirPort in the Control Strip"
};
