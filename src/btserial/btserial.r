/* os9lives -- "Bluetooth Serial", the extension: its resources.
 *
 *   'INIT' 128  the startup code (init.c), an accelerated code resource:
 *               routine descriptor + PEF, made by scripts/accel-rsrc.py
 *   'BtSD' 128  the .BtIn driver, a PEF that init.c installs from memory
 *   'BtSD' 129  the .BtOut driver
 *   'ICN#' 128  the Bluetooth icon: the Finder's, and the CRM record's
 *
 * BTSERIAL_INIT, BTSERIAL_IN and BTSERIAL_OUT are replaced with paths by the
 * Makefile, as src/scrollwheel does: $$read takes a literal. */
#include "MacTypes.r"
#include "Finder.r"

data 'INIT' (128, sysheap, locked) { $$read("BTSERIAL_INIT") };
data 'BtSD' (128, "Bluetooth Serial In", sysheap) { $$read("BTSERIAL_IN") };
data 'BtSD' (129, "Bluetooth Serial Out", sysheap) { $$read("BTSERIAL_OUT") };

resource 'vers' (1) {
	0x01, 0x00, development, 0x01, verUS, "1.0d1",
	"1.0d1, os9lives: a Bluetooth serial port"
};

data 'o9bs' (0, "Owner resource") { $"00" };

resource 'FREF' (128) { 'INIT', 0, "" };

resource 'BNDL' (128) {
	'o9bs', 0,
	{
		'ICN#', { 0, 128 },
		'FREF', { 0, 128 }
	}
};

#include "BTSERIAL_ICONS"
