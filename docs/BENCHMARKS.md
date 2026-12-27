# Benchmarks

Two harnesses. `sm_bench` times the modern core (DUAF boot, suspenders loop).
`bench/run_vm_compare.py` times Pigeon 0.5 against current Wren and sibling
bytecode VMs on the same scripts Wren has used since its loft records.

These numbers were taken on **elroy**, an NVIDIA Jetson-class aarch64 box
(ARM Cortex-A78AE, 6 cores, 1.728 GHz, Linux 5.15.148-tegra). suspenders
disables io_uring below kernel 5.19, so the game loop ran **poll**. Repeat
on a typical x86_64 Linux ≥ 5.19 host before treating loop throughput as
the io_uring figure.

Shorter times are better. VM comparisons keep the **best of 10** fresh
processes, matching Wren's harness. `sm_bench` is reported as three
consecutive runs.

## Reproduce

```sh
# Core (RelWithDebInfo, this tree)
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
./build/sm_bench   # three times on an idle machine

# Pigeon vs Wren vs Lua / LuaJIT / CPython / Ruby
./bench/setup_vm_compare.sh
python3 bench/run_vm_compare.py \
  --pigeon-test /tmp/vm-bench/pigeon-rel/bin/pigeon_test \
  --wren-test /tmp/vm-bench/wren/bin/wren_test \
  --pigeon-src "$PIGEON_SRC" \
  --wren-src /tmp/vm-bench/wren \
  --trials 10 --markdown /tmp/vm-bench/vm.md --json /tmp/vm-bench/vm.json
```

`setup_vm_compare.sh` builds Pigeon and Wren with Clang `-O2 -DNDEBUG`. Wren's
stock `release_64bit` makefile passes `-m64`; the script strips that so the
same config links on aarch64.

This run used:

| Piece | Version |
| --- | --- |
| Compiler (VMs) | Clang 22.1.3, `-O2 -DNDEBUG` |
| Compiler (`sm_bench`) | Clang 22.1.3, RelWithDebInfo |
| Pigeon | 0.5 `daf0b96aaf20e3ac2a0e83458e373666eb8634ec` |
| Wren | main `99d2f0b8fc2686134b32b18166e037639f7e9f2c` (latest tag is 0.4.0) |
| Lua | 5.4.4 |
| LuaJIT | 2.1.0-beta3 (`-joff` is the interpreter; unadorned `luajit` is the JIT) |
| CPython | 3.10.12 |
| Ruby | 3.0.2p107 |

Pigeon ran with NaN tagging and computed gotos. Scripts are Pigeon's
`test/benchmark/*.pg` and Wren's `test/benchmark/*.wren`.

## Core (`sm_bench`)

World: 8 areas × 100 rooms / 20 mobiles / 20 items. Exactly 20,000 input
lines accepted and processed. Loop backend: poll.

| Measurement | Run 1 | Run 2 | Run 3 |
| --- | ---: | ---: | ---: |
| B1 DUAF decode, µs/area | 99.7 | 105.8 | 109.5 |
| B2 cold start avg, ms | 1.15 | 1.29 | 1.13 |
| B2 best world boot, ms | 0.80 | 0.90 | 0.80 |
| B3 world arena | 411 KiB | 411 KiB | 411 KiB |
| B3 heap live / peak | 200 / 424 B | 200 / 424 B | 200 / 424 B |
| B4 loop, lines/s | 809664 | 776155 | 654885 |
| B4 ns/line | 1235 | 1288 | 1527 |
| B4 full retries | 19 | 18 | 19 |
| B5 idle process CPU, 1 s | 0.006% | 0.006% | 0.007% |
| B5 stop/join, ms | 0.776 | 0.594 | 2.122 |

B4 varies with scheduling on this 6-core board. Idle CPU stays near zero
with a 60 s pulse; stop does not wait out the pulse.

## Pigeon vs Wren

Best of 10. Ratio is Wren time / Pigeon time (above 1.00× means Pigeon is
faster).

