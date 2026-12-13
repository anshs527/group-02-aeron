// Viewer model checks (issue #72). Node.js built-ins only; run as
//   node tests/replay_viewer_test.js
"use strict";
const assert = require("node:assert/strict");
const path = require("node:path");
const { ReplayModel, ReplaySession } = require(path.join(__dirname, "..", "viewer", "replay_view.js"));

const tests = [];
const test = (name, body) => tests.push([name, body]);
const record = (seq, extra) => Object.assign({ seq, timeNs: seq, from: 1, msg: "NewOrder" }, extra);
// A record that satisfies the replay contract (issue #64), for files a session loads.
const order = (seq) => ({ seq, timeNs: seq, from: 1, msg: "NewOrder", clientId: 1, clientOrderId: seq, symbolId: 1,
  side: "Buy", priceTicks: 100, quantity: 1 });

test("follows live, pauses, rewinds and returns to live", () => {
  const m = new ReplayModel({ capacity: 100 });
  for (let i = 1; i <= 5; i++) m.add(record(i));
  assert.equal(m.current().seq, 5);
  m.pause();
  m.add(record(6));
  assert.equal(m.current().seq, 5, "paused view does not move");
  m.step(-2);
  assert.equal(m.current().seq, 3);
  m.seek(-10);
  assert.equal(m.current().seq, 1, "rewind clamps to the oldest entry");
  m.goLive();
  assert.equal(m.current().seq, 6);
  assert.equal(m.summary().mode, "live");
});

test("bounded history trims the oldest entries and keeps a paused position", () => {
  const m = new ReplayModel({ capacity: 3 });
  for (let i = 1; i <= 3; i++) m.add(record(i));
  m.seek(1);
  assert.equal(m.current().seq, 2);
  m.add(record(4));
  assert.equal(m.history.length, 3);
  assert.equal(m.trimmed, 1);
  assert.equal(m.current().seq, 2, "the paused entry stays selected after trimming");
  m.add(record(5));
  m.add(record(6));
  assert.equal(m.current().seq, 4, "clamped to the oldest once its entry is trimmed");
  assert.ok(m.warnings().some((w) => w.includes("3 oldest entries trimmed")));
});

test("tap and relay gaps, unexplained breaks and duplicates are visible", () => {
  const m = new ReplayModel({});
  m.add(record(1));
  m.add({ type: "gap", fromSeq: 2, toSeq: 9, missed: 8 });
  m.add(record(10));
  assert.equal(m.missed, 8);
  assert.equal(m.sequenceBreaks, 0, "a reported gap explains the jump");
  m.add({ type: "gap", source: "relay", fromId: 4, toId: 6, missed: 3 });
  assert.equal(m.missed, 11);
  m.add(record(12));
  assert.equal(m.sequenceBreaks, 1, "an unreported jump is counted");
  assert.equal(m.add(record(12)), false);
  assert.equal(m.duplicates, 1, "a repeated seq is ignored, not shown twice");
  const warnings = m.warnings().join("\n");
  assert.match(warnings, /11 events missed/);
  assert.match(warnings, /1 unexplained sequence breaks/);
});

test("disconnects and writer stops are shown; an exchange restart restarts seq", () => {
  const m = new ReplayModel({});
  m.connection = "disconnected";
  assert.ok(m.warnings().some((w) => w.startsWith("Disconnected")));
  m.connection = "live";
  m.add({ type: "status", state: "open", epoch: 1 });
  m.add(record(1));
  m.add(record(2));
  m.add({ type: "status", state: "exited", epoch: 1 });
  assert.ok(m.warnings().some((w) => w.includes("exited without closing")));
  m.add({ type: "status", state: "open", epoch: 2 });
  m.add(record(1));
  assert.equal(m.duplicates, 0, "seq 1 after a reopen is new, not a duplicate");
  assert.equal(m.sequenceBreaks, 0);
  assert.equal(m.restarts, 1);
  assert.equal(m.writer, "open");
});

