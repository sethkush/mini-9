/* os9lives -- the Cinema HD Display driver's resources: the 'cfrg' naming the
 * PEF in the data fork, as every disk-based driver fragment needs. */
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
		"OS9LivesCinemaHD"
	}
};

resource 'vers' (1) {
	0x01, 0x00, release, 0x00, verUS, "1.0",
	"1.0, os9lives: Apple Cinema HD Display brightness over USB"
};
