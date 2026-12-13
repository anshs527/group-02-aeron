"""End-to-end browser check of the bundled replay (issue #70, docs/replay-demo.md).

Opens viewer/index.html?demo=partial_fill_then_cancel&at=N from disk in headless
Chrome or Chromium for every position N, and checks that the rendered diagram,
timeline, book and trade agree with each other and with the acceptance fixture.
No server, exchange, network or cloud is used. Python stdlib only; the browser
is an existing local install, found as --chrome, $HFT_CHROME, or on PATH.
A throwaway profile directory is used, never the user's own.

  python3 -I tests/replay_browser_check.py [--chrome PATH]
Exit 0: all positions agree. Exit 1: a mismatch. Exit 77: no browser found.
"""
import argparse
import html.parser
import importlib.util
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
FIXTURE = ROOT / "tests" / "fixtures" / "acceptance" / "partial_fill_then_cancel.txt"
RECORDING = ROOT / "viewer" / "recordings" / "partial_fill_then_cancel.jsonl"
CANDIDATES = ["google-chrome", "google-chrome-stable", "chromium", "chromium-browser", "chrome",
              "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome",
              "/Applications/Chromium.app/Contents/MacOS/Chromium"]


def find_browser(explicit):
    for name in ([explicit] if explicit else []) + ([os.environ["HFT_CHROME"]] if os.environ.get("HFT_CHROME") else []) + CANDIDATES:
        path = shutil.which(name) or (name if os.path.isfile(name) and os.access(name, os.X_OK) else None)
        if path:
            return path
    return None


class Page(html.parser.HTMLParser):
    """Collects what the checks need from the rendered DOM."""

    def __init__(self):
        super().__init__()
        self.flow = None
        self.book_step = None
        self.book_pending = None
        self.levels = []
        self.orders = []
        self.trades = []
        self.empty = False
        self.trade = None
        self.current = None
        self.current_cells = []
        self.lifecycle = []
        self.related_rows = []
        self.recording = ""
        self.load_error = ""
        self.load_error_shown = False
        self.play_state = None
        self.speed = None
        self.position = None
        self.recorded = ""
        self.warnings = []
        self._in = []  # (tag, purpose)

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        classes = (a.get("class") or "").split()
        purpose = None
        if tag == "svg" and a.get("id") == "diagram":
            self.flow = a.get("data-flow", "")
        elif a.get("id") == "book":
            self.book_step = int(a["data-step"]) if "data-step" in a else None
            self.book_pending = a.get("data-pending")
        elif tag == "tr" and "data-level" in a:
            self.levels.append(a["data-level"])
        elif tag == "tr" and "data-order" in a:
            self.orders.append(a["data-order"])
        elif tag == "tr" and "data-trade-row" in a:
            self.trades.append(a["data-trade-row"])
        elif a.get("data-empty") == "true":
            self.empty = True
        elif a.get("id") == "trade":
            self.trade = a.get("data-trade")
        elif tag == "tr" and "data-index" in a:
            if "current" in classes:
                self.current = int(a["data-index"])
                purpose = "current"
            if "related" in classes:
                self.related_rows.append(int(a["data-index"]))
        elif tag == "td" and self._in and self._in[-1][1] == "current":
            self.current_cells.append("")
            purpose = "cell"
        elif tag == "li" and "data-index" in a:
            self.lifecycle.append(int(a["data-index"]))
        elif a.get("id") == "recording":
            purpose = "recording"
        elif a.get("id") == "load-error":
            purpose = "load_error"
            self.load_error_shown = "hidden" not in a
        elif a.get("id") == "play":
            self.play_state = a.get("data-state")
        elif a.get("id") == "speed":
            self.speed = a.get("data-speed")
        elif a.get("id") == "position":
            self.position = int(a["data-position"]) if "data-position" in a else None
        elif a.get("id") == "recorded":
            purpose = "recorded"
        elif tag == "li" and self._in and self._in[-1][1] == "warnings":
            purpose = "warning"
            self.warnings.append("")
        elif a.get("id") == "warnings":
            purpose = "warnings"
        if tag not in ("br", "img", "input", "meta", "link"):
            self._in.append((tag, purpose))

    def handle_endtag(self, tag):
        while self._in:
            if self._in.pop()[0] == tag:
                break

    def handle_data(self, data):
        purposes = [p for _, p in self._in]
        if "cell" in purposes and purposes[-1] == "cell":
            self.current_cells[-1] += data
        if "recording" in purposes:
            self.recording += data
        if "load_error" in purposes:
            self.load_error += data
        if "recorded" in purposes:
            self.recorded += data
        if purposes and purposes[-1] == "warning":
            self.warnings[-1] += data


