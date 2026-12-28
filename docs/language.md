# Language guide

A program is one file, or a folder of `.agua` files that share their names. It holds functions, types, services, layers
and tests, in any order. Types and variants start with a capital letter; everything else starts lowercase. A new line
ends a statement, and `;` does too.

## Values

| Type | Example |
|---|---|
| `Int` | `42`, `1_000`, `-7` (64 bits; overflow stops the program) |
| `Bool` | `true` |
| `Str` | `"hi ${name}"` (`\$` writes a dollar; `\n`, `\r`, `\t`, `\"` and `\\` work too) |
| `List<T>` | `[1, 2]`, `xs[0]`, `xs ++ ys` |
| `Map<K, V>` | `map().put("a", 1)`; keys can be of any type and keep their order |
| `Option<T>` | `Some(3)`, `None` |
| `Bytes` | any data, built with `empty_bytes()` and `push_bytes` |
| `Unit` | `()`, which a function without `->` returns |

Nothing can be changed after it is made. `let` names a value; a later `let` may reuse the name.

```rust
struct Point { x: Int, y: Int }
enum Shape { Dot, Circle(Int), Box(Point, Point) }

let p = Point { x: 1, y: 2 }
let q = Point { ..p, y: 5 }
```

`==`, `!=` and `"${..}"` work on every type. `<`, `<=`, `>` and `>=` work on `Int` and `Str`. `++` joins texts or lists.

`embed "notes.txt"` is the text of a file next to the source, read when the program is compiled.

## Functions

The last expression is the result. `f(x, y)` can also be written `x.f(y)`. A type parameter goes after the name.

```rust
fn first_or<T>(xs: List<T>, default: T) -> T {
  xs.get(0).or(default)
}
```

A function that ends by calling itself runs as a loop and does not use up the stack, unless it has an `ensures`.

## Control flow

`if` and `match` are expressions. A `match` must cover every case.

```rust
match shape {
  Dot => 0
  Circle(0) => 0
  Circle(r) => 3 * r * r
  Box(a, b) => (b.x - a.x) * (b.y - a.y)
}
```

`for` repeats an action. With `with`, it carries a value: each pass returns the next one, and the loop returns the last.

```rust
for line in lines { Console.print(line) }
let sum = for n in 1..11 with sum = 0 { sum + n }   // 55; the end is not included
```

`parallel for` returns the list of what its passes return, in order. Native programs spread long loops over the cores;
the result is the same either way. A pass sees only values from outside the loop: it cannot use services from outside,
`fail` or `become`. If several passes have a mistake, the first one in order is reported.

```rust
let sizes = parallel for path in paths { measure(path) }
```

## Failures

`fails E` says how a function can fail. `fail` ends it. Every call that can fail must say what happens then: `?` passes
the failure on, and `catch` handles it.

```rust
fn port(text: Str) -> Int fails ConfigError {
  match text.parse_int() {
    Some(n) => n
    None => fail BadPort(text)
  }
}

let n = port(text) catch { BadPort(_) => 80 }
```

Mistakes in the program itself stop it: overflow, a bad index, a broken contract, a failed `assert` or `trap("why")`.
The exit status is 101. A failure that `main` passes on exits with 1.

## Contracts

`requires` is what callers must ensure. `ensures` is what the function promises, about `result`. `where` holds for every
value of a struct. All three are checked whenever the program runs, and cannot have effects.

`agua test` also calls each function that has a contract, or that takes or returns a struct with `where`, with generated
inputs. It skips functions that are generic or have `needs`. Generated numbers stay mostly small and within about 32 bits.

## Proofs

`agua prove` tries to show that contracts hold for every input, including in functions that are generic or have `needs`.
It covers each `ensures`, each `assert`, the `where` of every struct a function makes, and the `requires` of every
function it calls. A test with parameters is proved like a function.

```
proved      withdraw
proved      deposit
  It can still stop:
  bank.agua:25:33: `account.balance + amount` could overflow
not proved  find
  bank.agua:30:11: `ensures accounts[result].owner == owner` could be false
```

