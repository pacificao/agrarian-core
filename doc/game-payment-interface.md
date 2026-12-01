# Native game payments: `agr-game-pay/1`

Core 2.1.9 and 2.1.10 ship general-purpose local RPC, not the game protocol.
Preview 1 supports regtest only. The stable 2.1.11 candidate supports opt-in
mainnet and regtest wallet paths with an internal journal
for exact quotes, signing, sealing, relay and seller address proof. It also
includes a shared frame decoder, strict request parser, single-use session
challenge, and an in-memory pairing registry scoped to the running wallet and
network. Launch the ordinary mainnet Qt wallet with `-gamepay=1` and use
`network:"main"` in scoped game requests. Launch an isolated QA wallet with
`-regtest -gamepayregtest=1` and use `network:"regtest"` for tests. Neither
option changes the active chain. The local broker routes discovery, temporary
pairing, authenticated balance, seller proof, and the buyer quote, approval,
cancel and recovery operations. Quit Core to discard the in-memory pairings;
restart and re-pair, then use the same trade UUID and original quote ID to
recover a signed transaction without authorizing a new one.
No listener is started by default or on testnet. Do not enable legacy cookie
RPC as a game fallback. Live trades must use the mainnet broker and mainnet
seller proofs; a regtest broker or proof is never a valid fallback.

## Setup and trust boundary

- Keep Agrarian Core a standalone desktop wallet. Pairing is opt-in and is
  never needed for ordinary use. The game owns the storefront, trade workflow,
  balance display, and settlement, not the wallet. Core owns keys, transaction
  policy, signing and broadcast. The connection is local to the player's PC.
- Discover a running, supported Windows or Linux Qt wallet via a versioned local IPC
  endpoint, independent of the install folder. If absent, offer to launch a
  verified installed executable or direct the player to the official release.
  Existing unsupported installations report `UNSUPPORTED_CORE`; never read
  `.cookie` or change the player's `agrarian.conf` during discovery.
- On Windows, use a named pipe with a user/SYSTEM ACL and remote clients
  rejected. Verify the local peer against the expected product identity before
  exchanging credentials. Store the pairing capability using per-user OS
  protected storage.
