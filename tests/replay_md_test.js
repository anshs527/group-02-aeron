// Market-data gap and snapshot recovery in the viewer (issue #71).
// Node.js built-ins only:  node tests/replay_md_test.js
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

const ROOT = path.join(__dirname, "..");
const { ReplaySession } = require(path.join(ROOT, "viewer", "replay_view.js"));
const { validate } = require(path.join(ROOT, "viewer", "replay_contract.js"));
const { flowGraph, dotAt } = require(path.join(ROOT, "viewer", "replay_flow.js"));
const { inspect } = require(path.join(ROOT, "viewer", "replay_inspect.js"));
const { marketDataAt, hasMarketData } = require(path.join(ROOT, "viewer", "replay_md.js"));
const RECORDED = fs.readFileSync(path.join(ROOT, "viewer", "recordings", "md_gap_recovery.jsonl"), "utf8");
const SYNTHETIC = fs.readFileSync(path.join(ROOT, "tests", "fixtures", "replay", "synthetic_md_gap_recovery.jsonl"), "utf8");
const EXCHANGE_TRACE = fs.readFileSync(path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.jsonl"), "utf8");

function load(text) {
  const session = new ReplaySession({});
  session.loadText(text);
  return session.model;
}
const statuses = (model) => model.history.map((_, i) => { const s = marketDataAt(model, i).subscribers[0]; return s ? s.status : "-"; });
const indexOf = (model, match) => model.history.findIndex((item) => Object.entries(match).every(([k, v]) => item[k] === v));

const tests = [];
const test = (name, body) => tests.push([name, body]);

test("the recorded recovery is a valid version 2 trace that the viewer loads whole", () => {
  const result = validate(RECORDED);
  assert.ok(result.ok, result.error && result.error.message);
  assert.equal(result.header.formatVersion, 2);
  const model = load(RECORDED);
  assert.equal(model.history.length, RECORDED.trim().split("\n").length - 1);
  assert.equal(model.sequenceBreaks + model.duplicates, 0);
  assert.ok(hasMarketData(model));
  assert.ok(!hasMarketData(load(EXCHANGE_TRACE)), "an exchange trace has no market-data panel");
});

test("the subscriber's status follows the captured states: current, stale, recovered, current", () => {
  for (const text of [RECORDED, SYNTHETIC]) {
    const model = load(text);
    const seen = statuses(model).filter((s, i, all) => s !== "-" && s !== all[i - 1]);
    assert.deepEqual(seen, ["recovering", "current", "behind", "current", "behind", "stale", "recovered", "behind", "current"]);
  }
});

test("the displayed sequences and the gap come from the recording", () => {
  const model = load(RECORDED);
  const stale = indexOf(model, { type: "book", state: "stale" });
  const view = marketDataAt(model, stale).subscribers[0];
  assert.deepEqual([view.status, view.sequence, view.gap, marketDataAt(model, stale).published.sequence],
    ["stale", 1, { expected: 2, received: 3 }, 3]);
  assert.deepEqual(view.levels, [{ side: "Sell", priceTicks: 101, quantity: 5 }], "the stale book is the old one");
  assert.equal(view.matches, null, "a stale book is not compared");
  // While away the subscriber is marked as not subscribed.
  const left = indexOf(model, { type: "subscription", state: "left" });
  assert.equal(marketDataAt(model, left).subscribers[0].subscribed, false);
  assert.equal(marketDataAt(model, left + 2).subscribers[0].subscribed, true);
});

test("book equality ignores level property order", () => {
  const lines = RECORDED.trim().split("\n").map(JSON.parse);
  const book = lines.find((line) => line.type === "book" && line.observer === "subscriber-tap" &&
    line.state === "synchronized" && line.levels.length);
  book.levels = book.levels.map(({ side, priceTicks, quantity }) => ({ quantity, priceTicks, side }));
  const model = load(lines.map((line) => JSON.stringify(line)).join("\n"));
  const index = model.history.findIndex((entry) => entry.type === "book" &&
    entry.observer === book.observer && entry.state === book.state && entry.sequence === book.sequence);
  assert.equal(marketDataAt(model, index).subscribers[0].matches, true);
});

test("the recovered and final books equal the exchange's, as the recording's verification says", () => {
  const model = load(RECORDED);
  const facts = model.header.verification;
  const recovered = model.history.findIndex((item, i) => marketDataAt(model, i).subscribers[0] &&
    marketDataAt(model, i).subscribers[0].status === "recovered");
  const view = marketDataAt(model, recovered).subscribers[0];
  assert.deepEqual([view.sequence, view.levels, view.matches], [facts.recoveredAt, facts.recoveredBook, true]);
  const last = marketDataAt(model, model.history.length - 1).subscribers[0];
  assert.deepEqual([last.status, last.sequence, last.levels, last.matches], ["current", facts.finalSequence, facts.finalBook, true]);
  // Every synchronized position matches the exchange.
  model.history.forEach((_, i) => {
    const s = marketDataAt(model, i).subscribers[0];
    if (s && s.state === "synchronized") assert.equal(s.matches, true, "position " + i);
  });
});

test("a mismatching subscriber book is reported, not hidden", () => {
  const lines = SYNTHETIC.trim().split("\n").map((line) => JSON.parse(line));
  const last = lines.map((l, i) => (l.type === "book" && l.observer === "subscriber-tap" ? i : -1)).filter((i) => i >= 0).at(-1);
  lines[last].levels[2].quantity = 9;
  const model = load(lines.map((l) => JSON.stringify(l)).join("\n") + "\n");
  assert.equal(marketDataAt(model, model.history.length - 1).subscribers[0].matches, false);
});

test("the diagram draws the subscriber path from the exchange and puts feed frames on it", () => {
  const model = load(RECORDED);
  const graph = flowGraph(model);
  assert.deepEqual(graph.nodes.map((n) => n.id), ["exchange", "subscriber-1"]);
  assert.deepEqual(graph.edges.map((e) => e.from + ">" + e.to + "@" + e.observer), ["exchange>subscriber-1@subscriber-tap"]);
  const exchange = graph.nodes.find((n) => n.id === "exchange");
  const subscriber = graph.nodes.find((n) => n.id === "subscriber-1");
  assert.ok(exchange.x < subscriber.x, "market data flows to the right");
  // No two boxes overlap, in this layout or the others.
  const traces = [RECORDED, EXCHANGE_TRACE, fs.readFileSync(path.join(ROOT, "tests", "fixtures", "replay", "synthetic_gateway_hops.jsonl"), "utf8")];
  for (const g of traces.map((text) => flowGraph(load(text)))) {
    for (const a of g.nodes) for (const b of g.nodes) {
      if (a !== b) assert.ok(Math.abs(a.x - b.x) >= (a.w + b.w) / 2 || Math.abs(a.y - b.y) >= (a.h + b.h) / 2, a.id + " overlaps " + b.id);
    }
  }
  const update = indexOf(model, { type: "md", msg: "LevelUpdate", sequence: 3 });
  const dot = dotAt(model, update);
  assert.deepEqual([dot.direction, dot.kind, dot.from, dot.to, dot.label], ["feed", "md-update", "exchange", "subscriber-1", "LevelUpdate → md seq 3"]);
  assert.equal(dotAt(model, indexOf(model, { type: "md", msg: "SnapshotBegin", snapshotId: 2 })).label, "SnapshotBegin → snapshot 2");
  assert.equal(dotAt(model, indexOf(model, { type: "book", state: "stale" })), null);
  // The exchange-only layout is unchanged.
  assert.equal(flowGraph(load(EXCHANGE_TRACE)).nodes.find((n) => n.id === "exchange").x, 470);
});

test("the inspector describes frames, books and subscription changes", () => {
  const model = load(RECORDED);
  const fields = (i) => Object.fromEntries(inspect(model, i).fields.map((f) => [f.field, f.value]));
  const update = fields(indexOf(model, { type: "md", msg: "LevelUpdate", sequence: 3 }));
  assert.deepEqual([update.msg, update.from, update.to, update.stream, update.sequence, update.updateIndex, update.side, update.priceTicks, update.quantity],
    ["LevelUpdate", "Exchange", "Subscriber", "incremental", "3", "1 of 1", "Buy", "98", "1"]);
  const stale = inspect(model, indexOf(model, { type: "book", state: "stale" }));
  assert.equal(stale.title, "Subscriber book");
  assert.deepEqual([fields(stale.index).state, fields(stale.index).failure, fields(stale.index).levels], ["stale", "sequence gap", "Sell 5@101"]);
  assert.equal(inspect(model, indexOf(model, { type: "subscription", state: "left" })).title, "Subscription left");
  model.history.forEach((_, i) => {
    for (const f of inspect(model, i).fields) assert.ok(f.value && !/undefined|NaN/.test(f.value), i + " " + f.label);
  });
});

let failed = 0;
for (const [name, body] of tests) {
  try {
    body();
    console.log("ok   " + name);
  } catch (error) {
    failed++;
    console.log("FAIL " + name + "\n" + (error && error.stack));
  }
}
console.log(tests.length - failed + "/" + tests.length + " passed");
process.exit(failed ? 1 : 0);