- **`proved`** means that whenever the function returns, its promise was kept. It does not say that the function ends.
- **It can still stop** lists the overflows, indexes, divisions and `trap`s that it could not rule out. A `requires` that
  limits the inputs usually removes them.
- **`not proved`** does not mean wrong. Run `agua test` to look for a counterexample.

The exit status is 0 when everything is proved, and 1 otherwise.

A function is followed branch by branch, with sums, comparisons, division by constants, structs, enums, lists, maps and
the lengths of lists and texts. Of a loop, the prover only finds out how the number or the length it carries grows. To
prove more about a loop, write it as a function that calls itself, with a contract: calls rely on the contract of what
they call. The code of layers is not checked.

## Services

A function that touches the outside world says so with `needs`, and so do its callers. `main` can need these:

| Service | Operations |
|---|---|
| `Console` | `print(line)`, `print_error(line)`, `read_line() -> Option<Str>` |
| `Files` | `read(path) -> Str`, `read_bytes(path) -> Bytes`, `write(path, text)`, `replace(path, bytes)`, `write_program(path, bytes)`, `list(folder) -> List<Str>`, `remove(path)`; all `fails FileError` |
| `Clock` | `now_ms() -> Int` |
| `Process` | `args() -> List<Str>`, `variable(name) -> Option<Str>`, `run(command) -> Int`, `exit(code)`, `platform() -> Str`, `temp_dir() -> Str` |
| `Net` | `connect(address, port, timeout_ms) -> Int`, `write(connection, bytes)`, `read(connection) -> Bytes`, `ask(address, port, question, timeout_ms) -> Bytes`; all `fails NetError`; and `close(connection)` |
| `Random` | `bytes(count) -> Bytes`, which nobody can guess |

`Net` takes addresses as 4 or 16 bytes. `read` waits until something arrives, and returns no bytes when the other side is
done. `ask` sends one UDP packet and waits for one. The caller closes what `connect` opened.

`Files.replace` creates the folders it needs, and others see the old file or the new one, never a part of it.

You can declare your own with `service`. A `layer` implements a service, and `provide` puts it in place for a block. A
layer can hold state, which `become` replaces and the block can read.

```rust
layer Recorder(lines: List<Str>) for Console {
  fn print(line: Str) { become lines = lines.push(line) }
  fn print_error(line: Str) {}
  fn read_line() -> Option<Str> { None }
}

test "greets" {
  provide Recorder([]) {
    greet("Ada")
    assert Recorder.lines == ["hello, Ada"]
  }
}
```

## The standard library

A file names the modules it wants before everything else in it. Their functions, types and variants then have the module
in front, so they never clash with yours.

```rust
use http

fn status(address: Str) -> Int needs Clock, Files, Net, Random fails http.Error {
  let request = http.Request { method: "GET", url: http.parse_url(address)?, headers: [], body: empty_bytes() }
  http.fetch(request, 1000000, 5000)?.status
}
```

