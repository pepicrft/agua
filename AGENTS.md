# Agua

Agua is a pure, compiled language, written in itself. Its main users are coding agents, and the people who read what
agents write.

## How to decide

**Choose what works best for agents.** Ideas from Alien, Blood, Clojure and Erlang are inspiration, not requirements,
and so are the ideas in an issue or a chat. Take the problem an idea solves, then find the best solution to it. When
that differs from what was suggested, say so and why.

An agent works by editing, checking and reading the result. A design is good for agents when:

- **A signature tells the truth.** Effects, failures and promises are in it, so a caller never has to read the body.
- **Mistakes surface early and precisely.** Prefer an error at compile time to one in a test, and one in a test to one
  in production. A report names the place, the reason and the smallest input that shows it.
- **Results repeat.** The same program and input give the same output, including test searches and schedules.
- **There is one way to do it.** A second spelling costs every reader and gives an agent one more thing to get wrong.
- **Feedback is fast.** Every millisecond between an edit and its result is paid thousands of times.

When two principles conflict, correctness wins over speed, and speed of feedback wins over speed of the program.

## Principles

1. **Values never change.** So they form no cycles, need no collector, and can be sent anywhere without locks.
2. **Effects are declared.** Code reaches the outside world only through a service named in `needs`.
3. **Failures are typed, bugs trap.** `fails` is for what a caller can handle. A broken contract stops the work at once.
4. **Contracts are proved where possible, and searched everywhere.** `agua prove` shows that a contract holds for every
   input. `agua test` looks for counterexamples without anyone writing a test; never call that proof. The prover may give
   up, but it must never claim something false.
5. **Concurrency is isolated processes**, after Erlang: each owns its state and handles one message at a time. No shared
   memory, no locks, no unbounded queues, no process without an owner. See [`docs/processes.md`](docs/processes.md).
6. **Code reloads while it runs**, as well as in Clojure, but an edit that does not check is never loaded.
7. **The compiler and linker aim to be the fastest.** Agua writes final executables itself. Measure before and after a
   change to the compiler, and do not claim a comparison nobody ran.
8. **Compiling is a graph of pure steps.** Each function, type and constant compiles on its own from declared inputs into
   a relocatable piece. So pieces can be cached by the hash of their inputs, locally or remotely, and compiled in
   parallel. Never let a piece depend on something it does not declare, such as the order of files, a global counter, the
   clock or an absolute path. A piece that shifts to another line should not have to be compiled again.
9. **Binaries are as small as possible.** A program contains only what it uses.
10. **Agua is built with Agua.** Do not add another implementation language. The C runtime and clang are temporary.
11. **One program, every target:** native ARM64 and x86-64 first, then WebAssembly, the web and phones. Behavior is the
    same on each.

A new feature should reuse an existing idea before adding one. Processes, for example, are layers that run on their own.

## Working here

- `compiler/` is the compiler, in the order the files run: `source`, `lexer`, `parser`, `check` (which produces the
  typed tree in `tree`) and `lastuse`. `prove` and `solve` prove contracts on the typed tree. `units` splits a program
  into units, looks them up in the cache and compiles the rest in parallel. For that, `native` and `values` write machine
  code through the layers in `machine`, and link it, while `emit` writes C. `live` makes the images
  that `dev` loads into a running program. `remote` shares what went through clang with other machines, and
  `reapi` does so over gRPC and runs work on them. `tuist` asks Tuist where its machines are.
  `library` has the modules of the standard library and gives their names in full. `main` is the command line.
- `std/` is the standard library, one folder for each module, with its tests beside it. A new module also goes into
  `library_names` and `library_text` in `compiler/library.agua`, and into `own_tests` in `tests/run.agua`. Mark only what
  callers need as `pub`, since every `pub` name is a promise. The compiler uses the modules of the compiler that builds it,
  so run `./build.sh --seed` after changing one, before the compiler itself uses the change.
- `runtime/` holds the prelude, the runtime of native programs in Agua, and the C runtime for `agua test`, `--optimize`
  and macOS.
- `./build.sh` builds `build/agua` and checks that it reproduces itself. `build/agua run tests/run.agua build/agua` runs
  every check. Run both after changing the compiler or runtime.
- The sources must compile with the checked-in `bootstrap/agua.c`. Add a language feature, run `./build.sh --seed`, and
  only then use it in the compiler.
- To add a runtime function, declare it in `runtime/prelude.agua`, write `rt_NAME` in both `runtime/native.agua` and
  `runtime/runtime.c`, and list it in `is_builtin` in `compiler/check.agua`.
- To check ARM64 code on x86-64, install `qemu-user`, build with `--target linux-arm64` and run `qemu-aarch64 PROGRAM`.
  The compiler built that way must produce the same bytes as the x86-64 one.
- `compiler/prove.agua` must follow exactly what a running program does. Whatever it does not know has to become an
  unknown value, never a guess. When you change it or the meaning of the language, add a false claim that a wrong version
  would accept to `proofs` in `tests/run.agua`.
- Anything new that a unit's code depends on belongs in its mark in `compiler/units.agua`, and in `heads` or `base` there if
  it can change without the item's own text. When a build looks stale,
  compare it with one made with `AGUA_CACHE=`, which turns the cache off.
- Holding a second reference to a value makes its next edit copy it. Look there first when the compiler gets slow.
- Start commit titles with `feat:`, `fix:`, `perf:`, `docs:`, `test:`, `ci:`, `refactor:` or `chore:`, and add `!` before
  the colon for a breaking change. `git-cliff` reads them. After every push to `main`, `.github/workflows/release.yml` runs
  the tests and publishes a release if there is a feature, a fix, a speedup or a breaking change since the last one. The
  number is written into `compiler/version.txt` while building and never committed.
- `docs/language.md` describes only what works today. Plans belong in `docs/roadmap.md`, and reasons in `docs/design.md`.
