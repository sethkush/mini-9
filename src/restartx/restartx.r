/* os9lives -- resources for Restart in Mac OS X. */
#include "Processes.r"
#include "CodeFragments.r"
#include "MacTypes.r"

resource 'cfrg' (0) {
	{
		kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
		kDefaultStackSize, kNoAppSubFolder,
		kApplicationCFrag, kDataForkCFragLocator, kZeroOffset, kCFragGoesToEOF,
		"Restart in Mac OS X"
	}
};

resource 'SIZE' (-1) {
	reserved, acceptSuspendResumeEvents, reserved, canBackground,
	doesActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
	ignoreChildDiedEvents, is32BitCompatible, isHighLevelEventAware,
	onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
	reserved, reserved, reserved,
	512 * 1024, 384 * 1024
};

/* The Finder's side: the signature, the bundle, and the icon family
 * (generated from the Aqua Apple in Tiger's loginwindow MacOSX.tif into
 * build/restartx-icons.r -- Apple's artwork, so not kept in the repository). */
#include "Finder.r"

data 'o9rx' (0, "Owner resource") { $"00" };

resource 'FREF' (128) { 'APPL', 0, "" };

resource 'BNDL' (128) {
	'o9rx', 0,
	{
		'ICN#', { 0, 128 },
		'FREF', { 0, 128 }
	}
};

#include "restartx-icons.r"
