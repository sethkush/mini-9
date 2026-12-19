/* os9lives -- the harness for Mac OS X (10.4 Tiger on the mini, PowerPC)
 *
 * The same wire protocol as the Mac OS 9 harness (src/harness/protocol.h), so
 * harnessctl and scripts/hw.sh drive either system without knowing which one
 * is booted: UDP port 9009, and the same packets as raw Ethernet frames
 * (EtherType 0x88B6) through BPF on the cable.
 *
 * Two copies of this one program run:
 *   - the daemon, as root from launchd: everything below;
 *   - the GUI agent (--agent), in the logged-in user's session, on
 *     127.0.0.1:9011 only. A launchd daemon cannot reach the window server on
 *     Tiger, so screenshots, `open` and AppleScript go through the agent.
 *
 * Commands it answers: PING, MORE, FILE/DATA/FEND, INST, GETF, LIST, REST,
 * STAT, PSLS, LNCH, BDEV (read only), and EXEC (Mac OS X only: a shell
 * command, as root or in the GUI session). INST takes a POSIX path: a file
 * is written there; a MacBinary file given a folder is unpacked into it with
 * its resource fork, type and creator -- for the Mac OS 9 volume, from Tiger.
 *
 * NOT AUTHENTICATED, and EXEC is a root shell. UDP is taken only from the
 * cable's network (192.168.50.0/24, -n to change) and from this machine;
 * raw Ethernet only on the cable's interface (-i, default en0).
 *
 * Build:  cc -O2 -o os9lives-harness osxharness.c -framework CoreFoundation
 */

#include <CoreFoundation/CoreFoundation.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/bpf.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "protocol.h"

#ifndef kHarnCmdExec
#define kHarnCmdExec 0x45584543UL      /* 'EXEC' */
#endif
#define kAgentPort   9011
#define kStaging     "/var/tmp/os9lives-staging"
#define kExecSeconds 600

static const char *gIface = "en0";
static in_addr_t  gNet, gMask;          /* UDP accepted from here */
static int        gAgent;               /* running as the GUI agent */
static int        gUdp = -1, gBpf = -1;
static unsigned   gBpfLen;
static uint8_t   *gBpfBuf;
static uint8_t    gMyMac[6];
static time_t     gStarted;

/* Who asked: by UDP or by raw Ethernet. */
static int                gFromEnet;
static struct sockaddr_in gFrom;
static uint8_t            gFromHw[6];

static struct {
	int                have, enet;
	struct sockaddr_in from;
	uint8_t            hw[6];
	uint32_t           seq, tag;
} gDone;

static char     gText[49152];
static uint32_t gTextLen;
static uint32_t gStatus;

