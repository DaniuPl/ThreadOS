// WebAssembly, for JavaScriptCore on ThreadOS and in Weft's pages: what
// it prints has to be exactly what Node.js prints for the same file
// (scripts/tests/t_jsc.py, t_webkit.py). The modules are written here
// byte by byte, by a small assembler, so that no tool is needed to make
// them and every engine is handed the same bytes. Lines starting with
// '~' differ from engine to engine (the tiers jsc reached, how much
// faster hot code ran) and are read on their own terms by the tests.
//
// Errors are told apart by their kind, not their message: V8 and
// JavaScriptCore word a trap differently, but both must raise
// WebAssembly.RuntimeError for one.
"use strict";

const out = typeof print === "function" ? print : console.log;
const jsc = typeof jscOptions === "function";

// --- the assembler ----------------------------------------------------

const I32 = 0x7f, I64 = 0x7e, F64 = 0x7c, FUNCREF = 0x70;

function uleb(n) {
    const b = [];
    do {
        let x = n % 128;
        n = Math.floor(n / 128);
        if (n)
            x |= 0x80;
        b.push(x);
    } while (n);
    return b;
}

function sleb(n) {
    n = BigInt(n);
    const b = [];
    for (;;) {
        const x = Number(n & 0x7fn);
        n >>= 7n;
        if ((n === 0n && !(x & 0x40)) || (n === -1n && (x & 0x40))) {
            b.push(x);
            return b;
        }
        b.push(x | 0x80);
    }
}

const name = t => [...uleb(t.length), ...[...t].map(c => c.charCodeAt(0))];
const vec = items => [...uleb(items.length), ...items.flat()];
const section = (id, bytes) => bytes ? [id, ...uleb(bytes.length), ...bytes] : [];
const f64 = x => [...new Uint8Array(new Float64Array([x]).buffer)];
const limits = (min, max) => max === undefined ? [0, ...uleb(min)]
                                               : [1, ...uleb(min), ...uleb(max)];

// The instructions used, by name
const op = {
    unreachable: 0x00, block: 0x02, loop: 0x03, if: 0x04, else: 0x05,
    try: 0x06, catch: 0x07, throw: 0x08, end: 0x0b, br: 0x0c, br_if: 0x0d,
    call: 0x10, call_indirect: 0x11, drop: 0x1a,
    local_get: 0x20, local_set: 0x21, local_tee: 0x22,
    global_get: 0x23, global_set: 0x24,
    i32_load: 0x28, i32_load8_u: 0x2d, i32_store: 0x36, i32_store8: 0x3a,
    memory_size: 0x3f, memory_grow: 0x40,
    i32_const: 0x41, i64_const: 0x42, f64_const: 0x44,
    i32_eqz: 0x45, i32_lt_s: 0x48, i32_gt_s: 0x4a, i32_ge_s: 0x4e,
    i32_ge_u: 0x4f, i64_eqz: 0x50,
    i32_add: 0x6a, i32_sub: 0x6b, i32_mul: 0x6c, i32_div_s: 0x6d,
    i32_and: 0x71, i32_xor: 0x73, i32_rotl: 0x77,
    i64_sub: 0x7d, i64_mul: 0x7e,
    f64_sqrt: 0x9f, f64_add: 0xa0, f64_sub: 0xa1, f64_div: 0xa3,
    i32_trunc_f64_s: 0xaa, f64_convert_i32_s: 0xb7,
};

// A module from its parts: types as [params, results], imports as
// [module, name, kind and its bytes], functions as {type, locals, code}
function assemble(m) {
    const fn = m.funcs || [];
    return new Uint8Array([
        0x00, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
        ...section(1, vec(m.types.map(([p, r]) =>
            [0x60, ...vec(p.map(x => [x])), ...vec(r.map(x => [x]))]))),
        ...section(2, m.imports && vec(m.imports.map(([mod, n, kind]) =>
            [...name(mod), ...name(n), ...kind]))),
        ...section(3, vec(fn.map(f => uleb(f.type)))),
        ...section(4, m.table && vec([[FUNCREF, ...m.table]])),
        ...section(5, m.memory && vec([m.memory])),
        ...section(13, m.tags && vec(m.tags.map(t => [0x00, ...uleb(t)]))),
        ...section(6, m.globals && vec(m.globals.map(([t, mut, init]) =>
            [t, mut, ...init, op.end]))),
        ...section(7, vec((m.exports || []).map(([n, kind, i]) =>
            [...name(n), kind, ...uleb(i)]))),
        ...section(9, m.elems && vec([[0x00, op.i32_const, ...sleb(m.elems[0]),
                                       op.end, ...vec(m.elems[1].map(uleb))]])),
        ...section(10, vec(fn.map(f => {
            const body = [...vec((f.locals || []).map(([n, t]) =>
                [...uleb(n), t])), ...f.code.flat(), op.end];
            return [...uleb(body.length), ...body];
        }))),
        ...section(11, m.data && vec(m.data.map(([at, bytes]) =>
            [0x00, op.i32_const, ...sleb(at), op.end, ...vec(bytes.map(b => [b]))]))),
    ]);
}

