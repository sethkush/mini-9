/* os9lives -- WirelessAPI's resources: the 'cfrg' that names the fragment
 * (the AirPort application imports "WirelessAPI", current version 2). */
#include "CodeFragments.r"
#include "MacTypes.r"

resource 'cfrg' (0) {
	{
		kPowerPCCFragArch,
		kIsCompleteCFrag,
		0x00000002,             /* current version */
		0x00000000,             /* oldest definition version still served */
		kDefaultStackSize,
		kNoAppSubFolder,
		kImportLibraryCFrag,
		kDataForkCFragLocator,
		kZeroOffset,
		kWholeFork,
		"WirelessAPI",

		/* The same code again as Open Transport's configuration helper for
		 * the port our scanner registers (fResourceInfo "radio"). */
		kPowerPCCFragArch,
		kIsCompleteCFrag,
		0x00000002,             /* the container's version, as above */
		0x00000000,
		kDefaultStackSize,
		kNoAppSubFolder,
		kImportLibraryCFrag,
		kDataForkCFragLocator,
		kZeroOffset,
		kWholeFork,
		"OTPortCfg$radio"
	}
};

resource 'vers' (1) {
	0x01, 0x00, development, 0x01, verUS, "1.0d1",
	"1.0d1, os9lives: AirPort for the AirPort Extreme card (BCM4306)"
};

/* Software Base Station texts the AirPort application loads from us
 * (docs/airport-re/swbs.md): our own words, index for index. */
resource 'STR ' (151) { "AirPort AP Configuration" };   /* the gateway's file */
resource 'STR ' (153) { "AirPort AP" };

resource 'STR#' (8102) { {
	"AirPort Software Base Station";
	"Software Base Station: On";
	"Software Base Station: Off";
	"Turn Software Base Station On";
	"Turn Software Base Station Off";
	"Becoming a software base station stops whatever this Mac is doing over AirPort now.";
	"Turning the software base station off disconnects every computer using it.";
	"Software Base Station Not Set Up";
	"Start";
	"Stop";
	"Click Start to make this Mac an AirPort base station, sharing its current TCP/IP connection.";
	"Click Stop to stop being a base station.";
	"The software base station is not set up yet. Set it up with the settings below and on the other tabs.";
	"AirPort is off. Turn AirPort on, then start the software base station."
} };

resource 'STR#' (8103) { {
	"The software base station is not set up yet. Set it up in the AirPort application first.";
	"The software base station needs the \"AirPort AP\" gateway in the Extensions folder (or Extensions (Disabled)). Install it from the AirPort software and try again.";
	"This Mac's TCP/IP uses Remote Access, which this software base station does not share. Connect TCP/IP over Ethernet and try again.";
	"The software base station cannot share an America Online connection.";
	"The software base station cannot share a CompuServe connection.";
	"This Mac's TCP/IP uses Remote Access, which this software base station does not share. Connect TCP/IP over Ethernet and try again.";
	"TCP/IP is using AirPort, so there is nothing for the base station to share. In the TCP/IP control panel, connect via Ethernet, then try again."
} };
