"""linuxbox as Bluetooth headphones (an A2DP sink), behaving like real ones.

usage (root): fakesink.py [SECS] [options]
  --profile P   what the headphones offer (default "multi"):
                  multi   AAC sink, then an aptX sink, then SBC (as many
                          current headphones list them: SBC is not first)
                  sbc     SBC only, the spec's mandatory set, bitpool 2-53
                  budget  SBC only, 44.1/48 kHz, bitpool 2-35 (cheap ones)
  --call MAC    power-on behaviour: the headphones connect to the Mac
                themselves (SDP for an audio source first), set the stream
                up as initiator and wait for the Mac to start it
  --lenient     the old fake: answer yes to everything
  --stay        keep going after the Mac closes the stream
  --refuse-start N  refuse the first N STARTs (busy headphones), to test
                the Mac's recovery
  --buttons B,B...  once streaming, press these on the remote control
                (AVRCP pass through, press and release, ~1 s apart):
                vol+ vol- mute play pause stop next prev; every answer is
                checked
  --wait-avctp  do not open the remote control channel: wait for the Mac
                (some headphones do)

Strict by default, as headphones are: commands for a stream endpoint that
does not exist, or in the wrong state, are rejected with the AVDTP error;
a configuration outside the endpoint's capabilities is rejected with the
A2DP error; the media channel's MTU is 895 (a common value); every media
packet is checked (RTP header, sequence, timestamp step, SBC frame header
against the configuration, bitpool within the configured range, packet
within the MTU) and problems are counted. Like most headphones, they also
try to open the remote control channel (AVCTP, PSM 23) once the stream is
open, and carry on if the Mac refuses.

The stream is saved to /tmp/a2dp.sbc and packet timing to /tmp/a2dp.times
(for audiotest.py, a2dpcheck.py)."""
import select, signal, socket, struct, sys, threading, time
def _term(*a):
    signal.signal(signal.SIGTERM, signal.SIG_IGN)      # sudo passes the same signal on: once is enough
    raise KeyboardInterrupt
signal.signal(signal.SIGTERM, _term)

args = sys.argv[1:]
secs = float(args.pop(0)) if args and not args[0].startswith("--") else 60
def opt(name, default=None):
    if name in args:
        i = args.index(name); v = args[i + 1] if default is not None else True
        del args[i:i + (2 if default is not None else 1)]; return v
    return default if default is not None else False
profile = opt("--profile", "multi"); call = opt("--call", ""); lenient = opt("--lenient"); stay = opt("--stay")
refuse_start = int(opt("--refuse-start", "0"))           # refuse the first N STARTs (busy headphones)
buttons = [b for b in opt("--buttons", "").split(",") if b]   # pressed once streaming, ~1 s apart
wait_avctp = opt("--wait-avctp")                          # leave opening AVCTP to the Mac
IMTU = 895
SOL_L2CAP, L2CAP_OPTIONS = 6, 1

def log(*a): print("%7.2f" % (time.time() - T0), *a, flush=True)
T0 = time.time()

# ---- stream endpoints: (seid, codec type, codec capability bytes)
SBC_ALL = bytes([0xFF, 0xFF, 2, 53])        # 16/32/44.1/48, all modes, all blocks/subbands/allocations
AAC = bytes([0x80, 0x01, 0x8C, 0x84, 0xE2, 0x00])   # MPEG-2 AAC LC, 44.1/48 kHz, 1-2 ch, VBR, 320 kbit/s
APTX = bytes([0x4F, 0, 0, 0, 0x01, 0x00, 0x32])     # vendor 0x004F (APT), codec 0x0001, 44.1/48, stereo
PROFILES = {
    "multi":  [(1, 2, AAC), (2, 0xFF, APTX), (3, 0, SBC_ALL)],
    "sbc":    [(1, 0, SBC_ALL)],
    "budget": [(1, 0, bytes([0x3F, 0xFF, 2, 35]))],
}
if profile not in PROFILES: sys.exit("profile: " + " ".join(PROFILES))
SEPS = {s: {"codec": c, "caps": b, "state": "idle", "cfg": None} for s, c, b in PROFILES[profile]}