const get = i => [op.local_get, ...uleb(i)];
const set = i => [op.local_set, ...uleb(i)];
const tee = i => [op.local_tee, ...uleb(i)];
const i32 = n => [op.i32_const, ...sleb(n)];
const i64 = n => [op.i64_const, ...sleb(n)];
const call = i => [op.call, ...uleb(i)];
const mem = (align, offset = 0) => [align, ...uleb(offset)];
const FUNC = 0, TABLE = 1, MEMORY = 2, GLOBAL = 3, TAG = 4;

// Each kind of error by its kind
function kind(f) {
    try {
        const v = f();
        return "returned " + v;
    } catch (e) {
        return e && e.constructor ? e.constructor.name : String(e);
    }
}

// --- arithmetic: integers, 64-bit ones as BigInt, doubles, recursion --

const MATH = assemble({
    types: [[[I32, I32], [I32]], [[I64], [I64]], [[I32], [I32]],
            [[I32], [F64]], [[F64], [I32]], [[I32, I32], [I32]]],
    funcs: [
        { type: 0, code: [get(0), get(1), op.i32_add] },
        // fac(n): n == 0 ? 1 : n * fac(n - 1), in 64 bits, wrapping
        { type: 1, code: [get(0), op.i64_eqz, op.if, I64, i64(1), op.else,
                          get(0), get(0), i64(1), op.i64_sub, call(1),
                          op.i64_mul, op.end] },
        // fib(n): n < 2 ? n : fib(n - 1) + fib(n - 2)
        { type: 2, code: [get(0), i32(2), op.i32_lt_s, op.if, I32, get(0),
                          op.else, get(0), i32(1), op.i32_sub, call(2),
                          get(0), i32(2), op.i32_sub, call(2), op.i32_add,
                          op.end] },
        // harmonic(n): the sum of sqrt(i) / i - 1 / (i + 0.5), as in jit.js
        { type: 3, locals: [[1, I32], [2, F64]],
          code: [i32(1), set(1), op.block, 0x40, op.loop, 0x40,
                 get(1), get(0), op.i32_gt_s, op.br_if, 1,
                 get(1), op.f64_convert_i32_s, tee(3), op.f64_sqrt, get(3),
                 op.f64_div, op.f64_const, f64(1), get(3), op.f64_const,
                 f64(0.5), op.f64_add, op.f64_div, op.f64_sub,
                 get(2), op.f64_add, set(2),
                 get(1), i32(1), op.i32_add, set(1), op.br, 0,
                 op.end, op.end, get(2)] },
        { type: 4, code: [get(0), op.i32_trunc_f64_s] },
        { type: 5, code: [get(0), get(1), op.i32_div_s] },
    ],
    exports: [["add", FUNC, 0], ["fac", FUNC, 1], ["fib", FUNC, 2],
              ["harmonic", FUNC, 3], ["trunc", FUNC, 4], ["div", FUNC, 5]],
});

function harmonicJS(n) {
    let s = 0;
    for (let i = 1; i <= n; i++)
        s += Math.sqrt(i) / i - 1 / (i + 0.5);
    return s;
}

// --- memory: a data segment, loads and stores, growing, traps ---------

const GREETING = "Hello Code from ThreadOS";
const MEM_IMPORTS = { env: { log: () => {} } };

