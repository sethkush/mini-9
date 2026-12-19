/* os9lives -- harness wire protocol, version 3
 *
 * One UDP packet asks, one answers, and the asker repeats itself until it is
 * answered. The Mac remembers the last request it carried out: a repeat of the
 * same sequence number gets the same answer again and is NOT carried out twice.
 * That is the whole of the reliability scheme, and it is why a lost packet can
 * delay a command but cannot break one.
 *
 * One exception to "one packet answers": while a start-up stage runs, the Mac
 * also sends kHarnLogLines packets to the asker, unasked, carrying the driver's
 * log as it is written -- so that the lines before a hang have already left the
 * machine. They have the request's seq and are not repeated if lost; the answer
 * says how many there were, and `log all` still has every line.
 *
 *   packet  = tag (4) seq (4) length (4) payload, big-endian
 *   request = any kHarnCmd*
 *   answer  = kHarnOk or kHarnErr, same seq; payload = total text length (4),
 *             then as much of the text as fits. Fetch the rest with kHarnCmdMore.
 *
 * NOT AUTHENTICATED. Anyone who can reach the port can install software on the
 * Mac. It belongs on a private cable to one other machine and nowhere else.
 */

#ifndef OS9LIVES_HARNESS_PROTOCOL_H
#define OS9LIVES_HARNESS_PROTOCOL_H

#include <stdint.h>

#define kHarnessVersion    3
#define kHarnessPort       9009
#define kHarnessEtherType  0x88B6  /* the same packets as raw Ethernet frames,
                                       beside TCP/IP (0x88B5 is the driver loopback) */
#define kHarnessHdr        12
#define kHarnessMaxPacket  1200
#define kHarnessChunk      1024

#define kHarnCmdPing     0x50494E47UL  /* 'PING'  name, build, uptime, IP */
#define kHarnCmdMore     0x4D4F5245UL  /* 'MORE'  seq (4), offset (4) */
#define kHarnCmdLog      0x4C4F4752UL  /* 'LOGR'  'A' = from the start */
#define kHarnCmdBegin    0x46494C45UL  /* 'FILE'  size (4) */
#define kHarnCmdData     0x44415441UL  /* 'DATA'  offset (4), bytes */
#define kHarnCmdEnd      0x46454E44UL  /* 'FEND'  size (4), CRC-32 (4) */
#define kHarnCmdInstall  0x494E5354UL  /* 'INST'  'E'xtensions, 'S'tartup Items,
                                          s'Y'stem Folder, 'M'acsBug Preferences,
                                          'C'ontrol Panels, or 'P' + a path
                                          from a volume: "Music:Installers" */
#define kHarnCmdRestart  0x52455354UL  /* 'REST' */
#define kHarnCmdStatus   0x53544154UL  /* 'STAT' */
#define kHarnCmdWifi     0x5746434CUL  /* 'WFCL'  scan, join N, ssid NAME, ... */
#define kHarnCmdCards    0x43415244UL  /* 'CARD' every PCI device in the machine */
#define kHarnCmdLoop     0x4C4F4F50UL  /* 'LOOP' */
#define kHarnCmdStart    0x53545254UL  /* 'STRT'  last stage to run (1) */
#define kHarnCmdRemove   0x524D4F56UL  /* 'RMOV'  folder as INST, then the name */
#define kHarnCmdCrash    0x43525348UL  /* 'CRSH'  'T'rap or 'A'ccess fault, soon */
#define kHarnCmdGestalt  0x47535421UL  /* 'GST!'  selector (4), bytes to dump (4):
                                          the value, and that many bytes at it
                                          if it points into RAM */
#define kHarnCmdFetch    0x47455446UL  /* 'GETF'  offset (4), path from the disk's
                                          root; answer = file size (4), then up
                                          to kHarnessFetchMax bytes from offset */
#define kHarnessFetchMax 32768
#define kHarnCmdList     0x4C495354UL  /* 'LIST'  path from the disk's root: a
                                          line per item in that folder */
#define kHarnCmdDisable  0x4453424CUL  /* 'DSBL'  'E' or 'C', then the name: to the
                                          "(Disabled)" folder */
#define kHarnCmdEnable   0x454E424CUL  /* 'ENBL'  the same, back again */
#define kHarnCmdTrash    0x54525348UL  /* 'TRSH'  full path: to that volume's Trash */
#define kHarnCmdXPRam    0x5850524DUL  /* 'XPRM'  'R' addr count | 'W' addr bytes... */
#define kHarnCmdReg      0x4E524547UL  /* 'NREG'  Name Registry path: its properties
                                          and children, read only */
#define kHarnCmdBootDev  0x42444556UL  /* 'BDEV'  [device path]: set and/or read
                                          Open Firmware's boot-device */
#define kHarnCmdNvRead   0x4E565244UL  /* 'NVRD'  offset (4): raw NVRAM flash, as
                                          GETF answers */
#define kHarnCmdRegProp  0x4E524750UL  /* 'NRGP'  offset (4), entry path NUL property:
                                          one Name Registry property, raw */
#define kHarnCmdNvWrite  0x4E565752UL  /* 'NVWR'  'C' check | 'W' write: the staged 8 KB
                                          bank into the older NVRAM bank */
#define kHarnCmdNvFix    0x4E564658UL  /* 'NVFX'  'C' | 'W': AMD flash routines into
                                          Mac OS's NVRAM plugin */
#define kHarnCmdProcs    0x50534C53UL  /* 'PSLS'  the running processes */
#define kHarnCmdLaunch   0x4C4E4348UL  /* 'LNCH'  full path: launch an application */
#define kHarnCmdPeek     0x5045454BUL  /* 'PEEK'  offset, address, length: memory */
#define kHarnCmdGPoke    0x47504F4BUL  /* 'GPOK'  selector, offset, bytes: into a Gestalt block */
#define kHarnCmdNvId     0x4E564944UL  /* 'NVID'  the flash chip's ID and CFI table */

#define kHarnCmdExec    0x45584543UL  /* 'EXEC'  Mac OS X harness only: 'R' or 'G'
                                          (root, or the GUI session), then a
                                          shell command; answer = its output */

#define kHarnLogLines    0x544C4F47UL  /* 'TLOG'  Mac -> asker: index (4), text */

#define kHarnOk          0x4F4B2020UL  /* 'OK  ' */
#define kHarnErr         0x45525220UL  /* 'ERR ' */

static inline void HarnPut32(uint8_t *p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static inline uint32_t HarnGet32(const uint8_t *p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* CRC-32 (IEEE). Start with crc = 0; may be fed in pieces. */
static inline uint32_t HarnCrc(uint32_t crc, const uint8_t *p, uint32_t n) {
	int k;
	crc = ~crc;
	while (n--) {
		crc ^= *p++;
		for (k = 0; k < 8; k++)
			crc = (crc >> 1) ^ (0xEDB88320UL & (0UL - (crc & 1)));
	}
	return ~crc;
}

#endif /* OS9LIVES_HARNESS_PROTOCOL_H */