def caps(seid, all_):
    sep = SEPS[seid]
    b = bytes([1, 0])                                       # media transport
    b += bytes([4, 2, 0x02, 0x00])                          # content protection: SCMS-T (most headphones list it)
    b += bytes([7, 2 + len(sep["caps"]), 0 << 4, sep["codec"]]) + sep["caps"]
    if all_: b += bytes([8, 0])                             # delay reporting: only in GET_ALL_CAPABILITIES
    return b

def one_bit(v): return v and not (v & (v - 1))
def check_sbc(want, have):
    """A2DP error for an SBC configuration, or 0."""
    f, m = want[0] >> 4, want[0] & 15
    bl, sb, al = want[1] >> 4, (want[1] >> 2) & 3, want[1] & 3
    if not one_bit(f): return 0xC3
    if not f & (have[0] >> 4): return 0xC4
    if not one_bit(m): return 0xC5
    if not m & (have[0] & 15): return 0xC6
    if not one_bit(bl): return 0xDD
    if not one_bit(sb): return 0xC7
    if not one_bit(al): return 0xC9
    if want[2] < 2 or want[2] > want[3]: return 0xCB
    if want[2] < have[2]: return 0xCC
    if want[3] > 250: return 0xCD
    if want[3] > have[3]: return 0xCE
    return 0

def parse_cats(b):
    out, i = {}, 0
    while i + 1 < len(b):
        out[b[i]] = b[i + 2:i + 2 + b[i + 1]]; i += 2 + b[i + 1]
    return out

def check_config(sep, cats):
    """(category, error) for a SET_CONFIGURATION, or None."""
    for c in cats:
        if c not in (1, 4, 7, 8): return (c, 0x17)          # BAD_SERV_CATEGORY
    if 1 not in cats: return (1, 0x17)
    if cats[1]: return (1, 0x23)                            # BAD_MEDIA_TRANSPORT_FORMAT
    if 7 not in cats: return (7, 0x17)
    c = cats[7]
    if len(c) < 2 or c[0] >> 4 != 0: return (7, 0xC1)
    if c[1] != sep["codec"]: return (7, 0xC2)
    if sep["codec"] == 0:
        if len(c) != 6: return (7, 0xC1)
        e = check_sbc(c[2:], sep["caps"])
        if e: return (7, e)
    return None

# ---- signalling
def recv_full(s):
    """One AVDTP message, joining start/continue/end packets."""
    p = s.recv(2048)
    if not p: return p
    pt = (p[0] >> 2) & 3
    if pt == 0: return p
    if pt != 1: return p                                    # a stray continue/end: hand it on as is
    label_typ = p[0] & 0xF3; n = p[1]; body = p[3:]
    for _ in range(n - 1):
        q = s.recv(2048); body += q[1:]
    return bytes([label_typ, p[2]]) + body

class Sig:
    def __init__(s, sock): s.sock = sock; s.label = 0; s.wait = {}
    def answer(s, label, sigid, body=b""): s.sock.send(bytes([(label << 4) | 2, sigid]) + body)
    def reject(s, label, sigid, body): s.sock.send(bytes([(label << 4) | 3, sigid]) + body)
    def general_reject(s, label, sigid): s.sock.send(bytes([(label << 4) | 1, sigid]))
    def command(s, sigid, body=b"", timeout=4):
        """Our command; the answer (its type and body), other messages handled meanwhile."""
        s.label = (s.label + 1) & 15
        s.sock.send(bytes([s.label << 4, sigid]) + body)
        end = time.time() + timeout
        while time.time() < end:
            r, _, _ = select.select([s.sock], [], [], end - time.time())
            if not r: break
            p = recv_full(s.sock)
            if not p: raise OSError("signalling closed")
            if p[0] & 3 and p[0] >> 4 == s.label and (p[1] & 0x3F) == sigid: return p[0] & 3, p[2:]
            handle(s, p)
        return None, b""

stats = {"bad": {}, "pkts": 0}
def bad(what):
    stats["bad"][what] = stats["bad"].get(what, 0) + 1
    if stats["bad"][what] <= 3: log("MEDIA PROBLEM:", what)

