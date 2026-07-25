# Browser usage (smaug_wasm)

Browsers can't host TCP listeners, so the wasm build runs the same
pulse/connection machinery **headlessly** (`port 0`) and shuttles I/O
across the JS boundary.

## Build

```sh
emcmake cmake -B build-wasm \
  -DSMAUG_WASM_PRELOAD=$PWD/examples/world    # lands at /world in the FS
cmake --build build-wasm -j
```

Produces `build-wasm/smaug_wasm.{js,wasm,html,data}`.
Key link flags (set by CMake): `-sPROXY_TO_PTHREAD` (suspenders runs on a
pthread; the page never blocks), `-sALLOW_MEMORY_GROWTH`,
`-sUSE_ZLIB=1`, `--shell-file examples/web/shell.html`,
`--preload-file …@/world`.

## Serve

`PROXY_TO_PTHREAD` needs SharedArrayBuffer → cross-origin isolation:

```sh
python3 tools/serve_coop_coep.py build-wasm 8000
# open http://localhost:8000/smaug_wasm.html
```

(A plain `python3 -m http.server` will *not* work — it lacks the
COOP/COEP headers.)

## JS bridge

```c
int         sm_wasm_boot(const char *world_dir);   /* default "/world" */
void        sm_wasm_input_line(const char *line);  /* JS → game       */
const char *sm_wasm_poll_output(void);             /* game → JS       */
```

- `sm_wasm_boot` creates the instance, `wake()`s the preloaded snapshot,
  initializes Lua, and spawns the loop thread.
- `sm_wasm_input_line` injects a command through
  `sm_loop_inject_line()` — the same inbox path as socket input, on a
  virtual connection (id 0).
- `sm_wasm_poll_output` drains a mutex-guarded ring; call it on a timer
  (the demo polls every 50 ms). The returned pointer is valid until the
  next poll — copy it in JS (`ccall` with `"string"` does this).

`examples/web/shell.html` is a complete terminal (history, line input)
wired exactly this way; the game callbacks in `sm_wasm.c` mirror the
native driver's `look / movement / say / Lua-verb` command set.
