// Order flow through the exchange (issue #67, docs/operations/replay-demo.md "Order flow").
// Node.js built-ins only:  node tests/replay_flow_test.js
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

const ROOT = path.join(__dirname, "..");
const { ReplayModel, ReplaySession } = require(path.join(ROOT, "viewer", "replay_view.js"));
const { PlaybackController } = require(path.join(ROOT, "viewer", "replay_playback.js"));
const { flowGraph, dotAt, hopOf, edgeLine, KINDS } = require(path.join(ROOT, "viewer", "replay_flow.js"));
const FIXTURES = path.join(ROOT, "tests", "fixtures", "replay");
const read = (file) => fs.readFileSync(file, "utf8");
const fixture = (name) => read(path.join(FIXTURES, name));
const RECORDED = path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.jsonl");

function load(text) {
  const session = new ReplaySession({});
  session.loadText(text);
  return session;
}
const ids = (graph) => graph.nodes.map((n) => n.id).sort();
const pairs = (graph) => graph.edges.map((e) => e.from + ">" + e.to).sort();
const eventIndices = (model) => model.history.map((item, i) => (item.type === undefined ? i : -1)).filter((i) => i >= 0);

const tests = [];
const test = (name, body) => tests.push([name, body]);

test("a trace without finer hops draws Firm A, Firm B and one combined exchange", () => {
  const graph = flowGraph(load(fixture("synthetic_partial_fill_then_cancel.jsonl")).model);
  assert.equal(graph.finer, false);
  assert.equal(graph.container, null);
  assert.deepEqual(ids(graph), ["client-1", "client-2", "exchange"]);
  assert.deepEqual(graph.nodes.filter((n) => n.kind === "client").map((n) => n.name), ["Firm A", "Firm B"]);
  assert.deepEqual(pairs(graph), ["client-1>exchange", "client-2>exchange", "exchange>client-1", "exchange>client-2"]);
});

test("custom exchange IDs and mixed exchange endpoints are drawable", () => {
  const header = {
    participants: [
      { id: "venue", kind: "exchange", name: "Example venue" },
      { id: "client-1", kind: "client", name: "Firm A", route: 1 },
      { id: "gateway", kind: "gateway", name: "Gateway", within: "venue" },
    ],
    connections: [{ from: "client-1", to: "venue", observer: "tap", count: 1, messages: { NewOrder: 1 } }],
  };
  for (const finer of [false, true]) {
    if (finer) header.connections.push({ from: "venue", to: "gateway", observer: "gate", count: 1, messages: { NewOrder: 1 } });
    const graph = flowGraph({ header, history: [] });
    assert.equal(graph.nodes.find((node) => node.id === "venue").name, "Example venue");
    assert.ok(graph.edges.every((edge) => edgeLine(graph, edge)));
  }
});

test("edges are the header's observed connections, with their message counts", () => {
  const session = load(fixture("synthetic_replace_and_rejects.jsonl"));
  const graph = flowGraph(session.model);
  assert.deepEqual(graph.edges.map((e) => ({ from: e.from, to: e.to, observer: e.observer, messages: e.messages, count: e.count })),
    session.model.header.connections.map((c) => ({ from: c.from, to: c.to, observer: c.observer, messages: c.messages, count: c.count })));
});

test("gateway and matching-engine hops appear individually only when the trace has them", () => {
  const graph = flowGraph(load(fixture("synthetic_gateway_hops.jsonl")).model);
  assert.equal(graph.finer, true);
  assert.ok(graph.container);
  assert.deepEqual(ids(graph), ["client-1", "client-2", "gateway", "matching-engine"]);
  assert.deepEqual(pairs(graph), ["client-1>gateway", "client-2>gateway", "gateway>client-1", "gateway>client-2",
    "gateway>matching-engine", "matching-engine>gateway"]);
  const gateway = graph.nodes.find((n) => n.id === "gateway");
  const engine = graph.nodes.find((n) => n.id === "matching-engine");
  assert.ok(gateway.x < engine.x, "the gateway sits between the clients and the engine");
  for (const n of [gateway, engine]) {
    assert.ok(n.x - n.w / 2 >= graph.container.x && n.x + n.w / 2 <= graph.container.x + graph.container.w, n.id + " inside the exchange");
  }
  // Declared but unused finer participants are not drawn.
  const session = load(fixture("synthetic_partial_fill_then_cancel.jsonl"));
  session.model.header.participants.push({ id: "gateway", kind: "gateway", name: "Gateway", within: "exchange" });
  assert.equal(flowGraph(session.model).finer, false);
});

