/* os9lives -- resources for the harness application.
 *
 * Not Retro68's stock RetroPPCAPPL.r: that one says the application cannot run
 * in the background and does not understand Apple events. This one must do both.
 * It has to answer while the Finder is in front, and the Finder cannot restart
 * the Mac cleanly unless it can ask us to quit. */

#include "Processes.r"
#include "CodeFragments.r"

resource 'cfrg' (0) {
	{
		kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
		kDefaultStackSize, kNoAppSubFolder,
		kApplicationCFrag, kDataForkCFragLocator, kZeroOffset, kCFragGoesToEOF,
		"os9lives-harness"
	}
};

resource 'SIZE' (-1) {
	reserved,
	ignoreSuspendResumeEvents,
	reserved,
	canBackground,
	needsActivateOnFGSwitch,
	backgroundAndForeground,
	dontGetFrontClicks,
	ignoreChildDiedEvents,
	is32BitCompatible,
	isHighLevelEventAware,
	onlyLocalHLEvents,
	notStationeryAware,
	dontUseTextEditServices,
	reserved,
	reserved,
	reserved,
	4096 * 1024,
	3072 * 1024
};
