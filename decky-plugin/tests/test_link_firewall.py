"""KytyLink's port in the firewall: tools/kytyps5-native/kytylink-firewall.sh and those that call it, with a made-up ufw, firewalld, systemctl and ip,
which keep their rules in a folder. Nothing of this machine's is asked or changed: the script's PATH has the made-up ones and a few plain tools.

    python3 -m unittest discover -s decky-plugin/tests"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")
SCRIPT = os.path.join(REPO, "tools", "kytyps5-native", "kytylink-firewall.sh")
TOOLS = ("sh", "bash", "awk", "grep", "sed", "sort", "tr", "tail", "head", "cut", "cat", "rm", "chmod", "install", "dirname", "readlink", "getent", "python3")
V4, V6 = ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"), ("fe80::/10", "fc00::/7")

HEAD = """#!%s
import json, os, sys
HERE = os.path.dirname(os.path.realpath(__file__))
STATE = os.path.join(HERE, "..", "state.json")
args = sys.argv[1:]
with open(STATE) as f:
    s = json.load(f)
def end(text="", code=0):
    with open(STATE, "w") as f:
        json.dump(s, f)
    if text:
        print(text, file=sys.stderr if code > 1 else sys.stdout)
    sys.exit(code)
""" % sys.executable

# As ufw 0.36: a rule that is there with another verb or comment is changed, "delete" does not look at the comment
UFW = HEAD + """
if args[0] == "status":
    end(("Status: active\\nDefault: %s (incoming), allow (outgoing)" % s["ufw_default"]) if s["ufw"] else "Status: inactive")
if args == ["show", "added"]:
    end("Added user rules (see 'ufw status' for running firewall):\\n" + "\\n".join("ufw %s %s%s" % (v, r, " comment '%s'" % c if c else "") for r, (v, c) in s["ufw_rules"].items()))
s["changes"] += 1
if s["broken"]:
    end("ERROR: problem running ufw-init\\n", 1)
if args[0] == "delete":
    end("Rule deleted" if s["ufw_rules"].pop(" ".join(args[2:]), None) else "Could not delete non-existent rule")
comment = args[-1] if "comment" in args else ""
s["ufw_rules"][" ".join(args[1:args.index("comment")] if comment else args[1:])] = [args[0], comment]
end("Rule added")
"""

# As firewall-cmd 2: several rules by one call, of which some may fail while it says "success"
FIREWALL_CMD = HEAD + """
if not s["firewalld"]:
    end("FirewallD is not running", 252)
later = "--permanent" in args
zones = s["later" if later else "now"]
value = {a.split("=", 1)[0]: a.split("=", 1)[1] for a in args if "=" in a}
zone = value.get("--zone", s["default"])
if "--get-default-zone" in args:
    end(s["default"])
if "--get-zone-of-interface" in value:
    z = s["cards"].get(value["--get-zone-of-interface"])
    end(z or "no zone", 0 if z else 2)
if "--list-all-zones" in args:
    end("\\n\\n".join("%s%s\\n  target: %s\\n  services: %s\\n  rich rules: %s" % (n, " (active)" if n in s["cards"].values() else "", z["target"], " ".join(z["services"]),
                    "".join("\\n\\t" + r for r in z["rules"])) for n, z in zones.items()))
if zone not in zones:
    end("Error: INVALID_ZONE: " + zone, 112)
if "--query-service" in value:
    there = value["--query-service"] in zones[zone]["services"]
    end("yes" if there else "no", 0 if there else 1)
if "--query-port" in value:
    there = value["--query-port"] in zones[zone]["ports"]
    end("yes" if there else "no", 0 if there else 1)
s["changes"] += 1
if s["broken"]:
    end("Error: COMMAND_FAILED: made up", 13)
for a in args:
    verb, _, rule = a.partition("=")
    if verb == "--add-rich-rule":
        if s["no_v6"] and 'family="ipv6"' in rule:
            print("Warning: COMMAND_FAILED: no ipv6", file=sys.stderr)
            continue
        assert rule not in zones[zone]["rules"], rule
        zones[zone]["rules"].append(rule)
    elif verb == "--remove-rich-rule":
        zones[zone]["rules"].remove(rule)
