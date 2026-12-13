# Training S3 transport backpressure: 5 ms bursts far above the exchange's
# service rate fill the 64 KiB IPC term so offers block.
# seed=22 is a placeholder; diagnosis.py substitutes each split seed.
name=backpressure
seed=22
symbolId=1
clients=2
profile=burst
rate=500
burstRate=1000000
burstPeriodMs=1000
burstLengthMs=5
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
