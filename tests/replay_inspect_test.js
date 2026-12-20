// Event timeline and inspector (issue #69, docs/operations/replay-demo.md "Timeline and inspector").
// Node.js built-ins only:  node tests/replay_inspect_test.js
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

const ROOT = path.join(__dirname, "..");
const { ReplayModel, ReplaySession } = require(path.join(ROOT, "viewer", "replay_view.js"));
const { dotAt } = require(path.join(ROOT, "viewer", "replay_flow.js"));
const { inspect } = require(path.join(ROOT, "viewer", "replay_inspect.js"));
const FIXTURES = path.join(ROOT, "tests", "fixtures", "replay");
const RECORDED = path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.jsonl");
const fixture = (name) => fs.readFileSync(path.join(FIXTURES, name), "utf8");
const ALL = {
  "synthetic_partial_fill_then_cancel.jsonl": fixture("synthetic_partial_fill_then_cancel.jsonl"),
  "synthetic_replace_and_rejects.jsonl": fixture("synthetic_replace_and_rejects.jsonl"),
  "synthetic_gateway_hops.jsonl": fixture("synthetic_gateway_hops.jsonl"),
  "partial_fill_then_cancel.jsonl (recorded)": fs.readFileSync(RECORDED, "utf8"),
};

function load(text) {
  const session = new ReplaySession({});
  session.loadText(text);
  return session.model;
}
// A headerless stream of events after an open status.
function stream(events) {
  const model = new ReplayModel({ capacity: 100 });
  model.loadItems([{ type: "status", state: "open", epoch: 1 }, ...events.map((e, i) => Object.assign({ seq: i + 1, epoch: 1 }, e))]);
  return model;
}
const field = (view, name) => { const f = view.fields.find((x) => x.field === name); return f ? f.value : undefined; };
const msgs = (model, indices) => indices.map((i) => model.history[i].msg + (model.history[i].liquidity ? "/" + model.history[i].liquidity : ""));

const tests = [];
const test = (name, body) => tests.push([name, body]);

test("the maker order can be followed from acceptance through execution and cancellation", () => {
  for (const name of ["synthetic_partial_fill_then_cancel.jsonl", "partial_fill_then_cancel.jsonl (recorded)"]) {
    const model = load(ALL[name]);
    const accepted = model.history.findIndex((e) => e.msg === "OrderAccepted" && e.clientId === 1);
    const life = model.related(accepted);
    assert.deepEqual(msgs(model, life), ["NewOrder", "OrderAccepted", "OrderExecuted/Maker", "CancelOrder", "OrderCancelled"], name);
    // Following any step of the lifecycle gives the same lifecycle.
    for (const i of life) assert.deepEqual(model.related(i), life, name + " from " + i);
    // The inspector links each step to the others, in order.
    const view = inspect(model, accepted);
    assert.deepEqual(view.links.filter((l) => l.relation === "lifecycle").map((l) => l.index), life.filter((i) => i !== accepted));
    assert.equal(view.order, "Firm A #101 (order " + model.history[accepted].orderId + ")");
  }
});

test("lifecycles agree with the header's contract-checked correlation", () => {
  let orders = 0;
  for (const [name, text] of Object.entries(ALL)) {
    const model = load(text);
    const correlation = model.header.correlation;
    if (!correlation) continue;
    for (const order of correlation.orders) {
      const accepted = model.history.findIndex((e) => e.msg === "OrderAccepted" && e.orderId === order.orderId);
      const seqs = model.related(accepted).map((i) => model.history[i].seq);
      assert.deepEqual(seqs, order.seqs, name + " order " + order.orderId);
      orders++;
    }
  }
  assert.equal(orders, 6);
});

