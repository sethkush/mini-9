/* os9lives -- resources for Startup Chime Volume, a background-only extension. */
#include "Processes.r"
#include "CodeFragments.r"
#include "MacTypes.r"

resource 'cfrg' (0) {
	{
		kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
		kDefaultStackSize, kNoAppSubFolder,
		kApplicationCFrag, kDataForkCFragLocator, kZeroOffset, kCFragGoesToEOF,
		"Startup Chime Volume"
	}
};

resource 'SIZE' (-1) {
	reserved, ignoreSuspendResumeEvents, reserved, canBackground,
	needsActivateOnFGSwitch, onlyBackground, dontGetFrontClicks,
	ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
	onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
	reserved, reserved, reserved,
	96 * 1024, 96 * 1024
};

resource 'vers' (1) {
	0x01, 0x00, release, 0x00, verUS, "1.0",
	"1.0, os9lives: the startup chime follows Mac OS 9's volume"
};
