/* os9lives -- driver control interface
 *
 * Control/status codes and parameter structures for the DoDriverIO path.
 * Included by both the NDRV (which implements them) and any configuration
 * application (which sends them through PBControl/PBStatus).
 *
 * On Mac OS 9, a userland application sends a control call by filling in a
 * CntrlParam block with csCode set to one of these values and csParam
 * pointing to the request-specific structure, then calling PBControlSync.
 * Status calls use PBStatusSync with the same conventions.
 *
 * WHY NOT DLPI
 * ------------
 * The DLPI path (STREAMS messages through the OT module) is the data plane.
 * Adding vendor-specific DLPI primitives for scan/join/disconnect would work
 * but would couple the wifi control logic to the STREAMS module, which is
 * the one part of the driver that took three milestones to get right and
 * should not acquire new complexity. Control calls go directly to DoDriverIO,
 * which runs in the NDRV fragment at task level.
 *
 * LEVELS
 * ------
 * The driver runs the control calls at secondary interrupt level so that a
 * deferred task cannot interleave with them. Until Open Transport has the port
 * open, the driver only makes progress inside these calls: poll.
 */

#ifndef OS9LIVES_BCMCTL_H
#define OS9LIVES_BCMCTL_H

#include <stdint.h>

/* Control codes (csCode values for PBControl). */
enum {
    kBcmCtlScan         = 200,  /* start a scan */
    kBcmCtlScanAbort    = 201,  /* abort a running scan */
    kBcmCtlJoin         = 202,  /* join a BSS */
    kBcmCtlDisconnect   = 203,  /* disconnect from current BSS */
    kBcmCtlSetPmk       = 204,  /* set WPA PMK */
    kBcmCtlPoll         = 205,  /* let the driver work; call while waiting */
    kBcmCtlStart        = 206,  /* run one start-up stage; csParam -> BcmCtlStartReq */
    kBcmCtlStats        = 207,  /* write counters and DMA/MAC state to the log */
    kBcmCtlDhcpProbe    = 208,  /* send one DHCP DISCOVER over the link; the
                                   reply shows in kBcmCtlStats */
    kBcmCtlTrace        = 209,  /* write the latency trace (handoff.h) to the log */
    kBcmCtlCreateIbss   = 210,  /* start a computer-to-computer network (open
                                   IBSS); csParam -> BcmCtlIbssReq. Joining one
                                   found by a scan is kBcmCtlJoin. */
    kBcmCtlSetWep       = 211,  /* WEP key for the next join; csParam ->
                                   BcmCtlWepReq (len 0 clears it) */
    kBcmCtlStartAp      = 212,  /* be an access point (Software Base Station);
                                   csParam -> BcmCtlApReq. Only when idle. */
    kBcmCtlStopAp       = 213,  /* back to a station */
    kBcmCtlAutoJoin     = 214,  /* join a network by name, scanning again
                                   until it is found: csParam ->
                                   BcmCtlAutoJoinReq. Set the key first. */
    kBcmCtlPower        = 215   /* what the Power Manager's sleep and wake
                                   calls do, for testing them without a
                                   sleep: csParam -> UInt32, 1 sleep, 0 wake */
};

/* START-UP STAGES
 * ---------------
 * The driver touches nothing on the card when Mac OS loads it. The chip is
 * started by these stages, one control call each and strictly in order, so that
 * whoever asks can save the log between them. A stage that hangs or crashes the
 * Mac then has a name, and the next boot is harmless because nothing runs until
 * it is asked for. Build with -DSTART_AT_BOOT to run them all from DriverStart.
 *
 * Stages 1-3 run at task level, so that interrupts and deferred tasks -- and a
 * caller's log streaming -- go on while they work. Stage 4 runs at secondary
 * interrupt level, like every other control call, because from its middle on
 * the station and the transmit ring are live.
 *
 * Result: noErr, statusErr (the stage ran and failed; the log says why) or
 * paramErr (unknown stage, or not the next one). */
enum {
    kBcmStageHwTest     = 1,    /* smoke test; does nothing unless HW_SMOKE_TEST */
    kBcmStageChip       = 2,    /* DMA memory, crystal, byte order, cores, SPROM, IRQ */
    kBcmStageCore       = 3,    /* firmware, the 802.11 core and the radio */
    kBcmStageFrames     = 4,    /* DMA engines, then chip interrupts */
    kBcmStageCount      = 4
};

typedef struct BcmCtlStartReq {
    uint8_t  stage;             /* kBcmStage* */
} BcmCtlStartReq;

/* The same stages, called directly rather than through PBControl, with a
 * function the driver calls after each log line it writes during the stage.
 *
 * On Mac OS 9 nothing preempts task-level code: a timer armed inside a stage
 * (from the driver or from the caller, through the Device Manager or not) fired
 * 0 times in 2 s on the emulator. So a caller that wants the log sent while a
 * stage runs -- the harness -- has to be called from inside it. `lines` runs at
 * task level, in the caller's own context, and may use Open Transport; it is
 * not called for lines written at interrupt level. NULL for none.
 *
 * Published on the driver's Name Registry node as the address of the structure,
 * the way the log ring is. */
#define kBcmStartProperty   "os9lives-start"
#define kBcmStartMagic      0x53545254UL    /* 'STRT' */

typedef struct BcmStartEntry {
    uint32_t magic;             /* kBcmStartMagic; cleared when the driver goes */
    int32_t  (*runStage)(uint8_t stage, void (*lines)(void *ctx), void *ctx);
} BcmStartEntry;