def handle(sig, p):
    """A message from the Mac."""
    label, typ, sigid = p[0] >> 4, p[0] & 3, p[1] & 0x3F
    body = p[2:]
    if typ != 0:
        log("unexpected answer %s" % p.hex()); return
    log("Mac: %s %s" % (NAMES.get(sigid, "%02x" % sigid), body.hex()))
    if lenient:
        hdr = bytes([(label << 4) | 2, sigid])
        if sigid == 1: sig.sock.send(hdr + bytes([1 << 2, 1 << 3]))
        elif sigid in (2, 0x0C): sig.sock.send(hdr + bytes([1, 0, 7, 6, 0, 0, 0xFF, 0xFF, 2, 53]))
        else:
            sig.sock.send(hdr)
            if sigid == 3: SEPS.setdefault(1, {"codec": 0, "caps": SBC_ALL, "state": "idle", "cfg": None})["cfg"] = parse_cats(body[2:]).get(7)
            if sigid == 7: state["streaming"] = True
            if sigid == 8: state["closed"] = True
        return
    seid = body[0] >> 2 if body else 0
    sep = SEPS.get(seid)
    if sigid == 0x01:                                       # DISCOVER
        out = b""
        for s, e in sorted(SEPS.items()):
            out += bytes([(s << 2) | (2 if e["state"] != "idle" else 0), (0 << 4) | (1 << 3)])   # audio, sink
        sig.answer(label, sigid, out)
    elif sigid in (0x02, 0x0C):                             # GET_(ALL_)CAPABILITIES
        if not sep: sig.reject(label, sigid, bytes([0x12])); return
        sig.answer(label, sigid, caps(seid, sigid == 0x0C))
    elif sigid == 0x03:                                     # SET_CONFIGURATION
        if not sep: sig.reject(label, sigid, bytes([0, 0x12])); return
        if sep["state"] != "idle": sig.reject(label, sigid, bytes([0, 0x13])); return
        cats = parse_cats(body[2:])
        e = check_config(sep, cats)
        if e: log("rejected the configuration: category %d error %02X" % e); sig.reject(label, sigid, bytes(e)); return
        sep["state"] = "configured"; sep["cfg"] = cats[7]; state["seid"] = seid
        log("configured endpoint %d: %s" % (seid, describe(cats[7])))
        sig.answer(label, sigid)
    elif sigid == 0x04:                                     # GET_CONFIGURATION
        if not sep: sig.reject(label, sigid, bytes([0x12])); return
        if sep["state"] == "idle": sig.reject(label, sigid, bytes([0x31])); return
        sig.answer(label, sigid, bytes([1, 0, 7, len(sep["cfg"])]) + sep["cfg"])
    elif sigid == 0x06:                                     # OPEN
        if not sep: sig.reject(label, sigid, bytes([0x12])); return
        if sep["state"] != "configured": sig.reject(label, sigid, bytes([0x31])); return
        sep["state"] = "open"; sig.answer(label, sigid)
    elif sigid == 0x07:                                     # START
        if not sep: sig.reject(label, sigid, bytes([body[0] if body else 0, 0x12])); return
        if not state["med"]: take_media(0.5)                # open at L2CAP already: a real stack knows it
        global refuse_start
        if refuse_start > 0:
            refuse_start -= 1; log("refusing START (as asked)"); sig.reject(label, sigid, bytes([body[0], 0x31])); return
        if sep["state"] != "open" or not state["med"]: sig.reject(label, sigid, bytes([body[0], 0x31])); return
        sep["state"] = "streaming"; state["streaming"] = True; sig.answer(label, sigid)
    elif sigid == 0x09:                                     # SUSPEND
        if not sep or sep["state"] != "streaming": sig.reject(label, sigid, bytes([body[0] if body else 0, 0x31])); return
        sep["state"] = "open"; sig.answer(label, sigid)
    elif sigid == 0x08:                                     # CLOSE
        if not sep: sig.reject(label, sigid, bytes([0x12])); return
        if sep["state"] not in ("open", "streaming"): sig.reject(label, sigid, bytes([0x31])); return
        sep["state"] = "idle"; sep["cfg"] = None; sig.answer(label, sigid); state["closed"] = True
    elif sigid == 0x0A:                                     # ABORT: always answered
        if sep: sep["state"] = "idle"; sep["cfg"] = None
        sig.answer(label, sigid)
    elif sigid == 0x0D:                                     # DELAY_REPORT: only for a source
        sig.reject(label, sigid, bytes([0x31]))
    else:
        sig.general_reject(label, sigid)

