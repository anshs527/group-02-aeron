// Viewer model checks (issue #72). Node.js built-ins only; run as
//   node tests/replay_viewer_test.js
"use strict";
const assert = require("node:assert/strict");
const path = require("node:path");
const { ReplayModel, ReplaySession } = require(path.join(__dirname, "..", "viewer", "replay_view.js"));

const tests = [];
const test = (name, body) => tests.push([name, body]);
const record = (seq, extra) => Object.assign({ seq, timeNs: seq, from: 1, msg: "NewOrder" }, extra);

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
  const file = (seqs) => seqs.map((n) => JSON.stringify(record(n))).join("\n") + "\n";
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
  assert.throws(() => session.loadText(JSON.stringify(record(7)) + "\nnot json\n"), /line 2/);
  assert.equal(session.model, before);
  assert.equal(JSON.stringify(session.model.summary()), snapshot);
  assert.deepEqual(session.model.history.map((i) => i.seq), [1, 2]);
  assert.deepEqual(closed, [], "the live stream stays open");
  assert.notEqual(session.source, null);
  // Same for offline: a bad second file keeps the first.
  session.loadText(JSON.stringify(record(5)) + "\n");
  assert.throws(() => session.loadText("{oops\n"));
  assert.deepEqual(session.model.history.map((i) => i.seq), [5]);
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
