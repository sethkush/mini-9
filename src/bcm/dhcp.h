/* os9lives -- a DHCP DISCOVER and the reply to it, as a test of the data path.
 *
 * Not a DHCP client. The driver sends one DISCOVER through the encrypted link
 * and recognises the router's OFFER, which proves both directions of the data
 * path (CCMP transmit and receive) without Open Transport and without changing
 * the Mac's TCP/IP settings. Pure functions; no OS calls. */

#ifndef OS9LIVES_DHCP_H
#define OS9LIVES_DHCP_H

#include <stdint.h>

#define kBcmDhcpDiscoverLen 342   /* Ethernet frame, as built */

/* An Ethernet frame holding a broadcast DHCP DISCOVER from `mac` with
 * transaction id `xid`. Returns its length, or 0 if `cap` is too small. */
uint32_t BcmDhcpBuildDiscover(uint8_t *out, uint32_t cap, const uint8_t mac[6],
                              uint32_t xid);

typedef struct BcmDhcpReply {
	uint8_t  type;          /* option 53: 2 OFFER, 5 ACK, 6 NAK */
	uint8_t  yiaddr[4];     /* the address offered */
	uint8_t  server[4];     /* option 54, or the IP source if absent */
	uint8_t  router[4];     /* option 3, 0 if absent */
	uint8_t  srcMac[6];     /* who sent it */
} BcmDhcpReply;

/* 1 if `eth` is a DHCP reply (UDP 67 -> 68, BOOTREPLY) for `xid`, filled in. */
int BcmDhcpParseReply(const uint8_t *eth, uint32_t len, uint32_t xid,
                      BcmDhcpReply *out);

#endif
