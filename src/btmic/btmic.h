/* os9lives -- the Bluetooth headset microphone: the block btd and the
 * sound input driver (.BtMic, src/btmic/driver.c) share.
 *
 * btd makes it in the system heap and publishes it as Gestalt 'btMc'.
 * btd writes the headset's samples (8 kHz, 16-bit, mono) into the ring and
 * advances head; the driver reads from tail. The driver sets want while the
 * Sound Input Manager has the device open for recording; btd calls the
 * headset then (a Read sets want too), says so in up, and hangs up a little
 * after want goes or activity stops moving. */
#ifndef BTMIC_H
#define BTMIC_H

#include <stdint.h>

enum { kBtMicMagic = 0x62744D63 /* 'btMc' */, kBtMicVersion = 1, kBtMicRing = 16384 };

typedef struct {
	uint32_t magic, version;
	volatile uint32_t want;          /* driver: 1 while open for recording */
	volatile uint32_t up;            /* btd: 1 while the headset's voice is coming */
	volatile uint32_t head;          /* btd: samples written */
	volatile uint32_t tail;          /* driver: samples taken */
	volatile uint32_t calls;         /* btd: voice links opened (so the driver can tell a new one) */
	volatile uint32_t gone;          /* btd: no longer chosen, but still open (signed out when closed) */
	volatile uint32_t activity;      /* driver: bumped every tick a recording runs */
	volatile uint32_t inits, closes, reads;   /* driver: what the Sound Input Manager sent (for testing) */
	volatile uint32_t readHead, endHead, endTail;   /* driver: head at the last Read, head and tail as it completed */
	volatile uint32_t traceN;        /* driver: the last 32 Status ('S') and Control ('C') calls: */
	uint32_t trace[32][2];           /*   { selector, kind << 24 | (result & 0xFFFFFF) } */
	unsigned char name[32];          /* btd: the name it is signed in under (Pascal) */
	int16_t  ring[kBtMicRing];
} BtMic;

#endif
