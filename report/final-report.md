# Measuring and optimizing latency in electronic trading infrastructure

**An Aeron exchange testbed for controlled performance experiments**

University of Illinois Urbana-Champaign · IE 421 High Frequency Trading · Group 02

Ansh Shah, Bhanu Kunam, Keshav Varma and William Hubbe

## Executive summary

Two deployments of our exchange answered 500 commands per second. From the trader's perspective, they behaved very differently. With shared memory, the median 99th-percentile response time was 13.52 microseconds. With the exchange inside a virtual machine on the same computer, it was 2.52 milliseconds. A throughput chart would have shown two identical lines.

We built a C++20 exchange and a pair of trading clients to study where that difference comes from and when a change in configuration is worth keeping. Aeron carried orders and replies. A separate controller repeated the same trading workload across configurations and checked that every command received an answer.

The most promising setting depended on demand. At 5,000 commands per second, keeping the trader busy while it waited for messages reduced tail latency by 14.9% in the median matched pair. At 500 and 1,000 commands per second it increased the delay. Assigning processes to specific CPUs also looked promising until we repeated the experiment with fresh workloads.

**We kept the default configuration.** The bounded search completed its comparisons and verified recovery, but neither candidate met the threshold for a second round. The study establishes a way to evaluate changes under repeatable demand. Whether an autonomous agent can consistently choose better changes remains open.

<!-- page -->

## 1. Motivation and system objective

### How long does a cancellation take?

Suppose a firm offers ten units for sale. Four trade before the firm decides to withdraw its offer. The trader sends a cancellation. Until the exchange replies, the firm cannot tell whether the remaining six units were canceled or another buyer reached them first.

That uncertainty lasts for the entire wait. It includes any time the trader spent ready to send but unable to run. A matching engine can process the cancellation in a few microseconds and still leave the trader waiting much longer. Counting completed requests tells us little about which part of that interval an engineer should try to shorten.

### The engineering question

Our original goal was to let an autonomous controller tune a distributed exchange. Before giving a controller that responsibility, we needed a reliable way to judge its decisions. A faster response could reflect a more efficient configuration, a lighter workload, or a favorable moment on a shared machine. A missing response could disappear from the latency distribution altogether.

We divided the investigation into three questions.

| Question | How we investigated it |
|---|---|
| How much does deployment affect the wait? | Run matched workloads over local shared memory, loopback UDP and a private VM connection. |
| Which runtime settings help? | Vary polling and CPU placement at several offered rates. |
| When should a change become the default? | Check command accounting, compare repeated trials and reserve fresh seeds for confirmation. |

The exchange supplies a known sequence of economic events against which we can check a systems experiment. A configuration that loses the seller's execution report is unacceptable, however quickly it answers the buyer.

<!-- page -->

## 2. System architecture

### One book, two participants

The trader process represents two firms. Each has its own order identifiers and pair of Aeron streams. The exchange binds each incoming stream to a gateway session. Both sessions submit commands to one application thread, which owns the order book for a single symbol.

| Path | Input or increment | Reply or snapshot | Owner |
|---|---|---|---|
| Firm A | 2001 | 2002 | Gateway session A |
| Firm B | 2003 | 2004 | Gateway session B |
| Market data | 3001 increments | 3002 snapshots | Aggregate book publisher |

The matching engine takes the best available price first and the oldest order at that price next. It stores integer ticks and quantities. A crossing order trades at the resting price. Reducing the quantity at the same price retains priority. Increasing it moves the order to the back of the price level.

### Following the cancellation through the exchange

| Command | Private replies | Resting offer |
|---|---|---|
| A sells 10 at 100 ticks | A receives an acceptance. | 10 at 100 |
| B buys 4 at 100 ticks | B receives acceptance. Each firm receives a fill. | 6 at 100 |
| A cancels the balance | A receives cancellation of six units. | Empty |

Three commands produce five replies and one trade. Treating the two execution reports as separate trades would double the reported volume. Checking only the number of trades would miss a lost fill notification. Our scripted client checks both the event sequence and the book after each step.

