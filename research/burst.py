"""Precompute the schedule exposure for existing deterministic burst workloads."""
# Allow direct execution from a checkout without installing the package.
if __package__ in (None, ""):
    import sys
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from optimizer.experiment import require


def exposure(rate, peak, period_ms, length_ms, warmup_ms, measure_ms):
    require(1 <= rate < peak <= 100_000, "invalid burst rates")
    require(2 <= period_ms <= 10_000 and 0 < length_ms < period_ms,
            "invalid burst period or duration")
    require(0 <= warmup_ms <= 10_000 and 0 < measure_ms <= 30_000, "invalid burst phases")
    end = warmup_ms + measure_ms
    scheduled = warmup_count = 0
    markers = []
    for start in range(0, end, period_ms):
        burst_end = min(start + length_ms, end)
        period_end = min(start + period_ms, end)
        for begin, stop, segment_rate in ((start, burst_end, peak),
                                           (burst_end, period_end, rate)):
            count = ((stop - begin) * segment_rate + 999) // 1000
            scheduled += count
            covered = max(0, min(stop, warmup_ms) - begin)
            warmup_count += (covered * segment_rate + 999) // 1000
        if burst_end > warmup_ms:
            markers.append([max(start, warmup_ms) - warmup_ms, burst_end - warmup_ms])
    count = scheduled - warmup_count
    offered = count * 1000 // measure_ms
    require(offered > 0, "empty burst measurement cohort")
    return {"count": count, "offeredRate": offered, "minRate": -(-offered * 99 // 100),
            "warmupCount": warmup_count, "markersMsFromMeasurementStart": markers,
            "totalPlanned": scheduled}