test("client order IDs are client-scoped", () => {
  const model = stream([
    { from: 1, msg: "NewOrder", clientId: 1, clientOrderId: 101, symbolId: 1, side: "Sell", priceTicks: 100, quantity: 5 },
    { to: 1, msg: "OrderAccepted", clientId: 1, clientOrderId: 101, orderId: 1, symbolId: 1, side: "Sell", priceTicks: 100, quantity: 5 },
    { from: 2, msg: "NewOrder", clientId: 2, clientOrderId: 101, symbolId: 1, side: "Buy", priceTicks: 99, quantity: 5 },
    { to: 2, msg: "OrderAccepted", clientId: 2, clientOrderId: 101, orderId: 2, symbolId: 1, side: "Buy", priceTicks: 99, quantity: 5 },
    { from: 2, msg: "CancelOrder", clientId: 2, clientOrderId: 102, origClientOrderId: 101, symbolId: 1 },
    { to: 2, msg: "OrderCancelled", clientId: 2, cancelClientOrderId: 102, origClientOrderId: 101, orderId: 2, symbolId: 1, cancelledQuantity: 5 },
  ]);
  assert.deepEqual(model.related(2), [1, 2]);
  assert.deepEqual(model.related(4), [3, 4, 5, 6]);
  assert.equal(field(inspect(model, 1), "clientOrderId"), "Client 1 #101");
  assert.equal(field(inspect(model, 3), "clientOrderId"), "Client 2 #101");
  assert.equal(field(inspect(model, 5), "origClientOrderId"), "Client 2 #101");
  assert.equal(inspect(model, 5).order, "Client 2 #101", "a cancel belongs to its target order");
  assert.equal(inspect(model, 6).order, "Client 2 #101 (order 2)");
  // Client 1 cancels its own 101 after client 2 used 101 too.
  model.add({ seq: 7, epoch: 1, from: 1, msg: "CancelOrder", clientId: 1, clientOrderId: 103, origClientOrderId: 101, symbolId: 1 });
  model.add({ seq: 8, epoch: 1, to: 1, msg: "OrderRejected", clientId: 1, clientOrderId: 103, symbolId: 1, requestType: "CancelOrder", rejectReason: "UnknownOrder" });
  assert.deepEqual(model.related(7), [1, 2, 7, 8]);
  assert.deepEqual(model.related(4), [3, 4, 5, 6]);
});

test("lifecycles stay within their run, where IDs restart", () => {
  const order = (seq, extra) => Object.assign({ seq, epoch: 1, clientId: 1, clientOrderId: 101, symbolId: 1, side: "Buy", priceTicks: 1, quantity: 1 }, extra);
  const model = new ReplayModel({ capacity: 100 });
  model.loadItems([
    { type: "status", state: "open", epoch: 1 },
    order(1, { from: 1, msg: "NewOrder" }),
    order(2, { to: 1, msg: "OrderAccepted", orderId: 1 }),
    { type: "status", state: "open", epoch: 2 },
    order(1, { epoch: 2, from: 1, msg: "NewOrder" }),
    order(2, { epoch: 2, to: 1, msg: "OrderAccepted", orderId: 1 }),
  ]);
  assert.deepEqual(model.related(2), [1, 2]);
  assert.deepEqual(model.related(5), [4, 5]);
});

test("a client order ID reused after a reject is a new order", () => {
  const model = stream([
    { from: 1, msg: "NewOrder", clientId: 1, clientOrderId: 101, symbolId: 9, side: "Buy", priceTicks: 100, quantity: 1 },
    { to: 1, msg: "OrderRejected", clientId: 1, clientOrderId: 101, symbolId: 9, requestType: "NewOrder", rejectReason: "UnknownSymbol" },
    { from: 1, msg: "NewOrder", clientId: 1, clientOrderId: 101, symbolId: 1, side: "Buy", priceTicks: 100, quantity: 1 },
    { to: 1, msg: "OrderAccepted", clientId: 1, clientOrderId: 101, orderId: 1, symbolId: 1, side: "Buy", priceTicks: 100, quantity: 1 },
  ]);
  assert.deepEqual(model.related(2), [1, 2]);
  assert.deepEqual(model.related(4), [3, 4]);
});

test("cancels of unknown orders, rejects and undecodable commands link only what they name", () => {
  const model = load(ALL["synthetic_replace_and_rejects.jsonl"]);
  const at = (seq) => model.history.findIndex((e) => e.seq === seq && !e.type);
  // seq 15 cancels 999, which never existed: just the cancel and its reject.
  assert.deepEqual(model.related(at(15)).map((i) => model.history[i].seq), [15, 16]);
  // seq 5's rejected NewOrder is alone with its reject, apart from client 2's next order.
  assert.deepEqual(model.related(at(5)).map((i) => model.history[i].seq), [5, 6]);
  // An InvalidCommand carries no IDs.
  assert.deepEqual(model.related(at(17)), [at(17)]);
  // Markers have no lifecycle.
  assert.deepEqual(model.related(0), []);
});

