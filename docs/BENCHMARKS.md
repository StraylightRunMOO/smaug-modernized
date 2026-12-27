# Benchmarks

`sm_bench` times the modern core (DUAF boot, suspenders loop). Pigeon vs
Wren / Lua / LuaJIT / CPython / Ruby lives in the Pigeon tree:
[performance page](https://straylightrunmoo.github.io/Pigeon/performance.html),
reproduced with `util/setup_wren.sh` and `util/compare_vms.py`.

These numbers were taken on **elroy**, an NVIDIA Jetson-class aarch64 box
(ARM Cortex-A78AE, 6 cores, 1.728 GHz, Linux 5.15.148-tegra). suspenders
disables io_uring below kernel 5.19, so the game loop ran **poll**. Repeat
on a typical x86_64 Linux ≥ 5.19 host before treating loop throughput as
the io_uring figure.

`sm_bench` is reported as three consecutive runs.

## Reproduce

```sh
cmake -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build -j
./build/sm_bench   # three times on an idle machine
```

This run used Clang 22.1.3, RelWithDebInfo.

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
