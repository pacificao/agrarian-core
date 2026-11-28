# Mainnet hybrid activation runbook

**Release status:** [Core 2.1.0](https://github.com/pacificao/agrarian-core/releases/tag/v2.1.0)
and later schedule the new mainnet rules at block **10,000**. Mainnet uses
the old rules through block 9,999. This document is a rehearsal and rollout
checklist, not confirmation that mainnet has crossed the boundary. Never
pass the regtest options to a production daemon or infer activation from its
binary version. For the live tip and exchange launch gates see the
[integration guide](https://agrariancoin.com/exchange-integration).

## Original pre-release gates and rehearsal references

1. Complete both normal and delayed-modifier multi-peer rehearsals. Require
   agreement on a competing branch with a branch-local stake origin, on a tie,
   and after restart and reindex. Also verify accumulator stake handling and
   modifier metadata reconstruction with public-network rules. No live wallet
   keys are necessary for these tests.
   Mainnet's current accumulator staking context requires the Zerocoin v2
   height (`999999999`); verify a rehearsal at 10,000 cannot bypass that
   independent legacy restriction. This does not authorize enabling zAGR.
2. Calibrate the PoW starting target and the separate PoS starting bound
   against their own participation. Derive the fixed fork-score references
   from those exact targets; do not freeze a raw mixed-era retarget estimate.
   Run both-only and shared participation, low participation, proof return,
   and PoW sunset cases. Do not treat observed wallet balances as participating
   stake. Compare results to the [offline snapshot report](split-difficulty.md).
3. In **one reviewed source commit**, enable every new public rule using the
   same activation boundary: independent targets, kernel and branch context,
   normalized fork selection, and candidate discovery. Verify the new binary
   agrees with the old binary through the parent of the activation block and
   rejects the wrong post-activation targets. Keep the public testnet and
   regtest override policies separate from production configuration.
4. Build the exact tagged Ubuntu daemon and Windows/Ubuntu Qt packages, verify
   compatibility and signed checksums, replay the immutable mainnet prefix,
   and rehearse the real Miningcore configuration against disposable wallets.
   Verify public daemons and explorer use the proper proof-specific targets.

## Rollout and observation

1. Inventory every authoritative relay, daemon, pool endpoint and wallet
   operator that needs to upgrade. Record the common best block and tested
   release hash; do not assume that every peer is under operator control.
2. Require the full rehearsal and a sufficient block-height upgrade window.
   If there is no credible window before 10,000, move the height in source
   **before** signing an activation release. If the legacy chain stalls, an
   activation at 10,000 cannot make the intervening legacy blocks arrive.
3. Deploy the relay/fallback first while the old rule still applies. Verify
   restart, peers, common chain and web wallet ownership. Then deploy the
   primary and pool-facing services. Keep wallet-serving services on explicit
   `-staking=0`; never use custody keys to advance the chain. Preserve scoped
   wallet backups, versioned executables and the old service configuration.
4. Activate by reaching the agreed block, not by restarting all nodes at once
   or flipping runtime switches. Compare block hash and validity across nodes
   at the boundary. Verify Miningcore template and share handling, observed
   confirmations, and both proof types when present. A running service without
   chain agreement is not a successful rollout.
5. Before activation, a tested binary rollback can preserve current wallet
   data. After activation, do not revert just one validator to legacy rules.
   If agreement breaks, suspend affected wallet writes and pool submissions,
   retain all state and logs, and coordinate recovery across the network.

## Initial calibration rehearsal

For the next **isolated** rehearsal, try PoW compact target `1d216ade` and PoS
compact target `1c010000`. Do not commit either as a public chain parameter
solely because the arithmetic is valid.

- PoW: 25 recent aggregate pool samples had a median of about 107 kH/s.
  This target represents approximately 128.5 million expected hashes per
  block (20 minutes at the measured rate). The same rate applied to the
  legacy-window projection at height 8,891 would imply about 8.6 days.
  A single pool observation does not establish total network hashrate.
- PoS: the 8,891 snapshot had no saturated outputs at `1c010000`. Verify
  actual eligibility, time behavior, very low effective stake, participation
  return, and long-running fork selection. Offline output-value data does
  not establish who is online or staking.
- Before release, repeat the measurements and exercise both proof streams
  at the reviewed targets. Initial equality of scoring units does not imply
  equal economic cost or a fixed stake/work quota after the retargets move.

The wallet-free `test/functional/mainnet_boundary_shadow.py` rehearsal uses
the actual mainnet snapshot but a **throwaway** build configured to switch
one block after that snapshot. Run with only loopback available in a network
namespace. It compares the exact legacy tip and UTXOs, checks both published
targets, and attempts a real PoW boundary block. It is not a substitute for a
PoS peer rehearsal or a signed build that schedules the production height.