test("a stored replay loads into the same state as the live stream", () => {
  const lines = [
    { type: "status", state: "open", epoch: 5, pid: 9, capacity: 16, last: 0 },
    record(1, { resting: 1 }),
    { seq: 2, timeNs: 2, to: 1, msg: "OrderAccepted" },
    { type: "gap", fromSeq: 3, toSeq: 3, missed: 1 },
    record(4, { resting: 0 }),
    { type: "status", state: "closed", epoch: 5, pid: 9, capacity: 16, last: 4 },
  ];
  const live = new ReplayModel({});
  lines.forEach((line) => live.add(JSON.parse(JSON.stringify(line))));
  const offline = new ReplayModel({});
  assert.equal(offline.loadText(lines.map((l) => JSON.stringify(l)).join("\n") + "\n\n"), 6);
  assert.deepEqual(offline.history, live.history);
  assert.deepEqual(offline.summary(), live.summary());
  // Saving the buffered history gives a file that loads back identically.
  const again = new ReplayModel({});
  again.loadText(live.toText());
  assert.deepEqual(again.history, live.history);
  assert.throws(() => new ReplayModel({}).loadText('{"seq":1}\nnot json\n'), /line 2/);
});

test("a reconnect across an exchange restart is recognized without the open marker", () => {
  const m = new ReplayModel({});
  m.add({ type: "status", state: "open", epoch: 1, last: 0 });
  for (let i = 1; i <= 3; i++) m.add(record(i, { epoch: 1 }));
  // Reconnect: the relay's resume window lost run 1's end and run 2's "open".
  m.add({ type: "gap", source: "relay", fromId: 5, toId: 6, missed: 2 });
  m.add(record(2, { epoch: 2 }));
  m.add(record(3, { epoch: 2 }));
  assert.equal(m.duplicates, 0, "seq 2 of the new run is not a duplicate of run 1's seq 2");
  assert.equal(m.sequenceBreaks, 0);
  assert.equal(m.restarts, 1);
  assert.equal(m.writer, "open");
  assert.equal(m.lastSeq, 3);
  assert.equal(m.history.filter((i) => typeof i.seq === "number").length, 5);
  // A tap gap of the next run also marks the restart.
  m.add({ type: "gap", epoch: 3, fromSeq: 1, toSeq: 4, missed: 4 });
  m.add(record(5, { epoch: 3 }));
  assert.equal(m.restarts, 2);
  assert.equal(m.sequenceBreaks, 0);
  assert.equal(m.duplicates, 0);
  // Same epoch: a repeat is still a duplicate.
  assert.equal(m.add(record(5, { epoch: 3 })), false);
  assert.equal(m.duplicates, 1);
});

test("with the open marker present, an epoch change is counted once", () => {
  const m = new ReplayModel({});
  m.add({ type: "status", state: "open", epoch: 1 });
  m.add(record(1, { epoch: 1 }));
  m.add({ type: "status", state: "closed", epoch: 1 });
  m.add({ type: "status", state: "open", epoch: 2 });
  m.add(record(1, { epoch: 2 }));
  assert.equal(m.restarts, 1);
  assert.equal(m.duplicates, 0);
});

test("epoch-less replay files still use the open status", () => {
  const m = new ReplayModel({});
  m.loadText([
    { type: "status", state: "open", epoch: 1 }, record(1), record(2),
    { type: "status", state: "closed", epoch: 1 },
    { type: "status", state: "open", epoch: 2 }, record(1), record(2),
  ].map((l) => JSON.stringify(l)).join("\n"));
  assert.deepEqual([m.restarts, m.duplicates, m.sequenceBreaks, m.lastSeq], [1, 0, 0, 2]);
  const bare = new ReplayModel({}); // no statuses or epochs at all
  bare.loadText([record(1), record(2), record(2), record(4)].map((l) => JSON.stringify(l)).join("\n"));
  assert.deepEqual([bare.restarts, bare.duplicates, bare.sequenceBreaks], [0, 1, 1]);
});

