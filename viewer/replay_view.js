// Replay view model (issue #72, docs/operations/live-replay.md). Shared by live streaming
// and offline stored-replay files, so both paths interpret events the same way.
// Plain script (no modules): the viewer must work when opened from file://.
(function (root) {
  "use strict";

  // The replay contract (issue #64): a <script> before this one in the page,
  // require() under Node.
  const Contract = root.ReplayContract || (typeof require !== "undefined" ? require("./replay_contract.js") : undefined);

  class ReplayModel {
    constructor(options) {
      this.capacity = (options && options.capacity) || 5000;
      this.history = []; // newest last; bounded by capacity
      this.live = true; // follow the newest entry
      this.cursor = -1; // index into history when paused
      this.trimmed = 0; // entries dropped from the front of the history
      this.missed = 0; // events the exchange tap or relay reported missing
      this.sequenceBreaks = 0; // seq jumps with no gap report (should stay 0)
      this.duplicates = 0; // repeated seq, ignored
      this.invalid = 0; // live messages that were not JSON objects
      this.writer = "unknown"; // last writer status from the reader
      this.connection = "offline";
      // Last seq per observer: each observer numbers its own events (a trace
      // with a gateway tap and an engine tap has two seq 1s, docs/architecture/replay-format.md).
      this.lastSeqs = new Map();
      this.restarts = 0;
      this.epoch = undefined; // writer epoch of the current run, when lines carry it
    }

    // One parsed replay line. Returns true if it was added to the history.
    add(item) {
      if (!item || typeof item !== "object") return false;
      if (item.type === "header") {
        // Trace header (docs/architecture/replay-format.md): run metadata, not an event.
        this.header = item;
        return false;
      }
      const opening = item.type === "status" && item.state === "open";
      if (!opening && item.epoch !== undefined && this.epoch !== undefined && item.epoch !== this.epoch) {
        // Records, tap gaps and statuses carry the writer epoch. A new one means
        // the exchange restarted and seq began again at 1, even when the "open"
        // status was lost (for example in a relay gap on reconnect). Lines
        // without an epoch (older files) rely on the "open" status alone.
        this.restarts++;
        this.lastSeqs.clear();
        if (item.type !== "status") this.writer = "open";
      }
      if (item.epoch !== undefined) this.epoch = item.epoch;
      if (item.type === "status") {
        if (opening) {
          if (this.writer !== "unknown" && this.writer !== "waiting") this.restarts++;
          // A (re)opened tap numbers its records from 1 again; a reader that
          // starts from the latest record begins mid-sequence, which is fine.
          this.lastSeqs.clear();
        }
        this.writer = item.state;
        return this.push(item);
      }
      if (item.type === "gap") {
        this.missed += item.missed || 0;
        if (item.toSeq !== undefined) this.lastSeqs.set(item.observer || "", Math.max(this.lastSeqOf(item), item.toSeq));
        return this.push(item);
      }
      if (typeof item.seq === "number") {
        const last = this.lastSeqOf(item);
        if (item.seq <= last) {
          this.duplicates++;
          return false;
        }
        if (last !== 0 && item.seq !== last + 1) this.sequenceBreaks++;
        this.lastSeqs.set(item.observer || "", item.seq);
      }
      return this.push(item);
    }

    lastSeqOf(item) {
      return this.lastSeqs.get(item.observer || "") || 0;
    }

    // The last seq of the trace's only (unnamed) observer, as most traces have.
    get lastSeq() {
      return this.lastSeqs.get("") || 0;
    }

    push(item) {
      this.history.push(item);
      if (this.history.length > this.capacity) {
        this.history.shift();
        this.trimmed++;
        if (!this.live) this.cursor = Math.max(0, this.cursor - 1);
      }
      return true;
    }

    // Lines already parsed and validated (ReplaySession.loadText).
    loadItems(items) {
      let added = 0;
      for (const item of items) if (this.add(item)) added++;
      return added;
    }

    // Offline: a stored replay, one JSON object per line. Throws on a bad line.
    // Parses only; ReplaySession.loadText also validates against the contract.
    loadText(text) {
      const lines = text.split(/\r?\n/);
      let added = 0;
      for (let i = 0; i < lines.length; i++) {
        const line = lines[i].trim();
        if (!line) continue;
        let item;
        try {
          item = JSON.parse(line);
        } catch (error) {
          throw new Error("line " + (i + 1) + ": not JSON");
        }
        if (this.add(item)) added++;
      }
      return added;
    }

    pause() {
      if (this.live) {
        this.live = false;
        this.cursor = this.history.length - 1;
      }
    }

    goLive() {
      this.live = true;
      this.cursor = -1;
    }

    // Moves the paused cursor by delta entries (negative rewinds).
    step(delta) {
      this.pause();
      this.seek(this.cursor + delta);
    }

    seek(index) {
      this.pause();
      this.cursor = Math.min(Math.max(index, 0), this.history.length - 1);
    }

    position() {
      return this.live ? this.history.length - 1 : this.cursor;
    }

    current() {
      const index = this.position();
      return index >= 0 ? this.history[index] : undefined;
    }

    // Entries up to the current position, newest last, at most `limit`.
    visible(limit) {
      const end = this.position() + 1;
      return this.history.slice(Math.max(0, end - limit), end);
    }

    // Lines for a stored replay of what is buffered (records, gaps, statuses).
    toText() {
      const items = this.header ? [this.header].concat(this.history) : this.history;
      return items.map((item) => JSON.stringify(item)).join("\n") + "\n";
    }

    // ---- Presentation views (issue #70, docs/operations/replay-demo.md). Each takes a
    // history index (default: the current position). flow, bookAt and tradeAt
    // look only at entries up to it, so seeking backward or forward gives the
    // same answer as stepping there; participants and related deliberately
    // scan the whole run. Lookups stay within one exchange run (from its
    // "open" status), because order and trade IDs restart with each run.

    runStart(index) {
      // One pass per history change, shared by every lookup until the next
      // change: the timeline asks for each visible row on every redraw.
      const stamp = this.history.length + ":" + this.trimmed;
      if (!this.runStarts || this.runStarts.stamp !== stamp) {
        const starts = new Array(this.history.length);
        let start = 0;
        let epoch;
        this.history.forEach((item, i) => {
          if ((item.type === "status" && item.state === "open") ||
            (item.epoch !== undefined && epoch !== undefined && item.epoch !== epoch)) start = i;
          if (item.epoch !== undefined) epoch = item.epoch;
          starts[i] = start;
        });
        this.runStarts = { stamp, starts };
      }
      return index >= 0 && index < this.history.length ? this.runStarts.starts[index] : 0;
    }

    at(index) {
      return index === undefined ? this.position() : index;
    }

    // Display name for a client route: the header's client participant, else "Client N".
    participantName(route) {
      const named = this.header && (this.header.participants || []).find((p) => p.kind === "client" && p.route === route);
      return named ? named.name : "Client " + route;
    }

    // Client routes observed in the current run, in order of first appearance.
    participants(index) {
      const end = this.at(index);
      const start = this.runStart(Math.max(end, 0));
      const seen = [];
      const note = (route) => {
        if (typeof route === "number" && !seen.includes(route)) seen.push(route);
      };
      // Whole run, not just up to the position, so the diagram does not jump.
      for (let i = start; i < this.history.length; i++) {
        const item = this.history[i];
        if (this.runStart(i) !== start) break;
        note(item.from);
        note(item.to);
      }
      return seen.map((route) => ({ route, name: this.participantName(route) }));
    }

    // The hop shown on the diagram: a command into the exchange or a reply out.
    flow(index) {
      const item = this.history[this.at(index)];
      if (!item || item.type) return null;
      if (typeof item.from === "number") return { from: item.from, to: "exchange", msg: item.msg, seq: item.seq };
      if (typeof item.to === "number") return { from: "exchange", to: item.to, msg: item.msg, seq: item.seq };
      return null;
    }

    // Book from the newest verified checkpoint at or before the position
    // (issue #68). The recording's only book evidence is checkpoints: the
    // exchange's own book, confirmed after a fixture step. No intermediate state
    // is derived from messages. Records after the checkpoint are listed in
    // `pending` as not yet reflected. null when the run has no checkpoint yet.
    bookAt(index) {
      const end = this.at(index);
      const start = this.runStart(Math.max(end, 0));
      const pending = [];
      for (let i = end; i >= start; i--) {
        const item = this.history[i];
        if (item.type === "checkpoint") {
          const levels = { Buy: new Map(), Sell: new Map() };
          for (const order of item.resting) {
            const side = levels[order.side];
            const level = side.get(order.priceTicks) || { priceTicks: order.priceTicks, quantity: 0, orders: [] };
            level.quantity += order.leavesQuantity;
            level.orders.push(order); // in the checkpoint's priority order
            side.set(order.priceTicks, level);
          }
          const sorted = (side, better) => [...levels[side].values()].sort(better);
          return {
            step: item.step,
            afterSeq: item.afterSeq,
            source: item.source,
            index: i,
            pendingRecords: pending.length,
            pending: pending.reverse(), // oldest first
            bids: sorted("Buy", (a, b) => b.priceTicks - a.priceTicks), // best (highest) first
            asks: sorted("Sell", (a, b) => a.priceTicks - b.priceTicks), // best (lowest) first
            orders: item.resting,
          };
        }
        if (typeof item.seq === "number") pending.push({ seq: item.seq, msg: item.msg });
      }
      return null;
    }

    // Every trade in the run up to the position, in the order it was first
    // reported (issue #68). A trade is reported twice, once to each side, so
    // reports are grouped by tradeId: one entry per trade, never one per
    // report. A report repeated exactly (same recipient, order and trade) is
    // counted once and noted in `duplicates`.
    tradesAt(index) {
      const end = this.at(index);
      const start = this.runStart(Math.max(end, 0));
      const trades = new Map();
      for (let i = start; i <= end; i++) {
        const item = this.history[i];
        if (item.msg !== "OrderExecuted") continue;
        let trade = trades.get(item.tradeId);
        if (!trade) {
          trade = { tradeId: item.tradeId, reports: [], keys: new Set(), duplicates: 0, lastIndex: i };
          trades.set(item.tradeId, trade);
        }
        const key = JSON.stringify([item.to, item.clientId, item.clientOrderId, item.orderId,
          item.liquidity, item.side, item.fillPriceTicks, item.fillQuantity, item.leavesQuantity]);
        if (trade.keys.has(key)) {
          trade.duplicates++;
          continue;
        }
        trade.keys.add(key);
        trade.lastIndex = i;
        trade.reports.push(item);
      }
      return [...trades.values()].map((trade) => {
        const reports = trade.reports;
        const side = (liquidity) => {
          const r = reports.find((report) => report.liquidity === liquidity);
          return r ? { seq: r.seq, clientId: r.clientId, orderId: r.orderId, side: r.side, leavesQuantity: r.leavesQuantity } : null;
        };
        const maker = side("Maker");
        const taker = side("Taker");
        const complete = reports.length === 2 && maker !== null && taker !== null;
        return {
          tradeId: trade.tradeId,
          priceTicks: reports[0].fillPriceTicks,
          quantity: reports[0].fillQuantity,
          maker,
          taker,
          reports: reports.map((r) => ({ seq: r.seq, clientId: r.clientId, orderId: r.orderId, side: r.side, liquidity: r.liquidity })),
          complete,
          consistent: new Set(reports.map((r) => r.fillPriceTicks)).size === 1 &&
            new Set(reports.map((r) => r.fillQuantity)).size === 1 && (reports.length === 1 || (complete && maker.side !== taker.side)),
          duplicates: trade.duplicates,
          lastIndex: trade.lastIndex,
        };
      });
    }

    // The trade whose newest report is at or before the position, or null
    // before the first fill.
    tradeAt(index) {
      const trades = this.tradesAt(index);
      if (!trades.length) return null;
      return trades.reduce((latest, trade) => (trade.lastIndex > latest.lastIndex ? trade : latest));
    }

    // History indices in the selected order's lifecycle: its command, replies,
    // fills, and the cancels and replaces aimed at it (with their rejects),
    // following the contract's linking (docs/architecture/replay-format.md section 8).
    // Searches the whole run so a presenter can see where the order goes next.
    related(index) {
      const at = this.at(index);
      const selected = this.history[at];
      if (!selected || selected.type) return [];
      const { lives } = this.lifecycles(at);
      const life = lives.get(at);
      const members = [];
      for (const [i, other] of lives) if (other === life) members.push(i);
      return members.sort((a, b) => a - b);
    }

    // Lifecycles of the run holding `index`: {lives: Map(history index ->
    // lifecycle id)}. Assigned in order, per observer, because client order
    // IDs are client-scoped and may be reused after a reject:
    // - a NewOrder starts a new lifecycle for (clientId, clientOrderId);
    // - a cancel or replace joins its target (origClientOrderId), and its own
    //   ID then names that lifecycle too;
    // - replies join by orderId, else by the client order ID they name;
    // - an InvalidCommand has no IDs and stands alone.
    // Observers see the same messages, so lifecycles sharing an exchange
    // orderId (unique within a run) are one order.
    lifecycles(index) {
      const stamp = this.history.length + ":" + this.trimmed;
      if (!this.lifeCache || this.lifeCache.stamp !== stamp) this.lifeCache = { stamp, runs: new Map() };
      const start = this.runStart(index);
      if (this.lifeCache.runs.has(start)) return this.lifeCache.runs.get(start);
      const parent = [];
      const find = (x) => (parent[x] === x ? x : (parent[x] = find(parent[x])));
      const union = (a, b) => { parent[find(a)] = find(b); };
      const fresh = () => { parent.push(parent.length); return parent.length - 1; };
      const perObserver = new Map(); // observer -> {keys: Map("c:k" -> life), orders: Map(orderId -> life)}
      const byOrder = new Map(); // orderId -> life, across observers
      const lives = new Map();
      for (let i = start; i < this.history.length; i++) {
        const item = this.history[i];
        if (this.runStart(i) !== start) break;
        if (item.type || typeof item.msg !== "string") continue;
        const observer = item.observer === undefined ? "" : String(item.observer);
        if (!perObserver.has(observer)) perObserver.set(observer, { keys: new Map(), orders: new Map() });
        const { keys, orders } = perObserver.get(observer);
        const key = (id) => (id === undefined ? undefined : item.clientId + ":" + id);
        const known = (id) => (id === undefined ? undefined : keys.get(key(id)));
        let life;
        switch (item.msg) {
          case "NewOrder":
            life = fresh();
            break;
          case "CancelOrder":
          case "ReplaceOrder":
            life = known(item.origClientOrderId);
            if (life === undefined) life = fresh(); // a target never seen: its own lifecycle
            break;
          case "InvalidCommand":
            life = fresh();
            break;
          default: // replies
            life = item.orderId !== undefined ? orders.get(item.orderId) : undefined;
            for (const id of [item.clientOrderId, item.cancelClientOrderId, item.replaceClientOrderId, item.origClientOrderId]) {
              if (life === undefined) life = known(id);
            }
            if (life === undefined) life = fresh();
        }
        // Its client order ID now names its lifecycle: a cancel's or replace's
        // own ID too, so the reject of that request finds it. (Replies naming
        // cancelClientOrderId or replaceClientOrderId always carry an orderId.)
        if (item.clientOrderId !== undefined) keys.set(key(item.clientOrderId), life);
        if (item.orderId !== undefined) {
          orders.set(item.orderId, life);
          if (byOrder.has(item.orderId)) union(life, byOrder.get(item.orderId));
          else byOrder.set(item.orderId, life);
        }
        lives.set(i, life);
      }
      for (const [i, life] of lives) lives.set(i, find(life));
      const result = { lives };
      this.lifeCache.runs.set(start, result);
      return result;
    }

    // Problems a viewer must show rather than hide.
    warnings() {
      const out = [];
      if (this.connection === "disconnected") out.push("Disconnected from the live stream; retrying");
      if (this.writer === "exited") out.push("Exchange exited without closing the tap");
      if (this.writer === "closed") out.push("Exchange closed the tap");
      if (this.writer === "replaced") out.push("Exchange restarted; a new tap replaced this one");
      if (this.missed > 0) out.push(this.missed + " events missed (overwritten before they were read)");
      if (this.sequenceBreaks > 0) out.push(this.sequenceBreaks + " unexplained sequence breaks");
      if (this.invalid > 0) out.push(this.invalid + " unreadable live messages");
      if (this.trimmed > 0) out.push(this.trimmed + " oldest entries trimmed from history");
      return out;
    }

    summary() {
      return {
        mode: this.live ? "live" : "paused",
        connection: this.connection,
        writer: this.writer,
        entries: this.history.length,
        position: this.position(),
        missed: this.missed,
        trimmed: this.trimmed,
        duplicates: this.duplicates,
        invalid: this.invalid,
        sequenceBreaks: this.sequenceBreaks,
        restarts: this.restarts,
      };
    }
  }

  // What to do about each contract error (docs/architecture/replay-format.md section 9),
  // shown with the error so the person loading the file knows the next step.
  const HINTS = {
    "not-json": "Open a replay .jsonl file: one JSON object per line.",
    "not-object": "Open a replay .jsonl file: one JSON object per line.",
    "non-integer-number": "Prices, quantities and identifiers are integers; the producer wrote a fraction or exponent.",
    "missing-header": "The file is empty.",
    "misplaced-header": "A trace has one header, on its first line; were two files joined?",
    "unsupported-format": "This is not an exchange replay trace.",
    "unsupported-version": "Re-export it with scripts/replay_package.py (docs/operations/replay-demo.md); this viewer reads format versions 1 and 2.",
  };
  const DEFAULT_HINT = "The file breaks the replay trace contract (docs/architecture/replay-format.md); fix the producer or re-export it.";

  // A replay file that cannot be shown: the contract's first error, plus a hint.
  class ReplayFileError extends Error {
    constructor(error) {
      const hint = HINTS[error.code] || DEFAULT_HINT;
      super(error.message + " " + hint);
      this.name = "ReplayFileError";
      this.code = error.code;
      this.line = error.line;
      this.hint = hint;
    }
  }

  // Validates a stored replay against the contract. A header on the first line
  // is always checked, as a trace; a file without one (a live relay recording,
  // or raw reader output) is checked as a headerless stream. Returns the parsed
  // lines; throws a ReplayFileError for the first problem.
  function validateReplay(text) {
    if (!Contract) throw new Error("replay_contract.js is not loaded");
    const result = Contract.validate(text, { requireHeader: false });
    if (!result.ok) throw new ReplayFileError(result.error);
    return result.items;
  }

  // What the page shows: one model, plus the live stream when there is one.
  // Opening a file validates and parses it into a fresh model first; only if
  // that succeeds is the stream closed and the model replaced. A bad file
  // changes nothing.
  class ReplaySession {
    constructor(options) {
      this.options = options || {};
      this.model = new ReplayModel(this.options);
      this.source = null;
      this.selection = null;
    }

    // The selected event (issue #67): shared viewer state that the diagram's
    // dots, and the inspector, read and set. Held by reference, so trimming
    // the live history never makes it point at another entry. null when
    // nothing is selected (the inspector then follows the playback position).
    select(index) {
      const item = this.model.history[index];
      this.selection = item === undefined ? null : item;
    }

    clearSelection() {
      this.selection = null;
    }

    // {index, item} of the selection, or null if none, if it was trimmed away,
    // or once playback has moved off it (selecting is done where playback is
    // paused; moving on returns the inspector to the playback position).
    selected() {
      if (!this.selection) return null;
      const index = this.model.history.indexOf(this.selection);
      if (index < 0 || index !== this.model.position()) {
        this.selection = null;
        return null;
      }
      return { index, item: this.selection };
    }

    // Live stream (an EventSource or anything with close()).
    attach(source) {
      this.source = source;
      this.model.connection = "connecting";
    }

    // Offline playback of a stored replay. Throws a ReplayFileError on a file
    // that breaks the contract, leaving the current model and stream untouched.
    // A stored file is shown whole: the live history cap does not trim it.
    loadText(text) {
      const items = validateReplay(text);
      const capacity = Math.max(this.options.capacity || 5000, items.length);
      const next = new ReplayModel(Object.assign({}, this.options, { capacity }));
      next.loadItems(items);
      if (this.source) {
        this.source.close();
        this.source = null;
      }
      next.connection = "offline";
      next.pause();
      next.seek(0);
      this.model = next;
      this.selection = null; // it belonged to the previous file
      return next;
    }
  }

  root.ReplayModel = ReplayModel;
  root.ReplaySession = ReplaySession;
  root.ReplayFileError = ReplayFileError;
  if (typeof module !== "undefined" && module.exports) module.exports = { ReplayModel, ReplaySession, ReplayFileError, validateReplay };
})(typeof window !== "undefined" ? window : globalThis);
