// Playback controls and file loading (issue #66, docs/operations/replay-demo.md "Playback").
// Node.js built-ins only:  node tests/replay_playback_test.js
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");

const ROOT = path.join(__dirname, "..");
const { ReplaySession, ReplayFileError } = require(path.join(ROOT, "viewer", "replay_view.js"));
const { PlaybackController, SPEEDS, recordedTime, formatOffset } = require(path.join(ROOT, "viewer", "replay_playback.js"));
const FIXTURES = path.join(ROOT, "tests", "fixtures", "replay");
const read = (name) => fs.readFileSync(path.join(FIXTURES, name), "utf8");
const SYNTHETIC = read("synthetic_partial_fill_then_cancel.jsonl");
const STEP = 1000;

// A session showing the synthetic fixture: 13 entries (open, 8 events, 3 checkpoints, closed).
function setup(text) {
  const session = new ReplaySession({});
  session.loadText(text || SYNTHETIC);
  return { session, playback: new PlaybackController(session, { stepMs: STEP }) };
}
const position = (session) => session.model.position();

// Everything a panel shows at the current position.
function views(session) {
  const m = session.model;
  const i = m.position();
  return JSON.stringify({ i, current: m.current(), flow: m.flow(i), book: m.bookAt(i), trades: m.tradesAt(i),
    trade: m.tradeAt(i), related: m.related(i), time: recordedTime(m, i), summary: m.summary() });
}

const tests = [];
const test = (name, body) => tests.push([name, body]);

test("plays one entry per step at 1x, faster or slower with the speed", () => {
  for (const [speed, entriesPerSecond] of [[25, 0.25], [50, 0.5], [100, 1], [200, 2], [800, 8]]) {
    const { session, playback } = setup();
    playback.setSpeed(speed);
    playback.play();
    assert.equal(playback.advance(4000), true);
    assert.equal(position(session), Math.min(4 * entriesPerSecond, 12), speed + "%");
  }
});

test("the same elapsed time gives the same position, however it is split into ticks", () => {
  const splits = [[2500], [1000, 1500], Array(100).fill(25), Array(6250).fill(0.4), [16.667, 16.667, 2466.666], [0.0004, 0.0004, 2499.9992]];
  for (const speed of SPEEDS) {
    const results = splits.map((ticks) => {
      const { session, playback } = setup();
      playback.setSpeed(speed);
      playback.play();
      ticks.forEach((ms) => playback.advance(ms));
      return [position(session), playback.status().progress];
    });
    for (const result of results) assert.deepEqual(result, results[0], "speed " + speed);
  }
});

test("pausing keeps the position, ignores time, and resuming starts a full step", () => {
  const { session, playback } = setup();
  playback.play();
  playback.advance(2600);
  assert.equal(position(session), 2);
  playback.pause();
  assert.equal(playback.advance(10000), false);
  assert.equal(position(session), 2);
  assert.equal(session.model.summary().mode, "paused");
  playback.play();
  playback.advance(999);
  assert.equal(position(session), 2, "the 600 ms before the pause are not carried over");
  playback.advance(1);
  assert.equal(position(session), 3);
});

test("playback stops at the end, and play at the end starts again from the beginning", () => {
  const { session, playback } = setup();
  playback.play();
  assert.equal(playback.advance(60000), true);
  assert.equal(position(session), 12);
  assert.deepEqual([playback.playing, playback.status().atEnd], [false, true]);
  assert.equal(playback.advance(1000), false);
  playback.play();
  assert.deepEqual([position(session), playback.playing], [0, true]);
});

test("restart and scrubbing keep playing; stepping pauses; both clamp at the ends", () => {
  const { session, playback } = setup();
  playback.play();
  playback.advance(5500);
  playback.restart();
  assert.deepEqual([position(session), playback.playing], [0, true]);
  playback.advance(999);
  assert.equal(position(session), 0, "the half step before restart is dropped");
  playback.seek(9);
  playback.advance(1000);
  assert.deepEqual([position(session), playback.playing], [10, true]);
  playback.step(-1);
  assert.deepEqual([position(session), playback.playing], [9, false]);
  playback.seek(99);
  assert.equal(position(session), 12);
  playback.step(1);
  assert.equal(position(session), 12);
  playback.seek(-5);
  playback.step(-1);
  assert.equal(position(session), 0);
});

