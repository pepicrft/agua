# Design

Agua starts from one observation about its two inspirations: some of their hardest problems disappear when their ideas
are combined.

## Two consequences of immutable values

**Memory needs no collector and no ownership rules.** A value can only refer to values that already existed, so values
never form a cycle. Reference counting therefore frees everything. The compiler moves a value at its last use, and the
runtime edits a list, text or struct in place when it has one owner. `for x in xs with out = [] { out.push(x) }` takes
linear time. A field moves out of a struct in the same way, so `State { ..s, xs: s.xs.push(x) }` edits the list in place.

**Contracts can be searched without setup.** A function without `needs` cannot touch the outside world. The compiler can
build inputs from the parameter types and call it thousands of times. Any broken promise is a real bug, with an input
that shows it.

## What came from where

| | Alien | Blood | Agua |
|---|---|---|---|
| Values | Immutable | Mutable, with checked borrows | Immutable |
| Memory | Garbage collector, arenas, unique types | Ownership | Reference counts, edited in place when unshared |
| Effects | Capability tags such as `!net` | `needs { Service }` | `needs Service` |
| Errors | `Option`, `Result`, `!try` | `fails { E }`, `?`, `catch` | `fails E`, `?`, `catch` |
| Contracts | Proved with Lean or a native verifier; checked at run time only on request | Checked when the program runs; the compiler proves bounds and overflow checks away | Checked when it runs, proved by `agua prove`, and searched by `agua test` |
| Test doubles | | Layers for a service | Layers for a service |
| Syntax | S-expressions | Braces | Braces |

## Decisions worth questioning

- **Searching is not proving.** "Held for 500 inputs" means exactly that. Agua searches everything and proves what it can,
  so a contract costs nothing beyond writing it, and says which evidence it has.
- **There is no proof language.** Alien can send a contract to Lean, where people write the harder proofs by hand. In Agua,
  a proof that needs help gets it from another contract, which also runs and is searched.
- **Contracts always run**, also in optimized builds. An expensive `ensures` slows the program down.
- **`needs` is exact.** Declaring a service and not using it is an error.
- **A failure has one type** per function. Combining errors takes an explicit `catch`.
- **Agua writes machine code itself**, one function at a time and without optimizing across them. Builds are fast and
  programs small, but they run slower than clang's. `agua build --optimize` still goes through C and clang, as do
  `agua test` and macOS.
- **The native runtime is written in Agua**, in [`runtime/native.agua`](../runtime/native.agua), with a few functions that
  read and write raw memory. Programs share that set of names, so avoid names that start with `rt_` or `host_`.

## How the search works

An input is built from a tape of random choices. To shrink a failure, the search deletes and lowers choices on the tape
and rebuilds the input, so one shrinker handles every type. It prefers small values, repeats values within an input so
lookups succeed, and tries numbers and texts that appear in the program, which reaches branches such as
`if amount == 4242`. It uses a fixed seed, so results repeat.

A run counts only if it reaches the `ensures`. Inputs that break `requires` or end in a failure do not count, and a
contract no input could reach is reported as failing.

## How builds are cached

A build is split into units: one function, layer or test each. A unit's key is a digest of everything its code depends
on: its own text, what the names in it declare, the target, the services provided, the embedded files, and the compiler
itself. It leaves out the line a unit is on, so moving a function does not compile it again. A name that is only
mentioned in a comment counts too, which at worst compiles something once too often.

Three shortcuts keep small edits quick, and none of them changes what is built:

- **Nothing changed.** The cache also has the finished program, under a digest of the files. Such a build only copies it.
- **No declaration changed.** Then only the items whose own text changed can differ, and no other key has to be computed.
- **The edited items refer to the same names as before.** Then the program has the same pieces in the same order, and
  the linker does not have to find them again.

Function bodies are only parsed when they are compiled. Linking reads units as they lie in the cache file.

Zig changes the old executable in place after an edit. We do not, since the result would then depend on the edits that
led to it, and the same program must always give the same bytes.

