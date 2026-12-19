/*
 *  MacMiniAudioFix.r  —  v3.1
 *  Rez source for Mini Sound Enabler extension.
 */

#include "Types.r"
#include "SysTypes.r"

resource 'vers' (1) {
    0x03, 0x10, release, 0x00, verUS,
    "3.1",
    "3.1 - Mini Sound Enabler"
};

resource 'vers' (2) {
    0x03, 0x10, release, 0x00, verUS,
    "3.1",
    "Speaker/headphone switching, alerts, volume"
};

resource 'STR ' (-16482, "Extension Description") {
    "Mini Sound Enabler 3.1 - Speaker/headphone "
    "switching, alert sounds and volume for Mac Mini G4."
};

resource 'STR ' (-16396, "Extension Name") {
    "Mini Sound Enabler"
};

/* Icons 128 (working), 129 (failed) and 130 (fallback fix only):
   ICN#, icl4, icl8 and the small ics# family: the puzzle-piece tile of
   Mac OS 9's Open Transport icon with a speaker drawn on it, made by
   Retro68/make_icons.py, which writes Icons.r. */
#include "Icons.r"

resource 'FREF' (128) {
    'INIT', 0, ""
};

resource 'BNDL' (128) {
    'MmAf', 0,
    { 'ICN#', { 0, 128 },
      'FREF', { 0, 128 } }
};

type 'MmAf' as 'STR ';
resource 'MmAf' (0) {
    "Mini Sound Enabler"
};
