/* os9lives -- the NDRV driver description
 *
 * This structure is how a disk-based native driver tells the Mac OS driver
 * loader which device it wants to drive. Per "Matching Drivers With Devices" in
 * Designing PCI Cards and Drivers, the loader compares nameInfoStr against the
 * device node's "name" property first, and *then*, if nothing matched, against
 * each string in the node's "compatible" property:
 *
 *   "If there is no match against the name property, then Mac OS attempts a
 *    match against each name string in the device's compatible property. The
 *    comparison is always against the nameInfoStr parameter in the driver
 *    description structure for each disk-based driver."
 *
 * That two-stage rule is why the generic "pciVVVV,DDDD" form below is a
 * reasonable default even though we do not yet know what the AirPort node is
 * actually called. Apple does not consistently name these nodes -- on several
 * PowerBook and iMac models the AirPort node is called something like "radio"
 * -- but the PCI ID form should still appear in "compatible" and match there.
 *
 * What we genuinely do not know is the *device ID*, since Apple shipped more
 * than one AirPort Extreme card revision. Resolving that empirically with
 * src/probe is phase 1, and is why this is a build-time override rather than a
 * hardcoded constant.
 */

#include <Devices.h>
#include <DriverServices.h>

/* The Open Transport service type is spelled out by hand rather than pulled in
 * from OpenTransportKernel.h, because that header (via OpenTransportProtocol.h)
 * typedefs dev_t, uid_t and gid_t as UInt32, which collides irreconcilably with
 * Retro68's newlib <sys/types.h> that Devices.h drags in. otmodule.c gets away
 * with including the OT headers only because it includes nothing from the
 * Toolbox side. Keeping the two apart is cheaper than fighting it.
 *
 * From OpenTransportKernel.h:
 *   #define OTPCIServiceType(devType, framingFlags, isTPI, isDLPI) \
 *       ((devType << 16) | (((framingFlags) & 0xff) << 8) | \
 *        (isTPI ? 2 : 0) | (isDLPI ? 1 : 0))
 * with kOTEthernetDevice = 10 (OpenTransport.h) and
 *      kOTFramingEthernet = 0x01 (OpenTransportProviders.h).
 *
 * 802.11 presents as Ethernet-like, we speak DLPI and not TPI, so:
 *   (10 << 16) | (0x01 << 8) | 0 | 1 == 0x000A0101
 */
#define kOTEthernetDeviceValue   10
#define kOTFramingEthernetValue  0x01
#define kOurOTServiceType \
	((kOTEthernetDeviceValue << 16) | ((kOTFramingEthernetValue & 0xff) << 8) | 1)

_Static_assert(kOurOTServiceType == 0x000A0101,
               "OT service type does not match the hand-computed value");

/* Override at build time, e.g. make MATCH_NAME='"\\x05radio"' */
#ifndef MATCH_NAME
	/* The mini's card, read from its device tree under Linux on Dec 11 2026:
	 * compatible = "pci106b,4e" "pci14e4,4320" -- a BCM4306 rev 3, not the
	 * BCM4318 this was first written for. */
	#define MATCH_NAME     "\x0cpci14e4,4320"
	#define MATCH_NAME_LEN 12
#endif

#ifdef MATCH_NAME_LEN
/* The leading byte is a Pascal length prefix; if it disagrees with the actual
 * string length the loader compares garbage and silently never matches. */
_Static_assert(sizeof(MATCH_NAME) - 2 == MATCH_NAME_LEN,
               "MATCH_NAME Pascal length prefix does not match string length");
#endif

#define kDriverName "\x08.BCM43xx"

/* Two services, not one.
 *
 * Declaring only kServiceCategoryOpenTransport was tried and stopped the Device
 * Manager loading us at all: the driver still appeared in the loader's
 * ExtFolderDriversDetailed list claiming both its names, but DriverStart never
 * ran and nothing was published. Declaring only the NDRV service gets
 * DriverStart but presumably no OT involvement.
 *
 * So declare both. DriverOSService is documented as "service[1] -- (at least
 * one)", and the OS reads nServices and indexes the array, so a longer array is
 * expected rather than a trick. It does mean the object cannot have type
 * DriverDescription, hence the local mirror of that struct; the field order and
 * types match DriverFamilyMatching.h exactly.
 */
typedef struct DriverDescriptionTwoServices {
	OSType             driverDescSignature;
	DriverDescVersion  driverDescVersion;
	MacDriverType      driverType;
	DriverOSRuntime    driverOSRuntimeInfo;
	ServiceCount       nServices;
	DriverServiceInfo  service[2];
} DriverDescriptionTwoServices;

DriverDescriptionTwoServices TheDriverDescription = {
	kTheDescriptionSignature,
	kInitialDriverDescriptor,

	/* driverType: which device we claim, and our own version */
	{ MATCH_NAME, { 0x00, 0x01, 0x20, 0x01 } }, /* 0.0.1d1 */

	/* driverOSRuntimeInfo: load as soon as the device is discovered, and open
	 * immediately so DriverStart runs without anything in userland having to
	 * ask for us. During bring-up that is exactly what we want -- the driver
	 * should log on boot whether or not anyone opens it. */
	{ kDriverIsLoadedUponDiscovery | kDriverIsOpenedUponLoad, kDriverName,
	  { 0 } }, /* driverDescReserved -- explicitly zeroed */

	2,
	{
		/* [0] keeps the milestone-2 behaviour: the Device Manager loads us and
		 * calls DriverStart, which is currently our only way to see anything. */
		{ kServiceCategoryNdrvDriver, kNdrvTypeIsNetworking,
		  { 0x00, 0x01, 0x20, 0x01 } },

		/* [1] is what Open Transport should notice: an Ethernet-framed DLPI
		 * device. See docs/05-ot-dlpi-driver.md. */
		{ kServiceCategoryOpenTransport, kOurOTServiceType,
		  { 0x00, 0x01, 0x20, 0x01 } }
	}
};
