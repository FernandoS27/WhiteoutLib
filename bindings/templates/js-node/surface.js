// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
//
// The package's surface over the Embind classes, from the generated tables in
// surface/<module>.js (tools/codegen/emit_js_surface.py). The same file ships
// in both packages.
//
//   - One function per C++ name: the overload is picked by the arguments,
//     and `undefined` goes in for each default left out, which the binding
//     reads as "use the C++ default".
//   - A failure the library reports throws a `WhiteoutError` (`.issues`).
//   - A service is disposable: `using parser = new whiteout.mdx.Parser()`
//     deletes it at the end of the block.

export class WhiteoutError extends Error {
    constructor(message, issues = []) {
        super(message);
        this.name = new.target.name;
        /** What the library reported, if anything. */
        this.issues = issues;
    }
}

/** Data could not be read as its format. */
export class ParseError extends WhiteoutError {}
/** A model, texture, file or archive could not be written. */
export class WriteError extends WhiteoutError {}
/** An archive or storage could not be opened. */
export class OpenError extends WhiteoutError {}

// By `tools/codegen/surface.error_kind`.
const ERRORS = { parse: ParseError, write: WriteError, open: OpenError, "": WhiteoutError };

function fits(tag, value) {
    if (tag.endsWith("?")) {
        if (value === null || value === undefined) return true;
        tag = tag.slice(0, -1);
    }
    switch (tag) {
        case "bytes": return value instanceof ArrayBuffer || ArrayBuffer.isView(value)
                             || Array.isArray(value);
        case "array": return Array.isArray(value) || ArrayBuffer.isView(value);
        case "string": return typeof value === "string";
        case "number": return typeof value === "number" || typeof value === "bigint";
        case "boolean": return typeof value === "boolean";
        case "function": return typeof value === "function";
        case "object": return value !== null && typeof value === "object";
        default: return value !== undefined;   // "any"
    }
}

function describe(value) {
    if (value === null) return "null";
    if (typeof value !== "object") return typeof value;
    return value.constructor?.name ?? "object";
}

// The overload these arguments reach, as [Embind name, argument count].
function pick(overloads, args, where) {
    for (const [name, required, tags] of overloads) {
        if (args.length < required || args.length > tags.length) continue;
        if (args.every((a, i) => (i >= required && a === undefined) || fits(tags[i], a))) {
            return [name, tags.length];
        }
    }
    const takes = overloads.map(([, required, tags]) =>
        `(${tags.map((t, i) => (i < required ? t : `${t}=`)).join(", ")})`);
    throw new TypeError(`${where}: no overload takes (${args.map(describe).join(", ")}); `
                        + `it takes ${takes.join(" or ")}`);
}

// An Embind VectorString as an array; the vector is freed.
function strings(vector) {
    if (Array.isArray(vector)) return vector;
    const out = [];
    for (let i = 0, n = vector.size(); i < n; i++) out.push(vector.get(i));
    vector.delete();
    return out;
}

function failed(fails, owner, result) {
    return (fails.includes("false") && result === false)
        || (fails.includes("empty") && (result === null || result === undefined))
        || (fails.includes("message") && result !== null && result !== undefined)
        || (fails.includes("parse_failed") && owner.lastParseFailed());
}

function failure(M, Err, where, owner, reasons, result) {
    let reason = "";
    let issues = [];
    for (const source of reasons) {
        if (source === "message" && typeof result === "string") reason ||= result;
        else if (source === "error_param") reason = M._wlTakeReason() || reason;
        else if (source === "issues" && owner) issues = strings(owner.getIssues());
        else if (source === "last_error" && owner) reason ||= owner.lastError();
    }
    const detail = reason || issues[issues.length - 1] || "";
    return new Err(detail ? `${where} failed: ${detail}` : `${where} failed`, issues);
}

function wrap(M, where, entry, invoke) {
    const Err = ERRORS[entry.error ?? ""] ?? WhiteoutError;
    const fails = entry.fails ?? [];
    const reasons = entry.reasons ?? [];
    return function (...args) {
        const [name, count] = pick(entry.overloads, args, where);
        while (args.length < count) args.push(undefined);
        const owner = entry.static || entry.data ? null : this;
        const result = invoke(name, this, args);
        if (fails.length && failed(fails, owner, result)) {
            throw failure(M, Err, where, owner, reasons, result);
        }
        if (fails.includes("message") || (fails.includes("false") && result === true)) {
            return undefined;
        }
        return result;
    };
}

/** Install every table's public names on the module's classes, and make the
 *  services disposable. A class this build lacks is passed over. */
export function installSurface(M, tables) {
    for (const table of tables) {
        for (const [cls, methods] of Object.entries(table)) {
            const C = M[cls];
            if (typeof C !== "function") continue;
            for (const [name, entry] of Object.entries(methods)) {
                if (entry.data) continue;   // dataFunctions
                if (entry.static) {
                    C[name] = wrap(M, `${cls}.${name}`, entry,
                                   (hidden, _self, args) => C[hidden](...args));
                } else {
                    C.prototype[name] = wrap(M, `${cls}.${name}`, entry,
                                             (hidden, self, args) => self[hidden](...args));
                }
            }
        }
    }
    if (typeof Symbol.dispose === "symbol") {
        for (const value of Object.values(M)) {
            const proto = typeof value === "function" ? value.prototype : null;
            if (proto && typeof proto.delete === "function"
                    && !Object.hasOwn(proto, Symbol.dispose)) {
                proto[Symbol.dispose] = function () { this.delete(); };
            }
        }
    }
}

/** The public functions of a data class's methods (each takes the value
 *  first), for the wrapped groups of `cls`. */
export function dataFunctions(M, tables, cls) {
    const out = {};
    for (const table of tables) {
        for (const [name, entry] of Object.entries(table[cls] ?? {})) {
            if (entry.data) {
                out[name] = wrap(M, `${cls}.${name}`, entry,
                                 (hidden, _self, args) => M[`${cls}_${hidden}`](...args));
            }
        }
    }
    return out;
}