The matcher has no clock or transport dependency. Replaying the same ordered commands produces the same transitions. A seeded workload fixes the intended demand, but the exchange can poll the two routes in a different order. We therefore validate the outcome of each trial independently.

<!-- page -->

### Messaging and deployment

```mermaid
flowchart LR
    A[Trader process]
    B[Aeron publication]
    C[Exchange process]
    A --> B --> C
    C -->|Private replies via Aeron| A
```

Simple Binary Encoding (SBE) defines the layout of orders and events. The build generates C++ codecs from versioned schemas. Aeron publications and subscriptions carry the encoded messages. A successful publication tells the trader that the transport accepted the bytes. Only an application reply tells it how the exchange processed the command.

| Layout | Trader and exchange | Media drivers |
|---|---|---|
| Local IPC | Separate processes on one Linux host | One shared driver |
| Loopback UDP | Two endpoints on one Linux kernel | One per endpoint |
| Guest UDP | Host trader and exchange in a Linux VM | One per endpoint |

An offer can encounter backpressure. The sender retries the same encoded message within a deadline. If the exchange changes the book and then cannot publish the reply, the trader has an uncertain outcome. We fail the trial. Restarting safely after such a failure would require persistent state and a reconciliation protocol.

### Two views of the same trade

Private execution reports tell each firm what happened to its own order. A separate publisher reports aggregate quantity at each price level. A subscriber can therefore see the offer drop from ten to six without learning the seller's identity.

If a subscriber misses the update, its view can remain wrong after the private replies have arrived. Sequence numbers expose the gap. The subscriber marks its book stale, rebuilds from a usable snapshot and applies subsequent updates in order. Section 7 describes how we checked that the rebuilt book agreed with the exchange.

The Python controller starts processes and evaluates evidence outside the matching thread. We enable the event tap for demonstrations and keep it off during timed workloads. This separates the cost of inspecting individual orders from the latency we want to measure.

<!-- page -->

## 3. Why configuration affects response time

### What happens between orders

At a steady 500 commands per second, two milliseconds separate scheduled commands. At 5,000 per second the interval falls to 200 microseconds. A trader can spend much of the first interval waiting for work. How it waits changes how quickly it notices a reply.

A yielding trader offers the scheduler a chance to run another task when no message is available. A spinning trader keeps polling. Spinning can notice a reply sooner, but it competes for CPU time with the exchange and media driver. Pinning each role to a CPU constrains where it runs. Other work can still run there. These competing effects make the preferred setting an experimental question.

### Why the arrival schedule matters

Consider a 20 ms stall during a workload of 1,000 commands per second. A client that waits for each reply before submitting the next command can have just one request exposed to the stall. A client on an independent schedule has about twenty commands due in that interval.

| During a stall | After processing resumes |
|---|---|
| A closed-loop client waits for its outstanding reply. | It resumes sending. The absent arrivals leave no delay samples. |
| An open-loop generator keeps the schedule. | It records late sends, outstanding work and expired requests. |

We used a closed-loop ping test to check connectivity. For performance experiments the generator schedules commands independently of replies. A slow system must account for demand even when the trader cannot publish on time.

### Why examine the tail?

The 99th percentile, or p99, describes the delay near the slowest one percent of observed answers. It says nothing about the commands that never received one. We report throughput, deadline outcomes and latency together so that a system cannot appear faster simply by dropping its slowest work.

<!-- page -->

## 4. Experimental methodology

### Starting the clock

Suppose a trader gets CPU time 80 µs after an order is due, publishes it at 85 µs and receives a reply at 100 µs. A timer started at publication reports 15 µs. The trader has already waited 85 µs by the time that timer starts.

| Trader clock interval | Example | What it includes |
|---|---|---|
| Scheduled to published | 85 µs | Scheduling, preparation and offer retries |
| Published to answered | 15 µs | Transport, exchange work and reply polling |
| Scheduled to answered | 100 µs | Full delay against the workload schedule |

