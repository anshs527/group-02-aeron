// Replay trace contract checks (issue #64, docs/architecture/replay-format.md), viewer side.
// Runs every case in tests/fixtures/replay/conformance.json through
// viewer/replay_contract.js. tests/replay_contract_test.py runs the same cases
// through the producer's validator, so the two must agree on every code and line.
// Node.js built-ins only:  node tests/replay_contract_test.js
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const { execFileSync, spawnSync } = require("node:child_process");

const ROOT = path.join(__dirname, "..");
const FIXTURES = path.join(ROOT, "tests", "fixtures", "replay");
const CONTRACT = path.join(ROOT, "viewer", "replay_contract.js");
const { validate, FORMAT, FORMAT_VERSION } = require(CONTRACT);
const read = (file) => fs.readFileSync(file, "utf8");
const SYNTHETIC = path.join(FIXTURES, "synthetic_partial_fill_then_cancel.jsonl");

// The same edit operations as tests/replay_contract_test.py.
function walk(value, dotted) {
  const parts = dotted.split(".");
  for (const part of parts.slice(0, -1)) value = Array.isArray(value) ? value[Number(part)] : value[part];
  const last = parts[parts.length - 1];
  return [value, Array.isArray(value) ? Number(last) : last];
}

function apply(text, ops) {
  const lines = text.split("\n");
  if (lines.length && lines[lines.length - 1] === "") lines.pop();
  let newline = "\n";
  for (const op of ops) {
    const i = (op.line || 0) - 1;
    if (op.op === "set" || op.op === "delete") {
      const item = JSON.parse(lines[i]);
      const [container, key] = walk(item, op.path);
      if (op.op === "delete") {
        if (Array.isArray(container)) container.splice(key, 1);
        else delete container[key];
      } else {
        container[key] = op.value;
      }
      lines[i] = JSON.stringify(item);
    } else if (op.op === "replaceLine") {
      lines[i] = op.text;
    } else if (op.op === "replaceText") {
      assert.equal(lines[i].split(op.from).length, 2, JSON.stringify(op));
      lines[i] = lines[i].replace(op.from, op.to);
    } else if (op.op === "insertBefore") {
      lines.splice(i, 0, op.text);
    } else if (op.op === "copyLine") {
      lines.splice(op.before - 1, 0, lines[i]);
    } else if (op.op === "removeLine") {
      lines.splice(i, 1);
    } else if (op.op === "swapLines") {
      [lines[op.a - 1], lines[op.b - 1]] = [lines[op.b - 1], lines[op.a - 1]];
    } else if (op.op === "append") {
      lines.push(op.text);
    } else if (op.op === "text") {
      return op.text;
    } else if (op.op === "crlf") {
      newline = "\r\n";
    } else {
      throw new Error("unknown op " + op.op);
    }
  }
  return lines.join(newline) + newline;
}

const tests = [];
const test = (name, body) => tests.push([name, body]);

test("every conformance case gives the expected result", () => {
  const doc = JSON.parse(read(path.join(FIXTURES, "conformance.json")));
  assert.ok(doc.cases.length > 80);
  const failures = [];
  for (const c of doc.cases) {
    const base = read(path.join(FIXTURES, c.base || doc.base));
    const result = validate(apply(base, c.ops), { requireHeader: c.requireHeader !== false });
    if (c.expect.ok) {
      if (!result.ok) failures.push(c.name + ": rejected: " + result.error.message);
    } else if (result.ok) {
      failures.push(c.name + ": accepted an invalid trace");
    } else if (result.error.code !== c.expect.code || result.error.line !== c.expect.line) {
      failures.push(c.name + ": got " + result.error.code + " at line " + result.error.line + " (" + result.error.message + ")");
    }
  }
  assert.deepEqual(failures, []);
});

test("the synthetic fixture is labelled, valid and links both execution reports", () => {
  const result = validate(read(SYNTHETIC));
  assert.ok(result.ok, result.error && result.error.message);
  assert.equal(result.header.format, FORMAT);
  assert.equal(result.header.formatVersion, FORMAT_VERSION);
  assert.equal(result.header.run.origin, "synthetic");
  assert.match(result.header.run.description, /SYNTHETIC/);
  const trade = result.header.correlation.trades[0];
  assert.deepEqual([trade.maker.seq, trade.taker.seq], [5, 6]);
  const events = result.items.filter((item) => item.seq !== undefined);
  assert.equal(events[4].timeNs, events[5].timeNs, "a same-time pair, ordered by seq");
});

test("every synthetic fixture is valid here too, including the Python-derived correlation", () => {
  // The fixtures' connections and correlation were written by the Python
  // derive(); accepting them means this validator derives the same facts.
  const names = fs.readdirSync(FIXTURES).filter((name) => name.endsWith(".jsonl")).sort();
  assert.deepEqual(names, ["synthetic_gateway_hops.jsonl", "synthetic_md_gap_recovery.jsonl", "synthetic_partial_fill_then_cancel.jsonl", "synthetic_replace_and_rejects.jsonl"]);
  for (const name of names) {
    const result = validate(read(path.join(FIXTURES, name)));
    assert.ok(result.ok, name + ": " + (result.error && result.error.message));
    assert.equal(result.header.run.origin, "synthetic");
  }
});

test("the bundled capture satisfies the contract", () => {
  const result = validate(read(path.join(ROOT, "viewer", "recordings", "partial_fill_then_cancel.jsonl")));
  assert.ok(result.ok, result.error && result.error.message);
  assert.equal(result.header.run.origin, "captured");
});

test("validation leaves the parsed lines unchanged", () => {
  const text = read(SYNTHETIC);
  const result = validate(text);
  const lines = text.trim().split("\n").map((line) => JSON.parse(line));
  assert.deepEqual(result.items, lines);
});

test("errors name the line, the field and the code", () => {
  const text = apply(read(SYNTHETIC), [{ op: "delete", line: 8, path: "fillQuantity" }]);
  const result = validate(text);
  assert.equal(result.ok, false);
  assert.equal(result.error.message, "line 8: OrderExecuted is missing fillQuantity [missing-field]");
});

test("the command line reports OK and the first problem", () => {
  const out = execFileSync(process.execPath, [CONTRACT, SYNTHETIC], { encoding: "utf8" });
  assert.match(out, /^REPLAY CONTRACT OK .* runs=1 events=8\n$/);
  const tmp = fs.mkdtempSync(path.join(require("node:os").tmpdir(), "replay-contract-"));
  try {
    const bad = path.join(tmp, "bad.jsonl");
    fs.writeFileSync(bad, '{"type":"status","state":"open","epoch":1}\n');
    const run = spawnSync(process.execPath, [CONTRACT, bad], { encoding: "utf8" });
    assert.equal(run.status, 1);
    assert.match(run.stderr, /REPLAY CONTRACT INVALID .*\[missing-header\]/);
    assert.equal(spawnSync(process.execPath, [CONTRACT, bad, "--no-header"]).status, 0);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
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