test("each file loads into a fresh model and replaces the previous one", () => {
  const closed = [];
  const session = new ReplaySession({ capacity: 100 });
  const source = { close: () => closed.push(true) };
  session.attach(source);
  session.model.add(record(1));
  session.model.add(record(2));
  const live = session.model;
  const file = (seqs) => seqs.map((n) => JSON.stringify(order(n))).join("\n") + "\n";
  session.loadText(file([10, 11, 12]));
  assert.deepEqual(closed, [true], "the live stream is closed on entering offline playback");
  assert.equal(session.source, null);
  assert.notEqual(session.model, live);
  assert.deepEqual(session.model.history.map((i) => i.seq), [10, 11, 12]);
  assert.equal(session.model.connection, "offline");
  assert.equal(session.model.summary().mode, "paused");
  assert.equal(session.model.position(), 0);
  session.loadText(file([20, 21]));
  assert.deepEqual(session.model.history.map((i) => i.seq), [20, 21], "the second file replaces the first");
  assert.equal(session.model.duplicates, 0, "no state carried over from the first file");
  assert.equal(closed.length, 1, "closed once");
});

test("a parse failure leaves the current session intact", () => {
  const closed = [];
  const session = new ReplaySession({});
  session.attach({ close: () => closed.push(true) });
  session.model.add(record(1));
  session.model.add(record(2));
  const before = session.model;
  const snapshot = JSON.stringify(before.summary());
  assert.throws(() => session.loadText(JSON.stringify(order(7)) + "\nnot json\n"), /line 2: not valid JSON/);
  assert.equal(session.model, before);
  assert.equal(JSON.stringify(session.model.summary()), snapshot);
  assert.deepEqual(session.model.history.map((i) => i.seq), [1, 2]);
  assert.deepEqual(closed, [], "the live stream stays open");
  assert.notEqual(session.source, null);
  // Same for offline: a bad second file keeps the first.
  session.loadText(JSON.stringify(order(5)) + "\n");
  assert.throws(() => session.loadText("{oops\n"));
  assert.deepEqual(session.model.history.map((i) => i.seq), [5]);
});

// ---- Issue #70: the presentation views over the bundled verified recording.
const fs = require("node:fs");
const bundled = () => {
  const m = new ReplayModel({});
  m.loadText(fs.readFileSync(path.join(__dirname, "..", "viewer", "recordings", "partial_fill_then_cancel.jsonl"), "utf8"));
  return m;
};
const indexOf = (m, predicate) => m.history.findIndex(predicate);
const levels = (book) => book && { asks: book.asks.map((l) => [l.priceTicks, l.quantity]), bids: book.bids.map((l) => [l.priceTicks, l.quantity]) };

test("the bundled recording loads as one closed run with its header kept aside", () => {
  const m = bundled();
  assert.equal(m.header.run.scenario, "partial_fill_then_cancel");
  assert.equal(m.history.length, 13, "open + 8 records + 3 checkpoints + closed");
  assert.equal(m.history.filter((i) => typeof i.seq === "number").length, 8);
  assert.deepEqual(m.warnings(), ["Exchange closed the tap"]);
  assert.deepEqual(m.participants(0), [{ route: 1, name: "Firm A" }, { route: 2, name: "Firm B" }]);
  // Saving keeps the header, so a saved copy is still a packaged recording.
  const again = new ReplayModel({});
  again.loadText(m.toText());
  assert.deepEqual(again.header, m.header);
  assert.deepEqual(again.history, m.history);
});

test("diagram flow follows the fixture: commands in, replies out, in order", () => {
  const m = bundled();
  const flows = m.history.map((_, i) => m.flow(i)).filter(Boolean).map((f) => f.from + ">" + f.to + ":" + f.msg);
  assert.deepEqual(flows, [
    "1>exchange:NewOrder", "exchange>1:OrderAccepted",
    "2>exchange:NewOrder", "exchange>2:OrderAccepted", "exchange>1:OrderExecuted", "exchange>2:OrderExecuted",
    "1>exchange:CancelOrder", "exchange>1:OrderCancelled",
  ]);
  assert.equal(m.flow(indexOf(m, (i) => i.type === "checkpoint")), null, "a checkpoint is not a message");
});

