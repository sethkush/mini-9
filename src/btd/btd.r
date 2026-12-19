/* os9lives -- resources for os9lives Bluetooth, a background-only extension. */
#include "Processes.r"
#include "CodeFragments.r"
#include "MacTypes.r"

resource 'cfrg' (0) {
	{
		kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
		kDefaultStackSize, kNoAppSubFolder,
		kApplicationCFrag, kDataForkCFragLocator, kZeroOffset, kCFragGoesToEOF,
		"os9lives Bluetooth"
	}
};

resource 'SIZE' (-1) {
	reserved, ignoreSuspendResumeEvents, reserved, canBackground,
	needsActivateOnFGSwitch, onlyBackground, dontGetFrontClicks,
	ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
	onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
	reserved, reserved, reserved,
	640 * 1024, 640 * 1024
};

resource 'vers' (1) {
	0x01, 0x00, development, 0x01, verUS, "1.0d1",
	"1.0d1, os9lives: Bluetooth mouse and keyboard"
};

/* .BtMic, the headset's sound input driver (src/btmic), installed at startup. */
data 'BtMc' (128, "Bluetooth Headset driver") { $$read("BTMIC_PEF") };