/* Status codes (csCode values for PBStatus). */
enum {
    kBcmStsGetState     = 200,  /* get MLME state */
    kBcmStsGetBssList   = 201,  /* get scan results */
    kBcmStsGetBssInfo   = 202,  /* get info about current association */
    kBcmStsGetStage     = 203,  /* how far start-up got; -> BcmStsStage */
    kBcmStsGetMac       = 204,  /* the card's MAC address; -> BcmStsMac */
    kBcmStsGetIbss      = 205,  /* in a computer-to-computer network; -> uint8_t */
    kBcmStsIpBound      = 206   /* TCP/IP (or anything) has IP bound on this
                                   port; -> uint8_t */
};

typedef struct BcmStsStage {
    uint8_t  done;              /* last stage that succeeded, 0 = none */
    uint8_t  failed;            /* stage that last failed, 0 = none */
} BcmStsStage;

/* -------------------------------------------------------- scan request -- */

typedef struct BcmCtlScanReq {
    uint8_t  ssid[32];          /* SSID to scan for (empty = broadcast) */
    uint8_t  ssidLen;
    uint8_t  channels[14];      /* channel list; 0 = use default 1-11 */
    uint8_t  channelCount;
} BcmCtlScanReq;

/* -------------------------------------------------------- join request -- */

typedef struct BcmCtlJoinReq {
    uint8_t  bssid[6];          /* BSSID to join (from scan results) */
} BcmCtlJoinReq;

/* --------------------------------------------------------- IBSS request -- */

typedef struct BcmCtlIbssReq {
    uint8_t  ssid[32];
    uint8_t  ssidLen;
    uint8_t  channel;           /* 1-14 */
    uint8_t  keyLen;            /* 0 open, 5 or 13: WEP-40/104 */
    uint8_t  key[13];
} BcmCtlIbssReq;

/* ---------------------------------------------------------- PMK request -- */

typedef struct BcmCtlPmkReq {
    uint8_t  pmk[32];           /* pre-computed PMK */
} BcmCtlPmkReq;

typedef struct BcmCtlApReq {
    uint8_t  ssid[32];
    uint8_t  ssidLen;
    uint8_t  channel;           /* 1-14 */
    uint8_t  key[13];           /* WEP key, 5 or 13 bytes; keyLen 0: open */
    uint8_t  keyLen;
} BcmCtlApReq;

typedef struct BcmCtlAutoJoinReq {
    uint8_t  ssid[32];
    uint8_t  ssidLen;
    uint8_t  tries;             /* scans at most, kBcmStaAutoPauseMs apart */
} BcmCtlAutoJoinReq;

typedef struct BcmCtlWepReq {
    uint8_t  key[13];           /* 5 bytes (40-bit) or 13 (104-bit) */
    uint8_t  len;               /* 0 clears */
    uint8_t  shared;            /* try shared key authentication first */
} BcmCtlWepReq;

/* ------------------------------------------------------ status replies -- */

typedef struct BcmStsMac {
    uint8_t  mac[6];            /* from the card's SPROM (zero before stage 1) */
} BcmStsMac;

typedef struct BcmStsState {
    uint8_t  mlmeState;         /* BcmMlmeState enum value */
    uint8_t  bssid[6];          /* current BSSID (zero if not associated) */
    uint8_t  channel;           /* current channel (0 if not associated) */
    uint16_t aid;               /* association ID (0 if not associated) */
    uint8_t  linkUp;            /* data can flow */
    uint8_t  havePmk;           /* PMK is configured */
    uint8_t  haveKey;           /* CCMP key is installed */
    uint32_t bssCount;          /* number of BSSes in scan results */
    uint8_t  ssid[32];          /* current SSID */
    uint8_t  ssidLen;
    uint8_t  txRate;            /* current TX rate code (kBcmRate*) */
    int8_t   rssi;              /* beacon signal in dBm, 0 if unknown */
    /* Since the last join. With WEP and open authentication nothing in the
     * join tests the key; frames that decrypt (or don't) are the only test. */
    uint32_t rxDecryptOk;
    uint32_t rxDecryptFailed;
    uint16_t failStatus;        /* 802.11 status of a refused join, 0 none */
    uint16_t dropReason;        /* 802.11 reason of the last disconnection */
    uint8_t  wep;               /* the current join is WEP */
    uint8_t  apMode;            /* we are an access point (linkUp is then 1) */
    uint8_t  apClients;         /* ...with this many stations associated */
    uint8_t  bgScanning;        /* a scan while joined is running (kBcmCtlScan) */
} BcmStsState;

/* One entry in the BSS list, packed for transfer to userland. */
typedef struct BcmStsBssEntry {
    uint8_t  bssid[6];
    uint8_t  ssid[32];
    uint8_t  ssidLen;
    uint8_t  channel;
    int16_t  rssi;              /* dBm, 0 if unknown */
    uint16_t beaconInterval;
    uint16_t capability;
    uint8_t  hasRsn;            /* WPA2 (RSN) IE present */
    uint8_t  hasWpa;            /* WPA (vendor) IE present */
    uint8_t  joinable;          /* a network type this driver can join */
    uint8_t  needsKey;          /* ...and it wants a PMK first */
    char     security[16];      /* "WPA2-PSK", "open", ... for display */
} BcmStsBssEntry;

typedef struct BcmStsBssList {
    uint32_t         count;
    BcmStsBssEntry   entries[32];  /* matches kBcmBssListMax */
} BcmStsBssList;

#endif /* OS9LIVES_BCMCTL_H */