test("book shows only confirmed checkpoints: 10, then 6, then empty", () => {
  const m = bundled();
  assert.equal(m.bookAt(indexOf(m, (i) => i.seq === 2)), null, "no verified book before the first checkpoint");
  const at = (n) => m.bookAt(indexOf(m, (i) => i.type === "checkpoint" && i.step === n));
  assert.deepEqual(levels(at(1)), { asks: [[100, 10]], bids: [] });
  assert.deepEqual(levels(at(2)), { asks: [[100, 6]], bids: [] });
  assert.deepEqual(levels(at(3)), { asks: [], bids: [] });
  // Between checkpoints the previous one is shown, with the unconfirmed events counted.
  const midTrade = m.bookAt(indexOf(m, (i) => i.seq === 5));
  assert.deepEqual(levels(midTrade), { asks: [[100, 10]], bids: [] });
  assert.equal(midTrade.step, 1);
  assert.equal(midTrade.pendingRecords, 3, "seq 3, 4 and 5 are not yet reflected");
  assert.equal(at(2).pendingRecords, 0);
});

test("paired execution reports form one trade of 4 at 100", () => {
  const m = bundled();
  assert.equal(m.tradeAt(indexOf(m, (i) => i.seq === 4)), null);
  const half = m.tradeAt(indexOf(m, (i) => i.seq === 5));
  assert.equal(half.complete, false, "only the maker's report so far");
  const trade = m.tradeAt(indexOf(m, (i) => i.seq === 6));
  assert.deepEqual([trade.tradeId, trade.quantity, trade.priceTicks, trade.complete, trade.consistent], [1, 4, 100, true, true]);
  assert.deepEqual(trade.reports.map((r) => [r.clientId, r.side, r.liquidity]), [[1, "Sell", "Maker"], [2, "Buy", "Taker"]]);
  assert.deepEqual(m.tradeAt(m.history.length - 1), trade, "still the latest trade at the end");
});

test("seeking backward and forward gives the same views as stepping", () => {
  const m = bundled();
  const views = (i) => JSON.stringify([m.flow(i), m.bookAt(i), m.tradeAt(i), m.related(i)]);
  const stepped = [];
  m.seek(0);
  for (let i = 0; i < m.history.length; i++) {
    stepped.push(views(m.position()));
    m.step(1);
  }
  for (const i of [12, 3, 9, 0, 6, 11, 1]) {
    m.seek(i);
    assert.equal(views(m.position()), stepped[i], "position " + i);
  }
});

test("the maker order is followed from acceptance through execution and cancel", () => {
  const m = bundled();
  const seqs = (i) => m.related(i).map((j) => m.history[j].seq);
  const maker = [1, 2, 5, 7, 8]; // NewOrder, OrderAccepted, OrderExecuted (Maker), CancelOrder, OrderCancelled
  for (const seq of maker) assert.deepEqual(seqs(indexOf(m, (i) => i.seq === seq)), maker, "from seq " + seq);
  assert.deepEqual(seqs(indexOf(m, (i) => i.seq === 3)), [3, 4, 6], "the taker's order is separate");
  assert.deepEqual(m.related(indexOf(m, (i) => i.type === "checkpoint")), []);
});

test("a trade groups only its own two reports", () => {
  const m = new ReplayModel({});
  const fill = (seq, to, tradeId, quantity, liquidity) => ({ seq, to, msg: "OrderExecuted", clientId: to, orderId: to, tradeId, fillPriceTicks: 100, fillQuantity: quantity, liquidity });
  [fill(1, 1, 1, 4, "Maker"), fill(2, 2, 1, 4, "Taker"), fill(3, 1, 2, 3, "Maker"), fill(4, 3, 2, 3, "Taker")].forEach((l) => m.add(l));
  const first = m.tradeAt(1);
  assert.deepEqual([first.tradeId, first.quantity, first.reports.length, first.complete], [1, 4, 2, true]);
  const partial = m.tradeAt(2);
  assert.deepEqual([partial.tradeId, partial.quantity, partial.reports.length, partial.complete], [2, 3, 1, false], "trade 1's reports are not counted");
  assert.deepEqual(m.tradeAt(3).reports.map((r) => r.seq), [3, 4]);
  m.add({ seq: 5, to: 1, msg: "OrderExecuted", clientId: 1, orderId: 1, tradeId: 3, fillPriceTicks: 100, fillQuantity: 1 });
  m.add({ seq: 6, to: 4, msg: "OrderExecuted", clientId: 4, orderId: 4, tradeId: 3, fillPriceTicks: 101, fillQuantity: 1 });
  assert.equal(m.tradeAt(5).consistent, false, "reports that disagree are flagged");
});

