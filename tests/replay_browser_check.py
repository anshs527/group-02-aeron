"""End-to-end browser check of the bundled replay (issue #70, docs/operations/replay-demo.md).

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
FIXTURES = ROOT / "tests" / "fixtures" / "replay"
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
        self.nodes = ""
        self.edges = ""
        self.finer = None
        self.dot = None  # data-* of the message dot
        self.active_edges = []
        self.selected = None
        self.inspected = None  # data-index of the inspector
        self.fields = {}  # data-field -> text
        self.links = []  # (relation, target)
        self.selected_rows = []
        self.detail_source = ""
        self.md = None  # md-summary data-*
        self.md_levels = {"md-subscriber": [], "md-exchange": []}
        self.md_matches = None
        self.md_panel_hidden = None
        self.node_status = {}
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
            self.nodes = a.get("data-nodes", "")
            self.edges = a.get("data-edges", "")
            self.finer = a.get("data-finer")
        elif "dot" in classes and "data-index" in a:
            self.dot = {k[5:]: v for k, v in a.items() if k.startswith("data-")}
            self.dot["tag"] = tag
            self.dot["selected"] = "selected" in classes
            self.dot["kind-class"] = next((c for c in classes if c.startswith("kind-")), "")
        elif tag == "path" and "edge" in classes:
            if "active" in classes:
                self.active_edges.append(a.get("data-edge"))
        elif a.get("id") == "detail":
            self.selected = a.get("data-selected")
        elif a.get("id") == "md-panel":
            self.md_panel_hidden = "hidden" in a
        elif a.get("id") == "md-summary":
            self.md = {k[5:]: v for k, v in a.items() if k.startswith("data-")}
        elif a.get("id") == "md-check":
            self.md_matches = a.get("data-matches")
        elif tag == "tr" and "data-md-level" in a:
            table = next((p for _, p in reversed(self._in) if p in ("md-subscriber", "md-exchange")), None)
            if table:
                self.md_levels[table].append(a["data-md-level"])
        elif a.get("id") in ("md-subscriber", "md-exchange"):
            purpose = a["id"]
        elif tag == "g" and "data-node" in a and "data-status" in a:
            self.node_status[a["data-node"]] = a["data-status"]
        elif a.get("id") == "inspector":
            self.inspected = a.get("data-index")
        elif tag == "dd" and "data-field" in a:
            purpose = "field:" + a["data-field"]
            self.fields[a["data-field"]] = ""
        elif tag == "li" and "data-link" in a:
            self.links.append((a["data-link"], int(a["data-target"])))
        elif a.get("id") == "detail-source":
            purpose = "detail_source"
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
            if "selected" in classes:
                self.selected_rows.append(int(a["data-index"]))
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
        if purposes and purposes[-1] and purposes[-1].startswith("field:"):
            self.fields[purposes[-1][6:]] += data
        if "detail_source" in purposes:
            self.detail_source += data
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
            flow = f"client-{item['from']}>exchange:{item['msg']}:{item['seq']}"
        elif "to" in item:
            flow = f"exchange>client-{item['to']}:{item['msg']}:{item['seq']}"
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
        fixture_flows.append(f"client-{step['cmd']['from']}>exchange:{step['cmd']['msg']}")
        fixture_flows.extend(f"exchange>client-{e['to']}:{e['msg']}" for e in step["expects"])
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
                ("diagram nodes", page.nodes == "client-1,client-2,exchange" and page.finer == "false", (page.nodes, page.finer)),
                ("dot", (page.dot is None) if not flow else (page.dot is not None and page.dot["index"] == str(index)
                 and page.dot["edge"] == flow.split(":")[0] and page.active_edges == [flow.split(":")[0]]
                 and page.dot["direction"] == ("command" if "from" in item else "reply")
                 and page.dot["tag"] == ("circle" if "from" in item else "rect")
                 and page.dot["kind-class"] == "kind-" + page.dot["kind"]), (page.dot, page.active_edges)),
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
        # Order flow (issue #67). A trace with gateway and matching-engine hops
        # draws them inside the exchange; each event's dot is on its own hop.
        hops = [json.loads(line) for line in (FIXTURES / "synthetic_gateway_hops.jsonl").read_text().splitlines()]
        hop_body = hops[1:]
        for at, item in enumerate(hop_body):
            page = render(browser, profile, f"demo=synthetic_gateway_hops&at={at}")
            if page.nodes != "client-1,client-2,gateway,matching-engine" or page.finer != "true":
                failures.append(f"gateway hops at {at}: nodes {page.nodes!r} finer {page.finer!r}")
            if "type" in item:
                if page.dot is not None or page.flow:
                    failures.append(f"gateway hops at {at}: a {item['type']} has a dot {page.dot!r}")
                continue
            route = f"client-{item.get('from', item.get('to'))}"
            hop = item.get("hop") or ({"from": route, "to": "gateway"} if "from" in item else {"from": "gateway", "to": route})
            want = f"{hop['from']}>{hop['to']}:{item['msg']}:{item['seq']}"
            if page.flow != want or page.dot is None or page.dot["edge"] != want.split(":")[0]:
                failures.append(f"gateway hops at {at}: flow {page.flow!r}, dot {page.dot!r}, expected {want!r}")
        # Selecting a dot pauses playback and shows that event as the selection.
        # A new position's dot animates once; re-rendering the same event leaves it at rest.
        for how in ("dot", "dot-enter"):
            clicked = render(browser, profile, f"demo=partial_fill_then_cancel&at=2&play=1&speed=1&click={how}")
            if not (clicked.play_state == "paused" and clicked.selected == "2" and clicked.dot and clicked.dot["selected"]
                    and clicked.current == 2 and clicked.dot["animated"] == "false"):
                failures.append(f"select by {how}: state={clicked.play_state} selected={clicked.selected!r} dot={clicked.dot!r}")
        unselected = render(browser, profile, "demo=partial_fill_then_cancel&at=2")
        if unselected.selected != "" or not unselected.dot or unselected.dot["selected"] or unselected.dot["animated"] != "true":
            failures.append(f"without a click: selected={unselected.selected!r} dot={unselected.dot!r}")
        # Timeline and inspector (issue #69). Clicking a timeline row selects
        # exactly the event a dot click there selects, with the same inspector.
        events = [i for i, item in enumerate(body) if "type" not in item]
        for i in events:
            by_dot = render(browser, profile, f"demo=partial_fill_then_cancel&at={i}&click=dot")
            by_row = render(browser, profile, f"demo=partial_fill_then_cancel&at={last}&click=row:{i}")
            same = lambda p: (p.selected, p.current, p.inspected, p.fields, p.lifecycle, p.links, p.dot and p.dot["index"], p.selected_rows)
            if same(by_dot) != same(by_row) or by_row.selected != str(i) or by_row.selected_rows != [i]:
                failures.append(f"row {i} vs dot: {same(by_row)!r} != {same(by_dot)!r}")
            if by_row.detail_source != "(selected in the timeline)" or by_dot.detail_source != "(selected in the order flow)":
                failures.append(f"selection source at {i}: {by_row.detail_source!r} / {by_dot.detail_source!r}")
        # The maker order, followed link by link from its acceptance, through its
        # fill and to its cancel, keeps one lifecycle and shows each step.
        accepted = next(i for i in maker if body[i]["msg"] == "OrderAccepted")
        start = render(browser, profile, f"demo=partial_fill_then_cancel&at={accepted}")
        steps = []
        for i in start.lifecycle:
            page = render(browser, profile, f"demo=partial_fill_then_cancel&at={accepted}&click=life:{i}")
            if page.selected != str(i) or page.current != i or page.lifecycle != maker:
                failures.append(f"following the maker to {i}: selected={page.selected!r} lifecycle={page.lifecycle}")
            steps.append(page.fields.get("msg"))
            # A cancel's own ID is new; the order it belongs to is its target.
            if page.fields.get("origClientOrderId", page.fields.get("clientOrderId")) != "Firm A #101":
                failures.append(f"maker step {i}: client order {page.fields!r}")
        if steps != ["NewOrder", "OrderAccepted", "OrderExecuted (Maker)", "CancelOrder", "OrderCancelled"]:
            failures.append(f"maker steps {steps}")
        fill = render(browser, profile, f"demo=partial_fill_then_cancel&at={maker[2]}")
        want = {"msg": "OrderExecuted (Maker)", "from": "Exchange", "to": "Firm A", "clientOrderId": "Firm A #101",
                "side": "Sell", "fillPriceTicks": "100", "fillQuantity": "4", "leavesQuantity": "6", "tradeId": "1"}
        if {k: fill.fields.get(k) for k in want} != want or not fill.fields.get("recorded", "").startswith("≈ +"):
            failures.append(f"maker fill inspector: {fill.fields!r}")
        taker = next(i for i, item in enumerate(body) if item.get("liquidity") == "Taker")
        if fill.links != [("counterparty", taker)]:
            failures.append(f"maker fill links: {fill.links!r}")
        followed = render(browser, profile, f"demo=partial_fill_then_cancel&at={maker[2]}&click=link:{taker}")
        if followed.selected != str(taker) or followed.fields.get("to") != "Firm B" or followed.links != [("counterparty", maker[2])]:
            failures.append(f"following the counterparty: {followed.selected!r} {followed.fields!r}")
        # Missing optional fields are left out; nothing reads "undefined".
        rejects = [json.loads(line) for line in (FIXTURES / "synthetic_replace_and_rejects.jsonl").read_text().splitlines()][1:]
        for at, item in enumerate(rejects):
            page = render(browser, profile, f"demo=synthetic_replace_and_rejects&at={at}")
            bad = [k for k, v in page.fields.items() if not v or "undefined" in v or "null" in v or "NaN" in v]
            if bad or page.inspected != str(at):
                failures.append(f"replace_and_rejects at {at}: empty or undefined fields {bad} {page.fields!r}")
            if item.get("msg") == "InvalidCommand" and set(page.fields) != {"msg", "from", "to", "seq", "epoch", "resting", "recorded", "timeNs"}:
                failures.append(f"InvalidCommand fields: {sorted(page.fields)}")
        # Market-data recovery (issue #71): at every position of the captured
        # recording, the page's subscriber status, sequences, books and check
        # equal what the recording says, computed here independently.
        md_lines = [json.loads(line) for line in (ROOT / "viewer" / "recordings" / "md_gap_recovery.jsonl").read_text().splitlines()]
        md_header, md_body = md_lines[0], md_lines[1:]
        level = lambda l: f"{l['side']}:{l['priceTicks']}:{l['quantity']}"
        published, book, previous, published_at, seen = None, None, None, {}, []
        for at, item in enumerate(md_body):
            if item.get("type") == "book" and item["observer"] == "exchange-publisher":
                published = item
                published_at[item["sequence"]] = item["levels"]
            elif item.get("type") == "book":
                previous, book = book, item
            if book is None:
                want_status = "recovering" if any(x.get("observer") == "subscriber-tap" for x in md_body[:at + 1]) else None
            elif book["state"] != "synchronized":
                want_status = book["state"]
            elif published is None or published["sequence"] != book["sequence"]:
                want_status = "behind"
            else:
                want_status = "recovered" if previous and previous["state"] != "synchronized" and book.get("gaps", 0) > 0 else "current"
            page = render(browser, profile, f"demo=md_gap_recovery&at={at}")
            want = (want_status or "", str(book["sequence"]) if book else ("0" if want_status else ""),
                    str(published["sequence"]) if published else "",
                    [level(l) for l in book["levels"]] if book else [], [level(l) for l in published["levels"]] if published else [],
                    "" if not book or book["state"] != "synchronized" else str(published_at.get(book["sequence"]) == book["levels"]).lower())
            got = (page.md.get("status") if page.md else None, page.md.get("sequence") if page.md else None,
                   page.md.get("published") if page.md else None, page.md_levels["md-subscriber"], page.md_levels["md-exchange"], page.md_matches)
            if page.md_panel_hidden or got != want or (want_status and page.node_status.get("subscriber-1") != want_status):
                failures.append(f"md_gap_recovery at {at}: got {got!r} node {page.node_status!r}, expected {want!r}")
            seen.append(want_status)
        facts = md_header["verification"]
        statuses = [s for i, s in enumerate(seen) if s and s != seen[i - 1]]
        if statuses != ["recovering", "current", "behind", "current", "behind", "stale", "recovered", "behind", "current"]:
            failures.append(f"md status sequence {statuses}")
        recovered = render(browser, profile, f"demo=md_gap_recovery&at={seen.index('recovered')}")
        if recovered.md_levels["md-subscriber"] != [level(l) for l in facts["recoveredBook"]]:
            failures.append(f"recovered book {recovered.md_levels!r} is not the verified {facts['recoveredBook']}")
        if not render(browser, profile, "demo=partial_fill_then_cancel&at=3").md_panel_hidden:
            failures.append("the market-data panel shows for an exchange trace")
    if failures:
        print("BROWSER CHECK FAILED\n" + "\n".join(failures))
        sys.exit(1)
    version = subprocess.run([browser, "--version"], capture_output=True, text=True).stdout.strip()
    books = " -> ".join(",".join(v[2]) or "empty" for i, v in enumerate(expected) if body[i].get("type") == "checkpoint")
    print(f"BROWSER CHECK OK positions={len(expected)} seek_paths={len(paths)} messages={len(seen_flows)} trade={expected[-1][3]} "
          f"book {books}; playback autoplay=end 1x=running synthetic=4; "
          f"flow combined+gateway-hops={len(hop_body)} dot-click=selected; "
          f"inspector row=dot×{len(events)} maker-steps={len(steps)} rejects={len(rejects)}; "
          f"md positions={len(md_body)} statuses={'>'.join(statuses)}; browser {version}")


if __name__ == "__main__":
    main()
