"""Essais du cœur du firmware, sur un ordinateur, contre une fausse box."""
import http.client
import json
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fake_box  # noqa: E402
import qr_reference as qr  # noqa: E402 - encodeur Python, comme référence
from fake_box import BOX  # noqa: E402

HOST = os.environ.get("NETPORTIER_HOST") or os.path.join(HERE, "build", "netportier_host")
PORT = 18080
KID, KID2, DAD, NEW, SRV = ("AA:BB:CC:DD:EE:01", "AA:BB:CC:DD:EE:02", "DC:00:00:00:00:30", "3E:00:00:00:00:09",
                            "00:11:22:33:44:55")
IP = {KID: "192.168.178.20", KID2: "192.168.178.21", DAD: "192.168.178.30", NEW: "192.168.178.40", SRV: "192.168.178.3"}
PW = "motdepasse parent"


def setUpModule():
    fake_box.start()


class Base(unittest.TestCase):
    armed = True

    def setUp(self):
        BOX.reset()
        BOX.hosts = [dict(mac=m, ip=IP[m], name=n, active=True) for m, n in
                     [(KID, "iPad <b>Léa</b> & co"), (KID2, "PC-2"), (DAD, "macbook"), (NEW, "inconnu-1"), (SRV, "pihole3")]]
        BOX.hosts += [dict(mac="24:A1:60:00:00:01", ip="192.168.178.60", name="netportier", active=True),
                      dict(mac="02:00:00:00:00:01", ip="127.0.0.1", name="fritz.box", active=True)]
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name
        with open(self.dir + "/arp.txt", "w") as f:
            f.writelines(f"{ip} {m}\n" for m, ip in IP.items())
        self.clock(0)
        self.write_config()
        self.start()
        self.cookie = ""

    def write_config(self):
        cfg = dict(children=[KID, KID2], trusted=[DAD], protected_ips=[IP[SRV]], labels={KID: "Léa"},
                   esp=dict(ssid="maison", wifi_pass="x" * 8, wifi_ok=True, hostname="netportier",
                            tz="CET-1CEST,M3.5.0,M10.5.0/3", box_host="127.0.0.1", box_user=fake_box.USER,
                            box_pass=fake_box.PASSWORD, armed=self.armed, session_key="k" * 64, pw_salt="", pw_hash=""))
        import hashlib
        cfg["esp"]["pw_salt"] = "sel"
        cfg["esp"]["pw_hash"] = hashlib.pbkdf2_hmac("sha256", PW.encode(), b"sel", 10000).hex()
        with open(self.dir + "/config.json", "w") as f:
            json.dump(cfg, f)

    def start(self, **env):
        self.out = open(self.dir + "/log", "a+")
        self.proc = subprocess.Popen([HOST, self.dir, str(PORT)], stdout=self.out, stderr=subprocess.STDOUT,
                                     env={**os.environ, **env})
        self.addCleanup(self.proc.kill)  # même si setUp échoue : pas d'orphelin sur le port
        for _ in range(500):
            if self.proc.poll() is not None:
                break  # port déjà pris : ne pas parler au serveur d'un autre
            try:
                self.get("/static/portier.js")
                return
            except OSError:
                time.sleep(0.02)
        self.fail("démarrage impossible : " + self.log())

    def stop(self):
        self.proc.terminate()
        self.proc.wait()
        self.out.close()

    def tearDown(self):
        alive = self.proc.poll() is None
        self.stop()
        log = self.log()
        self.tmp.cleanup()
        self.assertTrue(alive, log)
        self.assertNotIn("Sanitizer", log)
        self.assertNotIn("runtime error", log)

    def log(self):
        with open(self.dir + "/log", encoding="utf-8", errors="replace") as f:
            return f.read()

    def clock(self, offset):
        with open(self.dir + "/clock.tmp", "w") as f:
            f.write(str(offset))
        os.replace(self.dir + "/clock.tmp", self.dir + "/clock")

    def req(self, method, path, data=None, mac=KID, tls=False, cookie="", ip=None):
        c = http.client.HTTPConnection("127.0.0.1", PORT, timeout=20)
        h = {"X-Test-IP": ip or IP[mac], "Host": "netportier.local"}
        if tls:
            h["X-Test-TLS"] = "1"
        if cookie:
            h["Cookie"] = "a=b; " + cookie
        body = urllib.parse.urlencode(data) if data is not None else None
        c.request(method, path, body, h)
        r = c.getresponse()
        r.text = r.read().decode("utf-8", "replace")
        loc = r.getheader("Location") or ""
        r.flash = urllib.parse.parse_qs(urllib.parse.urlparse(loc).query).get("t", [""])[0]
        r.loc = loc
        c.close()
        return r

    def get(self, path, **k):
        return self.req("GET", path, **k)

    def post(self, path, **data):
        k = {x: data.pop(x) for x in ("mac_", "ip_") if x in data}
        return self.req("POST", path, data, mac=k.get("mac_", KID), ip=k.get("ip_"))

    def login(self):
        r = self.req("POST", "/parent/login", {"password": PW}, mac=DAD, tls=True)
        self.cookie = r.getheader("Set-Cookie").split(";")[0]
        return r

    def pget(self, path="/parent"):
        if not self.cookie:
            self.login()
        return self.req("GET", path, mac=DAD, tls=True, cookie=self.cookie)

    def ppost(self, path, **data):
        if not self.cookie:
            self.login()
        return self.req("POST", path, data, mac=DAD, tls=True, cookie=self.cookie)

    def run_pass(self):
        return int(self.req("POST", "/__pass").text)

    def ticket(self, minutes=30, validite=24):
        r = self.ppost("/parent/ticket", minutes=minutes, validite=validite)
        self.assertRegex(r.loc, r"^/parent/ticket/\w{8}$")
        html_ = self.pget(r.loc).text
        return (re.search(r'class="big">(\d{6})<', html_)[1], re.search(r"/t/([\w-]{22})", urllib.parse.unquote(html_))[1],
                r.loc)

    def cut(self):
        return {ip for ip, v in BOX.disallow.items() if v}


