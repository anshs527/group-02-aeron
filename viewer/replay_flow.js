// @ts-check
// Order flow through the exchange (issue #67, docs/operations/replay-demo.md "Order flow").
//
// What the diagram draws, computed from the trace alone so that it can be
// tested without a browser:
// - flowGraph(model): nodes and directed edges. With a header, the edges are
//   its observed connections (docs/architecture/replay-format.md section 7), and only the
//   participants they use. So a gateway and a matching engine appear
//   separately only when the trace observed hops through them; otherwise there
//   is one combined exchange. A headerless stream derives the same edges from
//   its events.
// - dotAt(model, index): the message at a playback position, as a dot on the
//   edge it was observed on, with its kind and direction.
// The page renders these with the shared playback position (replay_playback.js),
// so dots follow play, pause, step and seek.
(function (root) {
  "use strict";

  /** Message kinds, each with its own colour and label in the diagram. */
  const KINDS = {
    NewOrder: "new",
    CancelOrder: "cancel",
    ReplaceOrder: "replace",
    InvalidCommand: "invalid",
    OrderAccepted: "accepted",
    OrderRejected: "rejected",
    OrderCancelled: "cancelled",
    OrderExecuted: "executed",
    OrderReplaced: "replaced",
    // Market data (format version 2, issue #71).
    LevelUpdate: "md-update",
    SnapshotBegin: "md-snapshot",
    SnapshotLevel: "md-snapshot",
    SnapshotEnd: "md-snapshot",
  };
  const COMMANDS = new Set(["NewOrder", "CancelOrder", "ReplaceOrder", "InvalidCommand"]);
  const EXCHANGE = "exchange";
  const INSIDE = ["gateway", "matching-engine"];

  /**
   * @typedef {{ id: string, kind: string, name: string, route?: number, within?: string,
   *   x: number, y: number, w: number, h: number }} FlowNode
   * @typedef {{ key: string, from: string, to: string, observer: string, messages: Record<string, number>,
   *   count: number, lane: number }} FlowEdge
   * @typedef {{ nodes: FlowNode[], edges: FlowEdge[], container: { x: number, y: number, w: number, h: number, name: string } | null,
   *   width: number, height: number, finer: boolean }} FlowGraph
   * @typedef {{ index: number, seq: number, msg: string, kind: string, direction: "command" | "reply" | "feed",
   *   from: string, to: string, edge: string, label: string }} FlowDot
   */

  /** @param {string} from @param {string} to @param {string} observer */
  const edgeKey = (from, to, observer) => JSON.stringify([from, to, observer]);

  /** The observer of an event: named on the event, else the trace's only one. */
  function observerOf(header, item) {
    if (!header || !Array.isArray(header.observers)) return null;
    if (item.observer !== undefined) return header.observers.find((o) => o.id === item.observer) || null;
    return header.observers.length === 1 ? header.observers[0] : null;
  }

  /** The participant id of a client route: from the header, else "client-R". */
  function clientId(header, route) {
    const client = header && Array.isArray(header.participants) &&
      header.participants.find((p) => p.kind === "client" && p.route === route);
    return client ? client.id : "client-" + route;
  }

  /**
   * The hop an event was observed on, by the contract's rules: an explicit
   * hop, else a command arriving at the observer's participant or a reply
   * leaving it. Without a header the observer is the exchange.
   * @returns {{ from: string, to: string, observer: string } | null}
   */
  function hopOf(header, item) {
    // A market-data frame always names its hop (exchange to subscriber).
    if (item && item.type === "md" && item.hop && typeof item.hop.from === "string" && typeof item.hop.to === "string") {
      const observer = observerOf(header, item);
      return { from: item.hop.from, to: item.hop.to, observer: observer ? observer.id : "" };
    }
    if (!item || item.type !== undefined || typeof item.msg !== "string") return null;
    const route = item.from !== undefined ? item.from : item.to;
    if (typeof route !== "number") return null;
    const observer = observerOf(header, item);
    const at = observer ? observer.at : EXCHANGE;
    const id = observer ? observer.id : "";
    if (item.hop && typeof item.hop.from === "string" && typeof item.hop.to === "string") {
      return { from: item.hop.from, to: item.hop.to, observer: id };
    }
    const client = clientId(header, route);
    return item.from !== undefined ? { from: client, to: at, observer: id } : { from: at, to: client, observer: id };
  }

  /**
   * Nodes and edges for the whole trace, so the layout never moves during
   * playback.
   * @param {{ header?: any, history: any[] }} model
   * @returns {FlowGraph}
   */
  function flowGraph(model) {
    const header = model.header;
    /** @type {{from: string, to: string, observer: string, messages: Record<string, number>, count: number}[]} */
    let connections;
    if (header && Array.isArray(header.connections)) {
      connections = header.connections; // observed, and checked against the events (#64)
    } else {
      const byKey = new Map();
      for (const item of model.history) {
        const hop = hopOf(header, item);
        if (!hop) continue;
        const key = edgeKey(hop.from, hop.to, hop.observer);
        if (!byKey.has(key)) byKey.set(key, { from: hop.from, to: hop.to, observer: hop.observer, messages: {}, count: 0 });
        const c = byKey.get(key);
        c.count++;
        c.messages[item.msg] = (c.messages[item.msg] || 0) + 1;
      }
      connections = [...byKey.values()];
    }

    // Participants: the header's, or what the events imply.
    const declared = new Map();
    if (header && Array.isArray(header.participants)) for (const p of header.participants) declared.set(p.id, p);
    const describe = (id) => {
      if (declared.has(id)) return declared.get(id);
      if (id === EXCHANGE) return { id, kind: "exchange", name: "Exchange" };
      const route = Number(id.replace(/^client-/, ""));
      return { id, kind: "client", route, name: "Client " + route };
    };
    const used = new Set();
    for (const c of connections) {
      used.add(c.from);
      used.add(c.to);
    }
    const finer = [...used].some((id) => INSIDE.includes(describe(id).kind));
    const clients = [...used].map(describe).filter((p) => p.kind === "client").sort((a, b) => a.route - b.route);
    const subscribers = [...used].map(describe).filter((p) => p.kind === "subscriber").sort((a, b) => (a.id < b.id ? -1 : 1));

    // Layout: clients in a column on the left, the exchange on the right. With
    // finer hops the exchange is a box holding its gateway and matching engine.
    const exchange = [...declared.values()].find((p) => p.kind === "exchange") || describe(EXCHANGE);
    const inner = [...used].map(describe).filter((p) => INSIDE.includes(p.kind));
    const width = Math.max(640, 320 + inner.length * 160) + (finer && subscribers.length ? 160 : 0);
    const height = Math.max(200, 70 * Math.max(clients.length, subscribers.length) + 60);
    const box = (p, x, y, w, h) => Object.assign({ id: p.id, kind: p.kind, name: p.name, x, y, w, h },
      p.route !== undefined ? { route: p.route } : {}, p.within !== undefined ? { within: p.within } : {});
    /** @type {FlowNode[]} */
    const nodes = clients.map((p, i) => box(p, 90, (height * (i + 1)) / (clients.length + 1), 132, 36));
    let container = null;
    if (finer) {
      container = { x: 260, y: 24, w: width - 280 - (subscribers.length ? 160 : 0), h: height - 48, name: exchange.name };
      inner.sort((a, b) => INSIDE.indexOf(a.kind) - INSIDE.indexOf(b.kind));
      inner.forEach((p, i) => nodes.push(box(p, 260 + container.w * (i + 0.5) / inner.length, height / 2 + 12, 140, 40)));
      if (used.has(exchange.id)) nodes.push(box(exchange, 260 + container.w / 2, height / 2 - 44, 140, 40));
    } else {
      // With subscribers, the exchange moves to the middle and they take a
      // column on the right: orders flow in from the left, market data out.
      nodes.push(box(exchange, subscribers.length ? 330 : 470, height / 2, 140, 48));
    }
    subscribers.forEach((p, i) => nodes.push(box(p, width - 80, (height * (i + 1)) / (subscribers.length + 1), 132, 36)));

    // Two edges between the same pair (one each way) get separate lanes. The
    // lane offset is to the right of the direction of travel, so both
    // directions use lane 1 and end up on opposite sides of the centre line.
    const pairs = new Set(connections.map((c) => edgeKey(c.from, c.to, "")));
    const edges = connections.map((c) => ({ key: edgeKey(c.from, c.to, c.observer), from: c.from, to: c.to,
      observer: c.observer, messages: c.messages, count: c.count, lane: pairs.has(edgeKey(c.to, c.from, "")) ? 1 : 0 }));
    return { nodes, edges, container, width, height, finer };
  }

  /**
   * The message at a playback position, or null for a status, gap or checkpoint.
   * @param {{ header?: any, history: any[] }} model
   * @param {number} index
   * @returns {FlowDot | null}
   */
  function dotAt(model, index) {
    const item = model.history[index];
    const hop = hopOf(model.header, item);
    if (!hop) return null;
    const direction = item.type === "md" ? "feed" : COMMANDS.has(item.msg) ? "command" : "reply";
    // A feed frame is labelled with its market-data sequence (or snapshot), not the tap's seq.
    const label = direction === "feed"
      ? item.msg + " → " + (item.msg === "LevelUpdate" ? "md seq " + item.sequence : "snapshot " + item.snapshotId)
      : item.msg + " " + (direction === "command" ? "→" : "←") + " seq " + item.seq;
    return { index, seq: item.seq, msg: item.msg, kind: KINDS[item.msg] || "other", direction,
      from: hop.from, to: hop.to, edge: edgeKey(hop.from, hop.to, hop.observer), label };
  }

  /** Points where an edge leaves and enters its nodes, shifted onto its lane. */
  function edgeLine(graph, edge) {
    const a = graph.nodes.find((n) => n.id === edge.from);
    const b = graph.nodes.find((n) => n.id === edge.to);
    if (!a || !b) return null;
    const dx = b.x - a.x;
    const dy = b.y - a.y;
    const length = Math.hypot(dx, dy) || 1;
    // Leave each box at its border (along the line), then offset by lane.
    const exit = (n, sx, sy) => {
      const tx = sx === 0 ? Infinity : n.w / 2 / Math.abs(sx);
      const ty = sy === 0 ? Infinity : n.h / 2 / Math.abs(sy);
      return Math.min(tx, ty) + 4;
    };
    const ux = dx / length;
    const uy = dy / length;
    const da = exit(a, ux, uy);
    const db = exit(b, ux, uy);
    const ox = -uy * 6 * edge.lane;
    const oy = ux * 6 * edge.lane;
    return { x1: a.x + ux * da + ox, y1: a.y + uy * da + oy, x2: b.x - ux * db + ox, y2: b.y - uy * db + oy };
  }

  const api = { flowGraph, dotAt, hopOf, edgeLine, KINDS };
  /** @type {any} */ (root).ReplayFlow = api;
  if (typeof module !== "undefined" && module.exports) module.exports = api;
})(typeof window !== "undefined" ? window : globalThis);