const MEMORY_MODULE = assemble({
    types: [[[I32], []], [[I32], [I32]], [[], [I32]], [[I32, I32], []]],
    imports: [["env", "log", [FUNC, 0]]],
    funcs: [
        // checksum(n): bytes of memory read, mixed and written back
        { type: 1, locals: [[3, I32]],
          code: [i32(0x811c9dc5 | 0), set(2), op.block, 0x40, op.loop, 0x40,
                 get(1), get(0), op.i32_ge_u, op.br_if, 1,
                 get(1), i32(0xffff), op.i32_and, set(3),
                 get(2), get(3), op.i32_load8_u, ...mem(0), op.i32_xor,
                 i32(5), op.i32_rotl, i32(16777619), op.i32_mul, set(2),
                 get(3), get(2), get(1), op.i32_xor, op.i32_store8, ...mem(0),
                 get(1), i32(1), op.i32_add, set(1), op.br, 0,
                 op.end, op.end, get(2)] },
        { type: 1, code: [get(0), op.memory_grow, 0] },
        { type: 2, code: [op.memory_size, 0] },
        { type: 1, code: [get(0), op.i32_load, ...mem(2)] },
        { type: 3, code: [get(0), get(1), op.i32_store, ...mem(2)] },
        // tell(n): the squares of 0 .. n - 1 handed to JavaScript
        { type: 1, locals: [[1, I32]],
          code: [op.block, 0x40, op.loop, 0x40,
                 get(1), get(0), op.i32_ge_s, op.br_if, 1,
                 get(1), get(1), op.i32_mul, call(0),
                 get(1), i32(1), op.i32_add, set(1), op.br, 0,
                 op.end, op.end, get(0)] },
        { type: 2, code: [op.unreachable] },
        // deep(n): recursion with no end, the result used after the call
        { type: 1, code: [get(0), i32(1), op.i32_add, call(8), i32(1),
                          op.i32_add] },
    ],
    memory: limits(1, 256),
    exports: [["mem", MEMORY, 0], ["checksum", FUNC, 1], ["grow", FUNC, 2],
              ["size", FUNC, 3], ["peek", FUNC, 4], ["poke", FUNC, 5],
              ["tell", FUNC, 6], ["boom", FUNC, 7], ["deep", FUNC, 8]],
    data: [[16, [...GREETING].map(c => c.charCodeAt(0))]],
});

// --- a table for calls through it, a global, an exception tag ---------

const TABLE_MODULE = assemble({
    types: [[[I32], [I32]], [[I32, I32], [I32]], [[I32], []]],
    funcs: [
        { type: 0, code: [get(0), i32(2), op.i32_mul] },
        { type: 0, code: [get(0), get(0), op.i32_mul] },
        { type: 0, code: [i32(0), get(0), op.i32_sub] },
        { type: 1, code: [get(0), get(1), op.i32_add] },
        // dispatch(i, x): table[i](x), as a function of one i32
        { type: 1, code: [get(1), get(0), op.call_indirect, 0, 0] },
        // bump(n): counter += n
        { type: 0, code: [op.global_get, 0, get(0), op.i32_add,
                          op.global_set, 0, op.global_get, 0] },
        { type: 2, code: [get(0), op.throw, 0] },
        // catcher(x): what thrower(x) threw, plus 1000
        { type: 0, code: [op.try, I32, get(0), call(6), i32(-1), op.catch, 0,
                          i32(1000), op.i32_add, op.end] },
    ],
    table: limits(5, 5),
    tags: [2],
    globals: [[I32, 1, i32(100)]],
    exports: [["dispatch", FUNC, 4], ["bump", FUNC, 5], ["thrower", FUNC, 6],
              ["catcher", FUNC, 7], ["tab", TABLE, 0], ["counter", GLOBAL, 0],
              ["oops", TAG, 0]],
    elems: [0, [0, 1, 2, 3]],
});

// --- the run ----------------------------------------------------------