NAMES = {1: "DISCOVER", 2: "GET_CAPABILITIES", 3: "SET_CONFIGURATION", 4: "GET_CONFIGURATION", 5: "RECONFIGURE",
         6: "OPEN", 7: "START", 8: "CLOSE", 9: "SUSPEND", 0x0A: "ABORT", 0x0B: "SECURITY_CONTROL",
         0x0C: "GET_ALL_CAPABILITIES", 0x0D: "DELAY_REPORT"}

def describe(c):
    if len(c) == 6 and c[1] == 0:
        f = {8: 16000, 4: 32000, 2: 44100, 1: 48000}.get(c[2] >> 4, "?")
        m = {8: "mono", 4: "dual", 2: "stereo", 1: "joint"}.get(c[2] & 15, "?")
        return "SBC %s Hz %s, blocks %s, subbands %s, %s, bitpool %d-%d" % (
            f, m, {8: 4, 4: 8, 2: 12, 1: 16}.get(c[3] >> 4, "?"), {2: 4, 1: 8}.get((c[3] >> 2) & 3, "?"),
            {2: "SNR", 1: "loudness"}.get(c[3] & 3, "?"), c[4], c[5])
    return c.hex()

# ---- media checks
SBC_RATE = {0: 16000, 1: 32000, 2: 44100, 3: 48000}
def check_media(p):
    stats["pkts"] += 1
    if len(p) > IMTU: bad("packet of %d bytes over the MTU %d" % (len(p), IMTU))
    if len(p) < 13: bad("short packet"); return
    if p[0] >> 6 != 2: bad("RTP version %d" % (p[0] >> 6))
    if p[0] & 0x0F: bad("RTP CSRC count")
    pt = p[1] & 0x7F
    if pt < 96: bad("RTP payload type %d (not dynamic)" % pt)
    seq, ts = struct.unpack(">HI", p[2:8])
    nf = p[12] & 0x0F
    if p[12] & 0x80: bad("fragmented SBC frame")
    cfg = SEPS.get(state["seid"], {}).get("cfg")
    i, frames, samples = 13, 0, 0
    while i < len(p):
        if p[i] != 0x9C: bad("SBC sync byte"); break
        h = p[i + 1]
        rate, blocks = SBC_RATE[h >> 6], 4 * (((h >> 4) & 3) + 1)
        mode, alloc, sub = (h >> 2) & 3, (h >> 1) & 1, 8 if h & 1 else 4
        bp = p[i + 2]
        if cfg and cfg[1] == 0:
            want = cfg[2:]
            if {8: 16000, 4: 32000, 2: 44100, 1: 48000}.get(want[0] >> 4) != rate: bad("SBC rate %d not as configured" % rate)
            if {8: 0, 4: 1, 2: 2, 1: 3}.get(want[0] & 15) != mode: bad("SBC channel mode %d not as configured" % mode)
            if {8: 4, 4: 8, 2: 12, 1: 16}.get(want[1] >> 4) != blocks: bad("SBC blocks %d not as configured" % blocks)
            if {2: 4, 1: 8}.get((want[1] >> 2) & 3) != sub: bad("SBC subbands %d not as configured" % sub)
            if {2: 1, 1: 0}.get(want[1] & 3) != alloc: bad("SBC allocation not as configured")
            if not want[2] <= bp <= want[3]: bad("SBC bitpool %d outside %d-%d" % (bp, want[2], want[3]))
        ch = 1 if mode == 0 else 2
        if mode in (0, 1): fl = 4 + (4 * sub * ch) // 8 + (blocks * ch * bp + 7) // 8
        else: fl = 4 + (4 * sub * ch) // 8 + ((1 if mode == 3 else 0) * sub + blocks * bp + 7) // 8
        i += fl; frames += 1; samples += blocks * sub
    if frames != nf: bad("frame count %d in header, %d in packet" % (nf, frames))
    if i != len(p): bad("packet length does not end on a frame")
    if state["last"]:
        lseq, lts, lsamples = state["last"]
        if seq != (lseq + 1) & 0xFFFF: bad("sequence %d after %d" % (seq, lseq))
        elif (ts - lts) & 0xFFFFFFFF != lsamples: bad("timestamp step %d, %d samples sent" % ((ts - lts) & 0xFFFFFFFF, lsamples))
    state["last"] = (seq, ts, samples)

