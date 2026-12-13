# Agrarian Core 2.1.13

This release corrects local mining-rate reporting. The previous estimator
could overstate the initial rate and misattribute overlapping CPU/GPU batches
to measurement windows. The updated estimator uses monotonic batch start and
completion times for solo CPU mining and the desktop pool CPU/GPU worker.

This is a telemetry and mining-display correction only. It does not change
consensus, proof-of-work or proof-of-stake validation, difficulty, block
rewards, pool payout behavior, network protocol, wallet storage, or game
payments. It is not a mandatory consensus upgrade.

Desktop miners should update to see corrected local rates. Daemon operators
who use the local `gethashespersec` PoW-mining telemetry should update to get
the correction there as well. Nodes that do not mine locally may remain on
their current release without affecting network compatibility.

Back up the wallet and shut it down normally before installing. Verify the
OpenPGP-signed checksum manifest before installing a downloaded package.
Windows installers are not Authenticode-signed; keep endpoint protection
enabled.
