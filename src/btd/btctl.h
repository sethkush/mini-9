/*
 * os9lives -- the Bluetooth host's control block (Gestalt 'btCt'), shared by
 * the host (src/btd), the Control Strip module and the control panel.
 */
#ifndef BTCTL_H
#define BTCTL_H
#include <stdint.h>

/* Gestalt 'btCt': how the Control Strip module asks for things and sees the
 * devices. Append only; bump version on a change. */
enum { kCtlDevs = 8 };
typedef struct {
	uint32_t magic;             /* 'btCt' */
	uint32_t version;           /* 3: tuning and speakerMuteHeld appended; 4: serial, pin; 5: send */
	uint32_t connectRequests;   /* the strip adds one: page every paired device not connected */
	uint32_t running;           /* 1 while the host runs, 2 once the module is open */
	uint32_t nDev;
	struct { uint8_t addr[6]; uint8_t state; uint8_t hid; } dev[kCtlDevs];   /* addr big-endian */
	uint32_t rawSeq;            /* bumped by a developer after filling raw: the */
	uint8_t  raw[260];          /* HCI command (opcode LE, length, parameters) is sent, its answer logged */
	uint32_t keySeq;            /* bumped by a developer after filling keyAddr/key: a */
	uint8_t  keyAddr[6];        /* paired device known to this run only (memory, never */
	uint8_t  key[16];           /* the module's store); addr big-endian, key as HCI has it */
	/* Pairing, for the strip: it bumps pairSeq to search; pairState says
	 * where things are; it puts an index in pairPick and bumps pickSeq to
	 * pair with that device. */
	uint32_t pairSeq;
	uint32_t pairState;         /* kPair* */
	uint32_t nFound;
	struct { uint8_t addr[6]; uint8_t cod[3]; uint8_t named; char name[32]; } found[8];   /* addr big-endian */
	uint32_t pairPick, pickSeq;
	char     devName[8][32];    /* names of dev[], where known */
	/* Audio (A2DP), for testing: bump avSeq after filling avAddr (big-endian)
	 * and avSeconds: the device is connected as headphones and a test tone
	 * (440 Hz left, 1 kHz right) streamed for avSeconds. */
	uint32_t avSeq;
	uint8_t  avAddr[6];
	uint16_t avSeconds;
	uint32_t avState;           /* kAv* */
	uint32_t avPackets;         /* media packets sent */
	int32_t  aclCredits;        /* module buffers we think are free */
	uint32_t aclQueued;         /* ACL packets waiting to go */
	uint32_t aclBusy;           /* a write in flight */
	uint32_t aclSent, aclDone;  /* packets written; packets the module said it sent */
	/* Forget a device: fill forgetAddr (big-endian), bump forgetSeq. Its key
	 * leaves our file (the module's own store is never written) and any
	 * link to it is closed. */
	uint32_t forgetSeq;
	uint8_t  forgetAddr[6];
	/* Non-zero: at sleep, ask the module for USB remote wakeup, so a device
	 * calling wakes the Mac (see SleepProc). On from startup (2026-12-17:
	 * the wake hang it was blamed for was ATI's driver, fixed in sleepfix). */
	uint32_t remoteWake;
	/* Version 2, for the Bluetooth control panel. Settings: change power,
	 * discoverable or localName and bump settingsSeq; they are applied and
	 * kept in "os9lives Bluetooth Settings". */
	uint32_t settingsSeq;
	uint32_t power;             /* 1: on; 0: off (no links, nothing can connect) */
	uint32_t discoverable;      /* 1: other devices can find this Mac */
	char     localName[64];     /* the name they see (C string) */
	uint8_t  localAddr[6];      /* this Mac's address, big-endian */
	uint8_t  devKind[8];        /* of dev[i]: kKind* */
	/* Connect (linkWant 1) or disconnect (0) one paired device: fill
	 * linkAddr (big-endian) and linkWant, then bump linkSeq. */
	uint32_t linkSeq;
	uint8_t  linkAddr[6];
	uint8_t  linkWant;
	/* Developer tuning, 0 = the host's own choice: the most data in one ACL
	 * packet to the module, and SBC frames in one A2DP media packet. */
	uint32_t devFrag;           /* developer: ACL fragment size cap (0: the module's) */
	uint32_t devPer;            /* developer: SBC frames per media packet cap (0: as the MTU takes) */
	uint32_t devFlags;          /* developer: 4 sends audio as fast as the link takes it (capacity.sh) */
	/* 1 while the host has lifted the built-in output's mute because it
	 * silences Bluetooth Audio too; the user's setting is still "muted"
	 * (Startup Chime Volume reads it so). Put back when the sound ends. */
	uint32_t speakerMuteHeld;
	/* Bluetooth PAN (the "Bluetooth" network port, src/btpan): the device
	 * to connect to when TCP/IP uses the port (big-endian; zero: none), and
	 * what the connection is doing. */
	uint8_t  panAddr[6];
	uint8_t  panPad[2];
	uint32_t panState;          /* kPan* */
	/* The device the Bluetooth Serial port dials when an application opens
	 * it (big-endian; zero: none, other devices must call us), and how that
	 * went. The panel writes serAddr; the host saves it. */
	uint8_t  serAddr[6];
	uint8_t  serPad[2];
	uint32_t serState;          /* kPan* values: off, connecting, up, failed */
	/* Version 4. While pairing with a device that takes a typed PIN
	 * (keyboards, phones, computers): the PIN to type on it, digits and a
	 * zero; empty for devices with a fixed PIN (mice, headphones: 0000). */
	char     pin[8];
	/* Version 5. Send a file (OBEX Object Push): fill sendAddr (big-endian),
	 * sendVRef/sendDir/sendName (an FSSpec's fields, name a Pascal string),
	 * bump sendSeq. sendState says how it goes, sendDone of sendTotal bytes
	 * so far; sendMsg says why it failed. Bump stopSeq to stop it. */
	uint32_t sendSeq;
	uint8_t  sendAddr[6];
	int16_t  sendVRef;
	int32_t  sendDir;
	uint8_t  sendName[64];
	uint32_t sendState;         /* kSend* */
	uint32_t sendTotal, sendDone;
	char     sendMsg[64];
	uint32_t stopSeq;
	/* Version 6. Headsets: voiceAddr (big-endian) is the headset used for
	 * sound input (the panel's "Use for sound input"; the host saves it and
	 * signs it in with the Sound Input Manager under its name). Bump
	 * voiceSeq to call it; bump voiceHangSeq to hang up. voiceState says how it goes,
	 * voiceMsg why it ended; voiceIn/voiceOut count voice bytes. Tests:
	 * voiceTone sends a tone to the earpiece, voiceRecord saves 4 s of the
	 * microphone to Preferences "os9lives Mic Test". */
	uint32_t voiceSeq;
	uint8_t  voiceAddr[6];
	uint8_t  voicePad[2];
	uint32_t voiceState;        /* kVoice* */
	uint32_t voiceIn, voiceOut;
	char     voiceMsg[64];
	uint32_t voiceHangSeq;
	uint8_t  voiceTone, voiceRecord, voicePad2[2];
} BtCtl;
enum { kPanOff, kPanConnecting, kPanUp, kPanFailed };
enum { kVoiceOff, kVoiceConnecting, kVoiceUp, kVoiceFailed };
enum { kSendIdle, kSendConnecting, kSendSending, kSendDone, kSendFailed };
enum { kPairIdle, kPairSearching, kPairFound, kPairPairing, kPairDone, kPairFailed };
enum { kKindOther, kKindMouse, kKindKeyboard, kKindAudio, kKindPhone, kKindComputer,
       kKindHeadset };              /* appended: older panels show it as Device */

#endif
