/* os9lives -- the Bluetooth settings file, "os9lives Bluetooth Settings" in
 * the Preferences folder. Written by the Bluetooth host (src/btd/btd.c); the
 * PAN port scanner (src/btpan/panscan.c) reads the trailer for the module's
 * address, because TCP/IP opens the Bluetooth port during startup, before the
 * host runs, and keeps whatever hardware address the port gave it then.
 *
 * Layout: SetHead, then nDev SetDev records, then one SetPan, then SetSer, then SetVoice. Big-endian,
 * packed as the PowerPC compiler lays these out (no padding needed). */
#ifndef OS9LIVES_BTSETTINGS_H
#define OS9LIVES_BTSETTINGS_H
#include <stdint.h>

#define kBtSettingsName ((const unsigned char *)"\pos9lives Bluetooth Settings")

typedef struct { uint32_t magic, version, power, discoverable; char name[64]; uint32_t nDev; } SetHead;  /* 'o9bs', 1 */
typedef struct { uint8_t addr[6]; uint8_t cod[3]; uint8_t pad; } SetDev;
/* The network access point (display order) and this module's address. */
typedef struct { uint32_t magic; uint8_t addr[6]; uint8_t me[6]; } SetPan;  /* 'o9bn' */
/* After SetPan (optional): the device the Bluetooth Serial port dials. */
typedef struct { uint32_t magic; uint8_t addr[6]; uint8_t pad[2]; } SetSer;  /* 'o9bR' */
/* After SetSer (optional): the headset used for sound input. */
typedef struct { uint32_t magic; uint8_t addr[6]; uint8_t pad[2]; } SetVoice;  /* 'o9bV' */

#endif
