# Held-out S3 transport backpressure: 8 ms bursts at 500k/s every 800 ms (training: 5 ms at 1M/s every 1 s).
# Written after training calibration, before the freeze; never used to set rules.
# seed=22 is a placeholder; diagnosis.py substitutes each split seed.
name=backpressure
seed=22
symbolId=1
clients=2
profile=burst
rate=400
burstRate=500000
burstPeriodMs=800
burstLengthMs=8
warmupMs=1000
measureMs=4000
drainMs=2000
sendTimeoutMs=500
responseTimeoutMs=500
lateThresholdUs=1000
cancelPercent=20
unknownCancelPercent=5
priceMin=95
priceMax=105
quantityMin=1
quantityMax=20
maxCommands=10000000