| Module | What it has |
|---|---|
| `ascii` | `lower(byte)`, `lowercase(text)`, `same(a, b)` which ignores capitals, `is_letter(byte)`, `is_digit(byte)`, `number(text, base) -> Option<Int>` |
| `base64` | `encode(bytes) -> Str`, `decode(text) -> Option<Bytes>`, which also reads the alphabet for addresses |
| `crypt` | `lock(key, nonce, extra, data)` and `unlock(..) -> Option<Bytes>` with ChaCha20-Poly1305; `public_key(secret)` and `agreed(secret, other) -> Option<Bytes>` with X25519; `same(a, b)` for secrets |
| `dns` | `addresses(host, timeout_ms) -> List<Bytes>`, best one first; `address(text) -> Option<Bytes>` for one like `127.0.0.1` |
| `grpc` | `connect(url, headers, roots, limit, timeout_ms) -> Channel`, `ask(channel, method, messages, deadline) -> Received` for one answer, `start(channel, method, messages, deadline) -> Channel` and `next(channel, deadline) -> Received` for several, `close(channel)`. An event is a `Message(bytes)` or `Ended(status)` |
| `hash` | `blake3`, `sha256`, `sha384`, `sha512`, all `(bytes) -> Bytes`; `hmac_sha256(key, data)`, `hex(bytes) -> Str` |
| `http` | `Url`, `Header`, `Request`, `Reply`; `parse_url(text)`, `header(headers, name) -> Option<Str>`, `fetch(request, limit, timeout_ms) -> Reply`; `connect(url, roots, timeout_ms) -> Connection`, `exchange(connection, request, limit, timeout_ms) -> Answer` and `close(connection)` for several requests on one connection |
| `http2` | `connect(url, roots, timeout_ms) -> Connection`, `request(connection, request, deadline) -> Connection`, `receive(connection, deadline) -> Received`, `close(connection)`. A part of a reply is a `Head(headers)`, `Data(bytes)` or `End` |
| `json` | `parse(text) -> Value`, `field(value, name) -> Option<Value>`, `text(value, name) -> Option<Str>` |
| `protobuf` | `put_number(bytes, id, n)`, `put_data(bytes, id, data)`, `put_text(bytes, id, text)`; `fields(bytes) -> List<Field>`, then `number(fields, id)`, `data(fields, id) -> Option<Bytes>`, `text(fields, id)` and `every(fields, id) -> List<Bytes>` |
| `signature` | `is_valid(key, method, data, signature) -> Bool` for RSA and ECDSA |
| `tls` | `start(socket, host, protocols, roots, timeout_ms) -> Session`, `send(session, data)`, `receive(session, deadline)`, `finish(session)`; `system_roots()` |
| `x509` | `server_key(chain, roots, host, now) -> signature.Key`, `from_pem(text) -> List<Bytes>` |

`limit` is the most bytes a body may have. A `deadline` is a time as in `Clock`. A
`Connection`, a `Channel` and a `Session` change with every use, so go on with the one that
comes back. `fetch` trusts the authorities that the machine trusts.

**`crypt`, `signature`, `x509` and `tls` are unaudited**: no cryptographer has looked at them. Do not rely on them for secrets
that matter. The [design notes](design.md#how-tls-is-kept-small) say what they were tested with.

A program contains only the functions it reaches, so a `use` by itself adds nothing. In a file that uses `http`,
`http.f(..)` always means the module, also when a variable has that name.

Modules mark with `pub` what others can use. Your own programs cannot declare modules yet.

## Tests

A test has no access to the outside world, so it must `provide` every service it uses. A test with parameters runs with
generated inputs.

```rust
test "reversing twice changes nothing" (xs: List<Int>) {
  assert xs.reverse().reverse() == xs
}
```

## Built-in functions

| On | Functions |
|---|---|
| Lists | `len`, `push`, `set(index, x)`, `get(index) -> Option`, `contains`, `reverse`, `join(separator)` |
| Text | `chars`, `split(separator)`, `trim`, `parse_int -> Option<Int>`, `starts_with`, `ends_with` |
| Text, by byte | `size`, `byte(index)`, `slice(from, to)`, `has_at(index, part)`, `find_text(part, from) -> Option<Int>` |
| Maps | `put(key, value)`, `lookup(key) -> Option`, `has(key)`, `keys` |
| Options | `or(default)` |
| Bytes | `push_bytes(value, width)`, `set_bytes(index, value, width)`, `push_text`, `push_all`, `byte_count`, `byte_at(index)`, `number_at(index, width)`, `copy_bytes(from, to)`, `copy_text(from, to)`, `digest(seed) -> Int` |
| Bits of an `Int` | `bit_and`, `bit_or`, `bit_xor`, `shift_left`, `shift_right`, which fills with zeros |

Numbers in `Bytes` are written lowest byte first, `width` bytes wide. `digest` tells different data apart, but does not
resist someone who looks for two that match.