test("a recorded trace draws only what was observed", () => {
  const graph = flowGraph(load(read(RECORDED)).model);
  assert.equal(graph.finer, false);
  assert.ok(ids(graph).includes("exchange"));
  for (const edge of graph.edges) assert.ok(edge.from === "exchange" || edge.to === "exchange");
});

test("a headerless live stream derives the same edges from its events", () => {
  const text = fixture("synthetic_partial_fill_then_cancel.jsonl");
  const withHeader = flowGraph(load(text).model);
  const model = new ReplayModel({ capacity: 100 });
  model.loadItems(text.trim().split("\n").map((line) => JSON.parse(line)).filter((item) => item.type !== "header"));
  const derived = flowGraph(model);
  assert.deepEqual(pairs(derived), pairs(withHeader));
  const count = (graph) => Object.fromEntries(graph.edges.map((e) => [e.from + ">" + e.to, e.messages]));
  assert.deepEqual(count(derived), count(withHeader));
});

test("every event's dot lies on an edge of the graph, in its observed direction", () => {
  for (const name of ["synthetic_partial_fill_then_cancel.jsonl", "synthetic_replace_and_rejects.jsonl", "synthetic_gateway_hops.jsonl"]) {
    const model = load(fixture(name)).model;
    const graph = flowGraph(model);
    const keys = new Set(graph.edges.map((e) => e.key));
    for (const i of eventIndices(model)) {
      const dot = dotAt(model, i);
      assert.ok(keys.has(dot.edge), name + " index " + i + " on " + dot.edge);
      const item = model.history[i];
      assert.equal(dot.direction, item.from !== undefined ? "command" : "reply");
      assert.equal(dot.kind, KINDS[item.msg]);
      assert.equal(dot.index, i);
      assert.equal(dot.seq, item.seq);
    }
  }
});

test("commands travel to the exchange and replies from it", () => {
  const model = load(fixture("synthetic_partial_fill_then_cancel.jsonl")).model;
  const firstNew = model.history.findIndex((item) => item.msg === "NewOrder");
  const accepted = model.history.findIndex((item) => item.msg === "OrderAccepted");
  assert.deepEqual([dotAt(model, firstNew).from, dotAt(model, firstNew).to], ["client-" + model.history[firstNew].from, "exchange"]);
  assert.deepEqual([dotAt(model, accepted).from, dotAt(model, accepted).to], ["exchange", "client-" + model.history[accepted].to]);
  assert.match(dotAt(model, firstNew).label, /^NewOrder → seq \d+$/);
  assert.match(dotAt(model, accepted).label, /^OrderAccepted ← seq \d+$/);
});

test("finer hops follow the event's own hop, else its observer's place", () => {
  const model = load(fixture("synthetic_gateway_hops.jsonl")).model;
  const hops = eventIndices(model).map((i) => { const d = dotAt(model, i); return d.msg + ":" + d.from + ">" + d.to; });
  assert.deepEqual(hops.slice(0, 3), ["NewOrder:client-1>gateway", "NewOrder:gateway>matching-engine", "OrderAccepted:matching-engine>gateway"]);
  assert.ok(hops.includes("OrderAccepted:gateway>client-1"));
});

test("markers and non-events have no dot", () => {
  const model = load(fixture("synthetic_partial_fill_then_cancel.jsonl")).model;
  model.history.forEach((item, i) => { if (item.type !== undefined) assert.equal(dotAt(model, i), null); });
  assert.equal(dotAt(model, -1), null);
  assert.equal(dotAt(model, model.history.length), null);
  assert.equal(hopOf(null, { type: "gap" }), null);
  assert.equal(hopOf(null, { seq: 1, msg: "NewOrder" }), null); // no route
});

