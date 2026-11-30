# whiteout-node

Node.js-only WhiteoutLib build. Same parser/writer surface as
[`whiteout-wasm`](../js-ts/README.md) — models are plain values, services
are deleted when done, failures throw a `WhiteoutError` — but compiled
with:

- **`-sNODERAWFS=1`** — `std::ifstream` / `std::filesystem` calls hit the
  host disk directly; no `Module.FS.mount()` choreography required.
- **`-pthread`** — Emscripten pthreads back `std::thread`, which under
  Node maps to `worker_threads`. Lets `Texture::generateMipmaps`,
  BC7 encode, and CASC/MPQ decode run multi-threaded.
- **CASC** when built with `-DWHITEOUT_ENABLE_CASC=ON`.

If you don't need disk I/O or threading, prefer
[`whiteout-wasm`](../js-ts/README.md) — it's smaller, has no
`SharedArrayBuffer` requirement, and runs in browsers.

Every example below runs as a test (`tests/wasm/readme.test.js`), in a
folder holding the files it reads.

## Install

```bash
npm install whiteout-node
```

Requires Node 18+ (Atomics / SharedArrayBuffer enabled by default).

## Quick start

```js
import { Whiteout } from "whiteout-node";
import { readFileSync, writeFileSync } from "node:fs";

const whiteout = await Whiteout();

// ── M2 straight from disk: the parser reads each sibling file it needs ──
const model = whiteout.m2.parse("models", "character.m2");   // root folder, then the .m2
console.log(`${model.bones.length} bones`);

const pool = whiteout.threadPool(4);
try {
    // ── Mipmaps across the pool's worker_threads ──────────────────────────
    const tex = whiteout.png.parse(readFileSync("source.png"));
    try {
        whiteout.texture.generateMipmaps(tex, { pool });
        writeFileSync("out.dds", whiteout.dds.write(tex));
    } finally {
        tex.delete();
    }

    // ── MPQ on disk, decompressed on the pool ─────────────────────────────
    const archive = whiteout.mpq.open("war3.mpq", pool);   // OpenError when it cannot
    try {
        const blp = archive.readFile("textures/character/footman.blp");   // null when absent
        console.log(`${blp.length} bytes`);
    } finally {
        archive.delete();
    }
} finally {
    pool.delete();
}
```

## Your own HTTP client

`makeHttpHandler` turns a plain object into the C++ `HttpHandler` the
library calls for online CASC. Call `complete` exactly once per request.

```js
import { Whiteout } from "whiteout-node";

const whiteout = await Whiteout();
const handler = whiteout.makeHttpHandler({
    async getAsync(url, complete) {
        const reply = await fetch(url);
        complete({ statusCode: reply.status, body: new Uint8Array(await reply.arrayBuffer()) });
    },
    async getRangeAsync(url, start, end, complete) {
        const reply = await fetch(url, { headers: { Range: `bytes=${start}-${end}` } });
        complete({ statusCode: reply.status, body: new Uint8Array(await reply.arrayBuffer()) });
    },
});
handler.delete();
```

## Threading model

`whiteout.threadPool(n)` is a `utils::SimpleThreadPool` bound through
Embind. The hosting WASM binary was linked with a fixed number of
pre-spawned `worker_threads` (default 8, configurable via the CMake
cache variable `WHITEOUT_WASM_NODE_PTHREAD_POOL_SIZE`). Asking for
more workers than that is legal but blocks until additional pthreads
are created.

Threads share the WASM linear memory through `SharedArrayBuffer`.
Pointers passed between threads remain valid as long as the C++ object
lives — but **Embind `.delete()` MUST be called from the main thread**;
calling it from a worker is undefined behaviour.

## File I/O model

`OsFileSystem` is constructed with a root path; subsequent
`readFile("relative/path")` calls resolve `root / relative/path`
and read via `std::ifstream`. Because the binary was linked with
`-sNODERAWFS=1`, that maps directly to Node's `fs` syscalls — no
intermediate copy through Emscripten's MEMFS. `whiteout.m2.parse(root,
path)` builds one for you.

Paths may use either `/` or `\` separators; they are normalised on
the C++ side.

## What's not included (vs. whiteout-wasm)

Everything in `whiteout-wasm` is also here. Additions only.

## What's still not implemented

- Online CASC through the JS facade: `whiteout.casc` opens a local
  install (`whiteout.casc.open(path, pool)`); the online options are not
  bound in this build yet. `makeHttpHandler` is ready for them.
- `blizzard_game_finder` (Windows registry) — out of scope for WASM.
- Pool-driven parallelism inside MDX/M2/M3 parsers — the parsers are
  already CPU-light; only texture and archive paths benefit today.

## License

BSD-3-Clause
