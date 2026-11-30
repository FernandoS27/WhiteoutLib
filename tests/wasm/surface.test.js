// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// The package's surface over the Embind classes (surface.js, P6): bytes as
// Uint8Array both ways, one function per C++ name, defaults left out,
// failures thrown as WhiteoutError, disposable services, 64-bit as BigInt,
// a returned span as a copy.

import { test } from "node:test";
import { strict as assert } from "node:assert";
import { Whiteout, WhiteoutError, ParseError } from "../../packages/js-ts/index.js";

test("bytes come back as a Uint8Array and go in as any buffer", async () => {
    const whiteout = await Whiteout();
    const model = whiteout.mdx.Model();
    model.modelName = "bytes";
    const bytes = whiteout.mdx.write(model);
    assert.ok(bytes instanceof Uint8Array);
    // An ArrayBuffer, a DataView over it and a plain array all read as the
    // same file.
    const copy = bytes.slice();
    for (const input of [copy.buffer, new DataView(copy.buffer), Array.from(bytes)]) {
        assert.equal(whiteout.mdx.parse(input).modelName, "bytes");
    }
});

test("one function per C++ name picks the overload by its arguments", async () => {
    const whiteout = await Whiteout();
    const M = whiteout.module;
    const writer = new M.MdxWriter();
    try {
        const model = whiteout.mdx.Model();
        // write(model) leaves format and dialect to their C++ defaults.
        const bytes = writer.write(model);
        assert.ok(bytes.length > 0);
        assert.deepEqual(writer.write(model, M.MdxMDLXFormat.MDX), bytes);
    } finally {
        writer.delete();
    }
    // The C-suffixed overload names do not reach users.
    assert.equal(typeof M.MdxParser.prototype.parse_buffer_format, "undefined");

    const tex = M.Texture.create2D(whiteout.PixelFormat.RGBA8, 4, 4);   // mipCount left out
    try {
        assert.equal(tex.format(), whiteout.PixelFormat.RGBA8);           // the getter
        tex.format(whiteout.PixelFormat.R8);                              // the setter
        assert.equal(tex.format(), whiteout.PixelFormat.R8);
    } finally {
        tex.delete();
    }
});

test("an argument no overload takes is a TypeError naming them", async () => {
    const whiteout = await Whiteout();
    const parser = new whiteout.module.MdxParser();
    try {
        assert.throws(() => parser.parse(42), (e) =>
            e instanceof TypeError && /MdxParser\.parse/.test(e.message)
            && /bytes/.test(e.message) && /string/.test(e.message));
    } finally {
        parser.delete();
    }
});

test("a failure throws the error its family names", async () => {
    const whiteout = await Whiteout();
    assert.equal(whiteout.ParseError, ParseError);
    const tex = whiteout.module.Texture.create2D(whiteout.PixelFormat.RGBA8, 4, 4, 1);
    try {
        assert.equal(tex.generateMipmaps(3), undefined);   // nothing on success
        assert.equal(tex.mipCount(), 3);
        // An error message from C++ (an optional string set on failure).
        assert.throws(() => tex.generateMipmaps(99), (e) =>
            e instanceof WhiteoutError && !(e instanceof ParseError) && e.message.length > 20);
    } finally {
        tex.delete();
    }
});

test("strict parsing fails on what a lenient parse only warns about", async () => {
    const whiteout = await Whiteout();
    const bytes = whiteout.m3.write(whiteout.m3.Model());
    const parser = new whiteout.module.M3Parser();
    let warned;
    try {
        parser.parse(bytes);
        warned = parser.hasIssues();
    } finally {
        parser.delete();
    }
    assert.ok(whiteout.m3.parse(bytes));
    if (warned) {
        assert.throws(() => whiteout.m3.parse(bytes, { strict: true }), ParseError);
    } else {
        assert.ok(whiteout.m3.parse(bytes, { strict: true }));
    }
});

test("services are disposable", async () => {
    const whiteout = await Whiteout();
    const parser = new whiteout.module.MdxParser();
    assert.equal(typeof parser[Symbol.dispose], "function");
    parser[Symbol.dispose]();
    assert.ok(parser.isDeleted());
});

test("64-bit values are BigInt", async () => {
    const whiteout = await Whiteout();
    const tex = whiteout.module.Texture.create2D(whiteout.PixelFormat.RGBA8, 4, 4, 1);
    try {
        assert.equal(tex.dataSize(), 64n);
    } finally {
        tex.delete();
    }
});

test("a returned span is a Uint8Array copy", async () => {
    const whiteout = await Whiteout();
    const tex = whiteout.module.Texture.create2D(whiteout.PixelFormat.RGBA8, 4, 4, 1);
    try {
        const pixels = tex.data();
        assert.ok(pixels instanceof Uint8Array);
        assert.equal(pixels.length, 64);
        assert.equal(tex.mipData(0).length, 64);
        pixels[0] = 7;   // a copy: the texture keeps its own bytes
        assert.equal(tex.data()[0], 0);
    } finally {
        tex.delete();
    }
});
