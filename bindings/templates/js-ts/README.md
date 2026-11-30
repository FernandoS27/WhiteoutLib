# whiteout-wasm

WebAssembly build of [WhiteoutLib](https://github.com/FernandoS27/WhiteoutLib)
— pure-C++ parsers and writers for Blizzard model and texture formats.

**Scope:** models (MDX, M2, M3) and textures (BLP, DDS, PNG, JPEG, BMP,
TGA), and MPQ archives in memory. CASC and CDN/networking are out of
scope; this build expects callers to feed raw byte buffers. For disk I/O,
threads and CASC, use [`whiteout-node`](../js-node/README.md).

Every example below runs as a test (`tests/wasm/readme.test.js`), in a
folder holding the files it reads.

## Install

```bash
npm install whiteout-wasm
```

## Values and services

- **A model, and everything in it, is a plain JavaScript value**: numbers,
  strings, typed arrays for runs of numbers (`Float32Array`,
  `Uint32Array`, …), arrays of plain objects. `parse` copies it out of
  WASM, `write` copies it back in; there is nothing to free. Each data
  type is a factory of its default value: `whiteout.mdx.Bone()`.
- **A service** (a `Texture`, a parser, a writer, an MPQ `Storage`) is an
  Embind object that owns WASM memory: call `.delete()` when done (it
  also has `[Symbol.dispose]`, so `using` works where your runtime has
  it).
- **Bytes** come back as a `Uint8Array` you own; any buffer goes in (a
  `Uint8Array`, an `ArrayBuffer`, a typed array or `DataView`, an array
  of numbers).
- **Enums are numbers**, grouped by name (`whiteout.mdx.LayerFilterMode.Blend`);
  combine flags with `|`. **64-bit integers are `BigInt`.**

## API shape

<!-- readme: not run, a map of the API -->
```js
const whiteout = await Whiteout();

// Per-format namespaces — types and helpers together
whiteout.mdx.Bone(), whiteout.mdx.Sequence(), whiteout.mdx.Layer() // values
whiteout.mdx.NodeFlag, whiteout.mdx.SequenceFlag                  // enums
whiteout.mdx.NoParent, whiteout.mdx.MultipleGeosets               // constants
whiteout.mdx.parse(bytes), whiteout.mdx.write(model)              // binary MDX
whiteout.mdx.parseMdl(bytes), whiteout.mdx.writeMdl(model)        // MDL text
whiteout.m2.parse(files, mainPath)
whiteout.m3.parse(bytes), whiteout.m3.write(model)
whiteout.mpq.Storage.create(options), whiteout.mpq.Storage.open(path)

// Texture format facades
whiteout.blp.parse(bytes), whiteout.blp.write(texture)
whiteout.dds, whiteout.png, whiteout.jpeg, whiteout.bmp, whiteout.tga
whiteout.texture.create2D(format, width, height), whiteout.texture.generateMipmaps(texture)

// Shared types at the root
whiteout.Texture, whiteout.PixelFormat, whiteout.TextureType
whiteout.vec3(x, y, z), whiteout.quat(x, y, z, w)   // plain {x, y, z, ...} literals
whiteout.InMemoryFileSystem                          // for M2 sibling files

// Errors, and the raw Embind module as an escape hatch
whiteout.WhiteoutError, whiteout.ParseError, whiteout.WriteError, whiteout.OpenError
whiteout.module
```

## Usage

```js
import { Whiteout } from "whiteout-wasm";
import { readFileSync, writeFileSync } from "node:fs";

const whiteout = await Whiteout();

// Texture round-trip, BLP -> PNG. The texture is a service: delete it.
const tex = whiteout.blp.parse(readFileSync("texture.blp"));
try {
    console.log(`${tex.width()}x${tex.height()}, ${tex.data().length} bytes`);
    writeFileSync("texture.png", whiteout.png.write(tex));   // a Uint8Array
} finally {
    tex.delete();
}

// MDX: the model is a plain object; change it and write it back.
const model = whiteout.mdx.parse(readFileSync("model.mdx"));
console.log(`${model.modelName} v${model.version}: ${model.geosets.length} geosets`);
const bone = whiteout.mdx.Bone();
bone.node.name = "Root";
bone.node.parentId = whiteout.mdx.NoParent;
bone.node.flags = whiteout.mdx.NodeFlag.Bone;
model.bones.push(bone);
model.pivotPoints = new Float32Array([...model.pivotPoints, 0, 0, 0]);   // x, y, z per node
writeFileSync("model.mdl", whiteout.mdx.writeMdl(model, whiteout.mdx.MdlFormat.Hiveworkshop));

// M2: the .m2 and the sibling files it names, by path.
const m2Model = whiteout.m2.parse({
    "models/character.m2":     readFileSync("models/character.m2"),
    "models/character00.skin": readFileSync("models/character00.skin"),
}, "models/character.m2");
console.log(`${m2Model.bones.length} bones, ${m2Model.skinProfiles.length} skin`);
```

## Errors

Every failure throws a `WhiteoutError`: a `ParseError` from a parse that
produced nothing, a `WriteError` from a write that could not, an
`OpenError` from an archive that would not open. `issues` holds what the
library reported. A parse that succeeds with warnings returns the model;
pass `{ strict: true }` to make warnings fail it too.

```js
import { Whiteout, ParseError } from "whiteout-wasm";

const whiteout = await Whiteout();
try {
    whiteout.mdx.parse(new Uint8Array([1, 2, 3, 4]));
} catch (e) {
    if (!(e instanceof ParseError)) throw e;
    console.log(e.message, e.issues);
}
```

A lookup whose miss is normal (an MPQ `readFile` of a name that is not
there) returns `null` instead.

## Numbers, tracks and math types

A run of numbers is a typed array: `Float32Array` for floats and the math
types (flat, `x, y, z` per `Vector3f`, four per `Quaternion`),
`Uint32Array` and friends for integers. Plain arrays go in too. Math
values are plain `{x, y, z, ...}` literals; `vec2` / `vec3` / `vec4` /
`quat` spell them.

```js
import { Whiteout } from "whiteout-wasm";

const whiteout = await Whiteout();
const model = whiteout.mdx.Model();
model.modelExtent = {
    boundsRadius: 42,
    minimum: whiteout.vec3(-1, -2, -3),
    maximum: whiteout.vec3(4, 5, 6),
};

// A track's key count is explicit; Hermite and Bezier keys hold three
// values per key (value, in tangent, out tangent).
const rotation = whiteout.mdx.TrackQuaternion();
rotation.keyCount = 1;
rotation.timestamps = [0];
rotation.keys = new Float32Array([0, 0, 0, 1]);   // identity
console.log(rotation.keys instanceof Float32Array);
```

The `0xFFFFFFFF` sentinels are named on each format namespace:
`whiteout.mdx.NoParent`, `whiteout.mdx.MultipleGeosets`,
`whiteout.mdx.NoGlobalSequence`.

## MPQ in memory

```js
import { Whiteout } from "whiteout-wasm";

const whiteout = await Whiteout();
const storage = whiteout.mpq.Storage.create(whiteout.mpq.CreateOptions());
try {
    const script = new TextEncoder().encode("function main takes nothing returns nothing\nendfunction\n");
    storage.writeFile("war3map.j", script, whiteout.mpq.WriteOptions());
    console.log(storage.readFile("war3map.j").length);   // a Uint8Array
    console.log(storage.readFile("absent.txt"));         // null
} finally {
    storage.delete();
}
```

## What's not included

- CASC archives, and HTTP / CDN fetching (`whiteout-node` has CASC)
- Multithreading (BC7 encode is single-threaded; slow but correct)
- Disk-based BLP0 sibling-mip files

## License

BSD-3-Clause
