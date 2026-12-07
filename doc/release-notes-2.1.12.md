# Agrarian Core 2.1.12

The desktop wallet now shows local mining speed. Pool CPU and GPU workers
display separate rates and log the recent measured rate with each accepted or
rejected share. Solo CPU mining shows a live rate and records the rate and
local acceptance result when a block is found.

The additive `getpowhashrate` RPC estimates network proof-of-work hashrate
from a bounded sample of recent chain history. Staking blocks count toward
elapsed time but do not contribute work. The result includes sample heights,
seconds and PoW block count and returns null for insufficient samples. The
legacy `getnetworkhashps` is unchanged.

This release does not change network consensus, pool payouts, game pairing or
wallet storage. Daemon-only installations do not need an upgrade unless they
need the new RPC.

Back up your wallet and exit normally before installing. Verify the OpenPGP
signed checksums. The Windows installer is not Authenticode-signed; keep
endpoint protection enabled.