test("client order IDs are client-scoped and runs do not mix", () => {
  const m = new ReplayModel({});
  const lines = [
    { type: "status", state: "open", epoch: 1 },
    { seq: 1, from: 1, msg: "NewOrder", clientId: 1, clientOrderId: 7 },
    { seq: 2, from: 2, msg: "NewOrder", clientId: 2, clientOrderId: 7 },
    { seq: 3, to: 1, msg: "OrderAccepted", clientId: 1, clientOrderId: 7, orderId: 1 },
    { seq: 4, to: 1, msg: "OrderExecuted", clientId: 1, clientOrderId: 7, orderId: 1, tradeId: 1, fillPriceTicks: 5, fillQuantity: 2 },
    { type: "status", state: "closed", epoch: 1 },
    { type: "status", state: "open", epoch: 2 },
    { seq: 1, from: 1, msg: "NewOrder", clientId: 1, clientOrderId: 7 },
  ];
  lines.forEach((l) => m.add(l));
  assert.deepEqual(m.related(1), [1, 3, 4], "client 2's order 7 is another order");
  assert.deepEqual(m.related(7), [7], "the next run's IDs start again");
  assert.equal(m.tradeAt(7), null, "no trade yet in the new run");
  assert.equal(m.bookAt(4), null, "no checkpoint, so no book is invented");
  assert.equal(m.tradeAt(4).complete, false);
  assert.equal(m.participantName(3), "Client 3", "unnamed routes get a generic name");
});

// ---- Issue #68: book and trade panels driven by the shared position.
test("the book names the events it does not reflect yet, and its orders", () => {
  const m = bundled();
  const midTrade = m.bookAt(indexOf(m, (i) => i.seq === 5));
  assert.deepEqual(midTrade.pending, [{ seq: 3, msg: "NewOrder" }, { seq: 4, msg: "OrderAccepted" }, { seq: 5, msg: "OrderExecuted" }]);
  assert.deepEqual(midTrade.asks[0].orders.map((o) => [o.orderId, o.clientId, o.clientOrderId, o.leavesQuantity]), [[1, 1, 101, 10]]);
  const confirmed = m.bookAt(indexOf(m, (i) => i.type === "checkpoint" && i.step === 2));
  assert.deepEqual(confirmed.pending, []);
  assert.deepEqual(confirmed.asks.map((l) => [l.priceTicks, l.quantity, l.orders.length]), [[100, 6, 1]]);
  // Several orders and levels: best price first per side, priority order kept.
  const book = new ReplayModel({});
  book.add({ type: "checkpoint", step: 1, afterSeq: 0, resting: [
    { side: "Sell", priceTicks: 101, orderId: 3, clientId: 1, clientOrderId: 3, leavesQuantity: 2 },
    { side: "Sell", priceTicks: 100, orderId: 1, clientId: 1, clientOrderId: 1, leavesQuantity: 5 },
    { side: "Sell", priceTicks: 100, orderId: 4, clientId: 2, clientOrderId: 4, leavesQuantity: 1 },
    { side: "Buy", priceTicks: 98, orderId: 5, clientId: 2, clientOrderId: 5, leavesQuantity: 7 },
    { side: "Buy", priceTicks: 99, orderId: 2, clientId: 2, clientOrderId: 2, leavesQuantity: 3 },
  ] });
  const b = book.bookAt(0);
  assert.deepEqual(b.asks.map((l) => [l.priceTicks, l.quantity, l.orders.map((o) => o.orderId)]), [[100, 6, [1, 4]], [101, 2, [3]]]);
  assert.deepEqual(b.bids.map((l) => [l.priceTicks, l.quantity]), [[99, 3], [98, 7]]);
});

test("trades list one entry per trade from its paired reports", () => {
  const m = bundled();
  const trades = m.tradesAt(m.history.length - 1);
  assert.equal(trades.length, 1, "two execution reports, one trade");
  const [t] = trades;
  assert.deepEqual([t.tradeId, t.quantity, t.priceTicks, t.complete, t.consistent, t.duplicates], [1, 4, 100, true, true, 0]);
  assert.deepEqual(t.maker, { seq: 5, clientId: 1, orderId: 1, side: "Sell", leavesQuantity: 6 });
  assert.deepEqual(t.taker, { seq: 6, clientId: 2, orderId: 2, side: "Buy", leavesQuantity: 0 });
  const half = m.tradesAt(indexOf(m, (i) => i.seq === 5))[0];
  assert.equal(half.taker, null, "the taker's report has not arrived yet");
});