async function main() {
    out("WebAssembly: " + typeof WebAssembly + " " +
        ["Module", "Instance", "Memory", "Table", "Global", "Tag",
         "Exception", "CompileError", "LinkError", "RuntimeError"]
            .map(k => typeof WebAssembly[k]).join(" "));

    out("validate: " + WebAssembly.validate(MATH) + " " +
        WebAssembly.validate(new Uint8Array([0, 97, 115, 109, 1, 0, 0, 0, 1, 5, 1, 0x60, 9])) +
        " " + WebAssembly.validate(new Uint8Array([1, 2, 3])));
    out("compile error: " + kind(() => new WebAssembly.Module(new Uint8Array([0, 97, 115, 109, 2, 0, 0, 0]))));

    const m = await WebAssembly.compile(MATH);
    out("exports: " + WebAssembly.Module.exports(m).map(e => e.name + ":" + e.kind).join(" "));
    const { exports: math } = await WebAssembly.instantiate(m);
    out("add: " + math.add(2, 40) + " " + math.add(0x7fffffff, 1) + " " +
        math.add(-5, 3) + " " + math.add(1.9, 2.9) + " " + math.add("7", null));
    out("fac: " + math.fac(0n) + " " + math.fac(20n) + " " + math.fac(25n) +
        " " + kind(() => math.fac(20)));
    out("fib: " + math.fib(25) + " " + math.fib(1) + " " + math.fib(-3));
    const h = math.harmonic(100000);
    out("harmonic: " + h + " same as JavaScript's: " + (h === harmonicJS(100000)));
    out("trunc: " + math.trunc(-7.9) + " " + math.trunc(2147483647.5) + " " +
        kind(() => math.trunc(3e9)) + " " + kind(() => math.trunc(NaN)));
    out("div: " + math.div(-7, 2) + " " + kind(() => math.div(1, 0)) + " " +
        kind(() => math.div(-2147483648, -1)));

    // Memory: what the module wrote is seen from JavaScript, and back
    const told = [];
    const imports = { env: { log: v => {
        if (v === 49)
            throw new Error("seven squared");
        told.push(v);
    } } };
    const { module: mm, instance: inst } =
        await WebAssembly.instantiate(MEMORY_MODULE, imports);
    out("imports: " + WebAssembly.Module.imports(mm).map(i =>
        i.module + "." + i.name + ":" + i.kind).join(" "));
    const w = inst.exports;
    const bytes = new Uint8Array(w.mem.buffer, 16, GREETING.length);
    out("data: " + String.fromCharCode(...bytes) + " (" +
        w.mem.buffer.byteLength + " bytes)");
    w.poke(100, 0x01020304);
    out("poke: " + Array.from(new Uint8Array(w.mem.buffer, 100, 4)).join(",") +
        " peek: " + w.peek(100) + " unaligned: " + w.peek(101));
    new DataView(w.mem.buffer).setInt32(200, -123456789, true);
    out("from JavaScript: " + w.peek(200));
    out("checksum: " + (w.checksum(1000000) >>> 0) + " " + (w.checksum(70000) >>> 0));
    out("tell: " + w.tell(7) + " " + told.join(","));
    told.length = 0;
    let thrown;
    try {
        w.tell(10);
    } catch (e) {
        thrown = e.message;
    }
    out("a throw from JavaScript passes through: " + thrown + " after " +
        told.join(","));

    // Out of bounds: across the end, far past it, and at "negative"
    // addresses - all of which a fast memory catches by the fault
    out("past the end: " + kind(() => w.peek(65534)) + " " +
        kind(() => w.peek(65536)) + " " + kind(() => w.peek(0x7ffffff0)) +
        " " + kind(() => w.peek(-8)) + " " + kind(() => w.poke(1 << 20, 1)) +
        " last word: " + w.peek(65532));
    const before = w.mem.buffer;
    out("grow: " + w.grow(3) + " " + w.size() + " " + w.mem.buffer.byteLength +
        " old buffer detached: " + (before.byteLength === 0));
    w.poke(4 * 65536 - 4, 77);
    out("the grown end: " + w.peek(4 * 65536 - 4) + " " +
        kind(() => w.peek(4 * 65536 - 2)) + " " + w.grow(1000) + " " +
        w.mem.grow(1) + " " + w.size());
    out("unreachable: " + kind(() => w.boom()) + " instanceof: " +
        (() => { try { w.boom(); } catch (e) { return e instanceof WebAssembly.RuntimeError; } })());
    out("no end to it: " + kind(() => w.deep(0)));
    out("still well: " + w.peek(16) + " " + math.fib(20));

    // Many instances, each with its own memory
    const many = [];
    for (let k = 0; k < 40; k++) {
        const x = new WebAssembly.Instance(mm, imports).exports;
        x.poke(0, k * 3);
        many.push(x);
    }
    out("40 instances: " + many.reduce((s, x) => s + x.peek(0), 0) + " " +
        many[39].peek(16) + " " + w.peek(0));
    out("link error: " + kind(() => new WebAssembly.Instance(mm, { env: {} })) +
        " " + kind(() => new WebAssembly.Instance(mm, { env: { log: 5 } })));

    // A memory made in JavaScript
    const shared = new WebAssembly.Memory({ initial: 2, maximum: 4 });
    new Uint32Array(shared.buffer)[3] = 0xdeadbeef;
    out("Memory: " + shared.buffer.byteLength + " " + shared.grow(2) + " " +
        shared.buffer.byteLength + " " + new Uint32Array(shared.buffer)[3].toString(16) +
        " " + kind(() => shared.grow(1)));

    // Tables, globals and exceptions
    const t = (await WebAssembly.instantiate(TABLE_MODULE)).instance.exports;
    out("call_indirect: " + [0, 1, 2].map(i => t.dispatch(i, 7)).join(" ") +
        " " + kind(() => t.dispatch(3, 7)) + " " + kind(() => t.dispatch(4, 7)) +
        " " + kind(() => t.dispatch(5, 7)));
    out("table: " + t.tab.length + " " + t.tab.get(1)(9) + " " + t.tab.get(4));
    t.tab.set(4, t.tab.get(0));
    out("table set: " + t.dispatch(4, 21));
    out("global: " + t.counter.value + " " + t.bump(5) + " " + t.counter.value);
    t.counter.value = 1;
    out("global set: " + t.bump(1));
    const g = new WebAssembly.Global({ value: "i64", mutable: true }, 5n);
    g.value = -(2n ** 63n);
    out("i64 global: " + g.value + " " + kind(() => { g.value = 1; }));
    out("catcher: " + t.catcher(5));
    let ex;
    try {
        t.thrower(42);
    } catch (e) {
        ex = e;
    }
    out("exception: " + (ex instanceof WebAssembly.Exception) + " " +
        ex.is(t.oops) + " " + ex.getArg(t.oops, 0));

    // Hot code against cold, as jit.js measures JavaScript: the same
    // loop in fresh modules, each run once and too briefly to be
    // compiled by an optimizing tier, against one instance called until
    // it is. Compiling a module is not the call's time
    const now = jsc ? () => preciseTime() * 1000 : () => performance.now();
    const TURNS = 2000;
    let coldCalls = 0, coldMs = 0, hotCalls = 0, hotMs = 0, x = 0;
    while (coldMs < 100 && coldCalls < 2000) {
        const fs = [];
        for (let k = 0; k < 50; k++) {
            const f = new WebAssembly.Instance(new WebAssembly.Module(MEMORY_MODULE),
                                               MEM_IMPORTS).exports.checksum;
            f(0);
            fs.push(f);
        }
        const t0 = now();
        for (const f of fs)
            x ^= f(TURNS);
        coldMs += now() - t0;
        coldCalls += fs.length;
    }
    const hot = new WebAssembly.Instance(mm, imports).exports.checksum;
    for (let k = 0; k < 2000; k++)
        x ^= hot(TURNS);
    while (hotMs < 100) {
        const t0 = now();
        for (let k = 0; k < 200; k++)
            x ^= hot(TURNS);
        hotMs += now() - t0;
        hotCalls += 200;
    }
    out(`~speed-up ${Math.round(coldMs / coldCalls / (hotMs / hotCalls))} ` +
        `(${coldCalls} cold calls in ${Math.round(coldMs)} ms, ${hotCalls} hot ` +
        `in ${Math.round(hotMs)}; ${x & 1})`);
    if (jsc) {
        const o = jscOptions();
        out(`~options useWasmIPInt ${o.useWasmIPInt} useBBQJIT ${o.useBBQJIT} ` +
            `useOMGJIT ${o.useOMGJIT} useWasmFastMemory ${o.useWasmFastMemory}`);
    }
    out("done");
}

main().then(() => {
    if (typeof wasmDone === "function")
        wasmDone();
}, e => {
    out("failed: " + e + (e && e.stack ? "\n" + e.stack : ""));
    if (typeof wasmDone === "function")
        wasmDone();
});
