# Agua

Agua is a pure, compiled language. A function's signature says what it needs, how it can fail and what it promises.
`agua prove` shows that a promise holds for every input, and `agua test` looks for inputs that break it.

```rust
struct Account { owner: Str, balance: Int } where balance >= 0

fn withdraw(account: Account, amount: Int) -> Account
  fails BankError
  requires amount > 0
  ensures result.balance == account.balance - amount
{
  if amount > account.balance + 1 {
    fail Overdrawn(amount - account.balance)
  }
  Account { ..account, balance: account.balance - amount }
}
```

Nobody wrote a test for this function. `agua test` finds the mistake anyway:

```
FAIL  withdraw
  counterexample: withdraw(Account { owner: "", balance: 0 }, 1)
  `Account` broke `where balance >= 0`
    at bank.agua:18:3
```

It can do this because the function is pure. The compiler may call it with any input, as often as it likes, and nothing
outside changes.

With the mistake fixed, `agua prove` shows that there is no such input left:

```
proved      withdraw
```

> [!WARNING]
> Agua is an experiment at version 0.1. Expect everything to change.

## Try it

Install the latest [release](https://github.com/pepicrft/agua/releases) with [mise](https://mise.jdx.dev). There are
binaries for Linux on x86-64 and ARM64, and for macOS on Apple silicon. Then try an example from this repository:

```sh
mise use -g github:pepicrft/agua
agua run examples/bank.agua
agua test examples/bank.agua
```

On Linux, Agua writes executables without a C compiler or linker. You need clang for `agua test`, `--optimize` and
macOS. To build Agua itself, see [below](#work-on-the-compiler).

| Command | What it does |
|---|---|
| `agua check FILE` | Reports errors without running anything |
| `agua run FILE [ARGS..]` | Compiles and runs `main` |
| `agua dev FILE [ARGS..]` | Runs `main`, and loads every edit into the running program |
| `agua eval FILE EXPRESSION` | Prints a value from the program that `agua dev` runs |
| `agua test FILE [--runs N]` | Runs tests, and searches every contract with N inputs (default 500) |
| `agua prove FILE` | Shows that contracts hold for every input, or says where it could not |
| `agua build FILE [-o OUTPUT]` | Writes a small native executable, quickly |
| `agua build FILE --optimize` | Lets clang optimize it: slower to build, faster to run |
| `agua build FILE --target linux-arm64` | Builds for another machine, or `linux-x64` |
| `agua emit [--test] FILE` | Prints the C a program becomes |
| `agua version` | Prints which release this is, or `dev` |

`FILE` is one `.agua` file, or a folder whose `.agua` files make up one program. Native builds use all cores and keep what
they compiled in `~/.cache/agua`; set `AGUA_CACHE` to another folder, or to nothing to turn this off.

### Share results between machines

Machines can share passed tests and optimized programs, which are what takes long. Agua speaks two protocols, both of which
[Struo](https://struo.run/docs/reference/infrastructure/cache) uses too, and needs nothing installed for them:

- **`http://` and `https://`:** Struo's HTTP cache, so `struo cache serve` works as the server.
- **`grpc://` and `grpcs://`:** the [Remote Execution API](https://github.com/bazelbuild/remote-apis) of servers for Bazel, such as
  bazel-remote and NativeLink.

| Variable | Meaning |
|---|---|
| `AGUA_REMOTE_CACHE` | The address, such as `http://localhost:8080` or `grpcs://example.com`. Without it, nothing is shared |
| `AGUA_REMOTE_CACHE_TOKEN` | Sent as a bearer token, with TLS or to this machine. If it is set but empty, the cache is not used |
| `AGUA_REMOTE_CACHE_READ_ONLY` | `1` uses results without storing any, for jobs that run code nobody has reviewed |
| `AGUA_REMOTE_HEADERS` | More headers to send, as `name=value,name=value`. They need TLS too |
| `AGUA_REMOTE_INSTANCE` | The area to use on a server with gRPC, if it has several |
| `SSL_CERT_FILE` | The authorities to trust for TLS, instead of those of the machine |

`agua test` and `agua build --optimize` say `from the remote cache` when they did not have to work. If the server cannot be
reached, they work as usual. If it refuses the token, they stop. Whoever can write to the cache decides what everyone else
gets from it.

### Work on other machines

With `AGUA_REMOTE_EXECUTION`, the same two commands run on the workers of a server with the Remote Execution API, and this
machine needs no clang:

```sh
AGUA_REMOTE_EXECUTION=grpcs://example.com AGUA_REMOTE_PLATFORM=OSFamily=linux agua test FILE
```

| Variable | Meaning |
|---|---|
| `AGUA_REMOTE_EXECUTION` | The address, with `grpc://` or `grpcs://` |
| `AGUA_REMOTE_PLATFORM` | Which worker to ask for, as `name=value,name=value`. The service says which names it knows |

The token, headers and instance are those above. Files go through `AGUA_REMOTE_CACHE`, or through the same server if that is not
set. Workers need `sh` and clang. For `agua build --optimize`, they must also run the same system as this machine. Work that
takes longer than 10 minutes is stopped. If something goes wrong, the command fails and does not run here instead.

Sending work only pays off when it takes long: one function compiles faster than a message travels.

### Use Tuist

[Tuist](https://tuist.dev) runs both for you. Name your project, and Agua asks Tuist's server for the addresses and the image of the
workers:

```sh
export TUIST_TOKEN=... # an account token
AGUA_REMOTE_CACHE=tuist://account/project agua test FILE
AGUA_REMOTE_EXECUTION=tuist://account/project agua test FILE
```

The first line shares results, and the second runs the work on Tuist's Linux workers, which the account needs to have enabled.
Agua does not read the session of `tuist auth login` yet. `TUIST_URL` names another server, and `TUIST_CACHE_ENDPOINT` a cache in the
same network. The token is sent to that one even without TLS.

The TLS in all of this is written in Agua and **unaudited**. See the [design notes](docs/design.md#how-tls-is-kept-small).

The [language guide](docs/language.md) covers all of the syntax. The [design notes](docs/design.md) explain what Agua
takes from [Alien](https://github.com/alienlang/alien) and [Blood](https://github.com/anomalyco/blood), and why. The [roadmap](docs/roadmap.md)
covers WebAssembly, the web, mobile and packages. [Hot reloading](docs/reloading.md) says how `agua dev` works, and
[processes](docs/processes.md) describes the planned concurrency model.

## Work on the compiler

[`AGENTS.md`](AGENTS.md) has the principles behind the language and the rules for working on it.

The compiler is in [`compiler/`](compiler/), and the standard library in [`std/`](std/). The runtimes and the prelude are
in [`runtime/`](runtime/).

`build.sh` needs clang. It compiles `bootstrap/agua.c`, the C that an earlier Agua emitted for itself, uses that to build
the current sources, and checks that the result reproduces itself.

```sh
./build.sh
build/agua run tests/run.agua build/agua
```

The sources must build with the checked-in `bootstrap/agua.c`. To use a new language feature in the compiler, first
implement it, run `./build.sh --seed` to update that file, and then use it.

## License

[MIT](LICENSE)
