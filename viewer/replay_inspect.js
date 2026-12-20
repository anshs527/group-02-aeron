// @ts-check
// Event inspector (issue #69, docs/operations/replay-demo.md "Timeline and inspector").
//
// inspect(model, index) describes one history entry for the inspector panel,
// computed from the trace alone so it can be tested without a browser:
// - the identifiers it carries, with client order IDs always named with their
//   client (client-scoped, docs/architecture/replay-format.md section 8);
// - its source and destination, from the same hop rule as the order flow
//   diagram (replay_flow.js), so a dot and its inspector always agree;
// - side, price, quantity and recorded time, when present;
// - links to related entries: the order's lifecycle (ReplayModel.related), the
//   other report of the same trade, and the order a cancel or replace targets.
// Fields a message does not carry are left out, never shown as blanks.
(function (root) {
  "use strict";

  const flow = typeof module !== "undefined" && module.exports ? require("./replay_flow.js") : /** @type {any} */ (root).ReplayFlow;
  const playback = typeof module !== "undefined" && module.exports ? require("./replay_playback.js") : /** @type {any} */ (root).ReplayPlayback;

  /**
   * @typedef {{ label: string, value: string, field: string }} Field
   * @typedef {{ index: number, label: string, relation: string }} Link
   * @typedef {{ index: number, kind: "event" | "gap" | "status" | "checkpoint" | "md" | "book" | "subscription" | "other", title: string,
   *   order: string | null, fields: Field[], links: Link[] }} Inspection
   */

  /** The name of a participant id from the header, else the id itself. */
  function nodeName(model, id) {
    const p = model.header && Array.isArray(model.header.participants) && model.header.participants.find((x) => x.id === id);
    if (p) return p.name;
    const client = /^client-(\d+)$/.exec(id);
    return client ? model.participantName(Number(client[1])) : id === "exchange" ? "Exchange" : id;
  }

  /** The client an event's clientId belongs to, by name. */
  function clientName(model, item) {
    const header = model.header;
    const byId = header && Array.isArray(header.participants) &&
      header.participants.find((p) => p.kind === "client" && p.clientId === item.clientId);
    if (byId) return byId.name;
    const route = item.from !== undefined ? item.from : item.to;
    return typeof route === "number" ? model.participantName(route) : "client " + item.clientId;
  }

  /** "Firm A #101": a client order ID with its client, never alone. */
  function clientOrder(model, item, id) {
    return clientName(model, item) + " #" + id;
  }

  /** A one-line description of an entry, for link lists. */
  function describe(model, index) {
    const item = model.history[index];
    if (!item) return "";
    if (item.type === "gap") return "gap: " + item.missed + " missed";
    if (item.type === "md") return "seq " + item.seq + " " + item.msg + (item.sequence !== undefined ? " (md seq " + item.sequence + ")" : "");
    if (item.type) return item.type + (item.state ? " " + item.state : "");
    const hop = flow.hopOf(model.header, item);
    const route = hop ? nodeName(model, hop.from) + " → " + nodeName(model, hop.to) : "";
    return "seq " + item.seq + " " + item.msg + (route ? " (" + route + ")" : "") + (item.liquidity ? " " + item.liquidity : "");
  }

  /**
   * @param {any} model a ReplayModel
   * @param {number} index
   * @returns {Inspection | null}
   */
  function inspect(model, index) {
    const item = model.history[index];
    if (!item || typeof item !== "object") return null;
    /** @type {Field[]} */
    const fields = [];
    const add = (label, value, field) => {
      if (value !== undefined && value !== null && value !== "") fields.push({ label, value: String(value), field });
    };
    const time = playback.recordedTime(model, index);
    const recorded = () => {
      if (!time) return;
      add("Recorded time", playback.formatOffset(time.offsetNs, time.exact) + " from the run's first event" +
        (time.clock ? " on " + time.clock : ""), "recorded");
      // Above 2^53 a parsed timeNs is rounded; say so rather than show false digits.
      add("Recorded timeNs", (Number.isSafeInteger(item.timeNs) ? "" : "≈ ") + item.timeNs, "timeNs");
    };

    if (item.type === "gap") {
      add("Missed", item.missed, "missed");
      add("From", item.source === "relay" ? "relay id " + item.fromId : "seq " + item.fromSeq, item.source === "relay" ? "fromId" : "fromSeq");
      add("To", item.source === "relay" ? "relay id " + item.toId : "seq " + item.toSeq, item.source === "relay" ? "toId" : "toSeq");
      add("Reported by", item.source === "relay" ? "relay" : "exchange tap", "source");
      add("Observer", item.observer, "observer");
      return { index, kind: "gap", title: "Gap", order: null, fields, links: [] };
    }
    if (item.type === "status") {
      add("State", item.state, "state");
      add("Epoch", item.epoch, "epoch");
      add("Observer", item.observer, "observer");
      recorded();
      return { index, kind: "status", title: "Tap status", order: null, fields, links: [] };
    }
    if (item.type === "checkpoint") {
      add("After", "seq " + item.afterSeq + (item.step !== undefined ? " (step " + item.step + ")" : ""), "afterSeq");
      add("Symbol", item.symbolId, "symbolId");
      add("Resting orders", Array.isArray(item.resting) ? item.resting.length : undefined, "resting");
      add("Source", item.source, "source");
      add("Observer", item.observer, "observer");
      return { index, kind: "checkpoint", title: "Book checkpoint", order: null, fields, links: [] };
    }
    // Market data (format version 2, issue #71).
    const levelsText = (levels) => (levels.length ? levels.map((l) => l.side + " " + l.quantity + "@" + l.priceTicks).join(", ") : "empty");
    if (item.type === "md") {
      const hop = flow.hopOf(model.header, item);
      add("Message", item.msg, "msg");
      if (hop) {
        add("Source", nodeName(model, hop.from), "from");
        add("Destination", nodeName(model, hop.to), "to");
      }
      add("Stream", item.stream, "stream");
      add("Tap seq", item.seq, "seq");
      add("Observer", item.observer, "observer");
      add("Session", item.sessionId, "sessionId");
      add("Symbol", item.symbolId, "symbolId");
      add("Market-data sequence", item.sequence, "sequence");
      add("Snapshot", item.snapshotId, "snapshotId");
      if (item.updateCount !== undefined) add("Update", (item.updateIndex + 1) + " of " + item.updateCount, "updateIndex");
      if (item.levelIndex !== undefined) add("Level", item.levelIndex, "levelIndex");
      add("Levels", item.levelCount, "levelCount");
      add("Side", item.side, "side");
      add("Price (ticks)", item.priceTicks, "priceTicks");
      add("Quantity", item.quantity === 0 ? "0 (level deleted)" : item.quantity, "quantity");
      recorded();
      return { index, kind: "md", title: item.msg, order: null, fields, links: [] };
    }
    if (item.type === "book") {
      add("Held by", item.observer !== undefined ? item.observer : undefined, "observer");
      add("State", item.state, "state");
      add("Sequence", item.sequence, "sequence");
      add("Book", Array.isArray(item.levels) ? levelsText(item.levels) : undefined, "levels");
      add("Failure", item.failure, "failure");
      add("Gaps", item.gaps, "gaps");
      add("Recoveries", item.recoveries, "recoveries");
      add("After tap seq", item.afterSeq, "afterSeq");
      recorded();
      return { index, kind: "book", title: item.state === "published" ? "Published book" : "Subscriber book", order: null, fields, links: [] };
    }
    if (item.type === "subscription") {
      add("State", item.state, "state");
      add("Observer", item.observer, "observer");
      recorded();
      return { index, kind: "subscription", title: "Subscription " + item.state, order: null, fields, links: [] };
    }
    if (item.type !== undefined || typeof item.msg !== "string") {
      return { index, kind: "other", title: String(item.type || "entry"), order: null, fields, links: [] };
    }

    // An event.
    const hop = flow.hopOf(model.header, item);
    add("Message", item.msg + (item.liquidity ? " (" + item.liquidity + ")" : ""), "msg");
    if (hop) {
      add("Source", nodeName(model, hop.from), "from");
      add("Destination", nodeName(model, hop.to), "to");
    }
    add("Sequence", item.seq, "seq");
    add("Observer", item.observer, "observer");
    add("Epoch", item.epoch, "epoch");
    if (item.clientId !== undefined) add("Client", clientName(model, item) + " (clientId " + item.clientId + ")", "clientId");
    add("Client order", item.clientOrderId !== undefined ? clientOrder(model, item, item.clientOrderId) : undefined, "clientOrderId");
    add("Original order", item.origClientOrderId !== undefined ? clientOrder(model, item, item.origClientOrderId) : undefined, "origClientOrderId");
    add("Cancel request", item.cancelClientOrderId !== undefined ? clientOrder(model, item, item.cancelClientOrderId) : undefined, "cancelClientOrderId");
    add("Replace request", item.replaceClientOrderId !== undefined ? clientOrder(model, item, item.replaceClientOrderId) : undefined, "replaceClientOrderId");
    add("Exchange order", item.orderId, "orderId");
    add("Trade", item.tradeId, "tradeId");
    add("Symbol", item.symbolId, "symbolId");
    add("Side", item.side, "side");
    add("Price (ticks)", item.priceTicks, "priceTicks");
    add("Fill price (ticks)", item.fillPriceTicks, "fillPriceTicks");
    add("Quantity", item.quantity, "quantity");
    add("Fill quantity", item.fillQuantity, "fillQuantity");
    add("Cancelled quantity", item.cancelledQuantity, "cancelledQuantity");
    add("Leaves quantity", item.leavesQuantity, "leavesQuantity");
    add("Priority", item.priority, "priority");
    add("Request", item.requestType, "requestType");
    add("Reject reason", item.rejectReason, "rejectReason");
    add("Resting after", item.resting, "resting");
    recorded();

    // The order this event belongs to, named by its own client order ID: for a
    // cancel or replace, the target order.
    const own = item.origClientOrderId !== undefined && /^(CancelOrder|ReplaceOrder|OrderCancelled|OrderReplaced)$/.test(item.msg)
      ? item.origClientOrderId : item.clientOrderId;
    const order = own !== undefined && item.clientId !== undefined
      ? clientOrder(model, item, own) + (item.orderId !== undefined ? " (order " + item.orderId + ")" : "") : null;

    /** @type {Link[]} */
    const links = [];
    for (const i of model.related(index)) {
      if (i !== index) links.push({ index: i, label: describe(model, i), relation: "lifecycle" });
    }
    // The other report of the same trade, from the same observer and run: the
    // counterparty's fill.
    if (item.msg === "OrderExecuted" && item.tradeId !== undefined) {
      const start = model.runStart(index);
      for (let i = start; i < model.history.length; i++) {
        const other = model.history[i];
        if (model.runStart(i) !== start) break;
        if (i !== index && other.msg === "OrderExecuted" && other.tradeId === item.tradeId &&
          other.liquidity !== item.liquidity &&
          flow.hopOf(model.header, other)?.observer === hop?.observer) {
          links.push({ index: i, label: describe(model, i) + " — other side of trade " + item.tradeId, relation: "counterparty" });
        }
      }
    }
    return { index, kind: "event", title: item.msg, order, fields, links };
  }

  const api = { inspect, describe };
  /** @type {any} */ (root).ReplayInspect = api;
  if (typeof module !== "undefined" && module.exports) module.exports = api;
})(typeof window !== "undefined" ? window : globalThis);
