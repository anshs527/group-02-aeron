# Held-out S2 drain starvation: 30k commands/s with drainCap=2 (training: 35k, drainCap=1).
# Written after training calibration, before the freeze; never used to set rules.
# seed=22 is a placeholder; diagnosis.py substitutes each split seed.
name=drain
seed=22
symbolId=1
clients=2
profile=steady
rate=30000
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