test("opposite directions between a pair are drawn on separate lanes", () => {
  const graph = flowGraph(load(fixture("synthetic_partial_fill_then_cancel.jsonl")).model);
  const there = graph.edges.find((e) => e.from === "client-1" && e.to === "exchange");
  const back = graph.edges.find((e) => e.from === "exchange" && e.to === "client-1");
  const a = edgeLine(graph, there);
  const b = edgeLine(graph, back);
  // Same pair, reversed: the reverse line is not the same line backwards.
  const mid = (l) => [(l.x1 + l.x2) / 2, (l.y1 + l.y2) / 2];
  const [ax, ay] = mid(a);
  const [bx, by] = mid(b);
  assert.ok(Math.hypot(ax - bx, ay - by) >= 10, "lanes are apart");
  // Each line starts at its sender and ends at its receiver.
  const node = (id) => graph.nodes.find((n) => n.id === id);
  assert.ok(Math.abs(a.x1 - node("client-1").x) < Math.abs(a.x2 - node("client-1").x));
  assert.ok(Math.abs(b.x1 - node("exchange").x) < Math.abs(b.x2 - node("exchange").x));
  // A one-way edge stays on the centre line.
  const lone = { from: "client-1", to: "exchange", lane: 0 };
  const c = edgeLine(graph, lone);
  const slope = (node("exchange").y - node("client-1").y) / (node("exchange").x - node("client-1").x);
  assert.ok(Math.abs(c.y1 - (node("client-1").y + slope * (c.x1 - node("client-1").x))) < 1e-9);
  assert.equal(edgeLine(graph, { from: "client-9", to: "exchange", lane: 0 }), null);
  // Lines run between the boxes' borders, never inside a box, so arrowheads show.
  for (const g of [graph, flowGraph(load(fixture("synthetic_gateway_hops.jsonl")).model)]) {
    const inside = (n, x, y) => Math.abs(x - n.x) <= n.w / 2 && Math.abs(y - n.y) <= n.h / 2;
    for (const edge of g.edges) {
      const l = edgeLine(g, edge);
      for (const n of g.nodes) assert.ok(!inside(n, l.x1, l.y1) && !inside(n, l.x2, l.y2), edge.key + " ends inside " + n.id);
    }
  }
});

test("the dot follows playback: play, pause, step back and seek", () => {
  const session = load(fixture("synthetic_partial_fill_then_cancel.jsonl"));
  const playback = new PlaybackController(session, { stepMs: 1000 });
  const model = session.model;
  model.seek(0);
  const dot = () => dotAt(model, model.position());
  playback.play();
  playback.advance(1000);
  assert.equal(model.position(), 1);
  assert.equal(dot().index, 1);
  playback.pause();
  playback.advance(5000);
  assert.equal(dot().index, 1, "paused: the dot stays");
  playback.step(1);
  assert.equal(dot().index, 2);
  playback.step(-1);
  assert.equal(dot().index, 1);
  const last = eventIndices(model).at(-1);
  playback.seek(last);
  assert.equal(dot().index, last);
  assert.equal(dot().msg, model.history[last].msg);
});

test("selecting a dot exposes that event as the viewer's selection", () => {
  const session = load(fixture("synthetic_gateway_hops.jsonl"));
  assert.equal(session.selected(), null);
  const i = eventIndices(session.model)[2];
  session.model.seek(i);
  session.select(dotAt(session.model, i).index);
  assert.deepEqual(session.selected(), { index: i, item: session.model.history[i] });
  session.clearSelection();
  assert.equal(session.selected(), null);
  session.select(9999);
  assert.equal(session.selected(), null);
  session.select(i);
  session.loadText(fixture("synthetic_partial_fill_then_cancel.jsonl"));
  assert.equal(session.selected(), null, "a new file drops the old selection");
});

test("moving playback off the selected event drops the selection", () => {
  const session = load(fixture("synthetic_partial_fill_then_cancel.jsonl"));
  const playback = new PlaybackController(session, { stepMs: 1000 });
  session.model.seek(3);
  session.select(3);
  playback.step(1);
  assert.equal(session.selected(), null);
  playback.step(-1);
  assert.equal(session.selected(), null, "coming back does not restore it");
});

test("the layout is fixed for the whole trace", () => {
  const model = load(fixture("synthetic_gateway_hops.jsonl")).model;
  const before = JSON.stringify(flowGraph(model));
  model.seek(3);
  assert.equal(JSON.stringify(flowGraph(model)), before);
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
