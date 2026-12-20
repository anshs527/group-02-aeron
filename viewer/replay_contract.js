// Exchange replay trace contract, format version 1 (issue #64,
// docs/architecture/replay-format.md). The viewer uses this file; producers use its Python
// twin, scripts/replay_contract.py. Both return the same error code and line
// for every case in tests/fixtures/replay/conformance.json.
// Plain script (no modules): the viewer must work when opened from file://.
(function (root) {
  "use strict";

  const FORMAT = "hft-exchange-replay";
  const FORMAT_VERSION = 1; // exchange traces: what producers of order flow write
  const MD_FORMAT_VERSION = 2; // adds market-data lines (section 11); a reader accepts both
  const SUPPORTED_VERSIONS = [FORMAT_VERSION, MD_FORMAT_VERSION];
  const MAX_SAFE = Number.MAX_SAFE_INTEGER; // 2^53 - 1: identifiers, prices, quantities
  const MAX_U64 = 2 ** 64; // epoch and timeNs: 2^64 - 1 is not a double, so JS checks this bound approximately
  const ID32_MAX = 4294967294;

  const ENUMS = {
    Side: ["Buy", "Sell"],
    RequestType: ["NewOrder", "CancelOrder", "ReplaceOrder"],
    RejectReason: ["MalformedMessage", "UnsupportedVersion", "UnknownClient", "UnknownSymbol", "InvalidSide",
      "InvalidPrice", "InvalidQuantity", "DuplicateClientOrderId", "UnknownOrder", "OrderAlreadyDone",
      "Throttled", "InternalError"],
    Liquidity: ["Maker", "Taker"],
    QueuePriority: ["Retained", "Lost"],
  };
  // [field, type, optional]. Types: id32, id64, price, qty, qty0, or an ENUMS name.
  const COMMANDS = {
    NewOrder: [["clientId", "id32"], ["clientOrderId", "id64"], ["symbolId", "id32"], ["side", "Side"],
      ["priceTicks", "price"], ["quantity", "qty"]],
    CancelOrder: [["clientId", "id32"], ["clientOrderId", "id64"], ["origClientOrderId", "id64"], ["symbolId", "id32"]],
    ReplaceOrder: [["clientId", "id32"], ["clientOrderId", "id64"], ["origClientOrderId", "id64"], ["symbolId", "id32"],
      ["priceTicks", "price"], ["quantity", "qty"]],
    InvalidCommand: [],
  };
  const REPLIES = {
    OrderAccepted: [["clientId", "id32"], ["clientOrderId", "id64"], ["orderId", "id64"], ["symbolId", "id32"],
      ["side", "Side"], ["priceTicks", "price"], ["quantity", "qty"]],
    OrderRejected: [["clientId", "id32"], ["clientOrderId", "id64"], ["symbolId", "id32", true],
      ["requestType", "RequestType"], ["rejectReason", "RejectReason"]],
    OrderCancelled: [["clientId", "id32"], ["cancelClientOrderId", "id64"], ["origClientOrderId", "id64"],
      ["orderId", "id64"], ["symbolId", "id32"], ["cancelledQuantity", "qty"]],
    OrderExecuted: [["clientId", "id32"], ["clientOrderId", "id64"], ["orderId", "id64"], ["symbolId", "id32"],
      ["side", "Side"], ["tradeId", "id64"], ["fillPriceTicks", "price"], ["fillQuantity", "qty"],
      ["leavesQuantity", "qty0"], ["liquidity", "Liquidity"]],
    OrderReplaced: [["clientId", "id32"], ["replaceClientOrderId", "id64"], ["origClientOrderId", "id64"],
      ["orderId", "id64"], ["symbolId", "id32"], ["side", "Side"], ["priceTicks", "price"], ["quantity", "qty"],
      ["leavesQuantity", "qty0"], ["priority", "QueuePriority"]],
  };
  const RANGES = { id32: [1, ID32_MAX], id64: [1, MAX_SAFE], price: [1, MAX_SAFE], qty: [1, MAX_SAFE],
    qty0: [0, MAX_SAFE], u64: [0, MAX_U64] };
  const PARTICIPANT_KINDS = ["client", "exchange", "gateway", "matching-engine", "subscriber"];
  const V2_KINDS = ["subscriber"];
  // Version 2: market-data frames (schemas/market_data.xml) as a subscriber received them.
  const MD_MESSAGES = {
    LevelUpdate: ["incremental", [["sessionId", "id64"], ["symbolId", "id32"], ["sequence", "id64"],
      ["updateIndex", "qty0"], ["updateCount", "qty"], ["side", "Side"], ["priceTicks", "price"], ["quantity", "qty0"]]],
    SnapshotBegin: ["snapshot", [["sessionId", "id64"], ["symbolId", "id32"], ["snapshotId", "id64"],
      ["sequence", "qty0"], ["levelCount", "qty0"]]],
    SnapshotLevel: ["snapshot", [["sessionId", "id64"], ["symbolId", "id32"], ["snapshotId", "id64"],
      ["levelIndex", "qty0"], ["side", "Side"], ["priceTicks", "price"], ["quantity", "qty"]]],
    SnapshotEnd: ["snapshot", [["sessionId", "id64"], ["symbolId", "id32"], ["snapshotId", "id64"],
      ["sequence", "qty0"], ["levelCount", "qty0"]]],
  };
  const BOOK_STATES = ["published", "synchronized", "stale", "recovering"];
  const SUBSCRIPTION_STATES = ["joined", "left"];
  const V2_LINE_TYPES = ["md", "book", "subscription"];
  const RUN_ORIGINS = ["captured", "synthetic"];
  const STATUS_STATES = ["open", "closed", "exited", "replaced", "waiting", "relay-input-ended"];
  const ID_PATTERN = /^[A-Za-z0-9][A-Za-z0-9:._-]*$/;
  const UTC_PATTERN = /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z$/;

  class ContractError extends Error {
    constructor(code, line, message) {
      super("line " + line + ": " + message + " [" + code + "]");
      this.code = code;
      this.line = line;
      this.detail = message;
    }
  }
  const fail = (code, line, message) => {
    throw new ContractError(code, line, message);
  };
  const isObject = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
  const show = (v) => (v === undefined ? "nothing" : JSON.stringify(v));

  // JSON.parse cannot tell 4 from 4.0 or 4e0, and the contract allows integers
  // only. So number literals are checked in the source text: outside strings,
  // any number with a fraction or exponent fails the line.
  function hasNonIntegerNumber(text) {
    let inString = false;
    for (let i = 0; i < text.length; i++) {
      const c = text[i];
      if (inString) {
        if (c === "\\") i++;
        else if (c === '"') inString = false;
      } else if (c === '"') {
        inString = true;
      } else if (c === "-" || (c >= "0" && c <= "9")) {
        let j = i + 1;
        while (j < text.length && /[0-9.eE+-]/.test(text[j])) j++;
        if (/[.eE]/.test(text.slice(i, j))) return true;
        i = j - 1;
      }
    }
    return false;
  }

  function integer(value, type, line, where) {
    const [lo, hi] = RANGES[type];
    if (typeof value !== "number" || !Number.isInteger(value)) fail("wrong-type", line, where + " must be an integer, got " + show(value));
    if (value < lo || value > hi) fail("out-of-range", line, where + " must be from " + lo + " to " + hi + ", got " + value);
  }

  function field(item, name, type, line, where, optional) {
    const value = item[name];
    if (value === undefined) {
      if (optional) return;
      fail("missing-field", line, where + " is missing " + name);
    }
    if (ENUMS[type]) {
      if (typeof value !== "string") fail("wrong-type", line, where + "." + name + " must be a string");
      if (!ENUMS[type].includes(value)) fail("unknown-value", line, where + "." + name + " " + show(value) + " is not one of " + ENUMS[type].join(", "));
    } else if (type === "string") {
      if (typeof value !== "string" || value === "") fail("wrong-type", line, where + "." + name + " must be a non-empty string");
    } else if (type === "array") {
      if (!Array.isArray(value)) fail("wrong-type", line, where + "." + name + " must be an array");
    } else if (type === "object") {
      if (!isObject(value)) fail("wrong-type", line, where + "." + name + " must be an object");
    } else {
      integer(value, type, line, where + "." + name);
    }
  }

  function oneOf(value, allowed, line, where) {
    if (!allowed.includes(value)) fail("unknown-value", line, where + " " + show(value) + " is not one of " + allowed.join(", "));
  }

  function uniqueIds(list, line, where) {
    const ids = new Map();
    list.forEach((entry, i) => {
      const at = where + "[" + i + "]";
      if (!isObject(entry)) fail("wrong-type", line, at + " must be an object");
      field(entry, "id", "string", line, at);
      if (!ID_PATTERN.test(entry.id)) fail("unknown-value", line, at + ".id " + show(entry.id) + " has characters outside A-Z a-z 0-9 : . _ -");
      if (ids.has(entry.id)) fail("duplicate-id", line, where + " has two entries with id " + show(entry.id));
      ids.set(entry.id, entry);
    });
    return ids;
  }

  function reference(ids, value, line, where) {
    if (value === undefined) fail("missing-field", line, where + " is missing");
    if (typeof value !== "string") fail("wrong-type", line, where + " must be a string id");
    if (!ids.has(value)) fail("unknown-reference", line, where + " " + show(value) + " is not declared in the header");
    return ids.get(value);
  }

  // ---- Header -------------------------------------------------------------

  function checkHeader(h, line) {
    if (h.format !== FORMAT) fail("unsupported-format", line, "format is " + show(h.format) + ", expected " + show(FORMAT));
    if (typeof h.formatVersion !== "number" || !Number.isInteger(h.formatVersion)) fail("wrong-type", line, "formatVersion must be an integer");
    const version = h.formatVersion;
    if (!SUPPORTED_VERSIONS.includes(version)) fail("unsupported-version", line, "formatVersion " + version + " is not supported; this reader supports " + SUPPORTED_VERSIONS.join(" and "));
    field(h, "run", "object", line, "header");
    field(h.run, "scenario", "string", line, "run");
    field(h.run, "origin", "string", line, "run");
    oneOf(h.run.origin, RUN_ORIGINS, line, "run.origin");
    if (h.run.capturedAt !== undefined && (typeof h.run.capturedAt !== "string" || !UTC_PATTERN.test(h.run.capturedAt))) {
      fail("wrong-type", line, "run.capturedAt must be a UTC time like 2026-01-31T12:00:00Z");
    }

    field(h, "participants", "array", line, "header");
    if (!h.participants.length) fail("missing-field", line, "participants is empty");
    const participants = uniqueIds(h.participants, line, "participants");
    const routes = new Map();
    let exchanges = 0;
    h.participants.forEach((p, i) => {
      const at = "participants[" + i + "]";
      field(p, "kind", "string", line, at);
      oneOf(p.kind, PARTICIPANT_KINDS, line, at + ".kind");
      if (V2_KINDS.includes(p.kind) && version < MD_FORMAT_VERSION) fail("unknown-value", line, at + ".kind " + show(p.kind) + " needs formatVersion " + MD_FORMAT_VERSION);
      field(p, "name", "string", line, at);
      if (p.kind === "exchange") exchanges++;
      if (p.kind === "client") {
        field(p, "route", "id32", line, at);
        field(p, "clientId", "id32", line, at);
        if (routes.has(p.route)) fail("duplicate-id", line, "two clients use route " + p.route);
        routes.set(p.route, p);
      }
      if (p.within !== undefined) {
        if (p.kind !== "gateway" && p.kind !== "matching-engine") fail("header-rule", line, at + ": only a gateway or matching engine can be within another participant");
        if (reference(participants, p.within, line, at + ".within").kind !== "exchange") fail("header-rule", line, at + ".within must name the exchange");
      }
    });
    if (exchanges !== 1) fail("header-rule", line, "participants must include exactly one exchange, found " + exchanges);

    field(h, "clocks", "array", line, "header");
    if (!h.clocks.length) fail("missing-field", line, "clocks is empty");
    const clocks = uniqueIds(h.clocks, line, "clocks");
    h.clocks.forEach((c, i) => {
      const at = "clocks[" + i + "]";
      reference(participants, c.at, line, at + ".at");
      field(c, "source", "string", line, at);
      oneOf(c.unit, ["ns"], line, at + ".unit");
    });

    field(h, "observers", "array", line, "header");
    if (!h.observers.length) fail("missing-field", line, "observers is empty");
    const observers = uniqueIds(h.observers, line, "observers");
    h.observers.forEach((o, i) => {
      const at = "observers[" + i + "]";
      const place = reference(participants, o.at, line, at + ".at");
      const clock = reference(clocks, o.clock, line, at + ".clock");
      if (clock.at !== o.at && clock.at !== place.within) fail("header-rule", line, at + ": clock " + o.clock + " is on " + clock.at + ", not on the observer's host " + o.at);
    });

    field(h, "connections", "array", line, "header");
    h.connections.forEach((c, i) => {
      if (!isObject(c)) fail("wrong-type", line, "connections[" + i + "] must be an object");
    });
    if (h.correlation !== undefined) field(h, "correlation", "object", line, "header");
    return { participants, routes, clocks, observers, version };
  }

  // ---- Body lines ---------------------------------------------------------

  // Checks one event line. Returns where it was observed: {observer, hop}, or
  // nulls when there is no header to resolve participants against.
  function checkEvent(item, line, context) {
    integer(item.seq, "id64", line, "seq");
    if (typeof item.msg !== "string") fail("missing-field", line, "event is missing msg");
    const command = COMMANDS[item.msg];
    const reply = REPLIES[item.msg];
    if (!command && !reply) fail("unknown-message", line, "msg " + show(item.msg) + " is not a known message");
    const where = item.msg;
    const hasFrom = item.from !== undefined;
    const hasTo = item.to !== undefined;
    if (hasFrom === hasTo) fail("direction", line, where + " must have exactly one of from (a command) or to (a reply)");
    if (command && !hasFrom) fail("direction", line, where + " is a command, so it needs from, not to");
    if (reply && !hasTo) fail("direction", line, where + " is a reply, so it needs to, not from");
    const route = hasFrom ? item.from : item.to;
    integer(route, "id32", line, where + "." + (hasFrom ? "from" : "to"));
    for (const [name, type, optional] of command || reply) field(item, name, type, line, where, optional);
    if (item.epoch !== undefined) integer(item.epoch, "u64", line, where + ".epoch");
    if (item.timeNs !== undefined) integer(item.timeNs, "u64", line, where + ".timeNs");
    if (item.resting !== undefined) {
      if (!command) fail("direction", line, where + ".resting is recorded only on commands");
      integer(item.resting, "qty0", line, where + ".resting");
    }
    if (!context.header) return { observer: "", hop: null };
    const client = context.header.routes.get(route);
    if (!client) fail("unknown-reference", line, where + " route " + route + " is not a client in the header");
    if (item.clientId !== undefined && item.clientId !== client.clientId) {
      fail("correlation", line, where + ".clientId " + item.clientId + " is not route " + route + "'s client " + client.clientId);
    }
    const observer = observerOf(item, line, context, where);
    let hop = { from: hasFrom ? client.id : observer.at, to: hasFrom ? observer.at : client.id };
    if (item.hop !== undefined) {
      if (!isObject(item.hop)) fail("wrong-type", line, where + ".hop must be an object");
      reference(context.header.participants, item.hop.from, line, where + ".hop.from");
      reference(context.header.participants, item.hop.to, line, where + ".hop.to");
      if (item.hop.from === item.hop.to) fail("header-rule", line, where + ".hop goes from " + item.hop.from + " to itself");
      hop = { from: item.hop.from, to: item.hop.to };
    }
    // An observer records what arrives at or leaves its own participant.
    if (hasFrom && hop.to !== observer.at) fail("direction", line, where + " is a command observed at " + observer.at + ", so its hop must arrive there");
    if (hasTo && hop.from !== observer.at) fail("direction", line, where + " is a reply observed at " + observer.at + ", so its hop must leave there");
    return { observer: observer.id, hop };
  }

  // Checks one market-data frame line (version 2): {observer, hop, observedAs}.
  function checkMd(item, line, context) {
    integer(item.seq, "id64", line, "md.seq");
    if (typeof item.msg !== "string") fail("missing-field", line, "md is missing msg");
    const spec = Object.prototype.hasOwnProperty.call(MD_MESSAGES, item.msg) ? MD_MESSAGES[item.msg] : undefined;
    if (!spec) fail("unknown-message", line, "md msg " + show(item.msg) + " is not a market-data message");
    const msg = item.msg;
    const [stream, fields] = spec;
    field(item, "stream", "string", line, msg);
    if (item.stream !== stream) fail("unknown-value", line, msg + ".stream must be " + show(stream));
    for (const [name, type] of fields) field(item, name, type, line, msg);
    if (msg === "LevelUpdate" && item.updateIndex >= item.updateCount) fail("out-of-range", line, "LevelUpdate.updateIndex must be below updateCount");
    for (const key of ["epoch", "timeNs"]) if (item[key] !== undefined) integer(item[key], "u64", line, msg + "." + key);
    const header = context.header;
    field(item, "hop", "object", line, msg);
    const source = reference(header.participants, item.hop.from, line, msg + ".hop.from");
    const target = reference(header.participants, item.hop.to, line, msg + ".hop.to");
    if (source.kind !== "exchange" || target.kind !== "subscriber") fail("direction", line, msg + ".hop must go from the exchange to a subscriber");
    const observer = observerOf(item, line, context, msg);
    if (observer.at !== source.id && observer.at !== target.id) fail("direction", line, msg + " is observed at " + observer.at + ", which is neither end of its hop");
    return { observer: observer.id, hop: { from: source.id, to: target.id }, observedAs: observer.at === target.id ? "received" : "sent" };
  }

  // An aggregate book: bids best (highest) first, then asks best (lowest) first, uncrossed.
  function checkLevels(levels, line, where) {
    let bestBid;
    let previous;
    levels.forEach((level, i) => {
      const at = where + ".levels[" + i + "]";
      if (!isObject(level)) fail("wrong-type", line, at + " must be an object");
      field(level, "side", "Side", line, at);
      field(level, "priceTicks", "price", line, at);
      field(level, "quantity", "qty", line, at);
      if (previous) {
        if (previous.side === "Sell" && level.side === "Buy") fail("book", line, where + ": bids come before asks");
        if (previous.side === level.side) {
          const better = level.side === "Buy" ? level.priceTicks < previous.priceTicks : level.priceTicks > previous.priceTicks;
          if (!better) fail("book", line, where + ": " + level.side + " levels must be best price first, each price once");
        }
      }
      if (level.side === "Buy") {
        if (bestBid === undefined) bestBid = level.priceTicks;
      } else if (bestBid !== undefined && previous.side === "Buy" && level.priceTicks <= bestBid) {
        fail("book", line, where + ": the book is crossed (" + bestBid + " bid, " + level.priceTicks + " ask)");
      }
      previous = level;
    });
  }

  // A book as an observer held it (version 2).
  function checkBook(item, line, context, previousMd) {
    const observer = observerOf(item, line, context, "book");
    const place = context.header.participants.get(observer.at);
    field(item, "state", "string", line, "book");
    oneOf(item.state, BOOK_STATES, line, "book.state");
    if ((item.state === "published") !== (place.kind === "exchange")) {
      fail("book", line, "a published book is recorded at the exchange; a subscriber's is synchronized, stale or recovering");
    }
    if (place.kind !== "exchange" && place.kind !== "subscriber") fail("book", line, "book observer " + observer.id + " is at a " + place.kind);
    field(item, "sequence", "qty0", line, "book");
    field(item, "levels", "array", line, "book");
    checkLevels(item.levels, line, "book");
    if (item.state === "recovering" && item.levels.length) fail("book", line, "a recovering subscriber has no book yet; with an older book it is stale");
    for (const key of ["gaps", "recoveries", "timeNs"]) if (item[key] !== undefined) integer(item[key], "u64", line, "book." + key);
    if (item.failure !== undefined) field(item, "failure", "string", line, "book");
    if (item.afterSeq !== undefined) {
      field(item, "afterSeq", "id64", line, "book");
      if (!previousMd || previousMd.seq !== item.afterSeq || previousMd.observer !== observer.id) {
        fail("book", line, "book afterSeq " + item.afterSeq + " must directly follow the md line with that seq, from the same observer");
      }
    }
  }

  function checkSubscription(item, line, context) {
    const observer = observerOf(item, line, context, "subscription");
    if (context.header.participants.get(observer.at).kind !== "subscriber") fail("direction", line, "subscription is recorded at a subscriber");
    field(item, "state", "string", line, "subscription");
    oneOf(item.state, SUBSCRIPTION_STATES, line, "subscription.state");
    if (item.timeNs !== undefined) integer(item.timeNs, "u64", line, "subscription.timeNs");
  }

  function observerOf(item, line, context, where) {
    const observers = context.header.observers;
    if (item.observer === undefined) {
      if (observers.size > 1) fail("missing-field", line, where + " needs observer: the header declares " + observers.size);
      return observers.values().next().value;
    }
    return reference(observers, item.observer, line, where + ".observer");
  }

  function checkResting(list, line) {
    const ids = new Set();
    const last = { Buy: undefined, Sell: undefined };
    list.forEach((order, i) => {
      const at = "resting[" + i + "]";
      if (!isObject(order)) fail("wrong-type", line, at + " must be an object");
      for (const [name, type] of [["side", "Side"], ["priceTicks", "price"], ["orderId", "id64"],
        ["clientId", "id32"], ["clientOrderId", "id64"], ["leavesQuantity", "qty"]]) field(order, name, type, line, at);
      if (ids.has(order.orderId)) fail("checkpoint", line, "order " + order.orderId + " rests twice");
      ids.add(order.orderId);
      const previous = last[order.side];
      const better = order.side === "Buy" ? previous < order.priceTicks : previous > order.priceTicks;
      if (previous !== undefined && better) fail("checkpoint", line, order.side + " orders are not in priority order (best price first)");
      last[order.side] = order.priceTicks;
    });
  }

  // ---- Runs, sequence and correlation -------------------------------------
  // A run is one exchange process's tap: it starts at an "open" status or at
  // a line whose epoch differs from the current run's. seq restarts per run.

  class Run {
    constructor(epoch) {
      this.epoch = epoch;
      this.lastSeq = new Map(); // observer -> last seq (or gap end)
      this.gap = false;
      this.end = undefined;
      this.views = new Map(); // observer -> what it has seen, for correlation
      this.events = []; // {item, observer, hop}
    }

    // Each observer sees each message once, so identifiers are unique per
    // observer: the gateway and the engine may both record one OrderAccepted.
    view(observer) {
      if (!this.views.has(observer)) {
        this.views.set(observer, {
          accepted: new Map(), // orderId -> {clientId}
          clientKeys: new Set(), // "clientId:clientOrderId" of accepted orders
          trades: new Map(), // tradeId -> {tradeId, line, reports: {Maker, Taker}}
        });
      }
      return this.views.get(observer);
    }
  }

  function finishRun(run) {
    if (!run || run.end !== "closed" || run.gap) return;
    for (const view of run.views.values()) {
      for (const trade of view.trades.values()) {
        const roles = Object.keys(trade.reports);
        if (roles.length === 1) fail("correlation", trade.line, "trade " + trade.tradeId + " has only its " + roles[0] + " report, but the run closed without a gap");
      }
    }
  }

  function correlate(item, line, view) {
    const order = item.orderId !== undefined ? view.accepted.get(item.orderId) : undefined;
    if (item.msg === "OrderAccepted") {
      if (order) fail("correlation", line, "orderId " + item.orderId + " is accepted twice in one run");
      const key = item.clientId + ":" + item.clientOrderId;
      if (view.clientKeys.has(key)) fail("correlation", line, "client " + item.clientId + " order " + item.clientOrderId + " is accepted twice in one run");
      view.accepted.set(item.orderId, { clientId: item.clientId });
      view.clientKeys.add(key);
    } else if (order && order.clientId !== item.clientId) {
      fail("correlation", line, item.msg + " for order " + item.orderId + " goes to client " + item.clientId + ", but client " + order.clientId + " owns it");
    }
    if (item.msg !== "OrderExecuted") return;
    let trade = view.trades.get(item.tradeId);
    if (!trade) {
      trade = { tradeId: item.tradeId, line, reports: {} };
      view.trades.set(item.tradeId, trade);
    }
    if (trade.reports[item.liquidity]) fail("correlation", line, "trade " + item.tradeId + " has two " + item.liquidity + " reports");
    const other = trade.reports[item.liquidity === "Maker" ? "Taker" : "Maker"];
    if (other) {
      if (other.fillPriceTicks !== item.fillPriceTicks || other.fillQuantity !== item.fillQuantity) fail("correlation", line, "trade " + item.tradeId + " reports differ in price or quantity");
      if (other.side === item.side) fail("correlation", line, "trade " + item.tradeId + " reports are both " + item.side);
      if (other.orderId === item.orderId) fail("correlation", line, "trade " + item.tradeId + " reports name the same order on both sides");
    }
    trade.reports[item.liquidity] = item;
  }

  // ---- Derived header facts -----------------------------------------------

  // Observed connections, in order of first use: one per (hop, observer).
  function connections(events) {
    const out = [];
    const index = new Map();
    for (const { item, observer, hop, observedAs } of events) {
      const key = hop.from + ">" + hop.to + "@" + observer;
      let c = index.get(key);
      if (!c) {
        c = { from: hop.from, to: hop.to, observer, observedAs, count: 0, messages: {} };
        index.set(key, c);
        out.push(c);
      }
      c.count++;
      c.messages[item.msg] = (c.messages[item.msg] || 0) + 1;
    }
    return out;
  }

  // One run's order lifecycles and trades, from its events alone.
  function correlation(items) {
    const orders = [];
    const byOrderId = new Map();
    const byClientKey = new Map();
    const byCommand = new Map(); // "clientId:cancel or replace clientOrderId" -> its target order
    for (const e of items) {
      if (e.msg !== "OrderAccepted") continue;
      const order = { orderId: e.orderId, clientId: e.clientId, clientOrderId: e.clientOrderId, side: e.side,
        priceTicks: e.priceTicks, quantity: e.quantity, seqs: [], tradeIds: [], state: "open" };
      orders.push(order);
      byOrderId.set(e.orderId, order);
      byClientKey.set(e.clientId + ":" + e.clientOrderId, order);
    }
    for (const e of items) {
      let order;
      if (e.from !== undefined) {
        order = byClientKey.get(e.clientId + ":" + e.clientOrderId);
        if (!order && e.origClientOrderId !== undefined) {
          order = byClientKey.get(e.clientId + ":" + e.origClientOrderId);
          if (order) byCommand.set(e.clientId + ":" + e.clientOrderId, order);
        }
      } else if (e.orderId !== undefined) {
        order = byOrderId.get(e.orderId);
      } else if (e.msg === "OrderRejected") {
        order = byCommand.get(e.clientId + ":" + e.clientOrderId);
      }
      if (!order) continue;
      order.seqs.push(e.seq);
      if (e.msg === "OrderExecuted") {
        order.tradeIds.push(e.tradeId);
        if (e.leavesQuantity === 0) order.state = "filled";
      } else if (e.msg === "OrderCancelled") {
        order.state = "cancelled";
      } else if (e.msg === "OrderReplaced" && e.leavesQuantity === 0) {
        order.state = "done";
      }
    }
    const trades = [];
    const byTrade = new Map();
    for (const e of items) {
      if (e.msg !== "OrderExecuted") continue;
      let trade = byTrade.get(e.tradeId);
      if (!trade) {
        trade = { tradeId: e.tradeId, priceTicks: e.fillPriceTicks, quantity: e.fillQuantity };
        byTrade.set(e.tradeId, trade);
        trades.push(trade);
      }
      trade[e.liquidity === "Maker" ? "maker" : "taker"] = { seq: e.seq, clientId: e.clientId, orderId: e.orderId,
        clientOrderId: e.clientOrderId, side: e.side, leavesQuantity: e.leavesQuantity };
    }
    return { orders, trades };
  }

  // Equal JSON values: object key order is ignored, array order is not.
  function same(a, b) {
    if (Array.isArray(a) || Array.isArray(b)) {
      return Array.isArray(a) && Array.isArray(b) && a.length === b.length && a.every((x, i) => same(x, b[i]));
    }
    if (isObject(a) && isObject(b)) {
      const keys = Object.keys(a);
      return keys.length === Object.keys(b).length && keys.every((k) => Object.prototype.hasOwnProperty.call(b, k) && same(a[k], b[k]));
    }
    return a === b;
  }

  // ---- Entry point --------------------------------------------------------

  // Validates a whole trace. Returns {ok: true, header, items, runs, events}
  // or {ok: false, error: {code, line, message}} for the first problem found.
  // options.requireHeader (default true): false accepts a headerless stream,
  // such as a raw reader capture, and skips the checks that need the header.
  function validate(text, options) {
    const requireHeader = !options || options.requireHeader !== false;
    try {
      return validateOrThrow(String(text), requireHeader);
    } catch (error) {
      if (!(error instanceof ContractError)) throw error;
      return { ok: false, error: { code: error.code, line: error.line, message: error.message } };
    }
  }

  function parseLine(raw, line) {
    let item;
    try {
      item = JSON.parse(raw);
    } catch (error) {
      fail("not-json", line, "not valid JSON");
    }
    if (hasNonIntegerNumber(raw)) fail("non-integer-number", line, "numbers must be integers (no fraction or exponent)");
    if (!isObject(item)) fail("not-object", line, "each line must be a JSON object");
    return item;
  }

  function validateOrThrow(text, requireHeader) {
    const items = [];
    let header;
    let headerLine = 0;
    let context = { header: undefined };
    const runs = [];
    let run;
    let eventBefore; // {seq, observer} of the event on the previous line, for checkpoint placement
    let mdBefore; // the same for md lines, for book placement
    const enter = (epoch, opens) => {
      const differs = epoch !== undefined && run && run.epoch !== undefined && epoch !== run.epoch;
      if (!run || opens || differs) {
        finishRun(run);
        run = new Run(epoch);
        runs.push(run);
      } else if (run.epoch === undefined) {
        run.epoch = epoch;
      }
    };
    const lines = text.split("\n");
    for (let i = 0; i < lines.length; i++) {
      const line = i + 1;
      const raw = lines[i].replace(/\r$/, "");
      if (!raw.trim()) continue;
      const item = parseLine(raw, line);
      const first = items.length === 0;
      items.push(item);
      const previousEvent = eventBefore;
      eventBefore = undefined;
      const previousMd = mdBefore;
      mdBefore = undefined;
      if (item.type === "recording") {
        fail("unsupported-version", line, "this is a provisional recording (formatVersion " + show(item.formatVersion) + "); re-export it with scripts/replay_package.py");
      }
      if (item.type === "header") {
        if (!first) fail("misplaced-header", line, "the header must be the first line, and there is only one");
        header = item;
        headerLine = line;
        context = { header: checkHeader(item, line) };
        continue;
      }
      if (first && requireHeader) fail("missing-header", line, "the first line must be the header ({\"type\":\"header\",...})");

      if (item.type === undefined) {
        const seen = checkEvent(item, line, context);
        enter(item.epoch, false);
        const last = run.lastSeq.get(seen.observer);
        if (last !== undefined && item.seq !== last + 1) {
          fail("sequence", line, "seq " + item.seq + " does not follow seq " + last + (item.seq > last ? " and no gap line explains the jump" : ""));
        }
        run.lastSeq.set(seen.observer, item.seq);
        correlate(item, line, run.view(seen.observer));
        run.events.push({ item, observer: seen.observer, hop: seen.hop, observedAs: item.from !== undefined ? "received" : "sent" });
        eventBefore = { seq: item.seq, observer: seen.observer };
      } else if (item.type === "gap" && item.source === "relay") {
        for (const key of ["fromId", "toId", "missed"]) field(item, key, "id64", line, "relay gap");
        if (item.toId < item.fromId || item.missed !== item.toId - item.fromId + 1) fail("out-of-range", line, "relay gap missed must be toId - fromId + 1");
        if (run) {
          run.lastSeq.clear(); // lines were lost in transit: continuity is unknown
          run.gap = true;
        }
      } else if (item.type === "gap") {
        for (const key of ["fromSeq", "toSeq", "missed"]) field(item, key, "id64", line, "gap");
        if (item.epoch !== undefined) integer(item.epoch, "u64", line, "gap.epoch");
        if (item.toSeq < item.fromSeq || item.missed !== item.toSeq - item.fromSeq + 1) fail("out-of-range", line, "gap missed must be toSeq - fromSeq + 1");
        const observer = context.header ? observerOf(item, line, context, "gap").id : "";
        enter(item.epoch, false);
        const last = run.lastSeq.get(observer);
        if (last !== undefined && item.fromSeq !== last + 1) fail("sequence", line, "gap starts at seq " + item.fromSeq + ", but the last seq was " + last);
        run.lastSeq.set(observer, item.toSeq);
        run.gap = true;
      } else if (item.type === "status") {
        field(item, "state", "string", line, "status");
        oneOf(item.state, STATUS_STATES, line, "status.state");
        if (item.state !== "waiting" && item.state !== "relay-input-ended") field(item, "epoch", "u64", line, "status");
        for (const key of ["pid", "capacity", "last"]) if (item[key] !== undefined) integer(item[key], "u64", line, "status." + key);
        if (item.epoch !== undefined || item.state === "open") enter(item.epoch, item.state === "open");
        if (run && ["closed", "exited", "replaced"].includes(item.state)) run.end = item.state;
      } else if (item.type === "checkpoint") {
        field(item, "afterSeq", "id64", line, "checkpoint");
        field(item, "symbolId", "id32", line, "checkpoint");
        field(item, "resting", "array", line, "checkpoint");
        field(item, "source", "string", line, "checkpoint");
        if (item.step !== undefined) integer(item.step, "id64", line, "checkpoint.step");
        const observer = context.header ? observerOf(item, line, context, "checkpoint").id : "";
        checkResting(item.resting, line);
        // The book as of one event, so it sits on the line right after it.
        if (!previousEvent || previousEvent.seq !== item.afterSeq || previousEvent.observer !== observer) {
          fail("checkpoint", line, "checkpoint afterSeq " + item.afterSeq + " must directly follow the event with that seq, from the same observer");
        }
      } else if (V2_LINE_TYPES.includes(item.type) && context.header && context.header.version >= MD_FORMAT_VERSION) {
        if (item.type === "md") {
          const seen = checkMd(item, line, context);
          enter(item.epoch, false);
          const last = run.lastSeq.get(seen.observer);
          if (last !== undefined && item.seq !== last + 1) fail("sequence", line, "seq " + item.seq + " does not follow seq " + last);
          run.lastSeq.set(seen.observer, item.seq);
          run.events.push({ item, observer: seen.observer, hop: seen.hop, observedAs: seen.observedAs });
          mdBefore = { seq: item.seq, observer: seen.observer };
        } else if (item.type === "book") {
          checkBook(item, line, context, previousMd);
        } else {
          checkSubscription(item, line, context);
        }
      } else {
        const version = context.header ? context.header.version : FORMAT_VERSION;
        const needs = V2_LINE_TYPES.includes(item.type) ? "; it needs formatVersion " + MD_FORMAT_VERSION + " and a header" : "";
        fail("unknown-line-type", line, "line type " + show(item.type) + " is not part of format version " + version + needs);
      }
    }
    if (!items.length) fail("missing-header", 0, "the file is empty");
    finishRun(run);

    const events = [].concat(...runs.map((r) => r.events));
    if (header) {
      const derived = connections(events);
      if (!same(header.connections, derived)) {
        fail("derived-mismatch", headerLine, "header connections differ from the events; expected " + JSON.stringify(derived));
      }
      if (header.correlation !== undefined) {
        if (runs.length !== 1) fail("correlation", headerLine, "header correlation needs exactly one run, found " + runs.length);
        if (context.header.observers.size !== 1) fail("correlation", headerLine, "header correlation needs exactly one observer, found " + context.header.observers.size);
        const expected = correlation(runs[0].events.map((e) => e.item).filter((item) => item.type === undefined));
        if (!same(header.correlation, expected)) fail("derived-mismatch", headerLine, "header correlation differs from the events; expected " + JSON.stringify(expected));
      }
    }
    return { ok: true, header, items, runs: runs.length, events: events.length };
  }

  const api = { FORMAT, FORMAT_VERSION, MD_FORMAT_VERSION, validate };
  root.ReplayContract = api;
  if (typeof module !== "undefined" && module.exports) module.exports = api;

  // Command line: node viewer/replay_contract.js FILE [--no-header]
  if (typeof require !== "undefined" && typeof module !== "undefined" && require.main === module) {
    const fs = require("node:fs");
    const args = process.argv.slice(2);
    const file = args.find((a) => !a.startsWith("--"));
    if (!file) {
      console.error("usage: node viewer/replay_contract.js FILE [--no-header]");
      process.exit(2);
    }
    const result = validate(fs.readFileSync(file, "utf8"), { requireHeader: !args.includes("--no-header") });
    if (!result.ok) {
      console.error("REPLAY CONTRACT INVALID " + file + ": " + result.error.message);
      process.exit(1);
    }
    console.log("REPLAY CONTRACT OK " + file + " runs=" + result.runs + " events=" + result.events);
  }
})(typeof window !== "undefined" ? window : globalThis);