test("changing speed keeps the progress toward the next step", () => {
  const { session, playback } = setup();
  playback.play();
  playback.advance(500); // half a step at 1x
  playback.setSpeed(200);
  playback.advance(250); // a quarter step of time at 2x: the other half
  assert.equal(position(session), 1);
  assert.throws(() => playback.setSpeed(150), /speed must be one of/);
  assert.throws(() => new PlaybackController(session, { stepMs: 0.5 }), /stepMs/);
});

test("every way of reaching a position shows the same state, including same-time events", () => {
  // Positions 6 and 7 are the two execution reports, recorded at the same timeNs.
  const lines = SYNTHETIC.trim().split("\n").map((line) => JSON.parse(line));
  assert.equal(lines[7].timeNs, lines[8].timeNs);
  for (let i = 0; i <= 12; i++) {
    const direct = setup();
    direct.playback.seek(i);
    const expected = views(direct.session);

    const played = setup(); // played from the start, then paused
    played.playback.play();
    for (let t = 0; t < i; t++) played.playback.advance(STEP);
    played.playback.pause();

    const back = setup(); // from the end, stepping backward
    back.playback.seek(12);
    for (let t = 12; t > i; t--) back.playback.step(-1);

    const restarted = setup(); // played past it, restarted, scrubbed there
    restarted.playback.play();
    restarted.playback.advance(60000);
    restarted.playback.restart();
    restarted.playback.seek(i);
    restarted.playback.pause();

    for (const [name, run] of [["played", played], ["stepped back", back], ["restarted", restarted]]) {
      assert.equal(views(run.session), expected, name + " to " + i);
    }
  }
});

test("playback ignores recorded timing; recorded time is only shown", () => {
  // Stretch the recorded gaps a thousandfold: playback is unchanged.
  const stretched = SYNTHETIC.replace(/"timeNs":(\d+)/g, (_, t) => '"timeNs":' + Number(t) * 1000);
  const a = setup();
  const b = setup(stretched);
  for (const run of [a, b]) {
    run.playback.play();
    run.playback.advance(7000);
  }
  assert.equal(position(a.session), 7);
  assert.equal(position(b.session), 7);
  assert.deepEqual(recordedTime(a.session.model, 7), { timeNs: 2200, offsetNs: 1200, clock: "exchange-clock", exact: true });
  assert.equal(recordedTime(b.session.model, 7).offsetNs, 1200000);
  assert.equal(recordedTime(a.session.model, 6).offsetNs, recordedTime(a.session.model, 7).offsetNs, "same-time events");
  assert.equal(recordedTime(a.session.model, 0), null, "a status has no recorded time");
  assert.equal(formatOffset(-1200, true), "-1.200 µs");
  assert.equal(formatOffset(1200, true), "+1.200 µs");
  assert.equal(formatOffset(1797129651728763346 - 1797129651728731888, false), "≈ +31.5 µs");
});

test("recorded time is measured within one clock domain and one run", () => {
  // Give the matching engine its own clock: its offsets start from its own first event.
  const lines = read("synthetic_gateway_hops.jsonl").trim().split("\n").map((line) => JSON.parse(line));
  lines[0].clocks.push({ id: "engine-clock", at: "matching-engine", source: "synthetic", unit: "ns" });
  lines[0].observers[1].clock = "engine-clock";
  const { session } = setup(lines.map((line) => JSON.stringify(line)).join("\n"));
  const m = session.model;
  // History: 0 open, 1 gw NewOrder (1000), 2 engine NewOrder (1010), 3 engine Accepted (1020), ...
  assert.deepEqual([recordedTime(m, 1).clock, recordedTime(m, 1).offsetNs], ["exchange-clock", 0]);
  assert.deepEqual([recordedTime(m, 2).clock, recordedTime(m, 2).offsetNs], ["engine-clock", 0]);
  assert.deepEqual([recordedTime(m, 3).clock, recordedTime(m, 3).offsetNs], ["engine-clock", 10]);
  assert.deepEqual([recordedTime(m, 5).clock, recordedTime(m, 5).offsetNs], ["exchange-clock", 30]);
});