Units found in the cache are neither checked nor compiled. The rest are compiled with `parallel for`, and the linker puts
all of them together, so a cached build writes the same bytes as one from scratch. There is one cache file for each
program and target, and one with the finished program, in `~/.cache/agua` or the folder in `AGUA_CACHE`. `AGUA_CACHE=`
turns the cache off.

## What machines share

Only what goes through clang is worth a trip over the network. On the machine in the [roadmap](roadmap.md), the compiler
builds natively in 55 ms, and hashing what a remote cache would need for it takes about as long. Its tests take 1.1 s and
0.1 s from the cache, and an optimized build takes 8.5 s and 0.2 s from the cache, with a server on the same machine.

The key is a BLAKE3 hash of the C that clang would get, the flags, the versions of clang and the linker, and the kind of
machine. The C has everything in it that the program and Agua decide, so there is no list of inputs that could miss one. A new
Agua that writes the same C finds the old results. What the key leaves out is the system's C library, so machines that share
a cache should run the same system.

A passed test counts for every machine because tests are pure and their search always takes the same path. Failures are never
stored. Data is checked against its hash, but a record of which data belongs to a key is not, so writers must be trusted.

Messages contain the paths of files as they were given, so machines only share results for the same relative paths.

## How work runs elsewhere

An action of the Remote Execution API is a command and its files. Agua sends one file, the C of the whole program, and a short
script that calls clang and, for `agua test`, runs the result. So one round trip does everything, and nothing else can be
missing on the worker. Its digest is the key: the server knows whether it has done the same before, and this machine asks
before it sends anything.

What clang makes here depends on this machine's clang, and what a worker makes depends on the worker. The two therefore never
share a key. `AGUA_REMOTE_PLATFORM` is part of the second, so another kind of worker does the work again.

- **It never runs here instead.** Whoever asked for workers may not have clang, and should hear that something is wrong.
- **Work may run twice.** If the connection is lost, Agua listens again to the same work, and starts it again if the server lost
  it. That is safe because it depends on nothing but its files.
- **A program must fit.** A worker with another system or processor would make a program that does not run here, so the script
  compares `uname` first. It does not compare the version of the C library.
- **One function at a time stays here.** A native build of the compiler takes about as long as a few messages to a server.

HTTP/2, Protocol Buffers and gRPC are modules like `http`: pure functions from bytes to what they mean, and a few at the end that
use the network. There is one request at a time on a connection, and headers are sent without compression. A test cuts a reply at
every byte, and headers match the examples in RFC 7541. It all works with NativeLink 1.10.3, and the cache also with bazel-remote
2.6.4, whose HTTP/2 and gRPC come from other projects.

## How a machine signs in

`compiler/signin.agua` knows standards and no service: bearer and basic from RFC 6750 and 7617, tokens of OpenID Connect, and how
an authorization server trades those. What only Tuist does is in `compiler/tuist.agua`, on top of the same functions. Another
service that works by these standards needs no code in Agua.

- **Settings are only read from the environment.** A repository that someone cloned cannot say where a token goes.
- **`oidc` has to be asked for.** Otherwise every server named in `AGUA_REMOTE_CACHE` would learn who a job is.
- **A server is checked before it gets a token.** What it says about itself has to name the same issuer and the grant, and Agua
  follows no redirects.
- **A refusal shows a code and nothing else**, since the rest of the answer may repeat the token.
- **The Tuist command line renews its own session.** Its programs share one session, and each renewal ends the last token, so
  two that renew at once sign the person out. Agua asks `tuist auth token`, which has the lock, instead of copying it.
- **In a CI job, its identity comes before a session.** Struo looks for a session first. This way, the result does not depend on
  a file that happens to be there.

Getting a token takes up to a second, so a command keeps it for the next ones, in `sign-in` in the cache folder. That folder may
end up in the cache of a CI service or a snapshot of a machine, and a runner may do one job after another as the same user. So the
file is locked with ChaCha20-Poly1305, and the key comes from what the job itself was given: the token with which it asks GitHub
or Amp for its identity, or an identity from a variable. Another job has another secret, and neither finds nor opens the file.
Without such a secret, nothing is kept. That is also so for the session of the Tuist command line, which keeps its own, so that
signing out works at once.

## How the standard library is linked