class Reconcile(Base):
    def test_children_and_unknown_cut_nobody_else(self):
        self.assertLessEqual(self.run_pass(), 60)
        self.assertEqual(self.cut(), {IP[KID], IP[KID2], IP[NEW]})
        self.assertEqual({w[1] for w in BOX.writes}, {IP[KID], IP[KID2], IP[NEW]})

    def test_idempotent(self):
        self.run_pass()
        n = len(BOX.writes)
        self.run_pass()
        self.assertEqual(len(BOX.writes), n)

    def test_slow_list_when_fast_one_is_missing(self):
        BOX.fast = False
        self.run_pass()
        self.assertEqual(self.cut(), {IP[KID], IP[KID2], IP[NEW]})

    def test_truncated_list_falls_back(self):
        BOX.truncate = True
        self.run_pass()
        self.assertEqual(self.cut(), {IP[KID], IP[KID2], IP[NEW]})

    def test_hundred_hosts(self):
        BOX.hosts += [dict(mac=f"00:50:56:00:01:{i:02X}", ip=f"192.168.178.{100 + i}", name=f"h{i}", active=i % 2 == 0)
                      for i in range(100)]
        self.run_pass()
        self.assertEqual(len(self.cut()), 3 + 50)
        self.assertEqual(self.pget().status, 200)

    def test_ip_change_follows_mac(self):
        self.run_pass()
        BOX.hosts[0]["ip"] = "192.168.178.99"
        self.run_pass()
        self.assertIn("192.168.178.99", self.cut())

    def test_one_failure_does_not_stop_the_others(self):
        BOX.fail_ips = {IP[KID]}
        self.run_pass()
        self.assertEqual(self.cut(), {IP[KID2], IP[NEW]})
        self.assertIn("en échec", self.pget().text)
        self.assertIn("714", self.log())

    def test_box_down_then_back(self):
        BOX.down = True
        self.run_pass()
        self.run_pass()
        self.assertEqual(self.log().count("[ECHEC]"), 1)
        self.assertIn("HTTP 503", self.pget().text)
        BOX.down = False
        self.run_pass()
        self.assertTrue(self.cut())

    def test_stale_nonce(self):
        self.run_pass()
        BOX.nonce = "nouveau"
        BOX.disallow.clear()
        self.run_pass()
        self.assertEqual(len(self.cut()), 3)

    def test_unknown_time_does_not_cut_at_boot(self):
        self.clock("off")
        self.run_pass()
        self.assertEqual(BOX.writes, [])
        self.assertIn("pas encore l'heure", self.post("/code", pin="123456").flash)


