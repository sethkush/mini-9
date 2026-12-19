"""Decode a dump of the btCt control block (src/btd/btctl.h)."""
import struct, sys
b = open(sys.argv[1], "rb").read()
u = lambda o: struct.unpack(">I", b[o:o + 4])[0]
mac = lambda o: ":".join("%02X" % x for x in b[o:o + 6])
cstr = lambda o, n: b[o:o + n].split(b"\0")[0].decode("mac_roman")
K = ["other", "mouse", "keyboard", "audio", "phone", "computer"]
print("magic %r version %d running %d" % (b[0:4], u(4), u(12)))
n = u(16)
for i in range(n):
    o = 20 + 8 * i
    print("  dev %d %s state %d hid %d kind %s name %r" % (i, mac(o), b[o + 6], b[o + 7], K[b[1126 + i]] if b[1126 + i] < 6 else b[1126 + i], cstr(732 + 32 * i, 32)))
o = 376                                     # pairSeq (after rawSeq raw keySeq keyAddr key)
print("pairSeq %d state %d nFound %d" % (u(o), u(o + 4), u(o + 8)))
print("rawSeq %d" % u(84))
print("avSeq %d avAddr %s avState %d avPackets %d" % (u(988), mac(992), u(1000), u(1004)))
print("acl credits %d queued %d busy %d sent %d done %d" % (u(1008), u(1012), u(1016), u(1020), u(1024)))
if len(b) >= 1176: print("panAddr %s panState %d" % (mac(1164), u(1172)))
if len(b) >= 1188: print("serAddr %s serState %d" % (mac(1176), u(1184)))
if len(b) >= 1196: print("pin %r" % b[1188:1196].split(b"\0")[0].decode())
if len(b) >= 1356: print("sendSeq %d sendAddr %s sendState %d sendDone %d/%d msg %r stopSeq %d" % (u(1196), mac(1200), u(1276), u(1284), u(1280), b[1288:1352].split(b"\0")[0].decode("mac_roman"), u(1352)))
if len(b) >= 1164: print("devFrag %d devPer %d devFlags %d speakerMuteHeld %d" % (u(1148), u(1152), u(1156), u(1160)))
print("forgetSeq %d remoteWake %d settingsSeq %d power %d discoverable %d" % (u(1028), u(1040), u(1044), u(1048), u(1052)))
print("name %r addr %s linkSeq %d" % (cstr(1056, 64), mac(1120), u(1136)))
if len(b) >= 1452: print("voiceSeq %d voiceAddr %s voiceState %d in %d out %d msg %r hangSeq %d tone %d record %d" % (u(1356), mac(1360), u(1368), u(1372), u(1376), b[1380:1444].split(b"\0")[0].decode("mac_roman"), u(1444), b[1448], b[1449]))