end("success")
"""
SYSTEMCTL = HEAD + """
if args[0] == "is-active":
    end("", 0 if s["firewalld"] and args[-1] == "firewalld.service" else 3)
end()
"""
IP = HEAD + """
end(s["ip"].get(" ".join(args), ""))
"""


def zone(*services, target="default", ports=()):
    return {"services": list(services), "rules": [], "ports": list(ports), "target": target}


def rich(address, port=47800, proto="tcp"):
    return 'rule priority="4780" family="ipv%d" source address="%s" port port="%s" protocol="%s" accept' % (6 if ":" in address else 4, address, port, proto)


def plain(address, port=47800, proto="tcp"):
    return "from %s to any port %s proto %s" % (address, port, proto)


class Case(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="kyty-firewall-test-")
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.bin, self.etc = os.path.join(self.dir, "bin"), os.path.join(self.dir, "etc")
        for d in (self.bin, os.path.join(self.etc, "ufw"), os.path.join(self.etc, "default")):
            os.makedirs(d)
        for tool in TOOLS:
            path = shutil.which(tool)
            if path:
                os.symlink(path, os.path.join(self.bin, tool))
        for name, text in (("ufw", UFW), ("firewall-cmd", FIREWALL_CMD), ("systemctl", SYSTEMCTL), ("ip", IP), ("pkcheck", "#!/bin/sh\nexit 1\n")):
            self.program(name, text)
        self.program("id", "#!/bin/sh\necho 0\n")
        self.put("default/ufw", "IPV6=yes\n")
        self.put("ufw/ufw.conf", "ENABLED=yes\n")
        self.put("ufw/before.rules", "-A ufw-before-input -p udp -d 224.0.0.251 --dport 5353 -j ACCEPT\n")
        self.put("ufw/before6.rules", "-A ufw6-before-input -p udp -d ff02::fb --dport 5353 -j ACCEPT\n")
        zones = {"public": zone("ssh"), "home": zone("ssh", "mdns"), "docker": zone(target="ACCEPT")}
        self.set(ufw=False, ufw_default="deny", ufw_rules={}, firewalld=False, default="public", cards={"docker0": "docker"}, now=zones, later=zones, changes=0,
                 broken=False, no_v6=False,
                 ip={"-o link show up": "2: eth0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500\n3: tun0: <POINTOPOINT,NOARP,UP> mtu 1420\n4: docker0: <BROADCAST,UP> mtu 1500",
                     "-o address show up": "1: lo    inet 127.0.0.1/8 scope host lo\n2: eth0    inet 192.168.1.5/24 brd 192.168.1.255 scope global eth0\n"
                                           "2: eth0    inet6 fe80::5/64 scope link\n3: tun0    inet 10.8.0.2/24 scope global tun0\n4: docker0    inet 172.17.0.1/16 scope global docker0",
                     "-4 route show default": "default via 192.168.1.1 dev eth0 proto dhcp\ndefault dev tun0 scope link"})
        self.v6 = V6 if os.path.exists("/proc/net/if_inet6") else ()

    def program(self, name, text):
        path = os.path.join(self.bin, name)
        if os.path.lexists(path):
            os.remove(path)  # (a link to this machine's)
        with open(path, "w") as f:
            f.write(text)
        os.chmod(path, 0o755)

    def put(self, name, text):
        with open(os.path.join(self.etc, name), "w") as f:
            f.write(text)

    def set(self, **changes):
        path = os.path.join(self.dir, "state.json")
        s = {}
        if os.path.exists(path):
            with open(path) as f:
                s = json.load(f)
        s.update(changes)
        with open(path, "w") as f:
            json.dump(s, f)

    def state(self, name):
        with open(os.path.join(self.dir, "state.json")) as f:
            return json.load(f)[name]

    def run_it(self, *words, script=SCRIPT, **env):
        """(exit status, what it said)"""
        p = subprocess.run(["sh", script, *words], env={"PATH": self.bin, "KYTYLINK_FIREWALL_ETC": self.etc, **env}, stdin=subprocess.DEVNULL, capture_output=True, text=True)
        return p.returncode, (p.stdout + p.stderr).strip()

    def rules(self, when, name):
        return self.state(when)[name]["rules"]


class Ufw(Case):
    def setUp(self):
        super().setUp()
        self.set(ufw=True)

    def test_open_twice_and_close(self):
        self.assertEqual(self.run_it("status"), (1, "ufw: KytyLink is not let in (TCP 47800)"))
        for _ in range(2):
            self.assertEqual(self.run_it("open"), (0, "ufw: KytyLink is let in (TCP 47800)"))
            self.assertEqual(self.state("ufw_rules"), {plain(a): ["allow", "KytyLink"] for a in V4 + V6})
            self.assertEqual(self.state("changes"), 5)
        self.assertEqual(self.run_it("status"), (0, "ufw: KytyLink is let in (TCP 47800)"))
        self.assertEqual(self.run_it("close"), (0, "ufw: KytyLink's rules removed"))
        self.assertEqual(self.state("ufw_rules"), {})
        self.assertEqual(self.run_it("close")[0], 0)
        self.assertEqual(self.state("changes"), 10)

    def test_the_players_rules_stay(self):
        """Also one that is the same as ours, and one that has our comment but not our form."""
        own = {"22/tcp": ["allow", ""], "47800/tcp": ["allow", "KytyLink"], plain(V4[0]): ["allow", ""], plain(V4[1]): ["limit", "mine"]}
        self.set(ufw_rules=own)
        self.assertEqual(self.run_it("status")[0], 0)
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual(self.state("ufw_rules"), {**own, **{plain(a): ["allow", "KytyLink"] for a in V4[2:] + V6}})
        self.assertEqual(self.run_it("close")[0], 0)
        self.assertEqual(self.state("ufw_rules"), own)

    def test_what_the_player_forbids(self):
        own = {plain(V4[0]): ["deny", ""]}
        self.set(ufw_rules=own)
        self.assertEqual(self.run_it("open"), (1, "Firewall: there is a rule against it: ufw deny " + plain(V4[0])))
        self.assertEqual(self.state("ufw_rules"), own)

    def test_without_multicast_dns_and_ipv6(self):
        self.put("ufw/before.rules", "# -A ufw-before-input -p udp -d 224.0.0.251 --dport 5353 -j ACCEPT\n")
        self.put("default/ufw", "IPV6=no\n")
        self.assertEqual(self.run_it("status"), (1, "ufw: KytyLink is not let in (TCP 47800 and UDP 5353)"))
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual(self.state("ufw_rules"), {r: ["allow", "KytyLink"] for a in V4 for r in (plain(a), plain(a, 5353, "udp"))})

    def test_another_port(self):
        self.assertEqual(self.run_it("open", "50000")[0], 0)
        self.assertEqual(list(self.state("ufw_rules")), [plain(a, 50000) for a in V4 + V6])
        self.assertEqual(self.run_it("status")[0], 1)
        self.assertEqual(self.run_it("close")[0], 0)
        self.assertEqual(self.state("ufw_rules"), {})
        for port in ("80", "x", "1000000", "65536", "-5"):
            self.assertEqual(self.run_it("open", port)[0], 2, port)
        self.assertEqual(self.state("ufw_rules"), {})

    def test_all_is_let_in(self):
        self.set(ufw_default="allow")
        self.assertEqual(self.run_it("status")[0], 0)

    def test_it_fails(self):
        self.set(broken=True)
        self.assertEqual(self.run_it("open"), (1, "Firewall: ERROR: problem running ufw-init"))

    def test_not_root(self):
        self.program("id", "#!/bin/sh\necho 1000\n")
        self.assertEqual(self.run_it("status"), (3, "ufw: only root can read whether KytyLink is let in (TCP 47800)"))
        for word in ("open", "close"):
            self.assertEqual(self.run_it(word), (1, "run as root"))
        self.put("ufw/ufw.conf", "ENABLED=no\n")
        self.assertEqual(self.run_it("status"), (0, "no active firewall (ufw, firewalld)"))
        self.assertEqual(self.state("changes"), 0)


class Firewalld(Case):
    def setUp(self):
        super().setUp()
        self.set(firewalld=True)

    def test_open_twice_and_close(self):
        self.assertEqual(self.run_it("status"), (1, "firewalld: KytyLink is not let in (TCP 47800 and UDP 5353)"))
        wanted = [r for a in V4 + self.v6 for r in (rich(a), rich(a, 5353, "udp"))]
        for _ in range(2):
            self.assertEqual(self.run_it("open"), (0, "firewalld: KytyLink is let in (TCP 47800)"))
            for when in ("now", "later"):
                self.assertEqual(self.rules(when, "public"), wanted)
                self.assertEqual(self.rules(when, "home") + self.rules(when, "docker"), [])
            self.assertEqual(self.state("changes"), 2)
        self.assertEqual(self.run_it("status")[0], 0)
        self.assertEqual(self.run_it("close"), (0, "firewalld: KytyLink's rules removed"))
        self.assertEqual(self.rules("now", "public") + self.rules("later", "public"), [])
        self.assertEqual(self.run_it("close")[0], 0)
        self.assertEqual(self.state("changes"), 4)

    def test_the_zones_of_the_cards(self):
        """Of two that lead out both, by their own zones; without a way out those with a home address, but no tunnel."""
        ip = self.state("ip")
        ip["-o address show up"] += "\n5: wlan0    inet 10.1.1.2/24 scope global wlan0\n6: eth1    inet 192.168.9.1/24 scope global eth1"
        ip["-4 route show default"] = "default proto static\n\tnexthop via 192.168.1.1 dev eth0 weight 1\n\tnexthop via 10.1.1.1 dev wlan0 weight 1"
        zones = {**self.state("now"), "work": zone(), "other": zone()}
        self.set(ip=ip, cards={"eth0": "home", "wlan0": "work", "eth1": "other"}, now=zones, later=zones)
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual(self.rules("now", "home"), [rich(a) for a in V4 + self.v6])  # (it has multicast DNS)
        self.assertEqual(len(self.rules("now", "work")), 2 * len(self.rules("now", "home")))
        self.assertEqual(self.rules("now", "public") + self.rules("now", "other"), [])
        self.set(cards={"eth0": "other"})  # what is in a zone that is no longer the card's goes as well
        self.assertEqual(self.run_it("status")[0], 1)
        self.assertEqual(self.run_it("close")[0], 0)
        self.assertEqual([z["rules"] for when in ("now", "later") for z in self.state(when).values()], [[]] * 10)
        ip["-4 route show default"] = ""
        self.set(ip=ip, cards={"eth0": "home", "wlan0": "home", "eth1": "other", "tun0": "work", "docker0": "docker"})
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual([bool(self.rules("now", z)) for z in ("home", "other", "work", "public")], [True, True, False, False])

    def test_the_players_rules_stay(self):
        own = [rich(V4[0]).replace(' priority="4780"', ""), 'rule priority="4780" family="ipv4" source address="10.0.0.0/8" service name="ssh" accept']
        zones = self.state("now")
        zones["public"]["rules"] = own
        self.set(now=zones, later=zones)
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual(self.run_it("close")[0], 0)
        self.assertEqual((self.rules("now", "public"), self.rules("later", "public")), (own, own))

    def test_let_in_by_the_player(self):
        zones = {"public": zone("mdns", ports=["47800/tcp"])}
        self.set(now=zones)
        self.assertEqual(self.run_it("status")[0], 0)
        self.set(now={"public": zone(target="ACCEPT")})
        self.assertEqual(self.run_it("status")[0], 0)

    def test_it_fails(self):
        self.set(broken=True)
        self.assertEqual(self.run_it("open"), (1, "Firewall: Error: COMMAND_FAILED: made up"))
        self.set(broken=False, later={"home": zone()})  # a zone that is there only for now
        self.assertEqual(self.run_it("open"), (1, "Firewall: Error: INVALID_ZONE: public"))

    @unittest.skipUnless(os.path.exists("/proc/net/if_inet6"), "no IPv6 here")
    def test_one_of_several_fails(self):
        self.set(no_v6=True)
        self.assertEqual(self.run_it("open"), (1, "Firewall: Warning: COMMAND_FAILED: no ipv6"))

    def test_not_root(self):
        self.program("id", "#!/bin/sh\necho 1000\n")
        self.put("ufw/ufw.conf", "ENABLED=no\n")
        self.assertEqual(self.run_it("status"), (3, "firewalld: only root can read whether KytyLink is let in (TCP 47800)"))
        self.program("pkcheck", "#!/bin/sh\nexit 0\n")
        self.assertEqual(self.run_it("status")[0], 1)
        self.assertEqual(self.state("changes"), 0)


class Others(Case):
    def test_no_firewall(self):
        """Both are installed and off, then neither is there."""
        for _ in range(2):
            for word in ("open", "close"):
                self.assertEqual(self.run_it(word), (0, "no active firewall (ufw, firewalld): nothing changed"))
            self.assertEqual(self.run_it("status"), (0, "no active firewall (ufw, firewalld)"))
            self.assertEqual(self.state("changes"), 0)
            for name in ("ufw", "firewall-cmd", "systemctl"):
                if os.path.exists(os.path.join(self.bin, name)):
                    os.remove(os.path.join(self.bin, name))

    def test_the_active_one_of_two(self):
        self.set(ufw=True)
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual((len(self.state("ufw_rules")), self.rules("later", "public")), (5, []))
        self.assertEqual(self.run_it("close")[0], 0)
        self.set(ufw=False, firewalld=True)
        self.assertEqual(self.run_it("open")[0], 0)
        self.assertEqual((self.state("ufw_rules"), bool(self.rules("later", "public"))), ({}, True))

    def test_what_an_update_of_steamos_keeps(self):
        keep = os.path.join(self.etc, "atomic-update.conf.d")
        self.set(firewalld=True)
        self.run_it("open")
        self.assertFalse(os.path.exists(keep))  # another system
        os.mkdir(keep)
        self.run_it("open")
        with open(os.path.join(keep, "kytylink-firewall.conf")) as f:
            self.assertEqual([line for line in f.read().splitlines() if not line.startswith("#")], ["/etc/firewalld/zones/public.xml"])
        self.run_it("close")
        self.assertEqual(os.listdir(keep), [])

    def test_wrong_words(self):
        for words in ((), ("what",)):
            self.assertEqual(self.run_it(*words)[0], 2)

    def test_the_port_is_kytys(self):
        with open(os.path.join(REPO, "src/graphics/presentation/link/settings.h")) as f:
            self.assertIn("PORT = 47800;", f.read())

    def test_doctor(self):
        """Reads only, and speaks of the port when KytyLink is on."""
        app = os.path.join(self.dir, "app")
        os.makedirs(os.path.join(app, "program"))
        shutil.copy(os.path.join(REPO, "packaging/appimage/doctor.sh"), app)
        shutil.copy(SCRIPT, os.path.join(app, "program"))
        for name in ("uname", "stat"):
            os.symlink(shutil.which(name), os.path.join(self.bin, name))

        def says():
            out = self.run_it(script=os.path.join(app, "doctor.sh"), HOME=self.dir)[1]
            return [line.strip() for line in out.splitlines() if "KytyLink" in line]
        self.set(ufw=True)
        self.assertEqual(says(), ["ok    KytyLink is off"])
        os.makedirs(os.path.join(self.dir, ".config/KytyPS5-Native"))
        with open(os.path.join(self.dir, ".config/KytyPS5-Native/kytylink"), "w") as f:
            f.write("network\n")
        self.assertEqual(says(), ["WARN  ufw: KytyLink is not let in (TCP 47800). --install-helper opens it"])
        self.assertEqual(self.state("changes"), 0)
        self.run_it("open")
        self.assertEqual(says(), ["ok    ufw: KytyLink is let in (TCP 47800)"])

    def test_the_run_script_says_how(self):
        """--kytylink on by the player: one line with the command, which goes on when there is no firewall."""
        kyty = os.path.join(self.dir, "it's kyty")
        os.mkdir(kyty)
        for name in ("kytyps5-run.sh", "kytylink-firewall.sh"):
            shutil.copy(os.path.join(REPO, "tools/kytyps5-native", name), kyty)
        with open(os.path.join(kyty, "kytyps5-link.py"), "w") as f:
            f.write("print('KytyLink: on')\n")
        self.program("systemd-run", "#!/bin/sh\n")
        for name in ("mkdir", "basename", "date", "uname"):
            os.symlink(shutil.which(name), os.path.join(self.bin, name))
        self.program("id", "#!/bin/sh\necho 1000\n")

        def says():
            p = subprocess.run(["bash", os.path.join(kyty, "kytyps5-run.sh"), "--kytylink", "on"], capture_output=True, text=True, stdin=subprocess.DEVNULL,
                               env={"PATH": self.bin, "KYTYLINK_FIREWALL_ETC": self.etc, "HOME": self.dir, "XDG_RUNTIME_DIR": self.dir})
            self.assertEqual(p.returncode, 0, p.stderr)
            return p.stdout.splitlines()
        command = "sudo sh '%s/kytylink-firewall.sh' open" % kyty.replace("'", "'\\''")
        self.assertEqual(says(), ["KytyLink: on", "ufw: only root can read whether KytyLink is let in (TCP 47800). To open it: " + command])
        self.put("ufw/ufw.conf", "ENABLED=no\n")
        self.assertEqual(says(), ["KytyLink: on"])


class Setup(Case):
    """The two install-helper.sh, as far as the firewall goes: they write to this machine's /etc, so they run here without the rest of what they do."""

    def helper(self, *path):
        with open(os.path.join(REPO, *path, "install-helper.sh")) as f:
            text = f.read()
        self.assertNotIn(self.dir, text)
        for a, b in (("/etc/systemd/system/", self.etc + "/"), ("/etc/tmpfiles.d/", self.etc + "/"), ("/sys/module/", self.dir + "/"),
                     ("/var/usrlocal", self.dir + "/none"), ("/usr/local", self.dir + "/local"), ("/var/lib/kyty-lodhw", self.dir + "/lib")):
            text = text.replace(a, b)
        folder = os.path.join(self.dir, "helper")
        os.makedirs(os.path.join(self.dir, "local"), exist_ok=True)
        os.makedirs(folder, exist_ok=True)
        for name in ("kyty-lodhw", "kyty-lodhw.service"):
            with open(os.path.join(folder, name), "w") as f:
                f.write("ExecStart=@BIN@/kyty-lodhw\n")
        shutil.copy(SCRIPT, folder)
        with open(os.path.join(folder, "install-helper.sh"), "w") as f:
            f.write(text)
        self.program("getent", "#!/bin/sh\n")
        return os.path.join(folder, "install-helper.sh")

    def test_open_and_remove(self):
        for path in (("packaging", "appimage"), ("tools", "bc250-lodhw")):
            script = self.helper(*path)
            self.set(ufw=True)
            code, said = self.run_it(script=script)
            self.assertEqual((code, len(self.state("ufw_rules"))), (0, 5), said)
            code, said = self.run_it("--remove", script=script)
            self.assertEqual((code, self.state("ufw_rules")), (0, {}), said)

    def test_a_failure_is_one_line(self):
        for path in (("packaging", "appimage"), ("tools", "bc250-lodhw")):
            script = self.helper(*path)
            self.set(ufw=True, broken=True)
            code, said = self.run_it(script=script)
            self.assertEqual(code, 0, said)
            self.assertEqual([line for line in said.splitlines() if line.startswith("Firewall")], ["Firewall: ERROR: problem running ufw-init"])

    def test_the_plugin_leaves_it_to_its_switch(self):
        script = self.helper("tools", "bc250-lodhw")
        self.set(ufw=True)
        for words in ((), ("--remove",)):
            self.assertEqual(self.run_it(*words, script=script, KYTY_HELPER_FILES=os.path.dirname(script))[0], 0)
        self.assertEqual(self.state("changes"), 0)

    def test_it_is_shipped(self):
        for path in (("src/graphics/native_gpu/nativeGpu.cmake",), ("packaging/appimage/build-appimage.sh",), ("tools/kytyps5-native/kytyps5-decky-bundle.sh",)):
            with open(os.path.join(REPO, *path)) as f:
                self.assertIn("tools/kytyps5-native/kytylink-firewall.sh", f.read(), path)


if __name__ == "__main__":
    unittest.main()