class Observation(Base):
    armed = False

    def test_nothing_is_written_until_armed(self):
        self.run_pass()
        self.assertEqual(BOX.writes, [])
        self.assertIn("Mode observation", self.pget().text)
        pin, _, _ = self.ticket()
        self.assertIn("Ticket conservé", self.post("/code", pin=pin).flash)
        self.assertIn("1 appareil(s) rangé", self.ppost("/parent/tout-confiance").flash)
        self.ppost("/parent/activer")
        self.run_pass()
        self.assertEqual(self.cut(), {IP[KID], IP[KID2]})
        self.assertIn("jusqu'à", self.post("/code", pin=pin).flash)

    def test_import(self):
        doc = json.dumps(dict(children=[NEW], trusted=[NEW, SRV], labels={NEW: "Tom"}, protected_ips=["192.168.178.7"],
                              free_profile="filtprof3", web={"url": "http://x", "local_links": [{"name": "ai", "url": "http://ai"}]}))
        self.assertIn("3 enfants, 2 de confiance, 2 IP", self.ppost("/parent/importer", json=doc).flash)
        self.assertIn("migrate", self.ppost("/parent/importer", json='{"rules":[]}').flash)
        self.assertIn("JSON", self.ppost("/parent/importer", json="{oups").flash)
        exp = json.loads(self.pget("/parent/config.json").text)
        self.assertIn(NEW, exp["children"])
        self.assertNotIn(NEW, exp["trusted"])
        self.assertNotIn("esp", exp)
        self.assertNotIn(fake_box.PASSWORD, json.dumps(exp))
        self.assertIn("http://ai", self.get("/").text)


class OtherBoxes(Base):
    """D'autres modèles ne numérotent pas les profils comme la box d'origine."""

    def test_profile_number_is_learned(self):
        BOX.read_as = {}  # filtprof1 se relit filtprof1
        self.run_pass()
        self.post("/code", pin=self.ticket()[0])
        self.assertNotIn(IP[KID], self.cut())
        BOX.writes.clear()
        self.run_pass()
        self.assertEqual(BOX.writes, [])

    def test_opens_even_if_profile_is_refused(self):
        BOX.no_profile = True
        self.run_pass()
        self.assertIn("ouvert", self.post("/code", pin=self.ticket()[0]).flash)
        self.assertNotIn(IP[KID], self.cut())
        BOX.writes.clear()
        n = self.log().count("profil")
        self.run_pass()
        self.run_pass()
        self.assertEqual(BOX.writes, [])
        self.assertEqual(self.log().count("profil"), n)


