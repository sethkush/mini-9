/* os9lives -- resources for the Bluetooth control panel. */
#include "Processes.r"
#include "CodeFragments.r"
#include "MacTypes.r"
#include "ControlDefinitions.r"
#include "Finder.r"

resource 'cfrg' (0) {
	{
		kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
		kDefaultStackSize, kNoAppSubFolder,
		kApplicationCFrag, kDataForkCFragLocator, kZeroOffset, kCFragGoesToEOF,
		"Bluetooth"
	}
};

resource 'SIZE' (-1) {
	reserved, acceptSuspendResumeEvents, reserved, canBackground,
	doesActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
	ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
	onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
	reserved, reserved, reserved,
	640 * 1024, 512 * 1024
};

resource 'vers' (1) {
	0x01, 0x00, release, 0x00, verUS, "1.0",
	"1.0, os9lives: Bluetooth for Mac OS 9"
};

/* The tabs, in order: Devices, Settings. */
resource 'tab#' (128) {
	versionZero {
		{
			0, "Devices";
			0, "Settings"
		}
	}
};

/* The Finder's side: a control panel ('APPC'), its own icon. */
data 'o9bp' (0, "Owner resource") { $"00" };

resource 'FREF' (128) { 'APPC', 0, "" };

resource 'BNDL' (128) {
	'o9bp', 0,
	{
		'ICN#', { 0, 128 },
		'FREF', { 0, 128 }
	}
};

#include "btpanel-icons.r"