For each answered command, the first two intervals sum to the third. Their separate p99 values generally do not add because different commands can occupy each distribution's tail. We record the full interval directly in a histogram and use its p99 as our primary outcome.

All three timestamps come from the trader's clock. This allows a host to measure a round trip to a guest without synchronizing their clocks. It cannot tell us how much time the outbound packet spent on the network. The exchange's optional local timers describe work within that process.

### Environment and controls

The December 19 Release campaigns ran on Ubuntu 26.04.1 LTS with an Intel Core Ultra 9 185H, 22 allowed logical CPUs and the powersave governor. We did not reserve cores or control all competing work. The guest shared the same physical machine. An earlier diagnostic evaluation used a separate WSL2 laptop.

We launched fresh sessions, paired configurations by seed and workload digest, and retained per-trial histograms and accounting records in the research archive. The published extracts preserve trial identities and summary values. These results describe the historical builds and operating conditions.

<!-- page -->

### Workload and trial selection

The reference workload schedules 500 commands per second for ten seconds after a two-second warm-up. A two-second drain allows pending replies to arrive. It samples prices from 95 to 105 ticks and sizes from one to twenty units. The cancellation setting is 20%, with the unknown-cancel parameter set to 5%.

The sender has 50 ms to publish and the trader allows 500 ms for a response. A correlated rejection answers a command. A failed send or missing reply does not. We reconcile scheduled work before interpreting a latency histogram.

| Selected campaigns | Completed trials | Comparison |
|---|---|---|
| Load sweeps | 40 | Four rates, five seeds, two sweeps |
| Polling | 30 | Five pairs at each of three rates |
| Drain cap | 6 | Three pairs at 1,000/s |
| CPU placement | 64 | Driver, exchange and combined placement |
| Bursts and steady controls | 30 | Three matched traffic profiles |
| Local topology | 12 | Two smoke runs and five pairs |

These 182 completed trials describe selected campaigns. We kept pilots and interrupted attempts in the CSV. We used the completed repeat sweep in place of an interrupted attempt. The guest pairs, deliberate pauses and market-data checks are separate supplemental observations.

### Reading the comparisons

A five-second load trial at 500/s contributes 2,500 scheduled commands. A three-second polling trial at the same rate contributes 1,500. We compute p99 within each trial and report the median of those trial values. Pooling all responses would give longer or faster runs greater influence.

For polling, we also calculate the percentage change within each matched pair and take the median of those changes. That statistic can differ from the percentage change between the two column medians.

<!-- page -->

## 5. Results and interpretation

### 5.1 How much demand could the exchange sustain?

Both load sweeps answered the scheduled workload through 10,000 commands per second. At that rate, all ten five-second trials kept up. The experiment establishes a demonstrated rate over short windows. We never reached a confirmed saturation point.

![Figure 1. Each point represents a five-second trial. Lines join medians of five trials at each rate.](../research/study/load.png)

| Commands/s | First sweep p99 | Repeat p99 |
|---|---|---|
| 500 | 30.063 µs | 13.359 µs |
| 1,000 | 18.191 µs | 8.303 µs |
| 5,000 | 8.047 µs | 3.769 µs |
| 10,000 | 8.131 µs | 3.975 µs |

The surprising result was at the low end. The slowest tail in each sweep occurred at 500/s. A trader that yields between widely spaced commands may spend more time waiting to run again. We would need scheduling observations under a fixed power policy to test that explanation.

The second sweep randomized the rate order within each seed. Seeds and time of day also changed. The shift between sweeps was large enough that comparing a new configuration today with yesterday's baseline could easily mislead us. For subsequent comparisons we examined matched trials.

<!-- page -->

### 5.2 Deployment changed the wait at equal throughput

We first kept both processes on the host and replaced the shared-memory connection with two drivers and loopback UDP. At 1,000 commands per second, median p99 increased from 10.631 µs to 981.503 µs. The difference appeared even before introducing a guest operating system.

