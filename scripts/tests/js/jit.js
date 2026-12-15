// Code hot enough for JavaScriptCore to compile: its baseline JIT, then
// DFG, then FTL where it is built, and YARR for the regular
// expressions. Every result is printed, and Node.js has to print the
// same. Lines starting with '~' differ from engine to engine (the tiers
// jsc reached, the time a loop took) and are read on their own terms by
// t_jsc and t_webkit.
"use strict";

const out = typeof print === "function" ? print : console.log;
const jsc = typeof numberOfDFGCompiles === "function";

// Integers that stay integers, then overflow into doubles halfway: the
// optimized code checks for overflow and leaves for slower code
function sumSquares(n) {
    let s = 0;
    for (let i = 0; i < n; i++)
        s += i * i;
    return s;
}

function mix32(n) {
    let h = 0x811c9dc5 | 0;
    for (let i = 0; i < n; i++) {
        h ^= i & 0xff;
        h = Math.imul(h, 16777619);
        h = (h << 5 | h >>> 27) ^ (h >> 3);
    }
    return h >>> 0;
}

// Doubles: only what IEEE rounds exactly, so that two engines agree
function harmonic(n) {
    let s = 0;
    for (let i = 1; i <= n; i++)
        s += Math.sqrt(i) / i - 1 / (i + 0.5);
    return s;
}

// Objects of one shape, then of several: inline caches, monomorphic
// then polymorphic then megamorphic
class Point {
    constructor(x, y) { this.x = x; this.y = y; }
    norm1() { return Math.abs(this.x) + Math.abs(this.y); }
}

function walk(points) {
    let s = 0;
    for (const p of points)
        s += p.x * 3 - p.y;
    return s;
}

function shapes(n) {
    const kinds = [
        i => ({ x: i, y: 1 }),
        i => ({ y: 2, x: i }),
        i => ({ x: i, y: 3, z: 0 }),
        i => new Point(i, 4),
        i => Object.assign(Object.create(null), { x: i, y: 5 }),
        i => ({ a: 1, b: 2, x: i, y: 6 }),
        i => ({ get x() { return i; }, y: 7 }),
    ];
    let total = 0;
    for (let k = 1; k <= kinds.length; k++) {
        const pts = [];
        for (let i = 0; i < n; i++)
            pts.push(kinds[i % k](i));
        total += walk(pts);
    }
    return total;
}

// Calls, closures and inlining
function makeCounter(step) {
    let c = 0;
    return () => (c += step);
}

function closures(n) {
    const fs = [makeCounter(1), makeCounter(2), makeCounter(3)];
    let s = 0;
    for (let i = 0; i < n; i++)
        s += fs[i % 3]();
    return s;
}

// Typed arrays and plain arrays
function sieve(n) {
    const composite = new Uint8Array(n + 1);
    let count = 0, last = 0;
    for (let i = 2; i <= n; i++) {
        if (composite[i])
            continue;
        count++;
        last = i;
        for (let j = i * i; j <= n; j += i)
            composite[j] = 1;
    }
    return count + " primes, the last " + last;
}

function matmul(n) {
    const a = new Float64Array(n * n), b = new Float64Array(n * n);
    const c = new Float64Array(n * n);
    for (let i = 0; i < n * n; i++) {
        a[i] = (i % 7) - 3;
        b[i] = (i % 5) / 3 + 0.1;
    }
    for (let i = 0; i < n; i++)
        for (let k = 0; k < n; k++) {
            const aik = a[i * n + k];
            for (let j = 0; j < n; j++)
                c[i * n + j] += aik * b[k * n + j];
        }
    let s = 0;
    for (let i = 0; i < n * n; i++)
        s += c[i] * (i % 5 + 1);
    return s;
}

function arrays(n) {
    const xs = [];
    for (let i = 0; i < n; i++)
        xs.push(i % 2 ? i : -i);
    const ys = xs.map(x => x * 2).filter(x => x % 3).sort((p, q) => p - q);
    return ys.length + " " + ys[0] + " " + ys[ys.length - 1] + " " +
        ys.reduce((p, q) => p + q, 0);
}

