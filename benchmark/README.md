# LTSmin benchmark

`ltsmin_bench.py` checks FrEDDY for performance regressions in a real
application: symbolic reachability in the [LTSmin](https://ltsmin.utwente.nl)
model checker. LTSmin uses FrEDDY through [MetaDD](https://github.com/totalwert/MetaDD),
a wrapper over several BDD packages: `aiger2lts-sym --vset=metadd` with
`METADD_BACKEND=freddy`.

The script builds MetaDD and LTSmin against this FrEDDY tree, runs a set of
AIGER circuits, and compares the result with an earlier run. A run **fails**
when:

- CPU time or peak memory grows by more than 10% (the geometric mean of the
  per-circuit medians over all circuits), or
- a circuit that finished before now crashes or times out, or
- a circuit's number of reachable states changes, so FrEDDY computed
  something different.

Smaller slowdowns and any improvement pass.

## Requirements

Linux with Python 3.9+, Git, CMake, a C++23 compiler (GCC 13 or newer), and
LTSmin's build dependencies: autoconf, automake, libtool, pkg-config, bison,
flex, and the zlib, popt and GMP development packages. On Ubuntu 24.04:

```bash
sudo apt-get install build-essential cmake autoconf automake libtool libltdl-dev \
    pkg-config bison flex zlib1g-dev libpopt-dev libgmp-dev
```

The first build downloads MetaDD's dependencies (CUDD, Sylvan, BuDDy,
CacBDD, Boost). MetaDD is private, so cloning it needs access to its GitHub
repository, or point `--metadd-repo` at a local checkout.

The three default circuits in `circuits/` are from the
[HWMCC'11](https://fmv.jku.at/hwmcc11/) benchmark set. Use others with
`--circuits` and `--circuit-dir`.

## Usage

```bash
# Build MetaDD and LTSmin against this tree, run the circuits and compare
# with the baseline. The first time there is no baseline: the run becomes it.
benchmark/ltsmin_bench.py check --circuit-dir ~/hwmcc11/single

# After changing FrEDDY, the same command builds again and compares.
benchmark/ltsmin_bench.py check --circuit-dir ~/hwmcc11/single
```

`check` exits with 0 on a pass, 1 on a regression and 2 when something else
went wrong, such as a failed build.

To compare against a commit instead of an earlier run, use `ab`. It builds
LTSmin against both FrEDDY versions and runs them alternately on the same
machine, which is what CI does:

```bash
benchmark/ltsmin_bench.py ab --base main      # main vs. this working tree
```

The steps are also available one by one:

```bash
benchmark/ltsmin_bench.py build                      # clone/update and build
benchmark/ltsmin_bench.py run -o after.json          # run, write results
benchmark/ltsmin_bench.py compare before.json after.json
```

Clones, builds and results live in `~/.cache/freddy-ltsmin-bench`
(`--work-dir`), outside every repository. `baseline.json` there is the run
others are compared with; `check --update-baseline` replaces it after a pass.
Use local checkouts instead of the GitHub repositories with `--metadd-repo`
and `--ltsmin-repo`, and other branches with `--metadd-ref`/`--ltsmin-ref`.

Run `benchmark/ltsmin_bench.py COMMAND --help` for every option, among them
the circuits, the number of repetitions and the thresholds.

## FrEDDY's settings

MetaDD reads FrEDDY's settings from `config/freddy.conf`; the script writes
the one LTSmin's own MetaDD benchmarks use with GC and reordering off, which
is FrEDDY's fastest mode:

```
cache_size_hint=131072
init_var_cap=100
heap_mem_limit=1125899906842624   # 1 PiB: never reached, so FrEDDY never collects
reordering=false
```

Change single values with `--config KEY=VALUE`, for instance
`--config heap_mem_limit=268435456` to benchmark with GC. Runs are only
compared with a baseline that used the same settings.

## Getting stable numbers

Comparisons with a baseline only mean something on the same machine with the
same MetaDD and LTSmin; the report warns when the processor or either commit
differs. Each circuit runs three times by default and the median counts.
Circuits faster than half a second are left out of the CPU time average, as
their timing is mostly noise; they still fail the check if they get more than
10% and at least half a second slower (`--min-cpu`).

CPU time is noisier than it looks: on a WSL laptop, two runs of the same
build, pinned to one CPU, differed by 13% over all circuits, more than the
10% limit, while peak memory stayed within 1%. On such a machine, pin the
runs with `--cpu`, use more repetitions (`-n 5`) and a warm-up round
(`--warmup 1`), and treat a narrow CPU time failure with suspicion: run
`check` again before believing it.

## Continuous integration

`.github/workflows/ltsmin-benchmark.yml` runs `ab` on pull requests, comparing
them with their target branch, and on pushes to `main` or
`performance-optimization`, comparing with the previous commit. It only
benchmarks changes to `include/`, `CMakeLists.txt`, `benchmark/` or the
workflow itself; for other pull requests the job still runs, skips the
benchmark and passes, so it can be made a required check. Both versions run on the same runner, as
GitHub's runners differ too much from run to run to compare with stored
results.

The benchmark needs the hash-clustering fix from `performance-optimization`
(558ac55): without it, FrEDDY is so slow in LTSmin that every circuit times
out on both sides, and the comparison says nothing. Until that branch is
merged into `main`, target pull requests at `performance-optimization`. The job summary shows
the comparison table; the results are attached as the `ltsmin-benchmark`
artifact. A manual run (*Run workflow*) compares any branch with a base of
your choice.

The first run builds MetaDD's dependencies and LTSmin from scratch; later
runs restore that build from the cache and only rebuild the FrEDDY parts.

### Setup

MetaDD and the LTSmin fork it needs are private repositories, so the
workflow reads them with two read-only deploy keys. Without them, and on pull
requests from forks, which never receive secrets, the job is skipped with a
notice instead of failing.

1. A FrEDDY admin creates two key pairs (no passphrase):

   ```bash
   ssh-keygen -t ed25519 -N "" -C "freddy-ci MetaDD" -f metadd_deploy_key
   ssh-keygen -t ed25519 -N "" -C "freddy-ci LTSmin" -f ltsmin_deploy_key
   ```

2. They store the private keys as repository secrets in FrEDDY (*Settings →
   Secrets and variables → Actions*): the content of `metadd_deploy_key` as
   `METADD_DEPLOY_KEY`, that of `ltsmin_deploy_key` as `LTSMIN_DEPLOY_KEY`.
3. They send the public keys (`*.pub`) to the owner of MetaDD and LTSmin,
   who adds them as deploy keys without write access (*Settings → Deploy keys*)
   to `totalwert/MetaDD` and `totalwert/ltsmin`. The private keys never leave
   the FrEDDY admin.

The workflow reads `totalwert/MetaDD` (branch `main`) and `totalwert/ltsmin`
(branch `master`). Repository variables (*Settings → Secrets and variables →
Actions → Variables*) named `METADD_REPOSITORY`, `METADD_REF`,
`LTSMIN_REPOSITORY` and `LTSMIN_REF` override these; the deploy keys must
belong to the repositories used.

### Testing the workflow locally

[act](https://github.com/nektos/act) runs the workflow in Docker. Give it
SSH keys that can read both private repositories, for example your own, in a
secrets file, so the keys stay out of your shell history:

```bash
printf 'METADD_DEPLOY_KEY="%s"\nLTSMIN_DEPLOY_KEY="%s"\n' \
    "$(cat ~/.ssh/id_ed25519)" "$(cat ~/.ssh/id_ed25519)" > ~/.act-freddy.secrets
chmod 600 ~/.act-freddy.secrets
act pull_request -W .github/workflows/ltsmin-benchmark.yml --secret-file ~/.act-freddy.secrets
```