static void note(const char *fmt, ...) {
	va_list ap;
	char t[32];
	time_t now = time(NULL);
	strftime(t, sizeof(t), "%Y-%m-%d %H:%M:%S", localtime(&now));
	fprintf(stderr, "%s ", t);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static void say(const char *fmt, ...) {
	va_list ap;
	int n;
	uint32_t room = (uint32_t)sizeof(gText) - gTextLen;
	if (room < 2) return;
	va_start(ap, fmt);
	n = vsnprintf(gText + gTextLen, room, fmt, ap);
	va_end(ap);
	if (n > 0) gTextLen += (uint32_t)n < room ? (uint32_t)n : room - 1;
}

static void failed(const char *what, int err) {
	gStatus = kHarnErr;
	if (err) say("%s (%s)\n", what, strerror(err));
	else     say("%s\n", what);
}

/* ------------------------------------------------------------- network --- */

static void sendPacket(const uint8_t *p, uint32_t n) {
	if (gFromEnet) {
		uint8_t f[14 + kHarnessMaxPacket];
		uint32_t len = 14 + n;
		memcpy(f, gFromHw, 6);
		memcpy(f + 6, gMyMac, 6);
		f[12] = (uint8_t)(kHarnessEtherType >> 8);
		f[13] = (uint8_t)kHarnessEtherType;
		memcpy(f + 14, p, n);
		if (len < 60) { memset(f + len, 0, 60 - len); len = 60; }
		(void)write(gBpf, f, len);
	} else {
		(void)sendto(gUdp, p, n, 0, (struct sockaddr *)&gFrom, sizeof(gFrom));
	}
}

static void answer(uint32_t seq, uint32_t offset) {
	uint8_t p[kHarnessMaxPacket];
	uint32_t n;
	if (offset > gTextLen) offset = gTextLen;
	n = gTextLen - offset;
	if (n > kHarnessChunk) n = kHarnessChunk;
	HarnPut32(p, gStatus);
	HarnPut32(p + 4, seq);
	HarnPut32(p + 8, n + 4);
	HarnPut32(p + 12, gTextLen);
	memcpy(p + 16, gText + offset, n);
	sendPacket(p, 16 + n);
}

static int openUdp(void) {
	struct sockaddr_in a;
	int on = 1;
	gUdp = socket(AF_INET, SOCK_DGRAM, 0);
	if (gUdp < 0) return -1;
	setsockopt(gUdp, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(gAgent ? kAgentPort : kHarnessPort);
	a.sin_addr.s_addr = htonl(gAgent ? INADDR_LOOPBACK : INADDR_ANY);
	if (bind(gUdp, (struct sockaddr *)&a, sizeof(a)) != 0) {
		close(gUdp); gUdp = -1; return -1;
	}
	return 0;
}

static int myMac(const char *ifname, uint8_t out[6]) {
	struct ifaddrs *ifs, *i;
	int ok = 0;
	if (getifaddrs(&ifs) != 0) return 0;
	for (i = ifs; i; i = i->ifa_next)
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_LINK && !strcmp(i->ifa_name, ifname)) {
			struct sockaddr_dl *d = (struct sockaddr_dl *)i->ifa_addr;
			if (d->sdl_alen == 6) { memcpy(out, LLADDR(d), 6); ok = 1; }
		}
	freeifaddrs(ifs);
	return ok;
}

static void myIp(const char *ifname, char *out, size_t cap) {
	struct ifaddrs *ifs, *i;
	snprintf(out, cap, "none");
	if (getifaddrs(&ifs) != 0) return;
	for (i = ifs; i; i = i->ifa_next)
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && !strcmp(i->ifa_name, ifname)) {
			snprintf(out, cap, "%s", inet_ntoa(((struct sockaddr_in *)i->ifa_addr)->sin_addr));
			break;
		}
	freeifaddrs(ifs);
}

/* Raw Ethernet: only frames of our EtherType, on the cable. */
static int openBpf(void) {
	static struct bpf_insn prog[] = {
		BPF_STMT(BPF_LD + BPF_H + BPF_ABS, 12),
		BPF_JUMP(BPF_JMP + BPF_JEQ + BPF_K, kHarnessEtherType, 0, 1),
		BPF_STMT(BPF_RET + BPF_K, (u_int)-1),
		BPF_STMT(BPF_RET + BPF_K, 0),
	};
	struct bpf_program bp = { 4, prog };
	struct ifreq ifr;
	char dev[16];
	u_int on = 1;
	int i;

	if (!myMac(gIface, gMyMac)) return -1;
	for (i = 0; i < 16 && gBpf < 0; i++) {
		snprintf(dev, sizeof(dev), "/dev/bpf%d", i);
		gBpf = open(dev, O_RDWR);
	}
	if (gBpf < 0) return -1;
	memset(&ifr, 0, sizeof(ifr));
	strncpy(ifr.ifr_name, gIface, sizeof(ifr.ifr_name) - 1);
	if (ioctl(gBpf, BIOCGBLEN, &gBpfLen) < 0 || ioctl(gBpf, BIOCSETIF, &ifr) < 0 ||
	    ioctl(gBpf, BIOCIMMEDIATE, &on) < 0 || ioctl(gBpf, BIOCSETF, &bp) < 0) {
		close(gBpf); gBpf = -1; return -1;
	}
#ifdef BIOCSHDRCMPLT
	(void)ioctl(gBpf, BIOCSHDRCMPLT, &on);     /* our source address, as written */
#endif
#ifdef BIOCSSEESENT
	{ u_int off = 0; (void)ioctl(gBpf, BIOCSSEESENT, &off); }
#endif
	gBpfBuf = malloc(gBpfLen);
	return gBpfBuf ? 0 : -1;
}

/* ------------------------------------------------------------- helpers --- */