# ---- AVCTP / AVRCP: the headphones as remote control (controller)
OPS = {"vol+": 0x41, "vol-": 0x42, "mute": 0x43, "play": 0x44, "stop": 0x45, "pause": 0x46, "next": 0x4B, "prev": 0x4C}
avc = {"label": 0, "results": []}
def avc_cmd(s, frame, what):
    avc["label"] = (avc["label"] + 1) & 15
    s.send(bytes([avc["label"] << 4, 0x11, 0x0E]) + frame)
    s.settimeout(2)
    try:
        while True:
            r = s.recv(64)
            if r and r[0] >> 4 == avc["label"] and r[0] & 2: break
    except OSError as e:
        log("AVRCP %s: no answer (%s)" % (what, e)); avc["results"].append((what, "no answer")); return None
    finally: s.settimeout(None)
    if r[0] & 1: log("AVRCP %s: invalid profile (IPID)" % what); return None
    resp = {0x08: "NOT IMPLEMENTED", 0x09: "ACCEPTED", 0x0A: "REJECTED", 0x0C: "STABLE"}.get(r[3], "%02x" % r[3])
    if r[5] != frame[2]: resp += " (opcode %02x, asked %02x)" % (r[5], frame[2])
    avc["results"].append((what, resp))
    log("AVRCP %s: %s %s" % (what, resp, r[3:].hex()))
    return r[3:]

def avrcp_session(s):
    state["avctp"] = s
    avc_cmd(s, bytes([0x01, 0xFF, 0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF]), "UNIT INFO")
    avc_cmd(s, bytes([0x01, 0xFF, 0x31, 0x07, 0xFF, 0xFF, 0xFF, 0xFF]), "SUBUNIT INFO")
    # AVRCP 1.3+ controllers ask GET_CAPABILITIES (events supported): a 1.0 target says not implemented
    avc_cmd(s, bytes([0x01, 0x48, 0x00, 0x00, 0x19, 0x58, 0x10, 0x00, 0x00, 0x01, 0x03]), "GET_CAPABILITIES")
    for b in buttons:
        end = time.time() + 20
        while not state["streaming"] and time.time() < end: time.sleep(0.1)
        time.sleep(1.0)
        op = OPS[b]
        avc_cmd(s, bytes([0x00, 0x48, 0x7C, op, 0x00]), "%s press" % b)
        time.sleep(0.1)
        avc_cmd(s, bytes([0x00, 0x48, 0x7C, 0x80 | op, 0x00]), "%s release" % b)

def try_avrcp(addr):
    if wait_avctp: log("not opening the remote control channel: waiting for the Mac"); return
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.settimeout(8)
    try:
        s.connect((addr, 23)); s.settimeout(None); log("remote control channel (AVCTP) open (we opened it)")
    except OSError as e:
        log("remote control channel (AVCTP) refused: %s; carrying on without it" % e); return
    avrcp_session(s)

def avctp_listen():
    a = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    a.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    a.bind(("00:00:00:00:00:00", 23)); a.listen(1)
    while True:
        s, peer = a.accept()
        if state["avctp"]: s.close(); continue
        log("remote control channel (AVCTP) open (the Mac opened it)")
        threading.Thread(target=avrcp_session, args=(s,), daemon=True).start()

def sdp_has(addr, uuid):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    s.settimeout(10); s.connect((addr, 1))
    params = bytes([0x35, 3, 0x19]) + struct.pack(">H", uuid) + struct.pack(">H", 16) + b"\0"
    s.send(struct.pack(">BHH", 2, 1, len(params)) + params)
    r = s.recv(1024); s.close()
    return r[0] == 3 and struct.unpack(">H", r[7:9])[0] > 0

def l2(addr, psm, imtu=None):
    s = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
    if imtu: set_imtu(s, imtu)
    s.settimeout(15); s.connect((addr, psm)); s.settimeout(None); return s

