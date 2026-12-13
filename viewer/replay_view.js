// Replay view model (issue #72, docs/live-replay.md). Shared by live streaming
// and offline stored-replay files, so both paths interpret events the same way.
// Plain script (no modules): the viewer must work when opened from file://.
(function (root) {
  "use strict";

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
      this.lastSeq = 0;
      this.restarts = 0;
      this.epoch = undefined; // writer epoch of the current run, when lines carry it
    }

    // One parsed replay line. Returns true if it was added to the history.
    add(item) {
      if (!item || typeof item !== "object") return false;
      const opening = item.type === "status" && item.state === "open";
      if (!opening && item.epoch !== undefined && this.epoch !== undefined && item.epoch !== this.epoch) {
        // Records, tap gaps and statuses carry the writer epoch. A new one means
        // the exchange restarted and seq began again at 1, even when the "open"
        // status was lost (for example in a relay gap on reconnect). Lines
        // without an epoch (older files) rely on the "open" status alone.
        this.restarts++;
        this.lastSeq = 0;
        if (item.type !== "status") this.writer = "open";
      }
      if (item.epoch !== undefined) this.epoch = item.epoch;
      if (item.type === "status") {
        if (opening) {
          if (this.writer !== "unknown" && this.writer !== "waiting") this.restarts++;
          // A (re)opened tap numbers its records from 1 again; a reader that
          // starts from the latest record begins mid-sequence, which is fine.
          this.lastSeq = 0;
        }
        this.writer = item.state;
        return this.push(item);
      }
      if (item.type === "gap") {
        this.missed += item.missed || 0;
        if (item.toSeq !== undefined) this.lastSeq = Math.max(this.lastSeq, item.toSeq);
        return this.push(item);
      }
      if (typeof item.seq === "number") {
        if (item.seq <= this.lastSeq) {
          this.duplicates++;
          return false;
        }
        if (this.lastSeq !== 0 && item.seq !== this.lastSeq + 1) this.sequenceBreaks++;
        this.lastSeq = item.seq;
      }
      return this.push(item);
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

    // Offline: a stored replay, one JSON object per line. Throws on a bad line.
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
      return this.history.map((item) => JSON.stringify(item)).join("\n") + "\n";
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

  // What the page shows: one model, plus the live stream when there is one.
  // Opening a file parses it into a fresh model first; only if that succeeds
  // is the stream closed and the model replaced. A bad file changes nothing.
  class ReplaySession {
    constructor(options) {
      this.options = options || {};
      this.model = new ReplayModel(this.options);
      this.source = null;
    }

    // Live stream (an EventSource or anything with close()).
    attach(source) {
      this.source = source;
      this.model.connection = "connecting";
    }

    // Offline playback of a stored replay. Throws on a bad file, leaving the
    // current model and stream untouched.
    loadText(text) {
      const next = new ReplayModel(this.options);
      next.loadText(text);
      if (this.source) {
        this.source.close();
        this.source = null;
      }
      next.connection = "offline";
      next.pause();
      next.seek(0);
      this.model = next;
      return next;
    }
  }

  root.ReplayModel = ReplayModel;
  root.ReplaySession = ReplaySession;
  if (typeof module !== "undefined" && module.exports) module.exports = { ReplayModel, ReplaySession };
})(typeof window !== "undefined" ? window : globalThis);
