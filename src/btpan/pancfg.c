/* os9lives -- Bluetooth PAN: OTPortCfg$btpan, the name Open Transport's
 * control panels show for the port (TCP/IP's Connect via). */
#include <string.h>
#include <MacTypes.h>
#include <Files.h>
#include "btpan.h"

void OTGetUserPortName(void *port, Boolean includeSlot, Boolean includePort, Str255 name);
void OTGetUserPortName(void *port, Boolean includeSlot, Boolean includePort, Str255 name) {
	(void)port; (void)includeSlot; (void)includePort;
	name[0] = (unsigned char)strlen(kPanUserName);
	memcpy(name + 1, kPanUserName, name[0]);
}

typedef struct { FSSpec fFile; UInt16 fResID; } PortIconLocator;
Boolean OTGetPortIcon(void *port, PortIconLocator *where);
Boolean OTGetPortIcon(void *port, PortIconLocator *where) {
	(void)port; (void)where;
	return false;           /* the generic network icon */
}