The source of the modules is part of the compiler. A module that a file uses is compiled like the rest of the program, one
function at a time, and the linker keeps what `main` reaches. `use http` alone leaves `hello` the same, byte for byte. A
program that fetches a page is 185 KB, most of it TLS, and needs no C library. The cache keeps the
compiled functions, so only the first build pays for them.

What stays stable is the `pub` part of the source and not a binary interface. A binary interface would fix how values lie
in memory and how calls pass them, for the sake of mixing pieces from different compilers. Agua never does that: each
program is built whole, by one compiler.

Blood also links statically and drops what a program does not reach. It ships its library compiled in advance, for exactly
one build of its compiler, and the system's linker does the dropping.

Every name in a module is written in full, as in `http.fetch`, before parsing. Everything after that, such as the
checker, the cache and the linker, only sees longer names.

## How the network is used

Only the `Net` service touches the network, and it only moves bytes. DNS and HTTP are pure functions from the bytes that
have arrived to what they mean, after the libraries of Blood and Rust. So tests need no server: they cut a reply at every
byte, and `agua test` fills it with junk. A reply that two programs could read differently is refused, for example one
that gives its length twice.

## How TLS is kept small

TLS is written in Agua too, since a program that links a C library for it would not be small, or the same on every target.
**It is unaudited.** To leave less to get wrong, it offers one way to do everything: version 1.3, X25519 and
ChaCha20-Poly1305 with SHA-256. AES is left out because in plain code it needs tables, and how long a look-up takes can give
away a key. A server that insists on AES, on another kind of key exchange or on TLS 1.2 is refused.

Code that touches secrets does not branch on them. That is how it is written, and nobody has measured it. Checking signatures
handles nothing secret, so it is written to be plain and quick.

It is tested in these ways:

- 4,339 cases of [Wycheproof](https://github.com/C2SP/wycheproof) for the ciphers, X25519, RSA and ECDSA all come out right.
- Of 9,766 chains of certificates in [x509-limbo](https://github.com/C2SP/x509-limbo), 39 come out differently. Ten are valid
  ones that are refused, for having more than 16 certificates or a server with an odd certificate. The others are accepted
  although they break a rule about form, such as an underscore in a name. None has a wrong name, signature or root.
- The key schedule matches RFC 8448, and a recorded session does not open if any byte that was tried is changed.
- A server with OpenSSL asks for new keys, for a certificate, and sends small and padded records.

It does not know whether a certificate was revoked, and it does not show certificates of its own.

## How `parallel for` runs

The first process starts the passes in order. When enough work is left to be worth it, it forks copies of itself, which
share all values without copying them and hand their results back through shared memory. A copy that is done takes the
next passes that nobody has, so one slow pass does not hold up the others. The first process repeats, in order, whatever
a copy did not deliver, for example because of a mistake. So splitting changes neither the result nor which mistake is
reported. Programs built through clang run the loop in order.

## How proofs work

`agua prove` runs a function on unknown inputs and follows every branch. To prove a condition, it takes each path on which
the condition is false and shows that the facts on that path contradict each other. Facts about numbers are sums that are
at least zero; [`solve.agua`](../compiler/solve.agua) combines them until one says that a negative number is not negative.
It uses no outside solver.

**Contracts that always run make proofs simpler.** Once a call has returned, its `ensures` was checked, so a proof can
rely on it even if nobody proved it. The same holds for the `where` of any struct. That is also why a function that calls
itself may rely on its own contract. Alien leaves contracts out of ordinary builds, and Agua keeps them. Leaving out the
checks that were proved is a next step, and would make proofs pay for themselves.

What the prover does not understand becomes an unknown value, which can only make a proof fail. The danger is a rule that
is almost right. For example, two maps can be equal and still list their keys in different orders, so the prover may not
swap one for the other. Unlike Alien's verifier, this one does not check its reasoning a second time with a small kernel
yet.

## What is missing

- Functions as values, which `map` and `filter` need
- Modules of your own: only the standard library has them, and the files of a program share one set of names
- Floating-point numbers, and removing a key from a map
- Layers that use other services
- A formatter and editor support

The [roadmap](roadmap.md) covers speed, hot reloading, processes, and the web and mobile targets.
