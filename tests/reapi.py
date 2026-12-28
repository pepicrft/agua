# A small server of the Remote Execution API for the network checks in tests/run.agua, which runs commands on this machine.
# What it does wrong depends on the instance that a request names: see `Connection.execute` and `read`. It understands only
# what Agua sends, which are headers without compression.
import base64, hashlib, itertools, json, os, socket, socketserver, struct, subprocess, tempfile, threading, time

blobs, results, operations, seen = {}, {}, {}, set()
names = itertools.count(1)
SERVICE = "/build.bazel.remote.execution.v2."

# Who an identity has to be for to be let in.
audiences = set()

def is_welcome(given):
    """Whether what a request has in `Authorization` opens what is secret."""
    token = (given or "").removeprefix("Bearer ")
    if token.startswith("until-"):
        return time.time() < float(token[6:])
    if token.startswith("e30."):
        said = json.loads(base64.urlsafe_b64decode(token.split(".")[1] + "=="))["aud"]
        return bool(audiences & set([said] if isinstance(said, str) else said))
    return token in ("sesame", "kept", "old")

# ---- Protocol Buffers ----

def varint(n):
    out = b""
    n &= 2**64 - 1
    while n > 127:
        out, n = out + bytes([n & 127 | 128]), n >> 7
    return out + bytes([n])

def put(number, value):
    if isinstance(value, int):
        return varint(number * 8) + varint(value) if value else b""
    value = value.encode() if isinstance(value, str) else value
    return varint(number * 8 + 2) + varint(len(value)) + value

def read_varint(b, at):
    n = shift = 0
    while True:
        n, shift, at = n | (b[at] & 127) << shift, shift + 7, at + 1
        if b[at - 1] < 128:
            return n, at

def fields(b):
    out, at = {}, 0
    while at < len(b):
        key, at = read_varint(b, at)
        n, at = read_varint(b, at)
        if key & 7 == 2:
            n, at = b[at:at + n], at + n
        out.setdefault(key >> 3, []).append(n)
    return out

def one(message, number, default=b""):
    return message.get(number, [default])[-1]

def put_digest(number, data):
    return put(number, put(1, hashlib.sha256(data).hexdigest()) + put(2, len(data)))

def name_of(digest):
    return one(fields(digest), 1).decode()

def store(data):
    blobs[hashlib.sha256(data).hexdigest()] = data
    return data

# ---- Actions ----

def run(action):
    action = fields(blobs[action])
    command, folder = fields(blobs[name_of(one(action, 1))]), fields(blobs[name_of(one(action, 2))])
    with tempfile.TemporaryDirectory() as place:
        for file in map(fields, folder[1]):
            with open(os.path.join(place, one(file, 1).decode()), "wb") as f:
                f.write(blobs[name_of(one(file, 2))])
        env = {one(v, 1).decode(): one(v, 2).decode() for v in map(fields, command[2])}
        done = subprocess.run([a.decode() for a in command[1]], cwd=place, env=env, capture_output=True)
        out = put(4, done.returncode) + put_digest(6, store(done.stdout)) + put_digest(8, store(done.stderr))
        for path in command.get(7, []):
            made = os.path.join(place, path.decode())
            if os.path.exists(made):
                with open(made, "rb") as f:
                    out += put(2, put(1, path) + put_digest(2, store(f.read())) + put(4, 1))
        return done.returncode, out

# ---- HTTP/2 and gRPC ----

class Failed(Exception):
    pass

class Cut(Exception):
    pass

def literal(name, value):
    return b"\0" + bytes([len(name)]) + name.encode() + bytes([len(value)]) + value.encode()

