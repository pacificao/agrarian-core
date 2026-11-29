# Agrarian Core 2.1.9 — reliable initial synchronization

Agrarian Core 2.1.9 fixes a peer-sync issue that could leave a wallet or daemon
stuck while downloading the blockchain from scratch or catching up after a gap.
When a peer announces a block before its parent, the node now asks for the
complete remaining batch rather than stopping before the block it needs.

This is a recommended update for daemon operators and desktop wallet users.
It is not a hard fork and does not change consensus, wallet format, rewards,
or payouts. Existing compatible peers can continue connecting during a rolling
upgrade. There is no need to delete your blockchain data or create a new wallet.

Back up your wallet and exit Agrarian Core normally before replacing it.
Verify the package against the OpenPGP-signed checksums. The Windows installer
is not Authenticode-signed; keep endpoint protection enabled.