def set_imtu(s, imtu):
    o = s.getsockopt(SOL_L2CAP, L2CAP_OPTIONS, 12)
    omtu, _, rest = struct.unpack("<HH8s", o)
    s.setsockopt(SOL_L2CAP, L2CAP_OPTIONS, struct.pack("<HH8s", omtu, imtu, rest))

def initiate(sig):
    """As headphones do at power-on: find the Mac's audio source, set it up."""
    _, d = sig.command(0x01)
    seps = [(d[i] >> 2, d[i] & 2, d[i + 1] >> 4, d[i + 1] >> 3 & 1) for i in range(0, len(d) - 1, 2)]
    log("Mac's endpoints:", seps)
    src = [s for s, inuse, media, tsep in seps if not inuse and media == 0 and tsep == 0]
    if not src: log("no free audio source on the Mac: waiting for it instead"); return
    t, c = sig.command(0x0C, bytes([src[0] << 2]))
    if t != 2: t, c = sig.command(0x02, bytes([src[0] << 2]))
    cats = parse_cats(c)
    if 7 not in cats or cats[7][1] != 0: log("Mac's source is not SBC:", c.hex()); return
    have = cats[7][2:]
    mine = SEPS[[s for s, e in SEPS.items() if e["codec"] == 0][0]]["caps"]
    pick = lambda bits, order: next((b for b in order if bits & b), 0)
    f = pick(have[0] >> 4 & mine[0] >> 4, (2, 1, 4, 8)); m = pick(have[0] & mine[0] & 15, (1, 2, 4, 8))
    bl = pick(have[1] >> 4 & mine[1] >> 4, (1, 2, 4, 8)); sb = pick(have[1] >> 2 & mine[1] >> 2 & 3, (1, 2))
    al = pick(have[1] & mine[1] & 3, (1, 2))
    lo, hi = max(have[2], mine[2]), min(have[3], mine[3])
    cfg = bytes([0, 0, f << 4 | m, bl << 4 | sb << 2 | al, lo, hi])
    sink = [s for s, e in SEPS.items() if e["codec"] == 0][0]
    t, c = sig.command(0x03, bytes([src[0] << 2, sink << 2, 1, 0, 7, 6]) + cfg)
    if t != 2: log("Mac refused our configuration:", c.hex()); return
    SEPS[sink]["state"] = "configured"; SEPS[sink]["cfg"] = cfg; state["seid"] = sink
    log("configured the Mac's source %d: %s" % (src[0], describe(cfg)))
    t, c = sig.command(0x06, bytes([src[0] << 2]))
    if t != 2: log("Mac refused OPEN:", c.hex()); return
    SEPS[sink]["state"] = "open"
    state["med"] = l2(state["peer"], 25, IMTU); log("media channel open (we opened it); waiting for the Mac to start")

def take_media(wait):
    srv.settimeout(wait)
    try: m, _ = srv.accept()
    except OSError: return
    finally: srv.settimeout(None)
    state["med"] = m
    o = struct.unpack("<HH8s", m.getsockopt(SOL_L2CAP, L2CAP_OPTIONS, 12))
    log("media channel open (MTU in %d, out %d)" % (o[1], o[0]))

state = {"med": None, "seid": 0, "streaming": False, "closed": False, "last": None, "avctp": None, "peer": None}
srv = socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP)
srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
set_imtu(srv, IMTU)
srv.bind(("00:00:00:00:00:00", 25)); srv.listen(2)
if not lenient: threading.Thread(target=avctp_listen, daemon=True).start()
log("profile %s%s: %s" % (profile, " (lenient)" if lenient else "",
    ", ".join("%d %s" % (s, {0: "SBC", 2: "AAC", 0xFF: "vendor"}[e["codec"]]) for s, e in sorted(SEPS.items()))))