test("one order seen by two observers is one lifecycle, and orders stay apart", () => {
  const model = load(ALL["synthetic_gateway_hops.jsonl"]);
  const first = model.history.findIndex((e) => e.msg === "NewOrder" && e.clientId === 1);
  const life = model.related(first);
  assert.ok(life.every((i) => model.history[i].clientId === 1));
  assert.deepEqual([...new Set(life.map((i) => model.history[i].observer))].sort(), ["engine-tap", "gateway-tap"]);
  assert.equal(life.length, model.history.filter((e) => !e.type && e.clientId === 1).length);
});

test("the inspector shows identifiers, source and destination, side, price, quantity and recorded time", () => {
  const model = load(ALL["synthetic_partial_fill_then_cancel.jsonl"]);
  const maker = model.history.findIndex((e) => e.msg === "OrderExecuted" && e.liquidity === "Maker");
  const view = inspect(model, maker);
  assert.equal(view.title, "OrderExecuted");
  const shown = Object.fromEntries(view.fields.map((f) => [f.field, f.value]));
  assert.deepEqual(shown, {
    msg: "OrderExecuted (Maker)", from: "Exchange", to: "Firm A", seq: "5", epoch: "1", clientId: "Firm A (clientId 1)",
    clientOrderId: "Firm A #101", orderId: "1", tradeId: "1", symbolId: "1", side: "Sell", fillPriceTicks: "100",
    fillQuantity: "4", leavesQuantity: "6", recorded: "+1.200 µs from the run's first event on exchange-clock", timeNs: "2200",
  });
  const command = inspect(model, model.history.findIndex((e) => e.msg === "NewOrder" && e.clientId === 2));
  assert.equal(field(command, "from"), "Firm B");
  assert.equal(field(command, "to"), "Exchange");
  assert.equal(field(command, "priceTicks"), "100");
  assert.equal(field(command, "quantity"), "4");
  assert.equal(field(command, "orderId"), undefined, "a NewOrder has no exchange order yet");
});

test("missing optional fields are left out, never shown blank", () => {
  for (const [name, text] of Object.entries(ALL)) {
    const model = load(text);
    model.history.forEach((item, i) => {
      const view = inspect(model, i);
      assert.ok(view, name + " " + i);
      for (const f of view.fields) {
        assert.ok(!/undefined|null|NaN/.test(f.value) && f.value !== "", name + " " + i + " " + f.label + "=" + f.value);
      }
    });
  }
  const model = load(ALL["synthetic_replace_and_rejects.jsonl"]);
  const invalid = inspect(model, model.history.findIndex((e) => e.msg === "InvalidCommand"));
  assert.deepEqual(invalid.fields.map((f) => f.field), ["msg", "from", "to", "seq", "epoch", "resting", "recorded", "timeNs"]);
  assert.equal(invalid.order, null);
  const reject = inspect(model, model.history.findIndex((e) => e.msg === "OrderRejected" && e.requestType === "CancelOrder"));
  assert.equal(field(reject, "requestType"), "CancelOrder");
  assert.equal(field(reject, "side"), undefined);
  // A headerless stream has no clocks or names: participants are "Client N".
  const bare = stream([{ from: 3, msg: "NewOrder", clientId: 3, clientOrderId: 7, symbolId: 1, side: "Buy", priceTicks: 5, quantity: 1 }]);
  const view = inspect(bare, 1);
  assert.equal(field(view, "from"), "Client 3");
  assert.equal(field(view, "clientOrderId"), "Client 3 #7");
  assert.equal(field(view, "timeNs"), undefined);
  assert.equal(field(view, "recorded"), undefined);
});

test("capture timestamps beyond 2^53 are marked approximate", () => {
  const model = load(ALL["partial_fill_then_cancel.jsonl (recorded)"]);
  const view = inspect(model, model.history.findIndex((e) => e.msg === "OrderAccepted"));
  assert.match(field(view, "timeNs"), /^≈ \d+$/);
  assert.match(field(view, "recorded"), /^≈ \+/);
});

