#!/usr/bin/env python3
# test only: minimal Moonraker file API over a directory
import json, os, sys, shutil
from email.parser import BytesParser
from email.policy import HTTP
from http.server import BaseHTTPRequestHandler, HTTPServer
from urllib.parse import urlparse, parse_qs, unquote
ROOT = sys.argv[1]
KLIPPY = {"state": "ready", "msg": "Printer is ready"}   # set by POST /test/klippy (tests)
class H(BaseHTTPRequestHandler):
    def log_message(self, *a): pass
    def send(self, code, body, ct="application/json"):
        b = body.encode() if isinstance(body, str) else body
        self.send_response(code); self.send_header("Content-Type", ct); self.send_header("Content-Length", str(len(b))); self.end_headers(); self.wfile.write(b)
    def do_GET(self):
        u = urlparse(self.path)
        if u.path == "/server/files/list":
            out = []
            for d, _, fs in os.walk(ROOT):
                for f in fs:
                    p = os.path.relpath(os.path.join(d, f), ROOT)
                    out.append({"path": p, "modified": 0, "size": 1, "permissions": "rw"})
            return self.send(200, json.dumps({"result": out}))
        if u.path.startswith("/server/files/config/"):
            p = os.path.join(ROOT, unquote(u.path[len("/server/files/config/"):]))
            if os.path.isfile(p): return self.send(200, open(p, "rb").read(), "text/plain")
            return self.send(404, "{}")
        if u.path == "/server/info":
            return self.send(200, json.dumps({"result": {"klippy_state": KLIPPY["state"], "klippy_connected": True}}))
        if u.path == "/printer/info":
            return self.send(200, json.dumps({"result": {"state": KLIPPY["state"], "state_message": KLIPPY["msg"]}}))
        if u.path == "/printer/objects/query":
            return self.send(200, json.dumps({"result": {"status": {"print_stats": {"state": os.environ.get("STATE", "standby")}}}}))
        self.send(404, "{}")
    def do_POST(self):
        u = urlparse(self.path)
        if u.path == "/server/files/upload":
            n = int(self.headers["Content-Length"]); raw = self.rfile.read(n)
            msg = BytesParser(policy=HTTP).parsebytes(b"Content-Type: " + self.headers["Content-Type"].encode() + b"\r\n\r\n" + raw)
            fields = {}; fname = None; data = None
            for part in msg.iter_parts():
                name = part.get_param("name", header="content-disposition")
                if name == "file": fname = part.get_filename(); data = part.get_payload(decode=True)
                else: fields[name] = part.get_payload(decode=True).decode()
            sub = fields.get("path", "")
            dest = os.path.join(ROOT, sub, fname)
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            open(dest, "wb").write(data)
            return self.send(201, json.dumps({"result": {"item": {"path": os.path.join(sub, fname)}}}))
        if u.path == "/test/klippy":
            n = int(self.headers.get("Content-Length") or 0)
            KLIPPY.update(json.loads(self.rfile.read(n) or b"{}"))
            return self.send(200, "{}")
        if u.path == "/printer/restart":
            return self.send(200, json.dumps({"result": "ok"}))
        self.send(404, "{}")
    def do_DELETE(self):
        u = urlparse(self.path)
        if u.path == "/server/files/directory":
            p = os.path.join(ROOT, parse_qs(u.query)["path"][0][len("config/"):])
            if os.path.isdir(p): shutil.rmtree(p); return self.send(200, "{}")
            return self.send(404, "{}")
        p = os.path.join(ROOT, unquote(u.path[len("/server/files/config/"):]))
        if os.path.isfile(p): os.remove(p); return self.send(200, "{}")
        self.send(404, "{}")
HTTPServer(("127.0.0.1", int(sys.argv[2]) if len(sys.argv) > 2 else 17125), H).serve_forever()