| Benchmark | Pigeon (s) | Wren (s) | Wren / Pigeon |
| --- | ---: | ---: | ---: |
| method_call | 0.2001 | 0.2266 | 1.13× |
| delta_blue | 0.1952 | 0.2294 | 1.18× |
| binary_trees | 0.2844 | 0.3867 | 1.36× |
| binary_trees_gc | 1.3216 | 1.3151 | 1.00× |
| fib | 0.3022 | 0.4461 | 1.48× |
| fibers | 0.0518 | 0.0726 | 1.40× |
| for | 0.1357 | 0.1382 | 1.02× |
| map_numeric | 2.4186 | 2.3778 | 0.98× |
| map_string | 0.2069 | 0.2159 | 1.04× |
| string_equals | 0.3086 | 0.3338 | 1.08× |
| api_call | 0.0785 | 0.1055 | 1.34× |
| api_foreign_method | 0.4598 | 0.5610 | 1.22× |

Pigeon is ahead on 10 of 12, tied on GC binary-trees, and 2% behind on
numeric maps. The method-call and DeltaBlue wins are the ones that matter
for MEEP verb dispatch: numeric opcodes plus the monomorphic `CALL_*` cache
on top of the Wren object model.

## Interpreter bucket

LuaJIT **with the JIT on** is a different class (bucket 3). The tables
below keep `-joff` so Pigeon, Wren, Lua, CPython, and Ruby sit in the
same bytecode-interpreter bucket. Full numbers including the JIT are in
the per-benchmark tables after that.

### method_call

| Runtime | Best (s) | vs pigeon | σ |
| --- | ---: | ---: | ---: |
| pigeon | 0.2001 | 1.00× | 0.0039 |
| wren | 0.2266 | 1.13× | 0.0022 |
| luajit (-joff) | 0.3060 | 1.53× | 0.0017 |
| ruby | 0.3103 | 1.55× | 0.0051 |
| lua | 0.3645 | 1.82× | 0.0094 |
| python3 | 1.0222 | 5.11× | 0.0053 |

### delta_blue

| Runtime | Best (s) | vs pigeon | σ |
| --- | ---: | ---: | ---: |
| pigeon | 0.1952 | 1.00× | 0.0006 |
| wren | 0.2294 | 1.18× | 0.0007 |
| python3 | 0.6326 | 3.24× | 0.0032 |

### binary_trees

| Runtime | Best (s) | vs pigeon | σ |
| --- | ---: | ---: | ---: |
| luajit (-joff) | 0.2185 | 0.77× | 0.0018 |
| pigeon | 0.2844 | 1.00× | 0.0014 |
| ruby | 0.2981 | 1.05× | 0.0016 |
| wren | 0.3867 | 1.36× | 0.0021 |
| lua | 0.3883 | 1.37× | 0.0035 |
| python3 | 0.5796 | 2.04× | 0.0013 |

### fib

| Runtime | Best (s) | vs pigeon | σ |
| --- | ---: | ---: | ---: |
| luajit (-joff) | 0.1952 | 0.65× | 0.0011 |
| lua | 0.2674 | 0.88× | 0.0089 |
| ruby | 0.2983 | 0.99× | 0.0066 |
| pigeon | 0.3022 | 1.00× | 0.0012 |
| wren | 0.4461 | 1.48× | 0.0019 |
| python3 | 0.7676 | 2.54× | 0.0023 |

### fibers, for, maps, strings, API

| Benchmark | pigeon | wren | lua | luajit (-joff) | python3 | ruby |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| fibers | 0.0518 | 0.0726 | — | — | — | — |
| for | 0.1357 | 0.1382 | 0.0789 | 0.0381 | 0.2632 | 0.1709 |
| map_numeric | 2.4186 | 2.3778 | 0.1123 | 0.1117 | 1.0656 | 3.2975 |
| map_string | 0.2069 | 0.2159 | 0.1914 | 0.1337 | 0.1339 | 0.3518 |
| string_equals | 0.3086 | 0.3338 | — | — | 0.6106 | — |
| binary_trees_gc | 1.3216 | 1.3151 | — | — | — | — |
| api_call | 0.0785 | 0.1055 | — | — | — | — |
| api_foreign_method | 0.4598 | 0.5610 | — | — | — | — |

Lua tables are still the map champion. Pigeon/Wren maps are object hash
tables, not Lua's array-part tables.

## LuaJIT with the JIT

Same scripts, `luajit` with the JIT enabled. This is the third performance
bucket, not an interpreter comparison.

| Benchmark | luajit (s) | vs pigeon |
| --- | ---: | ---: |
| method_call | 0.0180 | 0.09× |
| binary_trees | 0.1177 | 0.41× |
| fib | 0.0424 | 0.14× |
| for | 0.0243 | 0.18× |
| map_numeric | 0.0172 | 0.01× |
| map_string | 0.0912 | 0.44× |
