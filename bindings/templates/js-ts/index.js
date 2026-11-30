// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// Ergonomic JS facade over the Emscripten/Embind module.
//
// API shape mirrors the Python bindings:
//
//     const wo = await Whiteout();
//     const model = whiteout.mdx.parse(bytes);        // a plain object
//     const bone = whiteout.mdx.Bone();               // a default Bone, also a plain object
//     bone.node.parentId = whiteout.mdx.NoParent;     // constants too
//     model.bones.push(bone);
//     const out = whiteout.mdx.write(model);
//
//     const tex = whiteout.png.parse(pngBytes);       // services stay objects with methods
//     const blp = whiteout.blp.write(tex);            // a Uint8Array
//
// Models and the other data types are values: numbers and strings, typed
// arrays for numeric runs, arrays of objects. They cross to and from WASM as
// one packed buffer (wire.js, data/<module>.js). Bytes are Uint8Array both
// ways (an ArrayBuffer or any typed array goes in too). A failure throws a
// WhiteoutError (surface.js). `whiteout.module` is still exposed for
// anything not surfaced by the facade.

import WhiteoutModule from "./whiteout.js";
import { install } from "./wire.js";
import {
    installSurface, dataFunctions, WhiteoutError, ParseError, WriteError, OpenError,
} from "./surface.js";
import { surface as mdxSurface } from "./surface/mdx.js";
import { surface as m2Surface } from "./surface/m2.js";
import { surface as m3Surface } from "./surface/m3.js";
import { surface as texturesSurface } from "./surface/textures.js";
import { surface as mpqSurface } from "./surface/mpq.js";
import { surface as utilsSurface } from "./surface/utils.js";
import { surface as wemSurface } from "./surface/wem.js";
import { dataClasses as mdxData } from "./data/mdx.js";
import { dataClasses as m2Data } from "./data/m2.js";
import { dataClasses as m3Data } from "./data/m3.js";
import { dataClasses as texturesData } from "./data/textures.js";
import { dataClasses as mpqData } from "./data/mpq.js";
// Only their codecs: these modules' values cross through other calls.
import "./data/utils.js";
import "./data/host.js";
import "./data/casc.js";

export { WhiteoutError, ParseError, WriteError, OpenError };

const SURFACES = [mdxSurface, m2Surface, m3Surface, texturesSurface, mpqSurface,
                  utilsSurface, wemSurface];

let _modulePromise = null;
function instantiate() {
    if (_modulePromise === null) _modulePromise = WhiteoutModule();
    return _modulePromise;
}

// Combine Embind enum values (or raw numbers) into a single bitmask.
//   whiteout.flags(whiteout.mdx.NodeFlag.Bone, whiteout.mdx.NodeFlag.Billboarded)
function flagsOf(...vals) {
    let n = 0;
    for (const v of vals) {
        if (v == null) continue;
        n |= (typeof v === "object" && "value" in v) ? v.value : v;
    }
    return n;
}

// Re-throw WASM exceptions as regular Errors so callers see useful messages.
function rethrow(M, e) {
    if (typeof WebAssembly !== "undefined" && e instanceof WebAssembly.Exception
            && typeof M.getExceptionMessage === "function") {
        const [type, msg] = M.getExceptionMessage(e);
        const out = new Error(msg || type || "WASM exception");
        out.cause = e;
        throw out;
    }
    throw e;
}

function call(M, fn) {
    try { return fn(); } catch (e) { rethrow(M, e); }
}

// `{ strict: true }`: warnings fail a parse too.
function checked(parser, value, strict) {
    if (strict && parser.hasIssues()) {
        const vector = parser.getIssues();
        const issues = [];
        for (let i = 0, n = vector.size(); i < n; i++) issues.push(vector.get(i));
        vector.delete();
        throw new ParseError(`parse found issues: ${issues[issues.length - 1]}`, issues);
    }
    return value;
}

// Enums cross as numbers (bindings/wasm/enum_marshal.h). The bindings
// register each named value as a constant `Enum$Value`; gather them into one
// object per enum, so `whiteout.mdx.LayerFilterMode.Blend` is a number.
function groupEnumConstants(M) {
    for (const key of Object.keys(M)) {
        const cut = key.indexOf("$");
        if (cut <= 0) continue;
        const name = key.slice(0, cut);
        if (typeof M[name] !== "object" || M[name] === null) M[name] = {};
        M[name][key.slice(cut + 1)] = M[key];
        delete M[key];
    }
}