class Tickets(Base):
    def test_pin_opens_now_and_closes_at_expiry(self):
        self.run_pass()
        pin, _, page = self.ticket(30)
        BOX.writes.clear()
        r = self.post("/code", pin=pin[:3] + " " + pin[3:])
        self.assertIn("Internet ouvert", r.flash)
        self.assertEqual(BOX.writes, [("profile", IP[KID], "filtprof1"), ("wan", IP[KID], "0")])
        self.assertIn("il reste", self.get("/").text)
        self.assertIn("Utilisé le", self.pget(page).text)
        self.run_pass()
        self.assertEqual(len(BOX.writes), 2)  # idempotent pendant l'accès
        self.assertIn("invalide", self.post("/code", pin=pin, mac_=KID2).flash)
        self.clock(29 * 60 + 40)
        self.assertLessEqual(self.run_pass(), 21)  # réveil à l'échéance
        self.assertNotIn(IP[KID], self.cut())
        self.clock(30 * 60 + 2)
        self.run_pass()
        self.assertIn(IP[KID], self.cut())

    def test_link_needs_a_click(self):
        self.run_pass()
        _, token, _ = self.ticket()
        self.assertIn("Activer sur cet appareil", self.get("/t/" + token).text)
        self.assertIn(IP[KID], self.cut())
        self.assertIn("ouvert", self.post("/t/" + token).flash)
        self.assertIn("déjà été utilisé", self.get("/t/" + token).text)

    def test_forced_write_when_box_lies(self):
        self.run_pass()
        pin, _, _ = self.ticket()
        BOX.disallow[IP[KID]] = False
        BOX.writes.clear()
        self.post("/code", pin=pin)
        self.assertIn(("wan", IP[KID], "0"), BOX.writes)

    def test_second_ticket_adds_up(self):
        a, b = self.ticket(30)[0], self.ticket(60)[0]
        self.post("/code", pin=a)
        self.post("/code", pin=b)
        until = int(re.search(r'data-until="(\d+)"', self.get("/").text)[1]) / 1000
        self.assertAlmostEqual(until - time.time(), 90 * 60, delta=10)

    def test_not_wasted_on_trusted_device(self):
        pin, _, _ = self.ticket()
        self.assertIn("conservé", self.post("/code", pin=pin, mac_=DAD).flash)
        self.assertIn("ouvert", self.post("/code", pin=pin).flash)

    def test_expired_and_cancelled(self):
        a, b = self.ticket(30, 4), self.ticket(30, 24)
        self.ppost(b[2] + "/annuler")
        self.assertIn("invalide", self.post("/code", pin=b[0]).flash)
        self.clock(4 * 3600 + 5)
        self.assertIn("invalide", self.post("/code", pin=a[0]).flash)

    def test_brute_force_is_stopped(self):
        pin, _, _ = self.ticket()
        wrong = "000000" if pin != "000000" else "000001"
        for _ in range(5):
            self.assertIn("invalide", self.post("/code", pin=wrong).flash)
        self.assertIn("Trop d'essais", self.post("/code", pin=pin).flash)
        self.assertIn("ouvert", self.post("/code", pin=pin, mac_=KID2).flash)

    def test_same_code_twice_at_once(self):
        self.run_pass()
        pin, _, _ = self.ticket()
        got = []
        ts = [threading.Thread(target=lambda m=m: got.append(self.post("/code", pin=pin, mac_=m).flash)) for m in (KID, KID2, NEW)]
        [t.start() for t in ts]
        [t.join() for t in ts]
        self.assertEqual(sum("Internet ouvert" in g for g in got), 1, got)
        self.assertEqual(len(self.cut()), 2)

    def test_ticket_during_a_pass_is_not_undone(self):
        for _ in range(6):
            pin, _, _ = self.ticket(5)
            t = threading.Thread(target=self.run_pass)
            t.start()
            self.post("/code", pin=pin)
            t.join()
            self.assertNotIn(IP[KID], self.cut())
            self.ppost("/parent/couper", mac=KID)
            self.assertIn(IP[KID], self.cut())

    def test_survives_reboot(self):
        self.run_pass()
        used, kept = self.ticket()[0], self.ticket()[0]
        self.post("/code", pin=used)
        self.stop()
        self.start()
        self.run_pass()
        self.assertNotIn(IP[KID], self.cut())
        self.assertIn("invalide", self.post("/code", pin=used, mac_=KID2).flash)
        self.assertIn("ouvert", self.post("/code", pin=kept, mac_=KID2).flash)

    def test_corrupt_state_fails_closed(self):
        self.post("/code", pin=self.ticket()[0])
        self.stop()
        with open(self.dir + "/state.json", "w") as f:
            f.write('{"overrides":[{"mac"')
        self.start()
        self.run_pass()
        self.assertIn(IP[KID], self.cut())


class Asks(Base):
    def ask(self, minutes=5, **k):
        return self.post("/demande", minutes=minutes, motif="dev<script>oirs", **k)

    def ask_id(self):
        return re.search(r'name="id" value="(\w+)"', self.pget().text)[1]

    def test_direct(self):
        self.run_pass()
        self.assertIn("envoyée", self.ask().flash)
        self.assertIn("moins d'une minute", self.ask().flash)
        self.assertNotIn("dev<script>", self.pget().text)
        self.assertIn("Léa", self.pget().text)
        self.assertIn("ouvert", self.ppost("/parent/demande", id=self.ask_id(), minutes=10, mode="direct").flash)
        self.assertNotIn(IP[KID], self.cut())
        self.assertIn("10 min accordées", self.get("/").text)

    def test_code_refuse_twice(self):
        self.ask()
        i = self.ask_id()
        r = self.ppost("/parent/demande", id=i, minutes=15, mode="code")
        self.assertIn("/parent/ticket/", r.loc)
        self.assertIn("avec un code", self.get("/").text)
        self.assertIn("déjà traitée", self.ppost("/parent/demande", id=i, minutes=15, mode="code").flash)
        self.assertEqual(self.pget().text.count("/annuler"), 1)
        self.ask(mac_=KID2)
        self.ppost("/parent/demande", id=self.ask_id(), refuser=1)
        self.assertIn("Demande refusée", self.get("/", mac=KID2).text)

    def test_limits(self):
        self.assertIn("invalide", self.ask(minutes=600).flash)
        self.assertIn("pas besoin", self.ask(mac_=DAD).flash)