- On Linux, use a pathname Unix-domain socket in a private, user-owned `0700`
  subdirectory of `$XDG_RUNTIME_DIR`, with the socket restricted to the owner.
  Reject symlinks, wrong ownership, and invalid runtime directories; do not fall
  back to an abstract socket, `/tmp`, TCP, or generic wallet RPC. Both endpoints
  check the peer UID with `SO_PEERCRED` and still require explicit pairing; a
  UID check does not identify an application. Keep the capability in the user's
  desktop keyring. Where no keyring is available, allow only an in-memory
  pairing that the player explicitly renews after exit, never a plaintext file.
  See the [XDG runtime-directory spec](https://specifications.freedesktop.org/basedir/latest/)
  and [Linux local socket documentation](https://man7.org/linux/man-pages/man7/unix.7.html).
- On both platforms the player consents in a Core-owned pairing prompt for a
  selected wallet/network. Give the game a revocable capability restricted to
  the operations below, not an RPC token. Exit Core to revoke all active
  sessions; restart without the opt-in to disable the integration. A revoked pairing cannot
  inspect or cancel payments, and revocation cannot erase a payment seal. This
  is not a sandbox against arbitrary malware running as the same OS user.
- The game draws the review inline. A game process cannot attest that a human
  actually clicked a game button. A Core-owned approval overlay can appear over
  the game (no browser or Qt main window), showing the same exact terms and
  collecting any required passphrase. Treat the game button as “Continue” and
  the Core overlay as the single final approval. Validate focus and overlay
  behavior in the game's supported Windows modes and on Linux (Wayland and
  X11). If the prompt cannot be presented, stop without signing; never route
  the passphrase through the game as a fallback. The game never
  collects the passphrase, gets a general unlock, or sends it to Core over IPC.
  If wallet-owned approval UI is disallowed, that is a different security model
  that would explicitly grant a paired game process spending authority.
- Use transient protected memory, no passphrase in arguments, stdout, IPC,
  logs, analytics, or network requests. Under the wallet lock, decrypt only
  the keys needed for the approved signing operation and destroy those copies
  immediately afterward. The global locked, staking-only, or unlocked state
  does not change. Never extend another operation's unlock lease or reuse the
  legacy Qt `WalletModel::UnlockContext` for game payments.

## Mock messages

### Discovery, framing and session

The Windows endpoint is `\\.\pipe\Agrarian.Core.GamePay.v1.<interactive-logon-SID>`.
Core hosts one broker per interactive logon session; it advertises only wallets
available in that session. Use the logon SID for connection isolation (not the
account SID, which can be shared by multiple logon sessions). The ACL grants
access only to that logon SID and SYSTEM, and the pipe rejects remote clients.
The broker uses first-instance protection and fails closed if that name is
already owned by another process. The helper uses an overlapped accept, verifies
the client's Windows session and permits one client at a time. The Qt broker
must cancel and drain any outstanding reads and writes before it rearms or
destroys the pipe. A matching logon or session is not a substitute for pairing.
Do not open a connection using a pipe path supplied by the game server. On Linux
the proposed endpoint is `$XDG_RUNTIME_DIR/agrarian/gamepay-v1.sock` with the
private-directory checks above. The listener holds a separate owner-only lease
and may reclaim an owned socket left by a crash only after verifying that no
listener answers and the file's identity has not changed. It never removes an
active socket, symlink, or ordinary file. An unavailable or incompatible
endpoint is not a reason to try general RPC.

Both use a bidirectional byte stream: a four-byte unsigned little-endian length
followed by that many UTF-8 JSON bytes. Valid payload length is 1–65,536 bytes.
Reject malformed frames and close the connection. Wait for one complete reply
before sending the next request; do not pipeline. Requests contain exactly
`id`, `method`, and `params`; duplicate fields, unknown methods, extra
parameters, and nonstring parameter values are rejected. A connection starts
unauthenticated; only `discover`, `pair`, `session_challenge`, and `open_session`
are accepted there.
`pair` requires Core UI consent and returns the pairing ID and a random secret
once over the local channel. The launcher must verify it is talking to the
expected local Core before storing the secret. For `session_challenge`, send
`{pairing_id,client_nonce}` and receive `{server_nonce,server_proof}`. The
nonces are independent 32-byte random values encoded as lowercase hex. The
pairing ID is 16 random bytes encoded the same way. Verify `server_proof`, then
send `{pairing_id,client_proof}` to `open_session` on the same connection. Each
proof is lowercase hex of HMAC-SHA-256 using the 32-byte pairing secret as the
key. The message is five ASCII lines, separated by LF with no final LF:
`agr-game-pay/1 session`, `server` or `client`, pairing ID, client nonce, server
nonce. Compare proofs in constant time. The challenge is single-use and expires
after 30 seconds; a reconnect starts a new handshake. The secret is transmitted
only during local pairing, never in either handshake or to the game server.
The authenticated session is bound to that connection,
wallet, and network. Call `open_session` again on reconnect; never cache a
connection state as authority to approve. Revocation closes active sessions and
rejects future ones. A paired session does not authorize either a signature or
a payment without Core's approval UI.

Handshake test vector (not credentials): pairing ID `11` repeated 16 times,
client nonce `22` repeated 32 times, server nonce `33` repeated 32 times, and
secret `44` repeated 32 times (decoded as bytes for the HMAC key):

```text
server e870f5210a02ee6cd828564d12deffe93de77eb6c69405fdaa952df7674147c8
client 8a7c61e842b2787c54f4f3305d31389bc23fb80ccaee875bd58ea859570aa02a
```

### Buyer

Use UTF-8 JSON request objects `{id,method,params}` and response objects
`{id,result}` or `{id,error}`. IDs are request correlation values only, never
authorization/recovery keys. Calls other than `discover` and `pair` require
the paired local session; no auth data goes to the game server. Examples use
mock addresses, quote IDs and TXIDs. Amounts are canonical decimal strings of
integer base units (8 decimals per AGR), never JSON floating-point values.

```json
{"id":"1","method":"discover","params":{}}
{"id":"1","result":{"protocol":"agr-game-pay/1","wallets":[{"wallet_id":"local-wallet-01","network":"regtest"}]}}
{"id":"2","method":"pair","params":{"wallet_id":"local-wallet-01"}}
{"id":"2","result":{"status":"paired","wallet_id":"local-wallet-01","pairing_id":"LOCAL_HEX_ID","pairing_secret":"LOCAL_HEX_SECRET"}}
{"id":"3","method":"prepare","params":{"trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64","wallet_id":"local-wallet-01","network":"regtest","seller_address":"REGTEST_SELLER_ADDRESS","amount_atoms":"1000000"}}
{"id":"3","result":{"status":"review_required","quote_id":"opaque-quote-id","trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64","network":"regtest","seller_address":"REGTEST_SELLER_ADDRESS","amount_atoms":"1000000","fee_atoms":"10000","total_debit_atoms":"1010000","expires_at":"2026-11-29T23:10:00Z"}}
{"id":"4","method":"approve","params":{"trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64","quote_id":"opaque-quote-id"}}
{"id":"4","result":{"status":"broadcast_unknown","txid":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}}
{"id":"5","method":"status","params":{"trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64"}}
{"id":"5","result":{"status":"broadcast","txid":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}}
{"id":"6","method":"cancel","params":{"trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64","quote_id":"opaque-quote-id"}}
{"id":"6","error":{"code":"ALREADY_SEALED","message":"Payment already signed. Check status; do not submit it again."}}
{"id":"7","error":{"code":"AUTH_FAILED","message":"Wallet unlock was unsuccessful."}}
```

`prepare` returns `review_required` or an already-sealed status, never a new
quote for a sealed UUID. `approve` takes the quote ID only; a replacement quote
requires a fresh review. Cancellation before signing returns `cancelled` and
releases the reserved change key; after sealing it cannot undo the transfer.
There is one pending review per wallet. A second trade gets `REVIEW_BUSY`.
Inputs are checked again at approval; a normal wallet spend can invalidate a
quote but never silently change its inputs or its fee. A successful `broadcast`
means Core observed submission/acceptance, not game settlement. The local
`confirmed` status also does not substitute for server-side verification.

| Error | Game action |
| --- | --- |
| `UNSUPPORTED_CORE`, `PAIRING_REQUIRED`, `PAIRING_REVOKED` | Guide the player through update/pairing; never fall back to wallet RPC. |
| `WRONG_NETWORK`, `INVALID_ADDRESS`, `INVALID_AMOUNT`, `INSUFFICIENT_FUNDS` | Stop before approval and show the specific problem. |
| `WALLET_LOCKED`, `AUTH_FAILED` | Let Core own any new unlock prompt; do not request a passphrase from the game. |
| `QUOTE_EXPIRED`, `QUOTE_CHANGED` | Get a fresh quote for the same intent and show all terms again. |
| `REVIEW_BUSY` | Finish or cancel the active quote first. |
| `CANCELLED` | No signed payment; stop the current approval. |
| `TRADE_CONFLICT`, `ALREADY_SEALED`, `STORAGE_UNCERTAIN` | Stop and reconcile; never create a replacement UUID to retry. |

### Read the wallet balance

`balance` is read-only, available only on an authenticated, non-revoked local
session, and requires no passphrase or prompt. It takes no wallet selector;
Core uses the wallet and network bound to that session. The desktop GUI and game
show the same wallet balance; the game can also explain why less is currently
available for a purchase. Never forward wallet balances to the game server.

```json
{"id":"balance-1","method":"balance","params":{}}
{"id":"balance-1","result":{"wallet_id":"local-wallet-01","network":"regtest","wallet_balance_atoms":"200000000","game_available_atoms":"150000000"}}
```

Both values are integer base-unit strings. `wallet_balance_atoms` uses the
desktop GUI's normal base balance. `game_available_atoms` counts confirmed,
mature, unspent single-key outputs eligible for the game flow, excluding locked
funds. It is before fees and does not guarantee a quote will succeed. When the
wallet is unavailable or pairing is revoked, show the balance as unavailable,
not zero. Keep balance refresh local and avoid polling while the UI is hidden.

### Seller receiving address and proof

In a paired seller session call `receive`. Core verifies network and wallet
scope, checks the challenge shape, and gets player approval before allocating
an address or signing proof. The game backend issues the challenge, sets its
expiry, binds it to the authenticated seller, trade and network, and consumes
it when accepting proof. Core does not contact the backend and does not rely
on game-provided metadata to decide that a challenge is unused. Treat the
challenge as opaque and never expose a generic message-signing method.

```json
{"id":"8","method":"receive","params":{"trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64","wallet_id":"local-wallet-01","network":"regtest","challenge":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}}
{"id":"8","result":{"status":"ready","trade_id":"bb9f93f3-4e95-4410-a041-5bdfec971f64","network":"regtest","seller_address":"REGTEST_P2PKH_ADDRESS","proof_scheme":"agr-game-receive/1","address_proof":"BASE64_COMPACT_SIGNATURE"}}
```

Core durably assigns one fresh wallet-owned P2PKH address per wallet, network
and trade UUID before returning it. Subsequent approved requests for the same
trade use that address, even after restarting or re-pairing. A new challenge
means a fresh proof, not a new address. The buyer must use the address pinned
by the game backend for that trade. Once pinned, the backend must reject an
address change even if the new proof is valid (including after a wallet restore
from before the assignment); resolve such a case without replacing payment
instructions for an existing trade. `receive` can report `PAIRING_REQUIRED`,
`WRONG_NETWORK`, `INVALID_CHALLENGE`, `WALLET_LOCKED`, `AUTH_FAILED`,
`CANCELLED`, `ADDRESS_UNAVAILABLE` or `STORAGE_UNCERTAIN`.

Canonical proof input: the five ASCII lines `agr-game-receive/1`, network ID,
lowercase trade UUID, canonical case-sensitive Base58 address, and lowercase
hex challenge (32 random bytes). Join with LF and **no final LF**. Hash the raw
bytes twice with SHA-256 (no wallet message-magic prefix, length prefix, or JSON
serialization). `address_proof` is standard padded Base64 of a 65-byte
recoverable secp256k1 compact signature. The server verifies that the recovered
public key produces the submitted canonical address on the expected network;
then it atomically consumes the authenticated unexpired challenge and records
the seller address. This proves only address control for that trade, not payment
or identity outside the game account.

## Exact quote and recovery

Bind the intent to the wallet, network ID and genesis, canonical trade UUID, canonical
seller output script, exact integer recipient amount, and (if added to the
protocol) a digest of authenticated order metadata. Derive the digest in Core.
The quote additionally binds inputs, outputs (including change), exact fee,
expiry and policy. Select inputs and reserve the change key when preparing;
construct an unsigned template with fixed outputs and a conservative size/fee.
Check policy, input availability, expiry and quote ID again before signing.
Do not silently substitute inputs, alter output values or deduct fees from the
seller. If the approved transaction cannot be signed as quoted, fail and show
a new quote only before a seal exists.

The wallet database is scoped by its wallet file and indexes the seal by chain
network ID, genesis and UUID, never by pairing/session. Agrarian currently shares
its genesis hash across mainnet, testnet and regtest, so a genesis match alone
is not a network check. Serialize approvals under the wallet
lock. Synchronously persist the approved intent hash, quote ID, TXID and exact
signed bytes before any relay. Recovery must consume only those same persisted
bytes and represent pending/spent inputs and change safely. A restore from a
pre-seal backup, lost journal, database failure, or conflicting active chain
transaction is **not** evidence of failure to pay; disable retry and reconcile
with the independent settlement record. Do not roll a supported wallet back to
a version with no journal support while any purchase is unresolved.

After an interrupted relay, show **“Payment may already have been sent. Do not
pay again. Check status.”** Include the original TXID when known, never return
raw signed bytes. Poll the original UUID after reconnect. Delivery independently
checks the correct chain, seller output script, exact amount and confirmation
policy, and atomically credits each `(network_id, genesis, txid, vout)` at most once.

### Independent settlement verifier

The game backend, not the player client, verifies the payment against an
independently synced wallet-disabled node. Keep node RPC private; run the
verifier with a narrow query interface and allow only the game backend to call
it. No wallet, signing key, trade metadata, or passphrase belongs on this node.
Use an indexed node (or a known block) for confirmed transaction lookup. Check
the active branch, network ID, exact seller output and amount, and the configured
confirmation threshold before granting the item. Reserve a unique
`(network_id, genesis, txid, vout)` in the game database in the same operation
that records delivery. Stale sync, network mismatch, reorg or unavailable node
leaves verification pending; none is grounds to ask the player to pay again.

An isolated Unraid regtest verifier is useful for testing now. A public P2P
listener is optional and is not how purchases are verified. If a public peer
is wanted, keep only chain P2P public and never expose daemon RPC. For production,
prefer a wallet-disabled verifier reachable over private networking near the
game backend; Unraid can remain a secondary peer or verifier. Verify both
nodes agree at the tip before moving confirmation traffic to a new verifier.

## Regtest release gates

The development quote validator takes a trusted unsigned template and wallet-
resolved input values, calculates the exact fee/debit, and checks the proposed
signed template before sealing. A sealed retry can recover even after the quote
expires. A quote ID is not an authorization credential. Do not accept quotes,
input values, or change ownership from the game. The validator does not verify
chain spendability or script signatures and does not itself reserve inputs.
The wallet adapter rechecks active-chain UTXOs, mempool spends, wallet-owned
change, and the exact quote before signing. If the wallet is
encrypted, it derives a signing key only for the explicitly approved ordinary
single-key input scripts. It checks current fee policy against the signed size
before recording the seal. It still requires the caller to select inputs and
reserve change, and does not provide the approval prompt. The separate relay
path reads only the previously sealed exact bytes and returns the original
TXID, whether the result is local broadcast, confirmation or unknown.

The seller adapter atomically removes a reserved key from the wallet keypool
and pins its address to the trade before returning a proof. On an encrypted
wallet it validates the Core-owned passphrase and signs with just the assigned
key without unlocking the wallet. New trades require an available pre-generated
keypool entry if the wallet is locked. Core itself has no backend challenge
store and does not consume server nonces.

The broker uses temporary pairings exclusively. An individual-pairing
revocation UI and OS-protected persistent pairings are not included. Before
opening mainnet purchases, verify the final Windows and Linux packages with
the game, and independently verify the game backend's mainnet settlement
configuration. Keep the game's live purchase switch off until those checks pass.
The game-payment release requires a packaged Qt wallet and native game client
on Windows x64 and Linux x64. Use clean Ubuntu 24.04 and 26.04 as the initial
Linux targets and check the approval prompt on Wayland and X11. Run a fresh
encrypted regtest datadir and a separate regtest node for each platform. Run
cancel, wrong passphrase, insufficient funds, wrong network, stale/altered
quote, double-click, revoked credentials and wallet relock. Verify rejection
of an unpaired client and that launching or updating the wallet does not enable
generic RPC. On Linux, also verify wrong UID rejection, stale socket handling,
and behavior without a keyring. On both platforms, force exit before relay and
immediately after relay before the first acknowledgment. Restart both the game
and Core; recover the same UUID and TXID and verify exactly one matching
confirmed seller output independently. Never run rehearsals against a mainnet
wallet, fund, endpoint, or installation.