// Patch `[Symbol.iterator]` onto every Embind-bound vector class so callers
// can write `for (const x of vec) ...`. Embind's own surface only exposes
// indexed access (`size`/`get`); this generator yields copies, matching
// Embind's read-by-copy semantics — mutation through the iterator value
// does NOT write back to the C++ vector.
function patchVectorIteration(M) {
    for (const key of Object.keys(M)) {
        if (!key.startsWith("Vector")) continue;
        const cls = M[key];
        const proto = cls?.prototype;
        if (!proto || typeof proto.size !== "function" || typeof proto.get !== "function") {
            continue;
        }
        if (proto[Symbol.iterator]) continue;   // already patched / native
        proto[Symbol.iterator] = function* () {
            const n = this.size();
            for (let i = 0; i < n; i++) yield this.get(i);
        };
    }
}

// Auto-populate `target` with every Embind export whose name starts with
// `prefix`, with the prefix stripped. Used to build the per-format
// namespaces (`whiteout.mdx`, `whiteout.m2`, `whiteout.m3`) from the auto-generated bindings.
function populateFromPrefix(M, prefix, target) {
    for (const key of Object.keys(M)) {
        if (key.length > prefix.length && key.startsWith(prefix)) {
            const stripped = key.slice(prefix.length);
            // Don't clobber explicit method/property names already on target.
            if (!(stripped in target)) {
                target[stripped] = M[key];
            }
        }
    }
    return target;
}

// Each data class as a factory of its default value (`whiteout.mdx.Bone()`,
// `new` works too), carrying the class's methods as functions of a value
// (`whiteout.m3.VertexBuffer.getPositions(vb)`).
function addDataClasses(M, module, prefix, names, target) {
    const make = M[`_wlDefault_${module}`];
    if (typeof make !== "function") return target;
    for (const name of names) {
        const tag = `${module}.${name}`;
        const factory = function () { return make(tag); };
        const methods = `${prefix}${name}_`;
        for (const key of Object.keys(M)) {
            // `__name`: an overload the public function below picks.
            if (key.startsWith(methods) && !key.startsWith(`${methods}__`)) {
                factory[key.slice(methods.length)] = M[key];
            }
        }
        Object.assign(factory, dataFunctions(M, SURFACES, `${prefix}${name}`));
        target[name] = factory;
    }
    return target;
}

function makeTextureFormat(M, prefix) {
    const ParserCtor = M[prefix + "Parser"];
    const WriterCtor = M[prefix + "Writer"];
    const ns = {
        Parser: ParserCtor,
        Writer: WriterCtor,
        ParseMode: M[prefix + "ParseMode"],
        WriteMode: M[prefix + "WriteMode"],
        /** Decode a texture; throws ParseError. `options`: `mode` (a
         *  ParseMode), `strict` (warnings fail it too). */
        parse(bytes, { mode = M[prefix + "ParseMode"]?.Lenient, strict = false } = {}) {
            return call(M, () => {
                const p = mode != null ? new ParserCtor(mode) : new ParserCtor();
                try { return checked(p, p.parse(bytes), strict); } finally { p.delete(); }
            });
        },
        write(texture) {
            return call(M, () => {
                const w = new WriterCtor();
                try { return w.write(texture); } finally { w.delete(); }
            });
        },
    };
    return ns;
}

