"""Deterministic bottleneck rules (issue #35, docs/diagnosis.md).

This file is the frozen unit: diagnosis.py records its SHA-256 as rulesSha256,
and the held-out split refuses to run when it differs from the freeze record.
Thresholds were calibrated on the training split only.

Each rule compares one diagnostic trial (the case) with healthy references from
the same split and session: the per-key median of the split's control trials
(the control spec at yield/64) and of its spin-reference trials (the same spec
at spin/64). Every test made is cited as evidence, with the metric keys and
values it read, whether or not it held. Ratios use exact fractions.
"""
from fractions import Fraction
import operator

RULES_VERSION = 1

THRESHOLDS = {
    # R-BP: commands queue behind a blocked transport: the median service time
    # (published -> answer) grows far above the control while the trader's
    # offers meet backpressure. (Offer p99 was not usable: on the training runs
    # it was higher at 100-500/s than at 100k/s, and backpressured offers were
    # fewer than 1% of sends.)
    "bp.serviceP50Ratio": Fraction(10),
    # R-GEN: the single trader loop falls behind its schedule. Healthy 500/s
    # training runs reached 1.15% late sends and 1.17 ms lag p99, so both
    # tests must hold, with margin; saturated 100k/s runs reached 3.8-5.4%.
    "gen.lateSendFraction": Fraction(3, 100),
    "gen.sendLagP99LateThresholds": 5,
    # R-DRAIN: answers wait unread behind a small drain cap: service p99 rises
    # and the exchange's event publication meets backpressure.
    "drain.serviceP99Ratio": Fraction(5),
    "drain.maxDrainCap": 4,
    # R-IDLE: wake-up cost of yielding dominates at a low offered rate.
    "idle.maxRate": 200,
    "idle.serviceP50Ratio": Fraction(3, 2),
    # Healthy gates: all answered, at least 99% of the offered rate.
    "healthy.minAnswerFraction": Fraction(99, 100),
}

LABELS = ("no-bottleneck", "transport-backpressure", "client-loop-saturation",
          "drain-starvation", "idle-wakeup", "inconclusive")
RULE_LABELS = {"R-BP": "transport-backpressure", "R-GEN": "client-loop-saturation",
               "R-DRAIN": "drain-starvation", "R-IDLE": "idle-wakeup"}
# A blocked send or a blocked exchange stops the loop, so both also produce
# lateness: R-BP and R-DRAIN explain R-GEN. Any other combination is a conflict.
PRECEDENCE = {frozenset({"R-BP", "R-GEN"}): "R-BP", frozenset({"R-DRAIN", "R-GEN"}): "R-DRAIN"}

# Every key a rule reads. Counters come from the #27 Prometheus export.
CASE_KEYS = ("latency.service.all.p50", "latency.service.all.p99", "latency.sendLag.p99",
             "measurement.sent", "measurement.lateSends", "measurement.sendFailed",
             "measurement.unsent", "measurement.timedOut", "offeredRate",
             "achievedAnswerRate", "spec.lateThresholdUs", "client.idle", "client.drainCap",
             "counter.backpressure.workload_trader", "counter.backpressure.local_exchange")
CONTROL_KEYS = ("latency.service.all.p50", "latency.service.all.p99")
SPIN_KEYS = ("latency.service.all.p50",)
COMPARATORS = {">=": operator.ge, ">": operator.gt, "<": operator.lt, "<=": operator.le,
               "==": operator.eq}


class Missing(Exception):
    pass


def _get(evidence, key):
    value = evidence.get(key)
    if value is None:
        raise Missing(key)
    return value


class _Rule:
    """Collects the tests one rule makes; it fires when all of them hold.

    Each evidence entry names the test, the metric keys and values it read from
    the case, control or spin reference, the compared value, the comparator,
    the threshold and whether the test held.
    """

    def __init__(self, name):
        self.name, self.evidence = name, []

    def check(self, test, cited, value, comparator, threshold, holds=None):
        if holds is None:
            holds = COMPARATORS[comparator](value, threshold)
        self.evidence.append({"rule": self.name, "test": test, "cited": cited,
                              "value": _plain(value), "comparator": comparator,
                              "threshold": _plain(threshold), "holds": bool(holds)})
        return holds

    @property
    def fired(self):
        return all(entry["holds"] for entry in self.evidence)


def _plain(value):
    if isinstance(value, Fraction):
        return str(value) if value.denominator != 1 else value.numerator
    return value


def _cite(case, *keys):
    return {"case": {key: _get(case, key) for key in keys}}


def _ratio(rule, key, case, reference, label, comparator, threshold):
    """case[key] / reference[key] compared with threshold, as an exact fraction."""
    numerator, denominator = _get(case, key), _get(reference, key)
    if denominator <= 0:
        raise Missing(f"{label}.{key} is not positive")
    return rule.check(f"{key} / {label} {key}", {"case": {key: numerator},
                                                   label: {key: denominator}},
                      Fraction(numerator, denominator), comparator, threshold)