/* A command's output into gText, stdout and stderr together, killed after
 * `seconds`. Returns its exit status, or -1. */
static int runShell(const char *cmd, int seconds) {
	int fd[2], status = 0;
	pid_t pid;
	time_t end = time(NULL) + seconds;
	int timedOut = 0, cut = 0;

	if (pipe(fd) != 0) { failed("pipe", errno); return -1; }
	pid = fork();
	if (pid < 0) { failed("fork", errno); close(fd[0]); close(fd[1]); return -1; }
	if (pid == 0) {
		int nul = open("/dev/null", O_RDONLY);
		setpgid(0, 0);
		dup2(nul, 0); dup2(fd[1], 1); dup2(fd[1], 2);
		close(fd[0]); close(fd[1]);
		if (gUdp > 2) close(gUdp);
		if (gBpf > 2) close(gBpf);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	close(fd[1]);
	for (;;) {
		fd_set r;
		struct timeval tv = { 1, 0 };
		char b[4096];
		ssize_t n;
		FD_ZERO(&r); FD_SET(fd[0], &r);
		if (time(NULL) > end) { kill(-pid, SIGKILL); timedOut = 1; break; }
		if (select(fd[0] + 1, &r, NULL, NULL, &tv) <= 0) continue;
		n = read(fd[0], b, sizeof(b));
		if (n <= 0) break;
		if (!cut && gTextLen + (uint32_t)n < sizeof(gText) - 64) {
			memcpy(gText + gTextLen, b, (size_t)n); gTextLen += (uint32_t)n;
		} else cut = 1;             /* keep reading, so the command can finish */
	}
	close(fd[0]);
	waitpid(pid, &status, 0);
	if (cut) say("\n[output cut at %lu bytes: send it to a file and fetch that]\n", (unsigned long)gTextLen);
	if (timedOut) { failed("killed: took too long", 0); return -1; }
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

/* 'P' paths are POSIX; "from the disk's root" without the slash, too. */
static void posixPath(const uint8_t *p, uint32_t n, char *out, size_t cap) {
	if (n >= cap - 2) n = (uint32_t)cap - 2;
	if (n == 0 || p[0] != '/') { out[0] = '/'; memcpy(out + 1, p, n); out[n + 1] = 0; }
	else { memcpy(out, p, n); out[n] = 0; }
}

static void shellQuote(const char *in, char *out, size_t cap) {
	size_t o = 0;
	if (cap < 3) { out[0] = 0; return; }
	out[o++] = '\'';
	for (; *in && o + 5 < cap; in++) {
		if (*in == '\'') { memcpy(out + o, "'\\''", 4); o += 4; }
		else out[o++] = *in;
	}
	out[o++] = '\''; out[o] = 0;
}

/* ---------------------------------------------------------- the agent --- */

/* EXEC 'G': through the agent in the GUI session, over loopback. The agent's
 * output lands in a file, which saves relaying its answer packet by packet. */
/* One request to the agent, repeated every 2 s until answered or `seconds`
 * pass. Returns the answer's length in q, or -1. */
static ssize_t agentAsk(uint32_t tag, const uint8_t *body, uint32_t n, int seconds,
                        uint8_t *q, size_t cap) {
	static uint32_t seq;
	uint8_t p[kHarnessMaxPacket];
	struct sockaddr_in a;
	time_t end = time(NULL) + seconds;
	ssize_t k = -1;
	int s = socket(AF_INET, SOCK_DGRAM, 0);

	if (s < 0 || n > sizeof(p) - kHarnessHdr) { if (s >= 0) close(s); return -1; }
	if (seq == 0) seq = (uint32_t)time(NULL) << 8;
	seq++;
	HarnPut32(p, tag); HarnPut32(p + 4, seq); HarnPut32(p + 8, n);
	memcpy(p + kHarnessHdr, body, n);
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(kAgentPort);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	while (k < 0 && time(NULL) < end) {
		fd_set r;
		struct timeval tv = { 2, 0 };
		(void)sendto(s, p, kHarnessHdr + n, 0, (struct sockaddr *)&a, sizeof(a));
		FD_ZERO(&r); FD_SET(s, &r);
		while (select(s + 1, &r, NULL, NULL, &tv) > 0) {
			ssize_t got = recv(s, q, cap, 0);
			if (got >= 16 && HarnGet32(q + 4) == seq) { k = got; break; }
			tv.tv_sec = 0; tv.tv_usec = 100000;
		}
	}
	close(s);
	return k;
}

/* EXEC 'G': through the agent in the GUI session, over loopback. Its output
 * lands in a file, which saves relaying the answer packet by packet. */
static void viaAgent(const char *cmd) {
	char outPath[] = "/var/tmp/os9lives-gui.XXXXXX";
	uint8_t body[kHarnessMaxPacket], q[2048];
	uint32_t n;
	ssize_t k;
	FILE *f;
	int fd;

	if (agentAsk(kHarnCmdPing, NULL, 0, 4, q, sizeof(q)) < 0) {
		failed("no GUI agent answering: is someone logged in?", 0); return;
	}
	fd = mkstemp(outPath);
	if (fd < 0) { failed("temporary file", errno); return; }
	close(fd);
	chmod(outPath, 0666);
	n = (uint32_t)snprintf((char *)body, sizeof(body), "F%s%c%s", outPath, 0, cmd);
	if (n >= sizeof(body)) { failed("command too long", 0); unlink(outPath); return; }
	k = agentAsk(kHarnCmdExec, body, n, kExecSeconds, q, sizeof(q));
	if (k < 0) { failed("the GUI agent did not finish in time", 0); unlink(outPath); return; }
	if ((f = fopen(outPath, "r")) != NULL) {
		gTextLen += (uint32_t)fread(gText + gTextLen, 1, sizeof(gText) - 64 - gTextLen, f);
		fclose(f);
	}
	unlink(outPath);
	if (HarnGet32(q) != kHarnOk) {
		uint32_t m = HarnGet32(q + 8) - 4;
		if (m > (uint32_t)k - 16) m = (uint32_t)k - 16;
		gStatus = kHarnErr;
		say("%.*s", (int)m, (char *)q + 16);
	}
}

/* In the agent: 'F' output-file NUL command. */
static void agentExec(const uint8_t *p, uint32_t n) {
	char path[256], cmd[1200];
	const char *nul;
	FILE *f;
	int rc;
	if (n < 3 || p[0] != 'F') { failed("bad request", 0); return; }
	nul = memchr(p + 1, 0, n - 1);
	if (!nul || (size_t)(nul - (const char *)p - 1) >= sizeof(path)) { failed("bad request", 0); return; }
	memcpy(path, p + 1, (size_t)(nul - (const char *)p - 1));
	path[nul - (const char *)p - 1] = 0;
	if (strncmp(path, "/var/tmp/os9lives-gui.", 22) != 0) { failed("bad request", 0); return; }
	snprintf(cmd, sizeof(cmd), "%.*s", (int)(n - (uint32_t)(nul + 1 - (const char *)p)), nul + 1);
	rc = runShell(cmd, kExecSeconds - 5);
	f = fopen(path, "w");
	if (f) { fwrite(gText, 1, gTextLen, f); fclose(f); }
	gTextLen = 0; gText[0] = 0;
	if (rc != 0 && gStatus == kHarnOk) { gStatus = kHarnErr; say("exit %d\n", rc); }
}

/* ------------------------------------------------------------ commands --- */

static void doPing(void) {
	char ip[32], ver[64] = "?";
	struct timeval boot;
	size_t len = sizeof(boot);
	int mib[2] = { CTL_KERN, KERN_BOOTTIME };
	long up = 0;
	FILE *f = popen("/usr/bin/sw_vers -productVersion 2>/dev/null", "r");
	if (f) { if (fgets(ver, sizeof(ver), f)) ver[strcspn(ver, "\n")] = 0; pclose(f); }
	if (sysctl(mib, 2, &boot, &len, NULL, 0) == 0) up = (long)(time(NULL) - boot.tv_sec);
	myIp(gIface, ip, sizeof(ip));
	/* "uptime" in ticks, as the Mac OS 9 harness counts. */
	say("os9lives-harness version %d (Mac OS X %s)\nbuild: %s %s\nuptime: %ld\n"
	    "ip: %s\nsession: osx-%lu\nsystem: Mac OS X %s\n",
	    kHarnessVersion, ver, __DATE__, __TIME__, up * 60, ip,
	    (unsigned long)gStarted, ver);
}

static int      gStage = -1;
static uint32_t gStageSize;

static void doBegin(const uint8_t *p, uint32_t n) {
	if (n < 4) { failed("bad request", 0); return; }
	if (gStage >= 0) close(gStage);
	gStage = open(kStaging, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (gStage < 0) { failed("cannot create the staging file", errno); return; }
	gStageSize = HarnGet32(p);
	if (ftruncate(gStage, (off_t)gStageSize) != 0) {
		failed("not enough disk space", errno); close(gStage); gStage = -1; return;
	}
	note("receiving %lu bytes", (unsigned long)gStageSize);
}

static void doData(const uint8_t *p, uint32_t n) {
	uint32_t off;
	if (gStage < 0 || n < 4) { failed("no transfer in progress", 0); return; }
	off = HarnGet32(p);
	if (off > gStageSize || n - 4 > gStageSize - off) { failed("data beyond the end of the file", 0); return; }
	if (pwrite(gStage, p + 4, n - 4, (off_t)off) != (ssize_t)(n - 4)) failed("write failed", errno);
}

static uint8_t *stagedBytes(void) {
	uint8_t *b = malloc(gStageSize ? gStageSize : 1);
	if (b && pread(gStage, b, gStageSize, 0) != (ssize_t)gStageSize) { free(b); b = NULL; }
	return b;
}

static void doEnd(const uint8_t *p, uint32_t n) {
	uint8_t *b;
	if (gStage < 0 || n < 8) { failed("no transfer in progress", 0); return; }
	b = stagedBytes();
	if (!b) { failed("cannot read the file back", errno); return; }
	if (HarnGet32(p) != gStageSize || HarnGet32(p + 4) != HarnCrc(0, b, gStageSize))
		failed("checksum mismatch: the file arrived damaged", 0);
	else
		say("received %lu bytes, checksum good\n", (unsigned long)gStageSize);
	free(b);
}

static int writeAll(const char *path, const uint8_t *b, uint32_t n) {
	char tmp[1100];
	int fd;
	snprintf(tmp, sizeof(tmp), "%s.os9lives-new", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return errno;
	if (write(fd, b, n) != (ssize_t)n) { int e = errno; close(fd); unlink(tmp); return e ? e : EIO; }
	close(fd);
	if (rename(tmp, path) != 0) { int e = errno; unlink(tmp); return e; }
	return 0;
}

static uint16_t crc16(const uint8_t *p, uint32_t n) {          /* XMODEM */
	uint16_t c = 0;
	int k;
	while (n--) {
		c ^= (uint16_t)(*p++ << 8);
		for (k = 0; k < 8; k++) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
	}
	return c;
}

static int isMacBinary(const uint8_t *b, uint32_t n) {
	uint32_t d, r;
	if (n < 128 || b[0] != 0 || b[74] != 0 || b[1] < 1 || b[1] > 63) return 0;
	d = HarnGet32(b + 83); r = HarnGet32(b + 87);
	if ((uint64_t)128 + ((d + 127) & ~127u) + r > n) return 0;
	return crc16(b, 124) == (uint16_t)((b[124] << 8) | b[125]) ||
	       memcmp(b + 102, "mBIN", 4) == 0;
}

/* Into folder `dir`: the data fork, the resource fork, type, creator, flags. */
static void unpackMacBinary(const uint8_t *b, const char *dir) {
	char name[512], path[1100], rpath[1200];
	uint32_t d = HarnGet32(b + 83), r = HarnGet32(b + 87), i;
	CFStringRef s;
	int e;
	struct attrlist al;
	uint8_t fi[32];

	s = CFStringCreateWithBytes(NULL, b + 2, b[1], kCFStringEncodingMacRoman, false);
	if (!s || !CFStringGetFileSystemRepresentation(s, name, sizeof(name))) {
		if (s) CFRelease(s);
		failed("cannot convert the file's name", 0); return;
	}
	CFRelease(s);
	for (i = 0; name[i]; i++) if (name[i] == '/') name[i] = ':';
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if ((e = writeAll(path, b + 128, d)) != 0) { failed("cannot write the data fork", e); return; }
	if (r) {
		int fd;
		snprintf(rpath, sizeof(rpath), "%s/..namedfork/rsrc", path);
		fd = open(rpath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (fd < 0 || write(fd, b + 128 + ((d + 127) & ~127u), r) != (ssize_t)r) {
			if (fd >= 0) close(fd);
			failed("cannot write the resource fork", errno); return;
		}
		close(fd);
	}
	memset(fi, 0, sizeof(fi));
	memcpy(fi, b + 65, 8);                              /* type, creator */
	fi[8] = b[73]; fi[9] = b[101];                      /* Finder flags */
	fi[8] &= (uint8_t)~0x01;                            /* not "on desk" */
	fi[9] &= (uint8_t)~0x01;                            /* not "inited": let the Finder place it */
	memset(&al, 0, sizeof(al));
	al.bitmapcount = ATTR_BIT_MAP_COUNT;
	al.commonattr = ATTR_CMN_FNDRINFO;
	if (setattrlist(path, &al, fi, sizeof(fi), 0) != 0) say("(type and creator not set: %s)\n", strerror(errno));
	say("installed %s (%lu + %lu bytes, %.4s/%.4s)\n", path, (unsigned long)d,
	    (unsigned long)r, (const char *)b + 65, (const char *)b + 69);
	note("installed %s", path);
}

static void doInstall(const uint8_t *p, uint32_t n) {
	char path[1024], parent[1024], q[2100], *slash;
	struct stat st;
	uint8_t *b;
	int e;

	if (gStage < 0) { failed("nothing received", 0); return; }
	if (n < 2 || p[0] != 'P') {
		failed("on Mac OS X, give a path: install FILE /path/to/folder-or-file", 0); return;
	}
	posixPath(p + 1, n - 1, path, sizeof(path));
	b = stagedBytes();
	if (!b) { failed("cannot read the staged file", errno); return; }
	if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
		if (isMacBinary(b, gStageSize)) unpackMacBinary(b, path);
		else failed("that is a folder, and the file is not MacBinary: give the full path", 0);
	} else {
		snprintf(parent, sizeof(parent), "%s", path);
		if ((slash = strrchr(parent, '/')) != NULL && slash != parent) {
			*slash = 0;
			if (stat(parent, &st) != 0) {
				shellQuote(parent, q + 9, sizeof(q) - 9);
				memcpy(q, "mkdir -p ", 9);
				(void)system(q);
			}
		}
		if ((e = writeAll(path, b, gStageSize)) != 0) failed("cannot write it", e);
		else { say("installed %s (%lu bytes)\n", path, (unsigned long)gStageSize); note("installed %s", path); }
	}
	free(b);
}

static void doFetch(const uint8_t *p, uint32_t n) {
	char path[1100];
	uint32_t off, count = 0;
	struct stat st;
	int fd, rsrc = 0;
	ssize_t got;

	if (n < 5 || n - 4 > 1000) { failed("bad request", 0); return; }
	off = HarnGet32(p);
	if (n - 4 > 5 && memcmp(p + 4, "rsrc ", 5) == 0) { rsrc = 1; p += 5; n -= 5; }
	posixPath(p + 4, n - 4, path, sizeof(path) - 20);
	if (rsrc) strcat(path, "/..namedfork/rsrc");
	fd = open(path, O_RDONLY);
	if (fd < 0) { failed("cannot open it", errno); return; }
	if (fstat(fd, &st) != 0) { failed("cannot read it", errno); close(fd); return; }
	if (off < (uint64_t)st.st_size) {
		count = (uint32_t)((uint64_t)st.st_size - off);
		if (count > kHarnessFetchMax) count = kHarnessFetchMax;
		got = pread(fd, gText + 4, count, (off_t)off);
		if (got < 0) { failed("cannot read it", errno); close(fd); return; }
		count = (uint32_t)got;
	}
	close(fd);
	HarnPut32((uint8_t *)gText, st.st_size > 0xFFFFFFFFLL ? 0xFFFFFFFFu : (uint32_t)st.st_size);
	gTextLen = 4 + count;
}

static void doList(const uint8_t *p, uint32_t n) {
	char path[1024], full[2100];
	DIR *d;
	struct dirent *e;
	struct stat st;
	posixPath(p, n, path, sizeof(path));
	d = opendir(path);
	if (!d) { failed("cannot open that folder", errno); return; }
	while ((e = readdir(d)) != NULL) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
		snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
		if (lstat(full, &st) != 0) { say("%s\t?\n", e->d_name); continue; }
		if (S_ISDIR(st.st_mode)) say("%s/\n", e->d_name);
		else say("%s\t%lld\n", e->d_name, (long long)st.st_size);
	}
	closedir(d);
}

static void doExec(const uint8_t *p, uint32_t n) {
	char cmd[1200];
	int rc;
	if (gAgent) { agentExec(p, n); return; }
	if (n < 2 || (p[0] != 'R' && p[0] != 'G') || n - 1 >= sizeof(cmd)) { failed("bad request", 0); return; }
	memcpy(cmd, p + 1, n - 1); cmd[n - 1] = 0;
	note("exec%s: %s", p[0] == 'G' ? " (gui)" : "", cmd);
	if (p[0] == 'G') { viaAgent(cmd); return; }
	rc = runShell(cmd, kExecSeconds);
	if (rc != 0 && gStatus == kHarnOk) { gStatus = kHarnErr; say("exit %d\n", rc); }
}

static void doRestart(void) {
	pid_t pid;
	say("restarting\n");
	note("restart requested");
	pid = fork();
	if (pid == 0) {
		sleep(2);
		execl("/sbin/shutdown", "shutdown", "-r", "now", (char *)NULL);
		_exit(1);
	}
}

static void doLaunch(const uint8_t *p, uint32_t n) {
	char path[1024], cmd[2200];
	posixPath(p, n, path, sizeof(path));
	snprintf(cmd, sizeof(cmd), "/usr/bin/open ");
	shellQuote(path, cmd + strlen(cmd), sizeof(cmd) - strlen(cmd));
	viaAgent(cmd);
}

static void handle(const uint8_t *p, uint32_t n) {
	uint32_t tag = HarnGet32(p), seq = HarnGet32(p + 4), len = HarnGet32(p + 8);
	const uint8_t *body = p + kHarnessHdr;
	int again;

	if (n < kHarnessHdr || len > n - kHarnessHdr) return;
	again = gDone.have && gDone.enet == gFromEnet &&
	        (gFromEnet ? memcmp(gDone.hw, gFromHw, 6) == 0
	                   : gDone.from.sin_addr.s_addr == gFrom.sin_addr.s_addr &&
	                     gDone.from.sin_port == gFrom.sin_port);
	if (tag == kHarnCmdMore) {
		if (again && len >= 8 && HarnGet32(body) == gDone.seq) answer(seq, HarnGet32(body + 4));
		return;
	}
	if (again && gDone.seq == seq && gDone.tag == tag) { answer(seq, 0); return; }

	gTextLen = 0; gText[0] = 0;
	gStatus = kHarnOk;
	if (gAgent && tag != kHarnCmdExec && tag != kHarnCmdPing) {
		failed("the GUI agent only runs commands", 0);
	} else switch (tag) {
	case kHarnCmdPing:    doPing(); break;
	case kHarnCmdBegin:   doBegin(body, len); break;
	case kHarnCmdData:    doData(body, len); break;
	case kHarnCmdEnd:     doEnd(body, len); break;
	case kHarnCmdInstall: doInstall(body, len); break;
	case kHarnCmdFetch:   doFetch(body, len); break;
	case kHarnCmdList:    doList(body, len); break;
	case kHarnCmdExec:    doExec(body, len); break;
	case kHarnCmdRestart: doRestart(); break;
	case kHarnCmdLaunch:  doLaunch(body, len); break;
	case kHarnCmdProcs:   (void)runShell("ps axww -o pid,user,%cpu,rss,command", 20); break;
	case kHarnCmdBootDev: (void)runShell("/usr/sbin/nvram boot-device", 10); break;
	case kHarnCmdStatus:
		doPing();
		(void)runShell("echo; /usr/bin/sw_vers; echo; /sbin/ifconfig -a | egrep '^[a-z]|inet |status'; "
		               "echo; /bin/df -h; echo; /usr/sbin/system_profiler SPAirPortDataType 2>/dev/null | head -40", 60);
		break;
	default:
		failed("not something the Mac OS X harness does", 0);
		break;
	}
	gDone.have = 1;
	gDone.enet = gFromEnet;
	gDone.from = gFrom;
	memcpy(gDone.hw, gFromHw, 6);
	gDone.seq = seq;
	gDone.tag = tag;
	answer(seq, 0);
}

/* ---------------------------------------------------------------- main --- */

static void readUdp(void) {
	uint8_t b[2048];
	socklen_t fl = sizeof(gFrom);
	ssize_t n = recvfrom(gUdp, b, sizeof(b), 0, (struct sockaddr *)&gFrom, &fl);
	in_addr_t a;
	if (n < (ssize_t)kHarnessHdr) return;
	a = gFrom.sin_addr.s_addr;
	if (a != htonl(INADDR_LOOPBACK) && (a & gMask) != (gNet & gMask)) return;
	gFromEnet = 0;
	handle(b, (uint32_t)n);
}

static void readBpf(void) {
	ssize_t n = read(gBpf, gBpfBuf, gBpfLen);
	uint8_t *q = gBpfBuf;
	while (n > 0 && q < gBpfBuf + n) {
		struct bpf_hdr *h = (struct bpf_hdr *)q;
		uint8_t *f = q + h->bh_hdrlen;
		uint32_t cap = h->bh_caplen;
		if (cap >= 14 + kHarnessHdr && memcmp(f + 6, gMyMac, 6) != 0) {
			uint32_t len = HarnGet32(f + 14 + 8), have = cap - 14;
			if (kHarnessHdr + len < have) have = kHarnessHdr + len;   /* padding */
			memcpy(gFromHw, f + 6, 6);
			gFromEnet = 1;
			handle(f + 14, have);
		}
		q += BPF_WORDALIGN(h->bh_hdrlen + h->bh_caplen);
	}
}

static int usage(void) {
	fprintf(stderr, "usage: os9lives-harness [--agent] [-i IFACE] [-n NET/BITS]\n");
	return 2;
}

int main(int argc, char **argv) {
	const char *net = "192.168.50.0/24";
	int i, bits;
	char nb[32], *slash;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--agent")) gAgent = 1;
		else if (!strcmp(argv[i], "-i") && i + 1 < argc) gIface = argv[++i];
		else if (!strcmp(argv[i], "-n") && i + 1 < argc) net = argv[++i];
		else return usage();
	}
	snprintf(nb, sizeof(nb), "%s", net);
	bits = 32;
	if ((slash = strchr(nb, '/')) != NULL) { *slash = 0; bits = atoi(slash + 1); }
	gNet = inet_addr(nb);
	gMask = bits <= 0 ? 0 : htonl(0xFFFFFFFFu << (32 - (bits > 32 ? 32 : bits)));

	signal(SIGPIPE, SIG_IGN);
	signal(SIGCHLD, SIG_DFL);
	gStarted = time(NULL);
	/* A second agent (one from launchd, one from the installer) just leaves. */
	if (openUdp() != 0) {
		if (gAgent) return 0;
		/* The daemon starts before the network sometimes: keep trying. */
		while (openUdp() != 0) sleep(5);
	}
	if (!gAgent) {
		if (openBpf() != 0) note("no raw Ethernet on %s (UDP only)", gIface);
		else note("raw Ethernet on %s", gIface);
	}
	note("%s listening on UDP %d", gAgent ? "GUI agent" : "harness",
	     gAgent ? kAgentPort : kHarnessPort);

	for (;;) {
		fd_set r;
		int max = gUdp;
		struct timeval tv = { 5, 0 };
		FD_ZERO(&r);
		FD_SET(gUdp, &r);
		if (gBpf >= 0) { FD_SET(gBpf, &r); if (gBpf > max) max = gBpf; }
		if (select(max + 1, &r, NULL, NULL, &tv) <= 0) {
			while (waitpid(-1, NULL, WNOHANG) > 0) {}          /* restart's child */
			continue;
		}
		if (FD_ISSET(gUdp, &r)) readUdp();
		if (gBpf >= 0 && FD_ISSET(gBpf, &r)) readBpf();
	}
}
