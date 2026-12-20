// @ts-check
// Replay playback controls (issue #66, docs/operations/replay-demo.md "Playback").
//
// The shared playback position is the model's position (ReplayModel.cursor),
// which every panel reads. This controller only moves it. It owns no timer:
// the page calls advance(elapsedMs) from its own tick. So playback is plain
// arithmetic on integer microseconds, and the same elapsed time always gives
// the same position, however it is split into ticks.
//
// Playback time is the viewer's clock, not the recording's. Each entry takes
// one step, stepMs at 1x, whatever its recorded timeNs. Recorded time is shown
// beside the position (recordedTime), within the event's own clock domain
// only. It never paces or orders playback (docs/architecture/replay-format.md section 6).
//
// Plain script with JSDoc types, checkable by TypeScript (tsc --checkJs) with
// no build step: the viewer must open from file:// (docs/operations/replay-demo.md).
(function (root) {
  "use strict";

  /** Speeds offered, as integer percentages of 1x (so arithmetic stays exact). */
  const SPEEDS = [25, 50, 100, 200, 400, 800];
  const DEFAULT_STEP_MS = 1000;

  /**
   * @typedef {{ cursor: number, live: boolean, history: object[], pause(): void, goLive(): void,
   *   seek(index: number): void, step(delta: number): void, position(): number }} PlaybackModel
   * @typedef {{ model: PlaybackModel, source?: object | null }} PlaybackSession
   * @typedef {{ playing: boolean, speed: number, position: number, last: number, atEnd: boolean,
   *   progress: number }} PlaybackStatus
   */

  class PlaybackController {
    /**
     * @param {PlaybackSession} session the model is read from the session on every call,
     *   so loading a new file (which replaces the model) needs no re-wiring
     * @param {{ stepMs?: number }} [options]
     */
    constructor(session, options) {
      const stepMs = (options && options.stepMs) || DEFAULT_STEP_MS;
      if (!Number.isInteger(stepMs) || stepMs < 1) throw new RangeError("stepMs must be a positive integer");
      this.session = session;
      this.stepMs = stepMs;
      this.playing = false;
      this.speed = 100; // percent of 1x
      this.remainder = 0;
      this.progress = 0; // toward the next step, in µs x percent; a step is stepMs x 1000 x 100
    }

    /** @returns {PlaybackModel} */
    get model() {
      return this.session.model;
    }

    /** Index of the newest entry, or -1 when there is none. */
    last() {
      return this.model.history.length - 1;
    }

    /**
     * Starts playing from the position. At the end of a stored replay it starts
     * again from the beginning; at the newest entry of a live stream there is
     * nothing to replay, so it follows the stream again.
     */
    play() {
      const model = this.model;
      if (this.last() < 0) return;
      if (model.position() >= this.last()) {
        if (this.session.source) {
          model.goLive();
          return;
        }
        model.seek(0);
      }
      model.pause(); // a live view freezes where it is, so playing never jumps
      this.playing = true;
      this.progress = 0;
      this.remainder = 0;
    }

    pause() {
      this.playing = false;
      this.progress = 0;
      this.remainder = 0;
      this.model.pause();
    }

    toggle() {
      if (this.playing) this.pause();
      else this.play();
    }

    /** Back to the first entry; keeps playing if it was. */
    restart() {
      this.seek(0);
    }

    /** One entry forward (+1) or back (-1). Stepping always pauses. */
    step(delta) {
      this.playing = false;
      this.progress = 0;
      this.remainder = 0;
      this.model.step(delta);
    }

    /** Scrubbing: jumps to an index and keeps playing if it was. */
    seek(index) {
      this.progress = 0;
      this.remainder = 0;
      this.model.seek(index);
    }

    /** @param {number} percent one of SPEEDS; progress toward the next step is kept */
    setSpeed(percent) {
      if (!SPEEDS.includes(percent)) throw new RangeError("speed must be one of " + SPEEDS.join(", ") + " (percent)");
      this.speed = percent;
    }

    /**
     * Moves playback on by elapsedMs of viewer time. Returns true if the
     * position moved. At the newest entry playback stops; on a live session it
     * returns to live, because it has caught up with the stream.
     * @param {number} elapsedMs
     */
    advance(elapsedMs) {
      if (!this.playing || !Number.isFinite(elapsedMs)) return false;
      const model = this.model;
      // Whole microseconds: exact integer arithmetic, fine enough for any tick rate.
      const micros = Math.max(0, elapsedMs) * 1000 + this.remainder;
      const elapsed = Math.round(micros);
      this.remainder = micros - elapsed;
      this.progress += elapsed * this.speed;
      const unit = this.stepMs * 1000 * 100;
      const steps = Math.floor(this.progress / unit);
      if (steps === 0) return false;
      this.progress -= steps * unit;
      const from = model.position();
      const target = Math.min(from + steps, this.last());
      model.seek(target);
      if (target >= this.last()) {
        this.playing = false;
        this.progress = 0;
        this.remainder = 0;
        if (this.session.source) model.goLive();
      }
      return target !== from;
    }

    /** @returns {PlaybackStatus} */
    status() {
      const position = this.model.position();
      return {
        playing: this.playing,
        speed: this.speed,
        position,
        last: this.last(),
        atEnd: position >= this.last(),
        progress: this.progress / (this.stepMs * 1000 * 100),
      };
    }
  }

  /**
   * The recorded time of the event at index, for display beside the playback
   * position: its timeNs, the clock domain it belongs to, and the offset from
   * the first event of the same run and clock domain (the first to carry
   * timeNs). Offsets are never taken across clock domains or runs. Returns
   * null for lines without timeNs (statuses, gaps, checkpoints, or a trace
   * without timestamps).
   * @param {{ history: any[], header?: any, runStart(index: number): number }} model
   * @param {number} index
   * @returns {{ timeNs: number, offsetNs: number, clock: string | null, exact: boolean } | null}
   */
  function recordedTime(model, index) {
    const item = model.history[index];
    if (!item || typeof item.timeNs !== "number") return null;
    const clock = clockOf(model.header, item);
    let first = item.timeNs;
    for (let i = model.runStart(index); i < index; i++) {
      const other = model.history[i];
      if (other && typeof other.timeNs === "number" && clockOf(model.header, other) === clock) {
        first = other.timeNs;
        break;
      }
    }
    // Doubles hold integers exactly only up to 2^53; capture timestamps are
    // about 1.8e18 ns, so their offsets are approximate (to within 256 ns).
    const exact = Number.isSafeInteger(item.timeNs) && Number.isSafeInteger(first);
    return { timeNs: item.timeNs, offsetNs: item.timeNs - first, clock, exact };
  }

  /** The clock domain id of an event: its observer's clock, from the header. */
  function clockOf(header, item) {
    if (!header || !Array.isArray(header.observers)) return null;
    const observer = item.observer !== undefined ? header.observers.find((o) => o.id === item.observer)
      : header.observers.length === 1 ? header.observers[0] : undefined;
    return observer ? observer.clock : null;
  }

  /** "+12.345 µs", or "≈ +12.3 µs" when the offset is approximate. */
  function formatOffset(offsetNs, exact) {
    const micros = offsetNs / 1000;
    const signed = (micros < 0 ? "" : "+") + micros.toFixed(exact ? 3 : 1);
    return (exact ? "" : "≈ ") + signed + " µs";
  }

  const api = { PlaybackController, SPEEDS, DEFAULT_STEP_MS, recordedTime, formatOffset };
  /** @type {any} */ (root).ReplayPlayback = api;
  if (typeof module !== "undefined" && module.exports) module.exports = api;
})(typeof window !== "undefined" ? window : globalThis);