// Strings
function strings(n) {
    let s = "";
    for (let i = 0; i < n; i++)
        s += String.fromCharCode(97 + i % 26);
    let h = 0;
    for (let i = 0; i < s.length; i++)
        h = (h * 31 + s.charCodeAt(i)) | 0;
    return s.length + " " + h + " " + s.slice(-30) + " " +
        s.split("z").length + " " + s.toUpperCase().indexOf("XYZ", 1000);
}

// A function made hot on integers and then handed everything else: its
// optimized code was for integers, the others make it leave and come
// back slower, and the results stay right
function add(a, b) {
    return a + b;
}

function deopt(n) {
    let s = 0;
    for (let i = 0; i < n; i++)
        s = add(s, i) | 0;
    const others = [add(1.5, 2.25), add("a", 1), add(1, "b"), add([1], [2]),
                    add(undefined, 1), add(null, 1), add(true, 1),
                    add(2 ** 31 - 1, 1), add(-0, 0), add({ valueOf() { return 7; } }, 1)];
    return s + " " + others.map(String).join(",");
}

// Exceptions thrown out of hot code, caught in hot code
function check(i) {
    if (i % 1000 === 999)
        throw new RangeError("at " + i);
    return i & 7;
}

function exceptions(n) {
    let s = 0, caught = 0, last = "";
    for (let i = 0; i < n; i++) {
        try {
            s += check(i);
        } catch (e) {
            caught++;
            last = e.message;
        }
    }
    return s + " " + caught + " " + last;
}

// Regular expressions, hot: YARR compiles them to machine code
function regexps(n) {
    const re = /(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2})/g;
    const words = /\b(\p{L}+)\b/gu;
    let text = "";
    for (let i = 0; i < n; i++)
        text += `${2000 + i % 30}-${String(1 + i % 12).padStart(2, "0")}-` +
            `${String(1 + i % 28).padStart(2, "0")}T${String(i % 24).padStart(2, "0")}:` +
            `${String(i % 60).padStart(2, "0")} żółw ${i} `;
    let years = 0, months = 0, count = 0;
    for (const m of text.matchAll(re)) {
        years += +m[1];
        months += +m[2];
        count++;
    }
    let letters = 0;
    for (const m of text.matchAll(words))
        letters += m[1].length;
    const back = /(a+)b\1/;
    let backs = 0;
    for (let i = 0; i < n; i++)
        if (back.test("a".repeat(i % 5 + 1) + "b" + "a".repeat(i % 3 + 1)))
            backs++;
    const sticky = /\d+/y;
    sticky.lastIndex = 5;
    return count + " " + years + " " + months + " " + letters + " " + backs +
        " " + sticky.exec("abcde12345x") + " " +
        text.replace(/(\d+)-(\d+)/g, "$2/$1").slice(0, 40);
}

// Loops long enough to be compiled while they run (on-stack replacement)
function longLoop() {
    let a = 0, b = 1;
    for (let i = 0; i < 3000000; i++) {
        const t = (a + b) % 1000003;
        a = b;
        b = t;
    }
    return a + " " + b;
}

// Generators, spread and destructuring in a hot loop
function* range(n) {
    for (let i = 0; i < n; i++)
        yield i;
}

function generators(n) {
    let s = 0;
    for (let k = 0; k < 50; k++)
        for (const [i, j] of [...range(n)].map(x => [x, x * k]))
            s += i ^ j;
    return s;
}

const tests = [
    ["sumSquares", () => sumSquares(200000)],
    ["mix32", () => mix32(500000)],
    ["harmonic", () => harmonic(400000)],
    ["shapes", () => shapes(20000)],
    ["closures", () => closures(300000)],
    ["sieve", () => sieve(500000)],
    ["matmul", () => matmul(60)],
    ["arrays", () => arrays(100000)],
    ["strings", () => strings(100000)],
    ["deopt", () => deopt(200000)],
    ["exceptions", () => exceptions(100000)],
    ["regexps", () => regexps(3000)],
    ["longLoop", () => longLoop()],
    ["generators", () => generators(500)],
];

// The function of a test whose compiles jsc reports. Read right after
// the test ran: code that has not run for a while is thrown away, and
// with it the count
const watched = {
    sumSquares, mix32, harmonic, shapes: walk, deopt,
};
const compiles = [];

