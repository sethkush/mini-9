"""A BlueZ pairing agent for bluez.sh: legacy PIN 0000 (as headphones),
every service authorized; logs what BlueZ asks. Run as root."""
import dbus, dbus.service, dbus.mainloop.glib, sys
from gi.repository import GLib
dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
bus = dbus.SystemBus()
P = "/os9lives/agent"
class Agent(dbus.service.Object):
    def log(self, *a): print("agent:", *a, flush=True)
    @dbus.service.method("org.bluez.Agent1", in_signature="o", out_signature="s")
    def RequestPinCode(self, dev): self.log("PIN asked by", dev, "-> 0000"); return "0000"
    @dbus.service.method("org.bluez.Agent1", in_signature="o", out_signature="u")
    def RequestPasskey(self, dev): self.log("passkey asked by", dev); return dbus.UInt32(0)
    @dbus.service.method("org.bluez.Agent1", in_signature="ou", out_signature="")
    def RequestConfirmation(self, dev, n): self.log("confirm", dev, n)
    @dbus.service.method("org.bluez.Agent1", in_signature="o", out_signature="")
    def RequestAuthorization(self, dev): self.log("authorize", dev)
    @dbus.service.method("org.bluez.Agent1", in_signature="os", out_signature="")
    def AuthorizeService(self, dev, uuid): self.log("service", dev, uuid)
    @dbus.service.method("org.bluez.Agent1", in_signature="", out_signature="")
    def Cancel(self): self.log("cancelled")
    @dbus.service.method("org.bluez.Agent1", in_signature="", out_signature="")
    def Release(self): self.log("released")
Agent(bus, P)
m = dbus.Interface(bus.get_object("org.bluez", "/org/bluez"), "org.bluez.AgentManager1")
m.RegisterAgent(P, "KeyboardDisplay"); m.RequestDefaultAgent(P)
print("agent: registered", flush=True)
GLib.MainLoop().run()
