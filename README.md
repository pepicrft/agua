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

Machines can share passed tests and optimized programs, which are what takes long. Agua speaks the
[HTTP cache protocol of Struo](https://struo.run/docs/reference/infrastructure/cache), so `struo cache serve` works as the
server, and Agua itself does not need Struo.

| Variable | Meaning |
|---|---|
| `AGUA_REMOTE_CACHE` | The address, such as `http://localhost:8080`. Without it, nothing is shared |
| `AGUA_REMOTE_CACHE_TOKEN` | Sent as a bearer token, and only to this machine, since there is no TLS yet. If it is set but empty, the cache is not used |
| `AGUA_REMOTE_CACHE_READ_ONLY` | `1` uses results without storing any, for jobs that run code nobody has reviewed |

`agua test` and `agua build --optimize` say `from the remote cache` when they did not have to work. If the server cannot be
reached, they work as usual. If it refuses the token, they stop. Whoever can write to the cache decides what everyone else
gets from it.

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