for (const [name, f] of tests) {
    // Each one twice: the second time the code is compiled already
    const first = f(), second = f();
    out(name + ": " + first + (second === first ? "" : " / " + second));
    if (jsc && watched[name]) {
        // The DFG compiles on a thread of its own while the function
        // goes on in the baseline JIT's code, so when its code is in
        // place depends on how the threads were scheduled - and code
        // that left for slower code too often (sumSquares, past the
        // overflow) is thrown away and waits for the next compile. A
        // few more calls, then, until it is there, and no more than
        // that: a function the DFG never compiles still says 0. (Not
        // without the DFG: there is no compile to wait for.)
        let more = 0;
        while (jscOptions().useDFGJIT && more < 40 &&
               numberOfDFGCompiles(watched[name]) < 1) {
            f();
            more++;
        }
        compiles.push([watched[name].name, numberOfDFGCompiles(watched[name]),
                       more]);
    }
}

if (jsc) {
    // The tiers: how far the hot functions got. Without a JIT jsc
    // pretends a function was compiled a million times, so that tests
    // that wait for it end
    const o = jscOptions();
    out(`~options useJIT ${o.useJIT} useDFGJIT ${o.useDFGJIT} ` +
        `useFTLJIT ${o.useFTLJIT} useRegExpJIT ${o.useRegExpJIT}`);
    for (const [name, n, more] of compiles) {
        out(`~dfg compiles of ${name}: ${n}`);
        out(`~calls past the second for ${name}: ${more}`);
    }

    // isFinalTier() is true only in code the last tier compiled - the
    // FTL's, or the DFG's where there is no FTL; the interpreter and
    // the baseline JIT call a function that says false
    function inner(i) {
        return (i * 3 + 1) & 1023;
    }
    function last(i) {
        let s = 0;
        for (let k = 0; k < 20; k++)
            s += inner(i + k);
        return isFinalTier() ? -1 - s : s;
    }
    let calls = 0;
    while (calls < 300000 && last(calls) >= 0)
        calls++;
    out(`~final tier: ${calls < 300000 ? "reached after " + calls + " calls" : "not reached"}`);
}

// A loop's time, for the tests to hold against an interpreter's: by
// jsc's clock, or a page's
const now = jsc ? () => preciseTime() * 1000 : () => performance.now();
const t0 = now();
let r = 0;
for (let k = 0; k < 5; k++)
    r += mix32(400000) & 1;
out(`~time ${Math.round(now() - t0)} ms (${r})`);

// Cold code against hot: one loop in many functions, each made apart
// and run once, too briefly to be compiled - the interpreter's speed -
// and in one function run until it is. An engine with a JIT runs the
// hot one many times faster; without one both run at the interpreter's
// speed. Each is timed for long enough for a coarse clock, and a cold
// function is called once with nothing to do before it is timed: its
// first call makes its code block, which is not the loop's time.
const loop = "let h = n; for (let i = 0; i < n; i++) h = (h * 31 + i) | 0; " +
    "return h;";
const TURNS = 40;
let coldCalls = 0, coldMs = 0, hotCalls = 0, hotMs = 0, x = 0;
while (coldMs < 100 && coldCalls < 40000) {
    const fs = [];
    for (let k = 0; k < 500; k++) {
        const f = new Function("n", `// ${coldCalls + k}\n` + loop);
        f(0);
        fs.push(f);
    }
    const t = now();
    for (const f of fs)
        x ^= f(TURNS);
    coldMs += now() - t;
    coldCalls += fs.length;
}
const hot = new Function("n", loop);
for (let k = 0; k < 200000; k++)
    x ^= hot(TURNS);
while (hotMs < 100) {
    const t = now();
    for (let k = 0; k < 10000; k++)
        x ^= hot(TURNS);
    hotMs += now() - t;
    hotCalls += 10000;
}
out(`~speed-up ${Math.round(coldMs / coldCalls / (hotMs / hotCalls))} ` +
    `(${coldCalls} cold calls in ${Math.round(coldMs)} ms, ${hotCalls} hot ` +
    `in ${Math.round(hotMs)}; ${x & 1})`);
out("done");