class Parent(Base):
    def test_protected(self):
        for path in ("/parent", "/parent/reglages", "/parent/config.json", "/parent/journal", "/parent/appareil?mac=" + KID):
            r = self.get(path, tls=True)
            self.assertNotIn(KID, r.text)
            self.assertNotIn("fritz", r.text.replace("FRITZ!Box", ""))
        r = self.req("POST", "/parent/ouvrir", {"mac": KID, "minutes": 60}, tls=True)
        self.assertIn("Session expirée", r.flash)
        good = self.login().getheader("Set-Cookie")
        for flag in ("HttpOnly", "Secure", "SameSite=Lax"):
            self.assertIn(flag, good)
        exp, sig = self.cookie.split("=")[1].split(".")
        for bad in (f"{int(exp) + 9}.{sig}", f"{exp}.", ".", exp):
            self.assertIn("Mot de", self.get("/parent", tls=True, cookie="netportier_parent=" + bad).text)
        self.assertIn("Nouveau ticket", self.pget().text)
        self.clock(31 * 86400)
        self.assertNotIn("Nouveau ticket", self.pget().text)

    def test_clear_http_is_sent_to_https(self):
        r = self.req("POST", "/parent/login", {"password": PW})
        self.assertEqual(r.loc, "https://netportier.local/parent")
        self.assertIsNone(r.getheader("Set-Cookie"))

    def test_password_attempts(self):
        for _ in range(5):
            self.req("POST", "/parent/login", {"password": "non"}, tls=True)
        self.assertIn("Trop d'essais", self.req("POST", "/parent/login", {"password": PW}, tls=True).flash)

    def test_open_extend_cut_usage(self):
        self.run_pass()
        self.assertIn("ouvert", self.ppost("/parent/ouvrir", mac=KID, minutes=60).flash)
        self.assertNotIn(IP[KID], self.cut())
        self.ppost("/parent/prolonger", mac=KID, minutes=15)
        self.clock(600)
        self.ppost("/parent/couper", mac=KID)
        self.assertIn(IP[KID], self.cut())
        if time.localtime().tm_hour != 23 or time.localtime().tm_min < 45:
            t = self.pget().text
            self.assertRegex(t, r"<strong>10 min</strong></td>")
            self.assertIn("1 accès", t)

    def test_offline_child_opened_on_return(self):
        BOX.hosts[0]["active"] = False
        self.run_pass()
        self.assertIn("hors ligne", self.pget().text)
        self.assertIn("ouvert", self.ppost("/parent/ouvrir", mac=KID, minutes=60).flash)

    def test_trust_lifts_the_cut_only_if_needed(self):
        self.run_pass()
        self.ppost("/parent/ranger", mac=NEW, groupe="trusted")
        self.run_pass()
        self.assertNotIn(IP[NEW], self.cut())
        BOX.writes.clear()
        self.ppost("/parent/ranger", mac=DAD, groupe="trusted")
        self.run_pass()
        self.assertEqual(BOX.writes, [])
        self.ppost("/parent/ranger", mac=NEW, groupe="child")
        self.assertIn(IP[NEW], self.cut())

    def test_trusted_offline_released_on_return(self):
        self.run_pass()
        BOX.hosts[3]["active"] = False
        self.run_pass()
        self.ppost("/parent/ranger", mac=NEW, groupe="trusted")
        self.run_pass()
        self.assertIn(IP[NEW], self.cut())
        self.stop()
        self.start()
        BOX.hosts[3]["active"] = True
        self.run_pass()
        self.assertNotIn(IP[NEW], self.cut())

    def test_suspend(self):
        self.run_pass()
        self.ppost("/parent/suspendre", minutes=60)
        self.run_pass()
        self.assertEqual(self.cut(), set())
        self.clock(3601)
        self.run_pass()
        self.assertEqual(len(self.cut()), 3)

    def test_identify_and_rename(self):
        self.run_pass()
        self.post("/identifie", prenom="Zoé <i>", mac_=NEW)
        t = self.pget().text
        self.assertIn("Zoé &lt;i&gt;", t)
        self.assertNotIn("<b>Léa", t)
        self.ppost("/parent/ranger", mac=NEW, groupe="child")
        self.assertIn("Zoé &lt;i&gt;", self.pget("/parent/appareil?mac=" + NEW).text)
        self.ppost("/parent/nommer", mac=NEW, nom="Tablette", prenom="Zoé")
        self.assertIn("Tablette", self.get("/", mac=NEW).text)

    def test_new_device_flagged(self):
        self.run_pass()
        self.assertNotIn(">nouveau<", self.pget().text)
        BOX.hosts.append(dict(mac="00:AA:00:AA:00:AA", ip="192.168.178.77", name="switch", active=True))
        self.run_pass()
        self.assertIn(">nouveau<", self.pget().text)
        self.assertIn("192.168.178.77", self.cut())

    def test_settings(self):
        base = dict(ssid="maison", wifi_pass="", box_host="127.0.0.1", box_user=fake_box.USER, box_pass="",
                    parent_pass="", hostname="netportier")
        self.assertIn("Enregistré", self.ppost("/parent/reglages", **base).flash)
        self.assertNotIn("REBOOT", self.log())
        self.assertIn("8 caract", self.ppost("/parent/reglages", **{**base, "parent_pass": "court"}).flash)
        self.assertIn("invalide", self.ppost("/parent/reglages", **{**base, "box_host": "fritz.box"}).flash)
        self.ppost("/parent/reglages", **{**base, "parent_pass": "un autre secret"})
        self.assertNotIn("Nouveau ticket", self.pget().text)  # sessions fermées
        self.assertNotIn(fake_box.PASSWORD, self.log())
        self.assertIsNone(self.req("POST", "/parent/login", {"password": PW}, tls=True).getheader("Set-Cookie"))
        self.assertTrue(self.req("POST", "/parent/login", {"password": "un autre secret"}, tls=True).getheader("Set-Cookie"))

    def test_house(self):
        r = self.ppost("/parent/maison", ips="192.168.178.40\r\n", links="ai | http://ai\r\n", web_url="")
        self.assertEqual(r.flash, "Enregistré.")
        self.run_pass()
        self.assertEqual(self.cut(), {IP[KID], IP[KID2]} | {IP[SRV]})
        self.assertIn("commence par http", self.ppost("/parent/maison", ips="", links="x | javascript:alert(1)", web_url="").flash)

    def test_unknown_visitor(self):
        self.assertIn("non reconnu", self.get("/", ip="10.0.0.9").text)
        self.assertEqual(self.get("/nimporte").status, 404)


