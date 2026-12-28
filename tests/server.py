# The web server for the network checks in tests/run.agua. `/secret/` needs a token, `/basic/` a name and password, and
# `/damaged/` spoils data. `/identity` says who a job is, as in GitHub Actions, and the authorization servers `/issuer`,
# `/plain` and `/liar` trade that for a token; the last one lies about its name. It writes its port to the file it is given, and that of the same with TLS to one with `-tls` after its name. `-grpc` and `-grpcs` are
# those of the servers in reapi.py. It stops after five minutes.
import base64, http.server, json, os, ssl, sys, threading, time, urllib.parse
sys.dont_write_bytecode = True
import reapi

stored = {}
GRANT = "urn:ietf:params:oauth:grant-type:"
asked = set()

def first(what):
    """Whether this happens for the first time."""
    asked.add(what) if (new := what not in asked) else None
    return new

def origin():
    return f"http://localhost:{ports['']}"

def identity(audience):
    said = json.dumps({"aud": audience, "exp": time.time() + 3600}).encode()
    return "e30." + base64.urlsafe_b64encode(said).decode().rstrip("=") + ".x"

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def answer(self, status, body=b""):
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def refused(self):
        given = self.headers["Authorization"]
        if given and given == self.headers["X-Refuse"]:
            return True
        if self.path.startswith("/basic/"):
            return given != "Basic " + base64.b64encode(b"me:pass:word").decode()
        return self.path.startswith("/secret/") and not reapi.is_welcome(given)

    # What an authorization server says about itself, after RFC 8414 or OpenID Connect Discovery.
    def describe(self, name):
        issuer = "http://localhost/other" if name == "liar" else f"{origin()}/{name}"
        said = {"issuer": issuer, "token_endpoint": f"{origin()}/token/{name}", "grant_types_supported": [GRANT + "jwt-bearer"]}
        if name == "plain":
            said["grant_types_supported"] = [GRANT + "token-exchange"]
        self.answer(200, json.dumps(said).encode())

    # Trades an identity for a token. The scope says what is wrong with that token.
    def trade(self, name, form):
        exchange = {"grant_type": GRANT + "token-exchange", "subject_token_type": "urn:ietf:params:oauth:token-type:jwt",
                    "requested_token_type": "urn:ietf:params:oauth:token-type:access_token"}
        scope = form.pop("scope", None)
        given = form.pop("subject_token" if name == "plain" else "assertion", "").split(".")
        if form.pop("resource", "a b&c") != "a b&c" or form != (exchange if name == "plain" else {"grant_type": GRANT + "jwt-bearer"}):
            return self.answer(400, b'{"error": "invalid_request"}')
        if scope == "none" or json.loads(base64.urlsafe_b64decode(given[1] + "=="))["aud"] != f"{origin()}/{name}":
            return self.answer(400, b'{"error": "invalid_grant", "error_description": "a secret"}')
        if scope == "late" and first("late"):
            return self.answer(503)
        said = {"access_token": "sesame", "token_type": "Bearer", "expires_in": 3600}
        if scope == "once" and not first("once"):
            return self.answer(400, b'{"error": "invalid_grant"}')
        if scope == "kept" and first("kept"):
            said["access_token"] = "kept"
        if scope and scope.startswith("ended") and first(scope):
            said["access_token"] = "ended"
        if scope == "short":
            said.update(access_token=f"until-{time.time() + 2}", expires_in=2)
        self.answer(200, json.dumps(said).encode())

    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"])).decode()
        if self.path.startswith("/token/"):
            self.trade(self.path[7:], dict(urllib.parse.parse_qsl(body)))
        elif self.path == "/api/auth/oidc/token":
            welcome = [{"token": "job"}, {"token": "job-2"}, {"token": "orb", "account_handle": "acme"}]
            fine = json.loads(body) in welcome
            token = "old" if "job-2" in body and first("job-2") else "sesame"
            self.answer(200 if fine else 401, json.dumps({"access_token": token, "expires_in": 3600} if fine else {}).encode())
        else:
            self.answer(404)

    # What Tuist says about the project `app` of the account `acme`. Its machines are the servers in reapi.py.
    def tuist(self):
        grpc = f"localhost:{ports['-grpc']}"
        given = self.headers["Authorization"]
        if given != "Bearer sesame" and not (given == "Bearer old" and first("old")):
            self.answer(401)
        elif self.path == "/api/cache/endpoints?account_handle=acme":
            self.answer(200, json.dumps({"endpoints": [f"http://{grpc}"]}).encode())
        elif self.path == "/api/remote-execution/acme/app/capabilities":
            said = {"image": "image-1", "max_concurrency": 1, "endpoint": f"grpc://{grpc}", "cas_endpoint": "grpc://inside:1"}
            self.answer(200, json.dumps({**said, "client_cas_endpoint": f"grpc://{grpc}"}).encode())
        elif "/away/" in self.path:
            self.answer(200, json.dumps({"image": "i", "endpoint": "grpc://example.com", "cas_endpoint": "grpc://example.com"}).encode())
        else:
            self.answer(404)

    def do_PUT(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        if self.refused():
            self.answer(401)
        else:
            stored[self.path] = body
            self.answer(201)

    def do_GET(self):
        if self.refused():
            self.answer(401)
        elif self.path in stored:
            spoiled = self.path.startswith("/damaged/v1.cas.")
            self.answer(200, stored[self.path][:-1] + b"?" if spoiled else stored[self.path])
        elif self.path.startswith("/api/"):
            self.tuist()
        elif self.path.startswith("/identity?v=1&audience=") and self.headers["Authorization"] in ("Bearer runner", "Bearer other"):
            self.answer(200, json.dumps({"value": identity(urllib.parse.unquote(self.path[23:]))}).encode())
        elif self.path in ("/.well-known/oauth-authorization-server/issuer", "/.well-known/oauth-authorization-server/liar"):
            self.describe(self.path.split("/")[-1])
        elif self.path == "/plain/.well-known/openid-configuration":
            self.describe("plain")
        elif self.path == "/chunked":
            self.send_response(200)
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            for part in (b"a" * 70000, b"b" * 5, b""):
                self.wfile.write(b"%x\r\n%s\r\n" % (len(part), part))
        elif self.path == "/cut":
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nabc")
            self.close_connection = True
        elif self.path == "/slow":
            time.sleep(1)
            self.close_connection = True
        elif self.path == "/drip":
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\n")
            try:
                for _ in range(9):
                    time.sleep(0.1)
                    self.wfile.write(b"a")
            except OSError:
                pass
            self.close_connection = True
        else:
            self.answer(404, b"no")

    do_HEAD = do_GET

    def log_message(self, *_):
        pass

server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
threading.Timer(300, lambda: os._exit(0)).start()
secure = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain("tests/tls/server.pem", "tests/tls/server.key")
context.set_alpn_protocols(["http/1.1"])
# Each connection does its handshake in its own thread, so a client that fails does not stop the server.
secure.socket = context.wrap_socket(secure.socket, server_side=True, do_handshake_on_connect=False)
threading.Thread(target=secure.serve_forever, daemon=True).start()
grpc_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
grpc_context.load_cert_chain("tests/tls/server.pem", "tests/tls/server.key")
grpc_context.set_alpn_protocols(["h2"])
ports = {"-tls": secure.server_port, "-grpc": reapi.serve(), "-grpcs": reapi.serve(grpc_context), "": server.server_port}
reapi.audiences.update(["agua", origin(), f"http://localhost:{ports['-grpc']}"])
for name, port in ((sys.argv[1] + end, port) for end, port in ports.items()):
    with open(name + ".new", "w") as f:
        f.write(str(port))
    os.rename(name + ".new", name)
server.serve_forever()