![Figure 2. Five matched pairs per comparison. Each panel has its own offered rate. The latency scale is logarithmic.](../research/study/topology.png)

We then compared local IPC with a trader on the host and the exchange inside a virtual machine. At 500 commands per second, the two layouts sustained the same demand. Median p99 rose from 13.519 µs to 2,523.135 µs, a factor of about 187.

At this rate a new command is due every 2,000 µs. Near the tail of the guest distribution, a trader could therefore have another command due before the previous answer arrived. The open-loop schedule lets both requests exist at once.

### What the comparison identifies

Driver count, kernel networking, process placement, guest scheduling and runtime differences all changed across layouts. Dividing the guest delay by two would not establish network travel time. Subtracting the loopback result from the guest result would also mix two offered rates.

To isolate virtualization, we would repeat both UDP layouts at the same rate, hold driver placement and software versions fixed, and collect scheduler observations alongside trader timing.

<!-- page -->

### 5.3 The effect of polling changed with demand

We held the drain cap at 64 and changed what the trader did when it found no messages. Each line below joins trials with the same workload plan. A downward line means spinning reduced the trader's scheduled-response p99.

![Figure 3. Five matched pairs per rate. The vertical scales differ across panels.](../research/study/tuning.png)

| Commands/s | Yield p99 | Spin p99 | Median paired change |
|---|---|---|---|
| 500 | 23.087 µs | 25.135 µs | +8.9% |
| 1,000 | 18.463 µs | 21.775 µs | +18.3% |
| 5,000 | 7.659 µs | 6.243 µs | −14.9% |

At the two lower rates, spinning increased the typical paired delay. At 5,000/s the direction reversed. A controller trained only on the busiest workload might choose a setting that made the trader slower during quieter periods.

None of the three comparisons passed our adoption rule. A 14.9% median improvement can coexist with individual spinning trials that are slower than some yielding trials. We would repeat the 5,000/s comparison with fresh seeds and collect CPU consumption under identical instrumentation before recommending a change.

The experiment leaves a narrower question for future work. How much additional CPU time would a trader spend to obtain a repeatable reduction in tail latency at high demand?

<!-- page -->

### 5.4 A promising CPU assignment weakened on repeat

At 1,000 commands per second, we assigned the trader, exchange and driver to specific CPUs. The slowest pinned trial measured 21.711 µs at p99. Even the fastest unpinned trial took 23.359 µs. The first three pairs gave us a reason to test the assignment again.

| 1,000/s comparison | Pairs | Default median | Pinned median |
|---|---|---|---|
| Discovery | 3 | 27.727 µs | 21.439 µs |
| Confirmation | 5 | 29.023 µs | 26.239 µs |

The reduction between medians fell from 22.7% to 9.6%. More importantly, the confirmation trials overlapped. The slowest pinned result was 28.863 µs and the fastest default result was 25.055 µs. A rule requiring every pinned result to beat every default result now failed.

### Checking other rates

We also compared the same roles at two other offered rates. Each row summarizes three pairs. We kept these trials separate from the 1,000/s confirmation because changing demand can change the scheduling behavior under investigation.

| Commands/s | Default median p99 | Pinned median p99 |
|---|---|---|
| 500 | 18.703 µs | 20.495 µs |
| 5,000 | 5.363 µs | 5.615 µs |

Neither row favored pinning by the difference between medians. The assignment restricted the CPUs available to each process while leaving those CPUs open to other tasks. A repeat on reserved cores would answer a different question about isolation.

The confirmation decision is conservative. It may reject a useful average improvement on a noisy machine. For a controller authorized to change a default automatically, we preferred to retain the existing setting when the trial ranges overlapped.

<!-- page -->

### 5.5 A queue can recover after the deadline has passed

We paused the exchange for 1.5 seconds on three occasions. Once it resumed, the backlog returned to its starting threshold in about five milliseconds. By then, hundreds of commands had already exceeded the trader's response deadline.

![Figure 4. First pause trial. Zero marks exchange resume. The right panel expands the first milliseconds of recovery.](../research/study/recovery.png)

| Pause | Peak unresolved | Sampled recovery | Timeouts |
|---|---|---|---|
| 1 | 2,244 | 5.21 ms | 725 |
| 2 | 2,242 | 4.53 ms | 728 |
| 3 | 2,280 | 4.38 ms | 728 |

An additional 58, 58 and 59 sends failed in the respective trials. These failures occurred before a reply could be expected.

We required two successive observations at or below the pre-pause threshold, at most 2.5 ms apart. That rule measures when the sampled backlog settled. A dashboard showing only the current queue would have looked healthy shortly after resume. The timeout counter preserves what the trader experienced during the interruption.

### Brief bursts were harder to observe

Five runs alternated a base rate of 200/s with 20 ms peaks of 5,000/s every 250 ms. The steady control offered the same average of 584/s. Across 60 burst windows, sampled unresolved work never exceeded the corresponding control maximum.

A short excursion could have occurred between samples. Without an observed rise we cannot locate the start of recovery, so we leave its duration unavailable. Recording zero would turn a sampling limit into a performance claim.

<!-- page -->

## 6. Automated configuration evaluation

### What counts as a better setting?

We gave the controller two choices to make. Should a candidate qualify for independent confirmation? If it qualifies, should it replace the current setting? Both decisions use the same checks.

| Stage | Requirement in the reference comparison |
|---|---|
| Workload | Each matched pair uses the same plan and seed. |
| Accounting | All 5,000 commands per trial are sent and answered. No timeouts or unresolved work remain. |
| Throughput | Every run sustains at least 495 answers per second against a target of 500. |
| Tail latency | The highest candidate scheduled p99 is below the lowest reference p99. |
| Response path | Median publication-to-answer p99 does not increase. |

The last check matters because a change can shorten the wait before sending while slowing the rest of the order path. The range comparison is an engineering policy. It supplies neither a confidence interval nor a statistical significance test. Adding trials also makes complete separation harder to achieve.

### What the search selected

The controller compared spinning with a drain cap of 32 and yielding with a cap of 32 against yielding with a cap of 64. The cap limits the amount of work drained in a polling pass. Each comparison used three matched seeds. A qualifying winner would face three new seeds, 25 through 27.

Neither candidate qualified. The controller retained yield/64 and both subsequent reference health checks passed. The separate CPU placement investigation in Section 5 reached confirmation. The bounded search stopped earlier because it had no eligible winner.

Before launching a trial, the controller records the prior configuration in a journal. A failed comparison can therefore trigger a return to that setting and a health check. If restoration itself fails, the journal remains available for recovery.

<!-- page -->

### Diagnosis across machines

Choosing what to test is harder than evaluating a proposed change. We built a rule-based classifier that compares each trial with controls. It records the measurements, thresholds and rule that support a diagnosis. Only proposals within the controller's allowed settings can proceed to an experiment.

A slow sender illustrates the ambiguity. The trader may fall behind its schedule because it rarely gets CPU time. It may also be trying to offer messages to a full transport buffer. A late-send counter alone cannot distinguish the two. The classifier also checks publication backpressure and the time from publication to reply.

| Held-out evaluation | Labels matched | Intended backpressure cases matched |
|---|---|---|
| WSL2, first run | 11 of 15 | 0 of 3 |
| WSL2, second run | 11 of 15 | 0 of 3 |
| Separate Linux Release evaluation | 7 of 15 | 0 of 3 |

The WSL2 runs repeated the same held-out scenarios. They do not constitute thirty independent cases. In the separate evaluation, none of the three drain-starvation scenarios matched its intended label either.

### What did the classifier miss?

The held-out burst produced much less queueing than the calibration workload. The measured counters did not satisfy the backpressure rule, even though the scenario was designed to create pressure. A scenario label captures the experimenter's intent. Establishing whether the intended condition occurred requires independent evidence.

This distinction limits what we can claim about diagnostic accuracy. The next evaluation should first verify the induced condition, mark unsuccessful injections separately, and only then score the classifier. Otherwise a controller could receive credit for recommending a change when the system was already healthy.

<!-- page -->

## 7. Monitoring and operational verification

### Reconstructing a trade

The offline replay lets a reviewer verify our opening cancellation example without running the exchange. Open viewer/index.html and select **Play example order**. Step through the event timeline. At the first execution report, the opposite side of the trade still needs its notification. After both reports arrive, the displayed trade quantity should remain four.

The viewer uses recorded checkpoints to show the resting book. Seeking backward and forward should produce the same state as stepping through from the beginning. Synthetic traces illustrate additional gateway hops. They are labeled separately because the exchange tap observes a combined process.

### Reconstructing the market

The gap-recovery recording shows two books, one authoritative and one maintained by the subscriber. The subscriber can briefly be behind while an update is in transit. A sequence gap is different. It tells the subscriber that applying the next increment alone could leave an incorrect quantity at another price.

We checked the reconstructed book against exchange state after three injected gaps. The books agreed in all three cases. This validates recovery of the market view in the tested scenarios. It does not establish whether an order committed before a process crash could be recovered.

### Choosing an observer

| Question | Evidence | Limitation |
|---|---|---|
| Did the right participant receive the fill? | Correlated reply and trade IDs | Requires both sides of the trade |
| Did a subscriber fall behind? | Matched stream positions and sequence gaps | Positions need the same stream and session |
| Where did the trader wait? | Scheduled and published timestamps | No one-way network breakdown |
| Did a service recover? | Backlog samples and timeout totals | Samples can miss brief excursions |

The optional monitoring stack displays operational trends. For configuration decisions we use the trial records, which preserve the workload and outcomes even after a dashboard has returned to normal.

<!-- page -->

## 8. Problems encountered and engineering lessons

### A failed experiment can resemble a capacity limit

One campaign stopped because it could not reserve enough storage. A load sweep was interrupted after three completed trials. If we had recorded only the last attempted rate, either failure could have been mistaken for exchange saturation.

We kept the incomplete campaign and assigned a separate identity to its replacement. A reviewer can distinguish a trial that never started from a trial that sent orders and missed deadlines. An estimate of maximum throughput requires repeated failures attributable to demand.

### The clock can hide the problem

An early connectivity check started the timer near the send attempt. It answered a useful question about transport round trips. It could not measure how long a scheduled order had already waited for the trader to run. Recording the scheduled time gave us a second interval to inspect before blaming the exchange.

The same reasoning applies to recovery. The backlog returned to its threshold within milliseconds of resume, yet the trader had already recorded hundreds of timeouts. The current queue and the accumulated deadline count answer different operational questions.

### A favorable median can be a poor reason to switch

The CPU placement experiment produced the clearest example. All three discovery pairs favored pinning. In confirmation, a single default run finished faster at p99 than several pinned runs. The median still favored the candidate, but our confidence in adopting it had changed.

We chose the acceptance rule before interpreting the result. Relaxing it after seeing the confirmation data would have made the same observations serve as both the design of the rule and the test of that rule. A less conservative policy is worth evaluating on a fresh set of trials, especially if future experiments quantify the cost of retaining a slower default.

<!-- page -->

## 9. Recommended future work

### Establish a controlled reference

Repeat the load sweep on reserved CPU cores under a recorded power policy. Interleave configurations within each rate, record scheduler activity and extend the measurement windows. When a rate misses the target, distinguish late or missing work from a setup failure and repeat the rate independently. This would put an upper bound on capacity and test the scheduling explanation for the unusually slow 500/s results.

### Compare experiment selection strategies

A useful first agent would receive a completed trial, name a suspected bottleneck, cite the supporting measurements and propose one allowed experiment. The controller would retain responsibility for workload generation, correctness checks, confirmation and rollback.

Give the agent, the frozen rules and the fixed search the same trial budget. Compare confirmed improvements on unseen workloads, unnecessary interventions, CPU cost and trials spent per improvement. Include healthy workloads where retaining the default is the right decision. The measured weak transfer of the diagnostic rules provides a concrete baseline.