// Build the `whiteout.texture` namespace — sugar over Texture's static
// factories plus the pipeline helpers. Each throws a WhiteoutError on failure.
//
// `opts.pool` is honoured by the Node build, which has a SimpleThreadPool;
// the web build has none, so there it stays null.
function makeTextureNamespace(M) {
    const T = M.Texture;

    const ns = {
        /** Raw Embind constructor — same as `whiteout.Texture`. */
        Texture: T,
        /** PixelFormat enum (mirrors `whiteout.PixelFormat`). */
        PixelFormat: M.PixelFormat,
        /** TextureType enum (mirrors `whiteout.TextureType`). */
        TextureType: M.TextureType,

        create2D(format, width, height, mipCount = 0) {
            return call(M, () => T.create2D(format,
                width >>> 0, height >>> 0, mipCount >>> 0));
        },
        create3D(format, width, height, depth, mipCount = 0) {
            return call(M, () => T.create3D(format,
                width >>> 0, height >>> 0, depth >>> 0, mipCount >>> 0));
        },
        createCube(format, size, mipCount = 0) {
            return call(M, () => T.createCube(format,
                size >>> 0, mipCount >>> 0));
        },
        create2DArray(format, width, height, arraySize, mipCount = 0) {
            return call(M, () => T.create2DArray(format,
                width >>> 0, height >>> 0, arraySize >>> 0, mipCount >>> 0));
        },
        createCubeArray(format, size, arraySize, mipCount = 0) {
            return call(M, () => T.createCubeArray(format,
                size >>> 0, arraySize >>> 0, mipCount >>> 0));
        },

        /** Generate the full mip chain in place. Throws on failure.
         *  Pass `{ newMipCount }` to override the default (preserve the
         *  existing count), `{ pool }` (Node) for multi-threaded Kaiser / BC7. */
        generateMipmaps(tex, opts = {}) {
            const { newMipCount = 0, pool = null } = opts;
            call(M, () => tex.generateMipmaps(newMipCount >>> 0, pool));
        },

        /** Drop `levels` leading mip levels in place (default 1).
         *  Throws on failure. */
        downscale(tex, levels = 1) {
            call(M, () => tex.downscale(levels >>> 0));
        },

        /** Combine N single-channel textures into one RGBA texture.
         *  `sources` is a `VectorTexture` and `channels` a `VectorChannel`
         *  (use `whiteout.module.VectorTexture` / `.VectorChannel` to
         *  build them). Throws on failure. */
        mergeChannels(sources, channels) {
            return call(M, () => T.mergeChannels(sources, channels));
        },
    };
    return ns;
}

