# Agrarian Core 2.1.11 — game integration preview (regtest only)

This preview is for connecting the game to a disposable wallet, not a stable
update or a mainnet payment release. Agrarian Core remains a standalone wallet
and the local game broker is off by default. Use a separate test data directory
and opt in with `-regtest -gamepayregtest=1`. Never point the preview at a live
wallet or copy real keys into the test directory.

See [the game-payment interface](game-payment-interface.md) for discovery,
pairing, balance, seller proof, and the buyer workflow. Core selects funds,
reserves a change address, and displays exact terms for approval. The game
does not obtain private keys, passphrases, or the administrative RPC cookie.
After reconnecting or re-pairing, keep the same trade UUID and original quote
ID to recover a saved payment. Do not ask the player to pay again when local
broadcast status is unknown.

Before any stable release or tester-feed promotion, test the exact packaged
Windows and Linux game and wallet builds with a separate regtest node. Forced
exit after broadcast must recover the same TXID, one seller payment, and one
durable item delivery. Keep mainnet and the public stable feed unchanged.