def render(browser, profile, query):
    url = (ROOT / "viewer" / "index.html").as_uri() + "?" + query
    result = subprocess.run(
        [browser, "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
         "--disable-extensions", "--user-data-dir=" + profile, "--virtual-time-budget=3000", "--dump-dom", url],
        capture_output=True, text=True, timeout=60)
    if result.returncode != 0 or "<html" not in result.stdout:
        raise SystemExit(f"BROWSER CHECK FAILED: {browser} exited {result.returncode}: {result.stderr[-400:]}")
    page = Page()
    page.feed(result.stdout)
    return page


def load_package_module():
    spec = importlib.util.spec_from_file_location("replay_package", ROOT / "scripts" / "replay_package.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def expected_views(body, fixture):
    """Per position: (flow, book step, levels, trade, lifecycle) computed independently of the viewer."""
    views, book_step, trade, checkpoint_at = [], None, None, None
    reports = {}
    for index, item in enumerate(body):
        if item.get("type") == "status" and item["state"] == "open":
            book_step, trade, reports, checkpoint_at = None, None, {}, None
        if item.get("type") == "checkpoint":
            book_step, checkpoint_at = item["step"], index
        if item.get("msg") == "OrderExecuted":
            reports.setdefault(item["tradeId"], []).append(item)
            trade = f"{item['tradeId']}:{item['fillQuantity']}@{item['fillPriceTicks']}:{len(reports[item['tradeId']])}"
        flow = ""
        if "from" in item:
            flow = f"{item['from']}>exchange:{item['msg']}:{item['seq']}"
        elif "to" in item:
            flow = f"exchange>{item['to']}:{item['msg']}:{item['seq']}"
        levels = []
        if book_step is not None:
            sums = {}
            for order in fixture["steps"][book_step - 1]["resting"]:
                key = (order["side"], order["priceTicks"])
                sums[key] = sums.get(key, 0) + order["leavesQuantity"]
            levels = sorted(f"{side}:{price}:{quantity}" for (side, price), quantity in sums.items())
        pending = None if book_step is None else ",".join(
            str(r["seq"]) for r in body[checkpoint_at + 1:index + 1] if "seq" in r)
        orders = [] if book_step is None else sorted(
            f"{o['orderId']}:{o['leavesQuantity']}" for o in fixture["steps"][book_step - 1]["resting"])
        trades = [f"{tid}:{rs[0]['fillQuantity']}@{rs[0]['fillPriceTicks']}:{len(rs)}" for tid, rs in reports.items()]
        views.append((flow, book_step, levels, trade, pending, orders, trades))
    return views


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--chrome")
    args = parser.parse_args()
    browser = find_browser(args.chrome)
    if not browser:
        print("BROWSER CHECK SKIPPED: no Chrome or Chromium found (use --chrome or HFT_CHROME)")
        sys.exit(77)
    package = load_package_module()
    fixture = package.parse_fixture(str(FIXTURE))
    with open(RECORDING, encoding="utf-8") as file:
        lines = [json.loads(line) for line in file if line.strip()]
    body = lines[1:]
    expected = expected_views(body, fixture)
    # The fixture's messages, in order, as the diagram must show them.
    fixture_flows = []
    for step in fixture["steps"]:
        fixture_flows.append(f"{step['cmd']['from']}>exchange:{step['cmd']['msg']}")
        fixture_flows.extend(f"exchange>{e['to']}:{e['msg']}" for e in step["expects"])
    maker = [i for i, item in enumerate(body) if item.get("clientId") == 1 and
             (item.get("orderId") == 1 or item.get("clientOrderId") == 101 or item.get("origClientOrderId") == 101)]

    seen_flows, failures = [], []
    with tempfile.TemporaryDirectory(prefix="hft-browser-check-") as profile:
        for index, (flow, book_step, levels, trade, pending, orders, trades) in enumerate(expected):
            page = render(browser, profile, f"demo=partial_fill_then_cancel&at={index}")
            where = f"position {index} ({body[index].get('msg') or body[index].get('type')})"
            item = body[index]
            checks = [
                ("recording banner", page.recording.startswith("Recording partial_fill_then_cancel"), page.recording[:80]),
                ("timeline current row", page.current == index, page.current),
                ("timeline msg", len(page.current_cells) > 2 and page.current_cells[2] ==
                 (item.get("msg") or {"status": "STATUS", "checkpoint": "BOOK CHECK", "gap": "GAP"}[item["type"]]), page.current_cells[:3]),
                ("diagram", page.flow == flow, page.flow),
                ("diagram agrees with timeline", not flow or flow.split(":")[1] == page.current_cells[2], page.flow),
                ("book checkpoint", page.book_step == book_step, page.book_step),
                ("book levels", sorted(page.levels) == levels and page.empty == (book_step is not None and not levels),
                 (page.levels, page.empty)),
                ("trade", page.trade == trade, page.trade),
                ("trades list", page.trades == trades, page.trades),
                ("book pending events", page.book_pending == pending, page.book_pending),
                ("book orders", sorted(page.orders) == orders, page.orders),
                ("warnings", page.warnings == ["Exchange closed the tap"], page.warnings),
            ]
            if index in maker:
                checks.append(("maker lifecycle", page.lifecycle == maker, page.lifecycle))
                checks.append(("related rows", sorted(page.related_rows + [index]) == maker, page.related_rows))
            for name, ok, actual in checks:
                if not ok:
                    failures.append(f"{where}: {name}: got {actual!r}")
            if flow:
                seen_flows.append(":".join(flow.split(":")[:2]))
        if seen_flows != fixture_flows:
            failures.append(f"diagram sequence {seen_flows} differs from the fixture {fixture_flows}")
        # Seeking within one loaded page, including backward, ends in the same
        # book, trades and timeline as opening that position directly.
        last = len(expected) - 1
        paths = [[last, 6], [last, 3], [last, 0], [6, 2], [3, last, 5], [0, last, 8, 4]]
        for path in paths:
            page = render(browser, profile, "demo=partial_fill_then_cancel&at=" + ",".join(map(str, path)))
            flow, book_step, levels, trade, pending, orders, trades = expected[path[-1]]
            got = (page.current, page.flow, page.book_step, sorted(page.levels), page.trade, page.book_pending,
                   sorted(page.orders), page.trades)
            want = (path[-1], flow, book_step, levels, trade, pending, orders, trades)
            if got != want:
                failures.append(f"seek path {path}: got {got!r}, expected {want!r}")
        bad = render(browser, profile, "demo=..%2Fsecret")
        if "invalid name" not in bad.load_error or not bad.load_error_shown:
            failures.append(f"an unsafe demo name was not refused on the page: {bad.load_error!r}")
        if page.load_error_shown or page.load_error:
            failures.append(f"a load error is shown after a good load: {page.load_error!r}")
        # Playback (issue #66). Chrome's virtual time runs the page's timers, so
        # 3 s of playback at 8x (125 ms per entry) plays the whole recording and
        # stops at the end, paused, in exactly the view of opening the end.
        played = render(browser, profile, "demo=partial_fill_then_cancel&play=1&speed=8")
        flow, book_step, levels, trade, pending, orders, trades = expected[last]
        got = (played.current, played.position, played.play_state, played.speed, played.flow, played.book_step,
               sorted(played.levels), played.trade, played.trades)
        want = (last, last, "paused", "800", flow, book_step, levels, trade, trades)
        if got != want:
            failures.append(f"autoplay to the end: got {got!r}, expected {want!r}")
        # At 1x the same time covers only a few entries, and playback is still running.
        running = render(browser, profile, "demo=partial_fill_then_cancel&at=2&play=1&speed=1")
        if not (running.play_state == "playing" and running.speed == "100" and 2 < running.position < last
                and running.current == running.position):
            failures.append(f"playback at 1x: state={running.play_state} speed={running.speed} position={running.position}")
        # The synthetic fixture (issue #64) is labelled as such, and recorded time
        # is shown per entry: the two execution reports share a timestamp.
        for at, recorded in ((1, "recorded +0.000 µs (exchange-clock)"), (6, "recorded +1.200 µs (exchange-clock)"),
                             (7, "recorded +1.200 µs (exchange-clock)"), (0, "")):
            synthetic = render(browser, profile, f"demo=synthetic_partial_fill_then_cancel&at={at}")
            if not synthetic.recording.startswith("SYNTHETIC trace synthetic_partial_fill_then_cancel"):
                failures.append(f"synthetic banner: {synthetic.recording[:80]!r}")
            if synthetic.recorded != recorded or synthetic.play_state != "paused":
                failures.append(f"synthetic at {at}: recorded {synthetic.recorded!r}, state {synthetic.play_state}")
    if failures:
        print("BROWSER CHECK FAILED\n" + "\n".join(failures))
        sys.exit(1)
    version = subprocess.run([browser, "--version"], capture_output=True, text=True).stdout.strip()
    books = " -> ".join(",".join(v[2]) or "empty" for i, v in enumerate(expected) if body[i].get("type") == "checkpoint")
    print(f"BROWSER CHECK OK positions={len(expected)} seek_paths={len(paths)} messages={len(seen_flows)} trade={expected[-1][3]} "
          f"book {books}; playback autoplay=end 1x=running synthetic=4; browser {version}")


if __name__ == "__main__":
    main()
