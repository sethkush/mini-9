/* os9lives -- "Bluetooth PAN": three fragments in one file, as Apple's
 * "Apple Enet DLPI Support" carries its USB Ethernet port: the port scanner
 * (found by its 'otan' / OTKrnl$pScnr extension, see src/scanner/scanner.r),
 * the port's module OTModl$btpan, and its configuration helper
 * OTPortCfg$btpan. The data fork is the three PEFs one after another; the
 * offsets and lengths come from the build (-d). */
#define cfrg_RezTemplateVersion 1
#include "CodeFragments.r"
#include "MacTypes.r"
#include "btpan-offsets.h"          /* written by scripts/catpef.py */

resource 'cfrg' (0) {
	{
		extendedEntry {
			kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
			kDefaultStackSize, kNoAppSubFolder, kImportLibraryCFrag,
			kDataForkCFragLocator, SCAN_OFF, SCAN_LEN,
			"OTKrnl$btpanPortScanner",
			'otan', "OTKrnl$pScnr", "", "", "os9lives Bluetooth PAN OTPortScanner"
		},
		extendedEntry {
			kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
			kDefaultStackSize, kNoAppSubFolder, kImportLibraryCFrag,
			kDataForkCFragLocator, MOD_OFF, MOD_LEN,
			"OTModl$btpan",
			'shlb', "", "", "", "btpan"
		},
		regularEntry {
			kPowerPCCFragArch, kIsCompleteCFrag, kNoVersionNum, kNoVersionNum,
			kDefaultStackSize, kNoAppSubFolder, kImportLibraryCFrag,
			kDataForkCFragLocator, CFG_OFF, CFG_LEN,
			"OTPortCfg$btpan"
		}
	}
};

resource 'vers' (1) {
	0x01, 0x00, development, 0x01, verUS, "1.0d1",
	"1.0d1, os9lives: Bluetooth PAN, a network port for TCP/IP"
};