def _rules(case, control, spin):
    t = THRESHOLDS
    late_ns = _get(case, "spec.lateThresholdUs") * 1000
    sent = _get(case, "measurement.sent")
    if sent <= 0:
        raise Missing("measurement.sent is zero")
    rules = []

    bp = _Rule("R-BP")
    _ratio(bp, "latency.service.all.p50", case, control, "control", ">=",
           t["bp.serviceP50Ratio"])
    bp.check("counter.backpressure.workload_trader > 0",
             _cite(case, "counter.backpressure.workload_trader"),
             _get(case, "counter.backpressure.workload_trader"), ">", 0)
    rules.append(bp)

    gen = _Rule("R-GEN")
    gen.check("measurement.lateSends / measurement.sent",
              _cite(case, "measurement.lateSends", "measurement.sent"),
              Fraction(_get(case, "measurement.lateSends"), sent), ">=",
              t["gen.lateSendFraction"])
    gen.check("latency.sendLag.p99 >= k * lateThresholdUs * 1000",
              _cite(case, "latency.sendLag.p99", "spec.lateThresholdUs"),
              _get(case, "latency.sendLag.p99"), ">=",
              t["gen.sendLagP99LateThresholds"] * late_ns)
    rules.append(gen)

    drain = _Rule("R-DRAIN")
    drain.check("client.drainCap <= drain.maxDrainCap", _cite(case, "client.drainCap"),
                _get(case, "client.drainCap"), "<=", t["drain.maxDrainCap"])
    _ratio(drain, "latency.service.all.p99", case, control, "control", ">=",
           t["drain.serviceP99Ratio"])
    drain.check("counter.backpressure.local_exchange > 0",
                _cite(case, "counter.backpressure.local_exchange"),
                _get(case, "counter.backpressure.local_exchange"), ">", 0)
    rules.append(drain)

    idle = _Rule("R-IDLE")
    idle.check("client.idle == yield", _cite(case, "client.idle"), _get(case, "client.idle"),
               "==", "yield")
    idle.check("offeredRate <= idle.maxRate", _cite(case, "offeredRate"),
               _get(case, "offeredRate"), "<=", t["idle.maxRate"])
    _ratio(idle, "latency.service.all.p50", case, spin, "spinReference", ">=",
           t["idle.serviceP50Ratio"])
    rules.append(idle)
    return rules


def healthy_gates(case):
    t = THRESHOLDS
    gate = _Rule("healthy")
    for key in ("measurement.sendFailed", "measurement.unsent", "measurement.timedOut"):
        gate.check(f"{key} == 0", _cite(case, key), _get(case, key), "==", 0)
    offered = _get(case, "offeredRate")
    gate.check("achievedAnswerRate >= minAnswerFraction * offeredRate",
               _cite(case, "achievedAnswerRate", "offeredRate"), _get(case, "achievedAnswerRate"),
               ">=", t["healthy.minAnswerFraction"] * offered)
    return gate


def classify(case, control, spin):
    """Return {label, rule, rulesFired, evidence, reason} for one diagnostic case."""
    try:
        rules = _rules(case, control, spin)
        gate = healthy_gates(case)
    except Missing as missing:
        return {"label": "inconclusive", "rule": None, "rulesFired": [], "evidence": [],
                "reason": f"missing or invalid evidence: {missing}"}
    evidence = [entry for rule in rules for entry in rule.evidence] + gate.evidence
    fired = sorted(rule.name for rule in rules if rule.fired)
    if not fired:
        if gate.fired:
            return {"label": "no-bottleneck", "rule": None, "rulesFired": [],
                    "evidence": evidence, "reason": "no rule fired and the healthy gates hold"}
        return {"label": "inconclusive", "rule": None, "rulesFired": [], "evidence": evidence,
                "reason": "no rule fired but the healthy gates fail"}
    if len(fired) == 1:
        winner = fired[0]
    else:
        winner = PRECEDENCE.get(frozenset(fired))
        if winner is None:
            return {"label": "inconclusive", "rule": None, "rulesFired": fired,
                    "evidence": evidence, "reason": "conflicting rules: " + ", ".join(fired)}
    return {"label": RULE_LABELS[winner], "rule": winner, "rulesFired": fired,
            "evidence": evidence, "reason": f"{winner} fired"}


def propose(label, settings):
    """Map a diagnosis to one allowlisted setting change, or (None, reason)."""
    idle, drain = settings
    if label == "client-loop-saturation":
        if idle == "yield":
            return (("spin", drain), "spin removes the yield between loop iterations")
        if drain > 1:
            return ((idle, drain // 2), "a smaller drain cap returns to sending sooner")
        return (None, "no allowlisted setting is left to try")
    if label == "drain-starvation":
        return (((idle, 64), "drain the backlog in fewer loop iterations") if drain < 64
                else (None, "the drain cap is already at its maximum"))
    if label == "idle-wakeup":
        return ((("spin", drain), "poll again immediately instead of yielding")
                if idle == "yield" else (None, "already spinning"))
    if label == "transport-backpressure":
        return (None, "no allowlisted setting changes the IPC term length or exchange capacity")
    if label == "no-bottleneck":
        return (None, "nothing to change")
    return (None, "an inconclusive diagnosis proposes nothing")