test("an execution report links to the other side of its trade, seen by the same observer", () => {
  for (const name of ["synthetic_partial_fill_then_cancel.jsonl", "synthetic_gateway_hops.jsonl"]) {
    const model = load(ALL[name]);
    model.history.forEach((item, i) => {
      if (item.msg !== "OrderExecuted") return;
      const other = inspect(model, i).links.filter((l) => l.relation === "counterparty").map((l) => l.index);
      assert.equal(other.length, 1, name + " " + i);
      const o = model.history[other[0]];
      assert.equal(o.tradeId, item.tradeId);
      assert.equal(o.observer, item.observer);
      assert.notEqual(o.liquidity, item.liquidity);
    });
  }
});

test("links stay within an epoch when the open status was lost", () => {
  const model = new ReplayModel({});
  const fill = { seq: 1, msg: "OrderExecuted", tradeId: 1, orderId: 1, to: 1, clientId: 1 };
  model.loadItems([
    { ...fill, epoch: 1, liquidity: "Maker" },
    { type: "gap", source: "relay", fromId: 2, toId: 2, missed: 1 },
    { ...fill, epoch: 2, liquidity: "Taker" },
  ]);
  assert.deepEqual(model.related(0), [0]);
  assert.deepEqual(model.related(2), [2]);
  assert.deepEqual(inspect(model, 0).links, []);
  assert.deepEqual(inspect(model, 2).links, []);
});

test("markers are described too", () => {
  const model = load(ALL["synthetic_partial_fill_then_cancel.jsonl"]);
  const checkpoint = inspect(model, model.history.findIndex((e) => e.type === "checkpoint"));
  assert.equal(checkpoint.kind, "checkpoint");
  assert.equal(field(checkpoint, "afterSeq"), "seq 2 (step 1)");
  assert.equal(inspect(model, 0).kind, "status");
  assert.equal(field(inspect(model, 0), "state"), "open");
  const gap = stream([]);
  gap.add({ type: "gap", fromSeq: 2, toSeq: 4, missed: 3 });
  const view = inspect(gap, 1);
  assert.deepEqual([view.kind, field(view, "missed"), field(view, "fromSeq"), field(view, "toSeq")], ["gap", "3", "seq 2", "seq 4"]);
  assert.equal(inspect(model, 999), null);
});

test("a dot and the inspector describe the same event, the same way", () => {
  for (const [name, text] of Object.entries(ALL)) {
    const model = load(text);
    model.history.forEach((item, i) => {
      const dot = dotAt(model, i);
      if (!dot) return;
      const view = inspect(model, i);
      const node = (id) => (model.header.participants.find((p) => p.id === id) || {}).name;
      assert.deepEqual([field(view, "from"), field(view, "to"), view.title, field(view, "seq")],
        [node(dot.from), node(dot.to), dot.msg, String(dot.seq)], name + " " + i);
    });
  }
});

test("selecting from the timeline or a dot resolves to the same shared event", () => {
  const session = new ReplaySession({});
  session.loadText(ALL["synthetic_gateway_hops.jsonl"]);
  const viaDot = (i) => { session.model.seek(i); session.select(dotAt(session.model, i).index); return session.selected(); };
  const viaRow = (i) => { session.model.seek(i); session.select(i); return session.selected(); };
  session.model.history.forEach((item, i) => {
    if (item.type) return;
    const a = viaDot(i);
    session.clearSelection();
    const b = viaRow(i);
    assert.equal(a.item, b.item, "same object, index " + i);
    assert.equal(a.index, b.index);
  });
});

test("lifecycles follow a live stream as it grows", () => {
  const model = stream([{ from: 1, msg: "NewOrder", clientId: 1, clientOrderId: 1, symbolId: 1, side: "Buy", priceTicks: 1, quantity: 1 }]);
  assert.deepEqual(model.related(1), [1]);
  model.add({ seq: 2, epoch: 1, to: 1, msg: "OrderAccepted", clientId: 1, clientOrderId: 1, orderId: 1, symbolId: 1, side: "Buy", priceTicks: 1, quantity: 1 });
  assert.deepEqual(model.related(1), [1, 2]);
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