test("a repeated execution report is counted once", () => {
  const m = new ReplayModel({});
  const report = (seq, to, liquidity) => ({ seq, to, msg: "OrderExecuted", clientId: to, orderId: to, tradeId: 1, side: to === 1 ? "Sell" : "Buy", fillPriceTicks: 100, fillQuantity: 4, leavesQuantity: 0, liquidity });
  [report(1, 1, "Maker"), report(2, 1, "Maker"), report(3, 2, "Taker")].forEach((r) => m.add(r)); // seq 2 repeats seq 1's report
  const trades = m.tradesAt(2);
  assert.equal(trades.length, 1);
  assert.deepEqual([trades[0].reports.length, trades[0].duplicates, trades[0].complete, trades[0].consistent], [2, 1, true, true]);
  assert.equal(m.add(report(3, 2, "Taker")), false, "the same seq again is dropped before it reaches the trade");
});

test("conflicting reports from the same participant are not duplicates", () => {
  const m = new ReplayModel({});
  const maker = { seq: 1, to: 1, clientId: 1, orderId: 1, tradeId: 1, msg: "OrderExecuted",
    side: "Sell", liquidity: "Maker", fillPriceTicks: 100, fillQuantity: 4, leavesQuantity: 2 };
  m.add(maker);
  m.add({ ...maker, seq: 2, leavesQuantity: 3 });
  const trade = m.tradesAt(1)[0];
  assert.deepEqual([trade.reports.length, trade.duplicates, trade.complete, trade.consistent], [2, 0, false, false]);
});

test("seeking backward restores the book and the last trade", () => {
  const m = bundled();
  const fresh = bundled();
  const state = (model, i) => {
    const book = model.bookAt(i);
    const trade = model.tradeAt(i);
    return {
      book: book && { step: book.step, asks: book.asks.map((l) => [l.priceTicks, l.quantity]), pending: book.pending.map((p) => p.seq) },
      trade: trade && [trade.tradeId, trade.quantity, trade.priceTicks, trade.reports.length],
      trades: model.tradesAt(i).length,
    };
  };
  const end = m.history.length - 1;
  const checkpoint = (n) => indexOf(m, (i) => i.type === "checkpoint" && i.step === n);
  m.seek(end);
  assert.deepEqual(state(m, m.position()), { book: { step: 3, asks: [], pending: [] }, trade: [1, 4, 100, 2], trades: 1 });
  m.seek(checkpoint(2));
  assert.deepEqual(state(m, m.position()), { book: { step: 2, asks: [[100, 6]], pending: [] }, trade: [1, 4, 100, 2], trades: 1 });
  m.seek(indexOf(m, (i) => i.seq === 5));
  assert.deepEqual(state(m, m.position()), { book: { step: 1, asks: [[100, 10]], pending: [3, 4, 5] }, trade: [1, 4, 100, 1], trades: 1 });
  m.seek(indexOf(m, (i) => i.seq === 4));
  assert.deepEqual(state(m, m.position()), { book: { step: 1, asks: [[100, 10]], pending: [3, 4] }, trade: null, trades: 0 });
  m.seek(1);
  assert.deepEqual(state(m, m.position()), { book: null, trade: null, trades: 0 });
  // Back and forth in any order gives what a fresh model shows at that position.
  for (const i of [end, 2, 9, 0, 6, 12, 5, 3]) {
    m.seek(i);
    assert.deepEqual(state(m, m.position()), state(fresh, i), "position " + i);
  }
});

let failed = 0;
for (const [name, body] of tests) {
  try {
    body();
    console.log("ok   " + name);
  } catch (error) {
    failed++;
    console.log("FAIL " + name + "\n" + error.stack);
  }
}
console.log(tests.length - failed + "/" + tests.length + " passed");
process.exit(failed ? 1 : 0);
