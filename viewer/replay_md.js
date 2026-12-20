// @ts-check
// Market-data recovery view (issue #71, docs/operations/replay-demo.md "Market-data recovery").
//
// marketDataAt(model, index) says, from the trace's captured evidence alone
// (docs/architecture/replay-format.md section 11), what each subscriber's book was at a
// playback position and how it relates to what the exchange had published:
// - status: "recovering" (no book yet), "stale" (an older book, kept after a
//   gap or failure), "recovered" (synchronized again after being stale, at
//   the exchange's latest sequence),
//   "current" (synchronized at the exchange's latest published sequence) or
//   "behind" (synchronized, but the exchange has published more since);
// - the sequence gap that made it stale: the sequence it expected and the one
//   it received;
// - whether its book equals the exchange's published book at the same
//   sequence (the recovery is verified, not assumed).
// Nothing is derived from the frames themselves: the states are the
// consumer's own, as captured.
(function (root) {
  "use strict";

  /**
   * @typedef {{ side: string, priceTicks: number, quantity: number }} Level
   * @typedef {{ observer: string, at: string, name: string, status: string, state: string, sequence: number,
   *   levels: Level[], index: number, failure: string, gap: { expected: number, received: number } | null,
   *   published: number | null, matches: boolean | null, subscribed: boolean, recoveries: number }} SubscriberView
   * @typedef {{ published: { sequence: number, levels: Level[], index: number } | null,
   *   subscribers: SubscriberView[] }} MarketDataView
   */

  const sameLevels = (a, b) => a.length === b.length && a.every((level, i) =>
    level.side === b[i].side && level.priceTicks === b[i].priceTicks && level.quantity === b[i].quantity);

  /** Whether the trace carries market-data recovery evidence at all. */
  function hasMarketData(model) {
    return model.history.some((item) => item && (item.type === "md" || item.type === "book"));
  }

  /**
   * @param {any} model a ReplayModel
   * @param {number} index playback position
   * @returns {MarketDataView}
   */
  function marketDataAt(model, index) {
    const header = model.header;
    const observers = header && Array.isArray(header.observers) ? header.observers : [];
    const participants = header && Array.isArray(header.participants) ? header.participants : [];
    const placeOf = (id) => { const o = observers.find((x) => x.id === id); return o ? o.at : ""; };
    const kindOf = (at) => { const p = participants.find((x) => x.id === at); return p ? p.kind : ""; };
    const nameOf = (at) => { const p = participants.find((x) => x.id === at); return p ? p.name : at; };
    const start = index >= 0 ? model.runStart(index) : 0;

    /** @type {{ sequence: number, levels: Level[], index: number } | null} */
    let published = null;
    const publishedAt = new Map(); // sequence -> levels the exchange published
    /** @type {Map<string, any>} */
    const subs = new Map();
    for (let i = start; i <= index && i < model.history.length; i++) {
      const item = model.history[i];
      if (i > start && item.type === "status" && item.state === "open") break;
      if (item.type === "book" && kindOf(placeOf(item.observer)) === "exchange") {
        published = { sequence: item.sequence, levels: item.levels, index: i };
        publishedAt.set(item.sequence, item.levels);
      } else if (item.type === "book" || item.type === "subscription") {
        const at = placeOf(item.observer);
        if (!subs.has(item.observer)) {
          subs.set(item.observer, { observer: item.observer, at, name: nameOf(at), book: null, previous: null,
            subscribed: true, lastMd: null });
        }
        const s = subs.get(item.observer);
        if (item.type === "subscription") s.subscribed = item.state === "joined";
        else {
          s.previous = s.book;
          s.book = Object.assign({ index: i, md: s.lastMd }, item);
        }
      } else if (item.type === "md") {
        if (!subs.has(item.observer)) {
          const at = placeOf(item.observer);
          subs.set(item.observer, { observer: item.observer, at, name: nameOf(at), book: null, previous: null,
            subscribed: true, lastMd: null });
        }
        subs.get(item.observer).lastMd = item;
      }
    }

    /** @type {SubscriberView[]} */
    const subscribers = [];
    for (const s of subs.values()) {
      const book = s.book;
      if (!book) {
        subscribers.push({ observer: s.observer, at: s.at, name: s.name, status: "recovering", state: "recovering",
          sequence: 0, levels: [], index: -1, failure: "", gap: null, published: published ? published.sequence : null,
          matches: null, subscribed: s.subscribed, recoveries: 0 });
        continue;
      }
      let status = book.state;
      if (book.state === "synchronized") {
        const wasStale = s.previous && s.previous.state !== "synchronized" && (book.gaps || 0) > 0;
        const atLatest = published !== null && published.sequence === book.sequence;
        status = !atLatest ? "behind" : wasStale ? "recovered" : "current";
      }
      // The gap: what it held (expected the next one) and the update that arrived.
      const gap = book.state === "stale" && book.failure === "sequence gap" && book.md && book.md.msg === "LevelUpdate"
        ? { expected: book.sequence + 1, received: book.md.sequence } : null;
      const exchange = publishedAt.get(book.sequence);
      subscribers.push({ observer: s.observer, at: s.at, name: s.name, status, state: book.state, sequence: book.sequence,
        levels: book.levels, index: book.index, failure: book.failure || "", gap,
        published: published ? published.sequence : null,
        matches: book.state === "synchronized" && exchange !== undefined ? sameLevels(exchange, book.levels) : null,
        subscribed: s.subscribed, recoveries: book.recoveries || 0 });
    }
    return { published, subscribers };
  }

  const api = { marketDataAt, hasMarketData };
  /** @type {any} */ (root).ReplayMarketData = api;
  if (typeof module !== "undefined" && module.exports) module.exports = api;
})(typeof window !== "undefined" ? window : globalThis);