class Connection(socketserver.BaseRequestHandler):
    def exactly(self, n):
        b = b""
        while len(b) < n:
            more = self.request.recv(n - len(b))
            if not more:
                raise Cut
            b += more
        return b

    def frame(self, kind, flags, stream, data):
        self.request.sendall(struct.pack(">I", len(data))[1:] + bytes([kind, flags]) + struct.pack(">I", stream) + data)

    def headers(self, b):
        out, at = {}, 0
        def word(at):
            n, at = b[at], at + 1
            if n == 127:
                more, at = read_varint(b, at)
                n += more
            return b[at:at + n].decode(), at + n
        while at < len(b):
            assert b[at] == 16
            name, at = word(at + 1)
            out[name], at = word(at)
        return out

    def handle(self):
        try:
            assert self.exactly(24) == b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
            # Requests may send 30,000 bytes before they have to wait.
            self.frame(4, 0, 0, struct.pack(">HI", 4, 30000))
            streams = {}
            while True:
                head = self.exactly(9)
                size, kind, flags, stream = int.from_bytes(head[:3], "big"), head[3], head[4], int.from_bytes(head[5:], "big")
                data = self.exactly(size)
                if kind == 1:
                    streams[stream] = [self.headers(data), b""]
                elif kind == 0:
                    streams[stream][1] += data
                    if size and not flags & 1:
                        self.frame(6, 0, 0, b"are you?")
                        for place in (0, stream):
                            self.frame(8, 0, place, struct.pack(">I", size))
                elif kind == 4 and not flags & 1:
                    self.frame(4, 1, 0, b"")
                if kind in (0, 1) and flags & 1:
                    self.call(stream, *streams.pop(stream))
        except (Cut, OSError):
            pass

    def call(self, stream, headers, body):
        messages, at = [], 0
        while at < len(body):
            size = int.from_bytes(body[at + 1:at + 5], "big")
            messages.append(fields(body[at + 5:at + 5 + size]))
            at += 5 + size
        self.stream, self.started = stream, False
        self.authorized = is_welcome(headers.get("authorization"))
        self.account = headers.get("x-tuist-account-handle")
        method = headers[":path"].removeprefix(SERVICE).split("/")[-1]
        status = (0, "")
        try:
            getattr(self, method)(messages)
        except Failed as e:
            status = e.args
        # The status compresses nothing, but goes in two frames.
        block = b"" if self.started else literal(":status", "200") + literal("content-type", "application/grpc")
        block += literal("grpc-status", str(status[0])) + literal("grpc-message", status[1])
        self.frame(1, 1, stream, block[:9])
        self.frame(9, 4, stream, block[9:])

    def say(self, message):
        if not self.started:
            self.started = True
            self.frame(1, 4, self.stream, literal(":status", "200") + literal("content-type", "application/grpc+proto"))
        data = b"\0" + struct.pack(">I", len(message)) + message
        for at in range(0, len(data), 16384):
            self.frame(0, 0, self.stream, data[at:at + 16384])

    def instance(self, request):
        instance = one(request, 1).decode()
        if instance in ("secret", "slow") and not self.authorized:
            raise Failed(16, "who%20are%0Ayou")
        if instance == "app" and not (self.authorized and self.account == "acme"):
            raise Failed(7, "")
        return instance

    # ---- What the services do ----

    def GetActionResult(self, messages):
        key = self.instance(messages[0]), name_of(one(messages[0], 2))
        if key not in results:
            raise Failed(5, "")
        self.say(results[key])

    def UpdateActionResult(self, messages):
        results[self.instance(messages[0]), name_of(one(messages[0], 2))] = one(messages[0], 3)
        self.say(one(messages[0], 3))

    def FindMissingBlobs(self, messages):
        self.instance(messages[0])
        self.say(b"".join(put(2, d) for d in messages[0].get(2, []) if name_of(d) not in blobs))

    def BatchUpdateBlobs(self, messages):
        for blob in map(fields, messages[0][2]):
            assert name_of(one(blob, 1)) == hashlib.sha256(store(one(blob, 2))).hexdigest()
        self.say(b"".join(put(1, put(1, one(fields(blob), 1))) for blob in messages[0][2]))

    def Write(self, messages):
        data = b""
        for m in messages:
            assert one(m, 2, 0) == len(data)
            data += one(m, 10)
        name = one(messages[0], 1).decode().split("/")
        assert one(messages[-1], 3, 0) == 1 and name[-2:] == [hashlib.sha256(store(data)).hexdigest(), str(len(data))]
        self.say(put(1, len(data)))

    def Read(self, messages):
        name = one(messages[0], 1).decode().split("/")
        self.instance({1: [name[0].encode()]})
        if name[-2] not in blobs:
            raise Failed(5, "")
        data = blobs[name[-2]]
        if name[0] == "spoiled":
            data = data[:-1] + b"?"
        for at in range(0, len(data), 50000):
            self.say(put(10, data[at:at + 50000]))

    def Execute(self, messages):
        instance, action = self.instance(messages[0]), name_of(one(messages[0], 6))
        first = (instance, action) not in seen
        # Tuist's workers have to be asked for by their image.
        if instance == "app":
            wanted = [one(fields(p), 2) for p in fields(one(fields(blobs[action]), 10))[1]]
            assert wanted == [b"amd64", b"Linux", b"image-1"]
        seen.add((instance, action))
        if instance == "busy" and first:
            raise Failed(8, "the queue is full")
        if instance == "slow":
            time.sleep(2.5)
        if instance == "bare":
            code, result = 125, put(4, 125)
        else:
            code, result = run(action)
        if code == 0:
            results[instance, action] = result
        name = f"operations/{next(names)}"
        done = put(1, name) + put(3, 1) + put(5, put(1, "type.googleapis.com/ExecuteResponse") + put(2, put(1, result)))
        self.say(put(1, name))
        if instance == "cut" or instance == "lost" and first:
            if instance == "cut":
                operations[name] = done
            self.request.shutdown(socket.SHUT_RDWR)
            raise Cut
        self.say(done)

    def WaitExecution(self, messages):
        if one(messages[0], 1).decode() not in operations:
            raise Failed(5, "")
        self.say(operations[one(messages[0], 1).decode()])

class Server(socketserver.ThreadingTCPServer):
    daemon_threads = True

def serve(context=None):
    """Starts a server, with TLS if there is a context for it, and returns its port."""
    server = Server(("127.0.0.1", 0), Connection)
    if context:
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_address[1]
