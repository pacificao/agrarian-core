# Agrarian Core 2.1.11

The desktop wallet now displays the clean release version (`v2.1.11`) instead
of appending a stray `-g`. This release does not change network rules or require
an upgrade of the production daemons.

This release includes the local game-payment integration from Preview 1. The
game connection is **off by default and available only on regtest**. The wallet
still works as a standalone wallet. To test the game connection, use a
disposable wallet in a separate data directory with `-regtest -gamepayregtest=1`.
Do not move live keys or balances into the test wallet. This release does not
enable mainnet game payments or move the game's tester feed.

Core controls the keys and prompts the player to approve the exact recipient,
amount and fee. The game must save both the original trade UUID and quote ID
before approval. After a restart, the game can inspect a saved transaction by
UUID, but must retry with both original IDs to reannounce the same transaction.

Back up your wallet and exit normally before installing. Verify the
OpenPGP-signed `SHA256SUMS` and compare the checksum for the package you chose.
Release key fingerprint: `4F4F AD72 FB96 8937 E91F B946 A431 01DB 0F93 B0EA`.
The Windows installer is not Authenticode-signed; keep endpoint protection
enabled.
