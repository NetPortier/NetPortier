"""Fausse FRITZ!Box : TR-064 avec authentification Digest, sur le port 49000.

Reproduit les bizarreries relevées sur une vraie box (FRITZ!OS 8.25) :
écrire filtprof1 se relit filtprof2, filtprof2 n'est pas assignable (HTTP
500), et le profil d'un appareil coupé se relit filtprof1.
"""
import hashlib
import html
import re
import secrets
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

USER, PASSWORD, REALM = "netportier", "p&ss \"<é>", "F!Box SOAP-Auth"


class Box:
    def __init__(self):
        self.lock = threading.Lock()
        self.reset()

    def reset(self):
        self.hosts = []       # dict(mac, ip, name, active)
        self.disallow = {}    # ip -> bool
        self.profile = {}     # ip -> profil relu
        self.writes = []      # (action, ip, valeur)
        self.calls = 0
        self.nonce = secrets.token_hex(8)
        self.down = False     # répond 503 à tout
        self.fast = True      # GetHostListPath disponible
        self.truncate = False # liste coupée en route
        self.fail_ips = set() # écritures refusées pour ces IP
        self.read_as = {"filtprof1": "filtprof2"}  # profil écrit -> profil relu
        self.delay = 0            # lenteur de la box, en secondes
        self.no_profile = False  # refuse tout changement de profil

    def host_xml(self):
        out = ['<?xml version="1.0"?><List>']
        for i, h in enumerate(self.hosts):
            out.append(f"<Item><Index>{i}</Index><IPAddress>{h['ip']}</IPAddress><MACAddress>{h['mac']}</MACAddress>"
                       f"<Active>{int(h['active'])}</Active><HostName>{html.escape(h['name'])}</HostName>"
                       "<InterfaceType>802.11</InterfaceType><X_AVM-DE_Port>0</X_AVM-DE_Port></Item>")
        return "".join(out) + "</List>"


BOX = Box()


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def reply(self, code, body, headers=()):
        raw = body.encode()
        self.send_response(code)
        for k, v in headers:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(raw)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(raw)
        self.close_connection = True

    def do_GET(self):
        if self.path != "/devicehostlist.lua?sid=abc&x=1" or BOX.down:
            return self.reply(404, "")
        raw = BOX.host_xml().encode()
        if BOX.truncate:  # Content-Length complet, corps coupé
            self.send_response(200)
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw[: len(raw) // 2])
            self.close_connection = True
            return
        # Par morceaux de taille impaire : des balises coupées en deux.
        self.send_response(200)
        self.send_header("Transfer-Encoding", "chunked")
        self.end_headers()
        for i in range(0, len(raw), 377):
            c = raw[i:i + 377]
            self.wfile.write(f"{len(c):x}\r\n".encode() + c + b"\r\n")
        self.wfile.write(b"0\r\n\r\n")
        self.close_connection = True

    def authorized(self):
        h = self.headers.get("Authorization") or ""
        f = dict((k, a or b) for k, a, b in re.findall(r'(\w+)=(?:"([^"]*)"|([^,\s]+))', h))
        if f.get("nonce") != BOX.nonce or f.get("username") != USER:
            return False
        md5 = lambda s: hashlib.md5(s.encode()).hexdigest()  # noqa: E731
        want = md5(":".join([md5(f"{USER}:{REALM}:{PASSWORD}"), f["nonce"], f["nc"], f["cnonce"], f["qop"],
                             md5(f"POST:{self.path}")]))
        return f.get("response") == want

    def do_POST(self):
        body = self.rfile.read(int(self.headers.get("Content-Length") or 0)).decode()
        if BOX.down:
            return self.reply(503, "")
        if not self.authorized():
            return self.reply(401, "", [
                ("WWW-Authenticate", f'Digest realm="{REALM}", nonce="autre", algorithm=SHA-256, qop="auth"'),
                ("WWW-Authenticate", f'Digest realm="{REALM}",nonce="{BOX.nonce}",algorithm=MD5,qop="auth"')])
        action = self.headers["SOAPAction"].split("#")[1]
        arg = {k: html.unescape(v) for k, v in re.findall(r"<(New\w+)>(.*?)</New\w+>", body)}
        ip = arg.get("NewIPv4Address")
        time.sleep(BOX.delay)
        with BOX.lock:
            BOX.calls += 1
            out = {}
            if action == "X_AVM-DE_GetHostListPath" and BOX.fast:
                out = {"X_AVM-DE_HostListPath": "/devicehostlist.lua?sid=abc&x=1"}
            elif action == "GetHostNumberOfEntries":
                out = {"HostNumberOfEntries": len(BOX.hosts)}
            elif action == "GetGenericHostEntry":
                h = BOX.hosts[int(arg["NewIndex"])]
                out = {"HostName": h["name"], "MACAddress": h["mac"], "IPAddress": h["ip"], "Active": int(h["active"])}
            elif action == "GetWANAccessByIP":
                out = {"Disallow": int(BOX.disallow.get(ip, False)), "WANAccess": "granted"}
            elif action == "GetHostEntryByIP":
                prof = "filtprof1" if BOX.disallow.get(ip) else BOX.profile.get(ip, BOX.read_as.get("filtprof1", "filtprof1"))
                out = {"FilterProfileID": prof, "HostName": "x"}
            elif action == "DisallowWANAccessByIP" and ip not in BOX.fail_ips:
                BOX.disallow[ip] = arg["NewDisallow"] == "1"
                BOX.writes.append(("wan", ip, arg["NewDisallow"]))
            elif action == "AddHostEntryToFilterProfile" and ip not in BOX.fail_ips and not BOX.no_profile \
                    and arg["NewFilterProfileID"] != "filtprof2":
                BOX.profile[ip] = BOX.read_as.get(arg["NewFilterProfileID"], arg["NewFilterProfileID"])
                BOX.writes.append(("profile", ip, arg["NewFilterProfileID"]))
            else:
                return self.reply(500, "<UPnPError><errorCode>714</errorCode><errorDescription>NoSuchEntry</errorDescription></UPnPError>")
        self.reply(200, f"<s:Envelope><s:Body><u:{action}Response>" + "".join(
            f"<New{k}>{html.escape(str(v))}</New{k}>" for k, v in out.items()) + f"</u:{action}Response></s:Body></s:Envelope>")


class Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 64


def start():
    srv = Server(("127.0.0.1", 49000), Handler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv
