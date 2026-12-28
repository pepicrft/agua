# The web server for the network checks in tests/run.agua. `/secret/` needs a token, and `/damaged/` spoils data. It writes
# its port to the file it is given, and that of the same with TLS to one with `-tls` after its name. `-grpc` and `-grpcs` are
# those of the servers in reapi.py. It stops after five minutes.
import http.server, json, os, ssl, sys, threading, time
sys.dont_write_bytecode = True
import reapi

stored = {}

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def answer(self, status, body=b""):
        self.send_response(status)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def refused(self):
        return self.path.startswith("/secret/") and self.headers["Authorization"] != "Bearer sesame"

    # What Tuist says about the project `app` of the account `acme`. Its machines are the servers in reapi.py.
    def tuist(self):
        grpc = f"localhost:{ports['-grpc']}"
        if self.headers["Authorization"] != "Bearer sesame":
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
for name, port in ((sys.argv[1] + end, port) for end, port in ports.items()):
    with open(name + ".new", "w") as f:
        f.write(str(port))
    os.rename(name + ".new", name)
server.serve_forever()