### Separate physical placement from virtualization

Begin with a pair of Compute Engine instances in one zone, then repeat the same workload across zones while holding machine type and software constant. Record actual cost per million completed responses alongside tail latency, missed deadlines and setup costs. The repository includes a Terraform design. We did not deploy it or measure cloud costs.

## 10. Conclusion

Our exchange showed that two systems can answer the same number of commands while exposing traders to very different waits. Polling results changed direction with demand, and the strongest CPU placement result weakened on repeat.

The controller kept yield/64. We demonstrated that it could reject candidates and check recovery. The next question is whether better experiment selection can find a repeatable improvement within a fixed budget while preserving every participant's order and execution history.

<!-- page -->

## Appendix A. Reproducing the study

### Inspect the historical measurements

Start with the [study guide](../research/study/report.md). The [trial CSV](../research/study/data/trials.csv) contains campaign names, seeds, settings, counts, latency summaries and manifest hashes. The [supplement](../research/study/data/supplement.json) contains the guest, burst, pause and recovery observations. Run the [notebook](../research/study/analysis.ipynb) with Python, IPython and Matplotlib to rebuild Figures 1–4.

For CPU placement, select complete rows from placement-all, placement-all-confirm and placement-all-expanded. Group by campaign, offered rate and label. Divide response_p99_ns by 1,000 before reporting medians in microseconds. Keep each seed paired with its corresponding baseline. The [study inventory](../research/README.md) explains archive boundaries.

### Run a fresh comparison

On a Linux host with the [pinned dependencies](../docs/development/dependencies.md) and socket access, run these commands from the repository root.

```bash
cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure
python3 research/preflight.py
python3 research/study/study.py baseline
```

The final command previews a new plan. Review the environment and workload before adding --execute. Keep fresh results separate from the historical extracts. The follow-up protocol uses longer windows and different seeds. See the [release checks](../docs/development/verification.md) for current verification limits.

### Technical references

- [Exchange architecture and state ownership](../docs/architecture/overview.md)
- [Matching rules and priority](../docs/architecture/matching-rules.md)
- [Timing definitions and clock domains](../docs/experiments/measurement.md)
- [Configuration evaluation and recovery](../docs/experiments/optimization.md)
- [Diagnostic rules and held-out results](../docs/experiments/diagnosis.md)
- [Market-data recovery contract](../docs/architecture/market-data.md)

<!-- page -->

## Appendix — Team Bios

### Ansh Shah

Ansh built the Aeron trading adapters and market-data publisher, configured UDP transport, and set up the local VM testbed. He wrote Terraform for the proposed cloud deployment and built the experiment controls, reproducible trial runner, and analysis workflows used to compare latency, transport behavior, and recovery across configurations.

[LinkedIn](https://www.linkedin.com/in/anshs527/) · [GitHub](https://github.com/anshs527/)

### Bhanu Kunam

Bhanu documented the exchange’s matching rules, implemented gateway order validation, and built the market-data consumer. He also added CI guards, Terraform checks, and Docker-based tooling for running the test suite.

[LinkedIn](https://www.linkedin.com/in/bhanuprakash-kunam/) · [GitHub](https://github.com/Bhanu-Kunam)

### Keshav Varma

Keshav implemented the limit order book, defined the order protocol and codecs, and added end-to-end order replacement and deterministic open-loop workloads. He also built the browser replay viewer and its trace export, playback controls, order flow, and market-data recovery views.

[LinkedIn](https://www.linkedin.com/in/keshav-v9/) · [GitHub](https://github.com/keshav-v9)

### William Hubbe

William developed trading acceptance tests that checked the live book and exchange behavior during a crash. He added HdrHistogram latency recording to the workload trader and built a bottleneck diagnosis tool, which he evaluated on held-out runs.

[LinkedIn](https://www.linkedin.com/in/william-hubbe/) · [GitHub](https://github.com/Will-Hubbe)
