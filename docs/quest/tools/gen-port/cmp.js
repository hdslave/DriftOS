// Runs the Quest page's GENERATE port (the block between GEN-ENGINE markers) on the cases ref.cpp wrote, and compares.
"use strict";
const fs = require("fs"), vm = require("vm"), readline = require("readline");
const [html, casesFile] = process.argv.slice(2);
const src = fs.readFileSync(html, "utf8");
const a = src.indexOf("/*GEN-ENGINE-START*/"), b = src.indexOf("/*GEN-ENGINE-END*/");
if (a < 0 || b < 0) throw new Error("engine markers not found");
const ctx = {}; vm.createContext(ctx); vm.runInContext(src.slice(a, b) + "\nthis.Gen = Gen;", ctx);
const Gen = ctx.Gen;
const F = ["play", "bare", "hit", "velocity", "ratchet", "burst", "offset", "from", "stepped", "woggled", "hitDelta", "rotDelta", "slide", "wvelocity", "burstRatchet", "clockEdge"];
let cases = 0, decisions = 0, bad = 0; const byField = {}; const examples = [];
const rl = readline.createInterface({ input: fs.createReadStream(casesFile) });
rl.on("line", (line) => {
  const c = JSON.parse(line); cases++;
  const s = c.s, seed = BigInt(c.seed), starts = BigInt(c.starts), stored = BigInt(c.stored), half = {};
  const n = Gen.cellSteps(s, c.span);
  c.d.forEach((want, k) => {
    const phase = k % Math.max(1, c.span), st = ((stored >> BigInt(phase % 64)) & 1n) === 1n;
    const clk = Gen.clock(c.base + k * c.stride, c.stride);
    const d = Gen.decide(s, st, phase, c.span, clk, seed, starts, half);
    const w = Gen.woggleAt(s, n, Gen.sixteenth(clk), seed, starts);
    const got = [+d.play, +d.bare, +d.hit, d.velocity, d.ratchet, d.burst, d.offset, d.from === undefined ? "missing" : d.from,
      w.stepped, w.woggled, w.hitDelta, w.rotDelta, w.slide, w.velocity, w.burstRatchet, +w.clockEdge];
    decisions++;
    let wrong = false;
    got.forEach((g, i) => { if (g !== want[i]) { byField[F[i]] = (byField[F[i]] || 0) + 1; wrong = true; } });
    if (wrong) { bad++; if (examples.length < 5) examples.push({ s, span: c.span, stride: c.stride, base: c.base, k, want, got }); }
  });
});
rl.on("close", () => {
  console.log(JSON.stringify({ cases, decisions, mismatched: bad, byField }));
  examples.forEach((e) => console.log(JSON.stringify(e)));
  process.exit(bad ? 1 : 0);
});