class Setup(Base):
    def test_first_setup(self):
        self.stop()
        os.remove(self.dir + "/config.json")
        self.start(NETPORTIER_SETUP="1")
        self.assertIn("Premier réglage", self.get("/generate_204").text)
        form = dict(ssid="Chez nous", wifi_pass="motdepasse", box_host="192.168.178.1", box_user="u", box_pass="p",
                    parent_pass=PW, hostname="NETPORTIER")
        self.assertIn("8 caract", self.req("POST", "/reglage", {**form, "parent_pass": ""}).text)
        self.assertIn("redémarre", self.req("POST", "/reglage", form).text)
        with open(self.dir + "/config.json") as f:
            raw = f.read()
        self.assertNotIn(PW, raw)
        esp = json.loads(raw)["esp"]
        self.assertEqual((esp["ssid"], esp["hostname"], esp["armed"], esp["wifi_ok"]), ("Chez nous", "netportier", False, False))
        self.assertIn("REBOOT", self.log())


class Qr(unittest.TestCase):
    def test_same_as_python(self):
        for text in ("a", "http://192.168.178.60/t/" + "Ab-_" * 5 + "xy", "http://netportier.example.org/t/" + "Z9" * 11,
                     "é" * 40, "x" * 120, "y" * 180, "z" * 213):
            out = subprocess.run([HOST, "--qr", text], capture_output=True, text=True).stdout.split()
            self.assertEqual(out, ["".join("01"[b] for b in row) for row in qr.encode(text)], text)
        self.assertEqual(subprocess.run([HOST, "--qr", "z" * 214], capture_output=True, text=True).stdout, "")


if __name__ == "__main__":
    unittest.main()
