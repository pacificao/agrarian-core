# Agrarian Core 2.1.11

The desktop wallet now displays the clean release version (`v2.1.11`) instead
of appending a stray `-g`. This release does not change network rules or require
an upgrade of the production daemons.

This release adds opt-in **mainnet game payments** to the Windows and Linux
desktop wallet. Launch the ordinary mainnet wallet with `-gamepay=1` to let a
locally paired Agrarian Game request payments. The game connection is off by
default, and the wallet still works without the game. Core shows a real-AGR
warning and requires approval before signing. Exiting Core revokes local
pairings; re-pairing does not erase or duplicate any approved payment.

For rehearsals, keep using a disposable wallet in a separate data directory
with `-regtest -gamepayregtest=1`. Do not move live keys or balances into that
wallet. Game delivery is verified separately by the game backend; a wallet
report of local broadcast is not a delivery confirmation.

Core controls the keys and prompts the player to approve the exact recipient,
amount and fee. The game must save both the original trade UUID and quote ID
before approval. After a restart, the game can inspect a saved transaction by
UUID, but must retry with both original IDs to reannounce the same transaction.

Back up your wallet and exit normally before installing. Verify the
OpenPGP-signed `SHA256SUMS` and compare the checksum for the package you chose.
Release key fingerprint: `4F4F AD72 FB96 8937 E91F B946 A431 01DB 0F93 B0EA`.
The Windows installer is not Authenticode-signed; keep endpoint protection
enabled.