export async function Whiteout() {
    const M = await instantiate();
    install(M);
    groupEnumConstants(M);
    patchVectorIteration(M);
    installSurface(M, SURFACES);

    // ── Per-format model namespaces ───────────────────────────────────────
    // Each starts with hand-written convenience methods (parse/write etc.),
    // then auto-populates with every type whose JS name carries the prefix.

    const mdx = {
        /** Parse binary MDX bytes into a Model; throws ParseError.
         *  @param bytes   The file's contents (Uint8Array, ArrayBuffer, ...).
         *  @param options `upgrade` (an UpgradeMode, default
         *                 UpgradeOldVersions), `strict` (warnings fail it). */
        parse(bytes, { upgrade = M.MdxUpgradeMode.UpgradeOldVersions, strict = false } = {}) {
            return call(M, () => {
                const p = new M.MdxParser(upgrade);
                try { return checked(p, p.parse(bytes, M.MdxMDLXFormat.MDX), strict); }
                finally { p.delete(); }
            });
        },
        /** Parse text MDL bytes (UTF-8) into a Model; options as `parse`. */
        parseMdl(bytes, { upgrade = M.MdxUpgradeMode.UpgradeOldVersions, strict = false } = {}) {
            return call(M, () => {
                const p = new M.MdxParser(upgrade);
                try { return checked(p, p.parse(bytes, M.MdxMDLXFormat.MDL), strict); }
                finally { p.delete(); }
            });
        },
        /** Encode a Model as binary MDX bytes. */
        write(model) {
            return call(M, () => {
                const w = new M.MdxWriter();
                try {
                    return w.write(model, M.MdxMDLXFormat.MDX, M.MdxMdlFormat.WarcraftIII);
                } finally { w.delete(); }
            });
        },
        /** Encode a Model as text MDL bytes.
         *  @param model   The MDX Model to serialise.
         *  @param dialect Optional MDL dialect (default: WarcraftIII engine-faithful;
         *                 pass `whiteout.mdx.MdlFormat.Hiveworkshop` for the
         *                 community-tool dialect). */
        writeMdl(model, dialect = M.MdxMdlFormat.WarcraftIII) {
            return call(M, () => {
                const w = new M.MdxWriter();
                try { return w.write(model, M.MdxMDLXFormat.MDL, dialect); }
                finally { w.delete(); }
            });
        },
    };
    addDataClasses(M, "mdx", "Mdx", mdxData, mdx);
    populateFromPrefix(M, "Mdx", mdx);

    const m2 = {
        // files: Record<string, Uint8Array>
        // mainPath: path key in `files` of the base .m2
        // options: `strict` (warnings fail it)
        parse(files, mainPath, { strict = false } = {}) {
            return call(M, () => {
                const fs = new M.InMemoryFileSystem();
                const p = new M.M2Parser();
                try {
                    for (const [path, data] of Object.entries(files)) {
                        fs.addFile(path, data);
                    }
                    return checked(p, p.parse(fs, mainPath), strict);
                } finally { p.delete(); fs.delete(); }
            });
        },
    };
    addDataClasses(M, "m2", "M2", m2Data, m2);
    populateFromPrefix(M, "M2", m2);

    const m3 = {
        /** Parse M3 bytes; throws ParseError. `options.strict`: warnings fail it. */
        parse(bytes, { strict = false } = {}) {
            return call(M, () => {
                const p = new M.M3Parser();
                try { return checked(p, p.parse(bytes), strict); } finally { p.delete(); }
            });
        },
        write(model) {
            return call(M, () => {
                const w = new M.M3Writer();
                try { return w.write(model); } finally { w.delete(); }
            });
        },
    };
    addDataClasses(M, "m3", "M3", m3Data, m3);
    populateFromPrefix(M, "M3", m3);

    // MPQ archive surface — type registry only; users go through
    // `whiteout.mpq.Storage.open(path)` / `.create(opts)`.
    const mpq = addDataClasses(M, "mpq", "Mpq", mpqData, {});
    populateFromPrefix(M, "Mpq", mpq);

    const wem = {
        parse(bytes, mode = M.WemParseMode.Lenient) {
            return call(M, () => {
                const p = new M.WemParser(mode);
                try { return p.parse(bytes); } finally { p.delete(); }
            });
        },
        write(model) {
            return call(M, () => {
                const w = new M.WemWriter();
                try { return w.write(model); } finally { w.delete(); }
            });
        },
    };
    populateFromPrefix(M, "Wem", wem);

    // Texture data types (MipLevel, ApngFrameInfo, ...) sit at the root, beside Texture.
    const root = addDataClasses(M, "textures", "", texturesData, {});

    return {
        ...root,
        // Raw module — escape hatch for anything not surfaced by the facade.
        module: M,

        // ── Errors: every failure throws one of these ─────────────────────
        WhiteoutError, ParseError, WriteError, OpenError,

        /** Combine Embind enum values (or raw integers) into a bitmask. */
        flags: flagsOf,

        // ── Shared types at root ───────────────────────────────────────────
        Texture: M.Texture,
        PixelFormat: M.PixelFormat,
        TextureType: M.TextureType,
        Vector2f: M.Vector2f,
        Vector3f: M.Vector3f,
        Vector4f: M.Vector4f,
        Quaternion: M.Quaternion,
        InMemoryFileSystem: M.InMemoryFileSystem,

        // ── Math-type factories ────────────────────────────────────────────
        // Vector2f/3f/4f and Quaternion are Embind value_object types —
        // they pass as plain JS literals. These factories are syntactic
        // sugar so callers don't have to spell the field names.
        vec2: (x, y)       => ({ x, y }),
        vec3: (x, y, z)    => ({ x, y, z }),
        vec4: (x, y, z, w) => ({ x, y, z, w }),
        quat: (x, y, z, w) => ({ x, y, z, w }),

        // ── Texture pipeline helpers (factories + mip ops) ────────────────
        texture: makeTextureNamespace(M),

        // ── Texture format facades (parse/write helpers + raw classes) ────
        blp:  makeTextureFormat(M, "Blp"),
        dds:  makeTextureFormat(M, "Dds"),
        png:  makeTextureFormat(M, "Png"),
        jpeg: makeTextureFormat(M, "Jpeg"),
        bmp:  makeTextureFormat(M, "Bmp"),
        tga:  makeTextureFormat(M, "Tga"),

        // ── Model format namespaces (types + parse/write) ─────────────────
        mdx, m2, m3, wem,

        // ── Storage backends ──────────────────────────────────────────────
        mpq,
    };
}

export default Whiteout;
