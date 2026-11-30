// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// The JS half of bindings/wasm/wire.h: data values cross as one packed
// buffer, read and written here by the generated `data/<module>.js`. See
// wire.h for the format. Numeric runs come back as typed arrays viewing the
// one buffer the native side handed over, so reading a model copies its
// vertex data once.

const utf8In = new TextDecoder("utf-8");
const utf8Out = new TextEncoder();

export class Reader {
    constructor(bytes) {
        this.buf = bytes.buffer;
        this.base = bytes.byteOffset;
        this.v = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
        this.i = 0;
    }
    u8() { return this.v.getUint8(this.i++); }
    i8() { return this.v.getInt8(this.i++); }
    bool() { return this.v.getUint8(this.i++) !== 0; }
    u16() { const x = this.v.getUint16(this.i, true); this.i += 2; return x; }
    i16() { const x = this.v.getInt16(this.i, true); this.i += 2; return x; }
    u32() { const x = this.v.getUint32(this.i, true); this.i += 4; return x; }
    i32() { const x = this.v.getInt32(this.i, true); this.i += 4; return x; }
    u64() { const x = this.v.getBigUint64(this.i, true); this.i += 8; return x; }
    i64() { const x = this.v.getBigInt64(this.i, true); this.i += 8; return x; }
    f32() { const x = this.v.getFloat32(this.i, true); this.i += 4; return x; }
    f64() { const x = this.v.getFloat64(this.i, true); this.i += 8; return x; }
    str() {
        const n = this.u32();
        const s = n ? utf8In.decode(new Uint8Array(this.buf, this.base + this.i, n)) : "";
        this.i += n;
        return s;
    }
    vec2() { return { x: this.f32(), y: this.f32() }; }
    vec3() { return { x: this.f32(), y: this.f32(), z: this.f32() }; }
    vec4() { return { x: this.f32(), y: this.f32(), z: this.f32(), w: this.f32() }; }
    mat4() { const m = new Array(16); for (let k = 0; k < 16; k++) m[k] = this.f32(); return m; }
    // A numeric run: count, padding, `count * per` scalars, as a view.
    bulk(Ctor, per) {
        const n = this.u32();
        const size = Ctor.BYTES_PER_ELEMENT;
        this.i += (size - ((this.base + this.i) % size)) % size;
        const view = new Ctor(this.buf, this.base + this.i, n * per);
        this.i += n * per * size;
        return view;
    }
    list(read) {
        const n = this.u32();
        const out = new Array(n);
        for (let k = 0; k < n; k++) out[k] = read(this);
        return out;
    }
    fixed(n, read) {
        const out = new Array(n);
        for (let k = 0; k < n; k++) out[k] = read(this);
        return out;
    }
    opt(read) { return this.u8() ? read(this) : null; }
}

export class Writer {
    constructor() {
        this.buf = new ArrayBuffer(1 << 12);
        this.v = new DataView(this.buf);
        this.u = new Uint8Array(this.buf);
        this.i = 0;
    }
    room(n) {
        if (this.i + n <= this.buf.byteLength) return;
        let size = this.buf.byteLength * 2;
        while (size < this.i + n) size *= 2;
        const next = new ArrayBuffer(size);
        new Uint8Array(next).set(this.u.subarray(0, this.i));
        this.buf = next;
        this.v = new DataView(next);
        this.u = new Uint8Array(next);
    }
    u8(x) { this.room(1); this.v.setUint8(this.i++, x ?? 0); }
    i8(x) { this.room(1); this.v.setInt8(this.i++, x ?? 0); }
    bool(x) { this.u8(x ? 1 : 0); }
    u16(x) { this.room(2); this.v.setUint16(this.i, x ?? 0, true); this.i += 2; }
    i16(x) { this.room(2); this.v.setInt16(this.i, x ?? 0, true); this.i += 2; }
    u32(x) { this.room(4); this.v.setUint32(this.i, x ?? 0, true); this.i += 4; }
    i32(x) { this.room(4); this.v.setInt32(this.i, x ?? 0, true); this.i += 4; }
    u64(x) { this.room(8); this.v.setBigUint64(this.i, BigInt(x), true); this.i += 8; }
    i64(x) { this.room(8); this.v.setBigInt64(this.i, BigInt(x), true); this.i += 8; }
    f32(x) { this.room(4); this.v.setFloat32(this.i, x ?? 0, true); this.i += 4; }
    f64(x) { this.room(8); this.v.setFloat64(this.i, x ?? 0, true); this.i += 8; }
    str(s) {
        const b = utf8Out.encode(s ?? "");
        this.u32(b.length);
        this.room(b.length);
        this.u.set(b, this.i);
        this.i += b.length;
    }
    vec2(o) { this.f32(o.x); this.f32(o.y); }
    vec3(o) { this.f32(o.x); this.f32(o.y); this.f32(o.z); }
    vec4(o) { this.f32(o.x); this.f32(o.y); this.f32(o.z); this.f32(o.w); }
    mat4(m) { for (let k = 0; k < 16; k++) this.f32(m[k]); }
    // `data` is a typed array or a plain array of `count * per` scalars.
    bulk(Ctor, data, per) {
        const typed = data instanceof Ctor ? data : Ctor.from(data ?? []);
        this.u32(typed.length / per);
        const size = Ctor.BYTES_PER_ELEMENT;
        const pad = (size - (this.i % size)) % size;
        this.room(pad + typed.byteLength);
        this.u.fill(0, this.i, this.i + pad);
        this.i += pad;
        this.u.set(new Uint8Array(typed.buffer, typed.byteOffset, typed.byteLength), this.i);
        this.i += typed.byteLength;
    }
    list(items, write) {
        const a = items ?? [];
        this.u32(a.length);
        for (const x of a) write(this, x);
    }
    fixed(n, items, write) {
        for (let k = 0; k < n; k++) write(this, items[k]);
    }
    opt(x, write) {
        if (x === null || x === undefined) { this.u8(0); return; }
        this.u8(1);
        write(this, x);
    }
    finish() { return new Uint8Array(this.buf, 0, this.i); }
}

// `tag` -> { read(reader), write(writer, value) }, filled by data/<module>.js.
export const registry = new Map();

export function register(table) {
    for (const [tag, codec] of Object.entries(table)) registry.set(tag, codec);
}

// `X[]` is a list of X and `X?` an optional X, as service signatures use them.
function codec(tag) {
    let c = registry.get(tag);
    if (c) return c;
    if (tag.endsWith("[]")) {
        const item = codec(tag.slice(0, -2));
        c = { read: (r) => r.list(item.read), write: (w, v) => w.list(v, item.write) };
    } else if (tag.endsWith("?")) {
        const item = codec(tag.slice(0, -1));
        c = { read: (r) => r.opt(item.read), write: (w, v) => w.opt(v, item.write) };
    } else {
        throw new Error(`no codec for ${tag}`);
    }
    registry.set(tag, c);
    return c;
}

// The two calls wire.h makes, installed on the Embind module.
export function install(M) {
    M._wlDecode = (tag, bytes) => codec(tag).read(new Reader(bytes));
    M._wlEncode = (tag, value) => {
        const w = new Writer();
        codec(tag).write(w, value);
        return w.finish();
    };
}