test("recorded offsets restart with each run", () => {
  // A relay recording of two exchange runs (no header): the second run's
  // offsets count from its own first event, not the first run's.
  const body = SYNTHETIC.trim().split("\n").slice(1).map((line) => JSON.parse(line));
  const second = body.map((line) => Object.assign({}, line, line.epoch !== undefined ? { epoch: 2 } : {},
    typeof line.timeNs === "number" ? { timeNs: line.timeNs + 50000 } : {}));
  const { session } = setup(body.concat(second).map((line) => JSON.stringify(line)).join("\n"));
  const m = session.model;
  assert.equal(m.history.length, 26);
  assert.deepEqual([recordedTime(m, 1).offsetNs, recordedTime(m, 14).offsetNs, recordedTime(m, 20).offsetNs], [0, 0, 1200]);
});

test("duplicates are counted per observer", () => {
  const lines = read("synthetic_gateway_hops.jsonl").trim().split("\n").slice(1).map((line) => JSON.parse(line));
  const session = new ReplaySession({});
  session.attach({ close() {} });
  for (const line of lines.slice(0, 4)) session.model.add(line); // open, gateway seq 1, engine seq 1, engine seq 2
  assert.equal(session.model.add(lines[2]), false, "the engine's seq 1 again");
  assert.equal(session.model.add(lines[1]), false, "the gateway's seq 1 again");
  assert.deepEqual([session.model.duplicates, session.model.history.length], [2, 4]);
});

test("on a live stream: play freezes the view, plays the buffer, then returns to live", () => {
  const session = new ReplaySession({});
  session.attach({ close() {} });
  const lines = SYNTHETIC.trim().split("\n").slice(1).map((line) => JSON.parse(line)); // no header, as streamed
  lines.slice(0, 5).forEach((line) => session.model.add(line));
  const playback = new PlaybackController(session, { stepMs: STEP });
  playback.play(); // at the live edge: nothing to replay
  assert.deepEqual([playback.playing, session.model.live], [false, true]);
  playback.pause(); // frozen at the newest entry; Play follows the stream again
  assert.equal(session.model.live, false);
  playback.play();
  assert.deepEqual([playback.playing, session.model.live], [false, true]);
  playback.seek(1);
  playback.play();
  assert.equal(session.model.live, false);
  lines.slice(5, 7).forEach((line) => session.model.add(line)); // arrives while playing
  assert.equal(position(session), 1, "new lines do not move a playing view");
  playback.advance(60000);
  assert.deepEqual([session.model.live, playback.playing, position(session)], [true, false, 6]);
});

test("a file that breaks the contract is refused with its line, code and a hint", () => {
  const { session } = setup();
  const before = session.model;
  const cases = [
    ["not json\n", "not-json", 1, /one JSON object per line/],
    [SYNTHETIC.replace('"fillQuantity":4,', ""), "missing-field", 8, /breaks the replay trace contract/],
    [SYNTHETIC.replace('"formatVersion":1', '"formatVersion":3'), "unsupported-version", 1, /re-export|Re-export/],
    ['{"type":"recording","format":"hft-exchange-replay-jsonl","formatVersion":"0.1-provisional"}\n', "unsupported-version", 1,
      /provisional recording.*Re-export it with scripts\/replay_package.py/],
    ["\n\n", "missing-header", 0, /The file is empty/],
  ];
  for (const [text, code, line, message] of cases) {
    let error;
    assert.throws(() => session.loadText(text), (e) => (error = e) instanceof ReplayFileError);
    assert.deepEqual([error.code, error.line], [code, line]);
    assert.match(error.message, message);
    assert.equal(session.model, before, "the view is unchanged");
  }
});

test("every synthetic fixture loads whole, including two observers' own seq numbers", () => {
  for (const name of fs.readdirSync(FIXTURES).filter((n) => n.endsWith(".jsonl"))) {
    const text = read(name);
    const session = new ReplaySession({});
    session.loadText(text);
    const m = session.model;
    assert.equal(m.history.length, text.trim().split("\n").length - 1, name + ": every line but the header");
    assert.deepEqual([m.duplicates, m.sequenceBreaks, m.missed], [0, 0, 0], name);
  }
});

test("headerless streams load, and a stored file is never trimmed", () => {
  const session = new ReplaySession({ capacity: 10 });
  const stream = SYNTHETIC.trim().split("\n").slice(1).join("\n"); // a relay recording has no header
  session.loadText(stream);
  assert.equal(session.model.history.length, 13);
  assert.equal(session.model.trimmed, 0, "13 entries with a 10-entry live cap");
  assert.equal(session.model.header, undefined);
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