sig = None
if call:
    state["peer"] = call
    for _ in range(6):                                      # headphones page for a while after power-on
        try:
            socket.socket(socket.AF_BLUETOOTH, socket.SOCK_SEQPACKET, socket.BTPROTO_L2CAP).connect((call, 1)); break
        except OSError as e:
            log("paging the Mac: %s; again" % e); time.sleep(5)
    try:
        src_rec = sdp_has(call, 0x110A); log("SDP: Mac %s an audio source record" % ("has" if src_rec else "has NO"))
        log("SDP: Mac %s a remote control target record" % ("has" if sdp_has(call, 0x110C) else "has no"))
    except OSError as e:
        log("SDP failed:", e); src_rec = False
    if not src_rec: log("real headphones would stop here (most look for the source record first); going on anyway")
    sig = Sig(l2(call, 25)); log("signalling open (we opened it)")
    time.sleep(1.0)                                         # many headphones give the source a moment first
    r, _, _ = select.select([sig.sock], [], [], 0)
    if not r: initiate(sig)
else:
    log("waiting for the Mac (AVDTP, PSM 25)")
    srv.settimeout(secs)
    sock, peer = srv.accept(); state["peer"] = peer[0]; sig = Sig(sock); log("signalling from", peer[0])
out = open("/tmp/a2dp.sbc", "wb")
arrivals = []; seqs = []; stamps = []
end = time.time() + secs; done = False; tried_avrcp = False
try:
  while time.time() < end and not done:
      if not tried_avrcp and not lenient and any(e["state"] in ("open", "streaming") for e in SEPS.values()):
          tried_avrcp = True; threading.Thread(target=try_avrcp, args=(state["peer"],), daemon=True).start()
      socks = [sig.sock, srv] + ([state["med"]] if state["med"] else [])
      r, _, _ = select.select(socks, [], [], 1)
      for s in r:
          if s is srv:
              m, _ = srv.accept()
              if state["med"]: log("a second media channel? closing it"); m.close(); continue
              if not lenient and not any(e["state"] == "open" for e in SEPS.values()):
                  log("media channel before OPEN: closing it"); m.close(); continue
              state["med"] = m
              o = struct.unpack("<HH8s", m.getsockopt(SOL_L2CAP, L2CAP_OPTIONS, 12))
              log("media channel open (MTU in %d, out %d)" % (o[1], o[0])); continue
          try: p = recv_full(s) if s is sig.sock else s.recv(4096)
          except OSError as e: log("closed:", e); done = True; break
          if not p:
              if s is state["med"]: log("media channel closed"); state["med"] = None; state["last"] = None; continue
              log("signalling closed")
              if stay and not call:                     # still on and connectable: the next setup
                  for e in SEPS.values(): e["state"] = "idle"; e["cfg"] = None
                  if state["med"]: state["med"].close()
                  state.update(med=None, streaming=False, closed=False, last=None)
                  srv.settimeout(max(1, end - time.time()))
                  try: sock, peer = srv.accept()
                  except OSError: done = True; break
                  finally: srv.settimeout(None)
                  sig = Sig(sock); log("signalling from", peer[0], "again"); tried_avrcp = False; break
              done = True; break
          if s is state["med"]:
              if not state["streaming"] or (not lenient and not any(e["state"] == "streaming" for e in SEPS.values())):
                  bad("media before START")
              arrivals.append(time.time()); seqs.append(struct.unpack(">H", p[2:4])[0]); stamps.append(struct.unpack(">I", p[4:8])[0])
              if not lenient: check_media(p)
              out.write(p[13:]); out.flush(); continue
          handle(sig, p)
          if state["closed"] and not stay: done = True
except KeyboardInterrupt:
    log("stopped")
out.close()
open("/tmp/a2dp.times", "w").write("".join("%.6f %d %d\n" % t for t in zip(arrivals, stamps, seqs)))
n = len(arrivals)
print("media packets:", n)
if n > 1:
    gaps = [b - a for a, b in zip(arrivals, arrivals[1:])]
    lost = sum((b - a - 1) & 0xFFFF for a, b in zip(seqs, seqs[1:]))
    span = arrivals[-1] - arrivals[0]
    print("span %.2f s, audio %.2f s, seq gaps %d, longest gap %.0f ms" % (span, (stamps[-1] - stamps[0]) / 44100, lost, 1000 * max(gaps)))
if avc["results"]:
    print("remote control:", "; ".join("%s %s" % r for r in avc["results"]))
if not lenient:
    print("media problems:", "none" if not stats["bad"] else "; ".join("%s x%d" % kv for kv in stats["bad"].items()))
