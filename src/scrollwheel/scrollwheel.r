/* os9lives -- Scroll Wheel: the INIT, loaded into the system heap and locked
 * (the code detaches itself to stay resident). */
#include "Retro68.r"
#include "MacTypes.r"

type 'INIT' {
	RETRO68_CODE_TYPE
};

resource 'INIT' (128, sysheap, locked) {
	dontBreakAtEntry, $$read("SCROLLWHEEL_FLT");
};

resource 'vers' (1) {
	0x01, 0x20, release, 0x00, verUS, "1.2",
	"1.2, os9lives: the mouse wheel clicks scroll arrows"
};
