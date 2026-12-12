// Viewer model checks (issue #72). Node.js built-ins only; run as
//   node tests/replay_viewer_test.js
"use strict";
const assert = require("node:assert/strict");
const path = require("node:path");
const { ReplayModel } = require(path.join(__dirname, "..", "viewer", "replay_view.js"));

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
