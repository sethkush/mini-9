/* os9lives -- the Brightness control strip module's resources. A native
 * module: Control Strip loads the fragment named here and calls its main entry. */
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
		"os9lives Brightness Strip"
	}
};

resource 'vers' (1) {
	0x01, 0x00, release, 0x00, verUS, "1.0",
	"1.0, os9lives: Cinema HD Display brightness in the Control Strip"
};
