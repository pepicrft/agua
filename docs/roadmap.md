# Roadmap

These goals shape what comes next: proofs, the fastest compiler and linker, hot reloading as good as Clojure's, the smallest
binaries, safe processes, builds that are cached and spread over machines, and programs that run on the web and on
phones.

## Where we are

On Linux, Agua writes x86-64 and ARM64 executables itself, without a C compiler, an assembler or a linker. Measured on a
16-core x86-64 machine, against the same programs built through clang 18 with `--optimize`:

| Build | Nothing cached | One function edited | All cached | Through clang |
|---|---|---|---|---|
| `hello` | 3.5 ms | | 0.5 ms | 78 ms |
| The compiler, 8,600 lines | 47 ms | 13 ms | 1.2 ms | 5.8 s |

| Executable | x86-64 | ARM64 | x86-64 through clang |
|---|---|---|---|
| `hello` | 4,665 bytes | 5,620 bytes | 10,096 bytes |
| The compiler | 1,175,288 bytes | 1,284,296 bytes | 1,437,472 bytes |

Small programs against Zig 0.17.1 and Blood 0.0.24 on Linux x86-64. Each language uses its standard library and its
setting for the smallest executable (`ReleaseSmall`, stripped and without threads, and `--opt z`). Memory is the peak.

| Program | Agua | Zig | Blood |
|---|---|---|---|
| Print a line: size | 4.5 KB | 160 KB | 80 KB |
| A list of a million numbers: size | 6.2 KB | 161 KB | 101 KB |
| The same: memory, time | 7.9 MB, 5 ms | 7.9 MB, 3 ms | 9.6 MB, 3 ms |
| Count 500,000 words, 50,000 of them different: size | 11 KB | 163 KB | 109 KB |
| The same: memory, time | 4.1 MB, 103 ms | 3.2 MB, 24 ms | 5.0 MB, 26 ms |

So the executables are the smallest here, but memory is not always. A Zig program that skips the standard library and
calls Linux itself is smaller still: 1.7 KB to print a line. Blood's executables also need the system's C library, and the
others need nothing.

Programs built natively run slower than clang's: on one core the compiler takes 1.2 times as long, and loops over lists or programs
that mostly allocate take about 3 times as long. ARM64 has only run under emulation so far. We have not compared build
times with other languages, so "fastest" is a goal and not a claim.

Next for the native backend:

- **Faster edits.** A build after an edit still reads all files, finds the declarations in them and writes the cache. That is
  about 8 of the 13 ms for the compiler, and a compiler that stays in memory would not need most of it.
- **macOS**, which needs another file format and a signature. It goes through clang for now.
- **`agua test`**, whose search is still C, and then removing the C runtime and clang.
- **Faster code**: values in registers instead of memory, and fewer changes to owner counts. Counting words shows the need.
- **Smaller texts and maps**: a text takes 33 bytes besides its characters, which is why Zig needs less memory for words.

## Proofs

`agua prove` handles branches, numbers, structs, enums and simple loops. In `examples/bank.agua` it proves 7 of 9
functions and tests in 15 ms, and in the compiler 8 of 47 in 0.9 s. Next, in this order:

- **What a loop keeps true:** a condition on the value a loop carries, checked like every other contract. This is what
  `find` in the bank example is missing, and most of the compiler.
- **Conditions about every item of a list**, such as "sorted" or "contains no duplicates".
- **Faster programs:** leave out a check at run time when it was proved.
- **One report:** `agua test` proves first and searches only what is left.
- **A second opinion:** the solver writes down its steps, and a much smaller program checks them.
- **Proofs that functions end**, from a number that gets smaller with each call.
- **The code of layers**, with a condition that their state always meets.

**Done when** every contract in the compiler is proved or has a stated reason why not.

## 1. WebAssembly

The code generator talks to a processor through the `Machine` service, which has one layer for x86-64 and one for ARM64.
WebAssembly has no registers or jumps to labels, so it needs a layer that keeps the structure of `if` and loops. One
backend then serves the browser, servers and hot reloading during development.

**Done when** the test suite passes on WebAssembly.

## 2. Hot reloading

`agua dev` keeps a program running on Linux and loads every edit into it, also when a type or a signature changes, and
`agua eval` runs expressions inside it. [Hot reloading](reloading.md) says how it works and what is missing. Most of that is
speed: an edit takes 12 ms in a small program, and 35 ms in one the size of the compiler.

**Done when** saving a change to one function shows its effect in under 10 ms, in a program the size of the compiler.

## 3. Processes, from Erlang

A process is a layer with a mailbox: it owns its state and handles one message at a time. That gives reloading a safe
moment, between two messages. [Processes](processes.md) describes the model, why it is safe, and how `agua test` searches
for races.

## 4. Caching and parallel builds, after Bazel

On one machine this works. Each function, layer and test is checked and compiled on its own, on all cores, and kept in a
local cache. An edit compiles again only what it touched, and callers only when a signature changed. The
[design notes](design.md#how-builds-are-cached) say what a cached unit depends on. Still to build:

- **Cached checks:** `agua check` takes 12 ms for the compiler and does not use the cache yet. A contract's result can be
  cached too, since the search is deterministic.
- **Remote cache:** machines share passed tests and optimized builds, over the HTTP protocol of Struo or the Remote Execution
  API. See the [design notes](design.md#what-machines-share). TLS needs an audit before anyone should rely on it.
- **Tuist:** its workers speak the Remote Execution API, but the addresses, the account and the image come from Tuist's own server.
  Today they have to be given as variables. Next, Agua should ask that server itself, and be tried against the real service.
- **Units stay on one machine.** Sharing them only pays off once programs are much larger or hashing is much faster. Their keys
  need a cryptographic hash first, because today's digest does not resist someone who looks for collisions.
- **Remote execution:** `agua test` and `agua build --optimize` run whole on a worker. See the
  [design notes](design.md#how-work-runs-elsewhere). A long search could be spread over many workers, one contract each. A function
  compiles faster than a network round trip, so single ones are not worth sending.

**Done when** two machines share a hosted cache and produce the same bytes.

## 5. The web and phones

- **Web:** the `.wasm` file plus a small JavaScript file that provides services such as `Console`. A page is a function
  from state to a view, so reloading applies to it unchanged.
- **Agua's own site** is the first real project for this target, written in Agua.
- **Phones, while developing:** the same WebAssembly inside a web view, reloaded over the network.
- **Phones, when shipping:** native ARM64 code. Apple does not let ordinary apps generate machine code while they run, so
  iOS needs code compiled ahead of time.

## 6. Packages

One central registry, so that there is one place to look and one way to publish. Its server is Agua compiled to
WebAssembly on Cloudflare Workers, with package files in R2 and the index in D1. It therefore needs the WebAssembly
backend first, and is the first real server written in Agua.

- **The server only stores and serves.** A published version never changes and is named by the hash of its contents.
  Choosing versions happens in the compiler, so a build works offline once its packages are there.
- **A lockfile** records the hash of every package, so two machines build the same program.
- **Packages have no hidden effects.** A package reaches the outside world only through `needs`, and the program lists the
  services each package may use, as Blood does. An update that starts to need `Files` does not build until someone allows
  it.
- **Nothing runs on install.** A package is source code and never a script.
- **Compatibility is checked.** Signatures say what a caller relies on, so the registry can refuse a minor version that
  removes a function, adds a failure or asks for more in `requires`.

This needs modules in programs first. The standard library has them, but the files of a program share one set of names.

**Done when** the compiler builds a program that uses a package from the registry, and the registry runs on Agua.
