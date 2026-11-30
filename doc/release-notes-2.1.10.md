# Agrarian Core 2.1.10 — desktop mining and update prompts

- Closing the Pool mining panel leaves CPU and GPU mining running. Reopen
  the panel to stop mining, or close the main wallet window to stop it.
- Pool payouts default to an address controlled by the desktop wallet.
  Stop mining before changing the address. An external override requires
  confirmation and applies to the current wallet session only.
- On mainnet, the wallet checks for a newer stable release at startup and
  offers to open the official release page. It does not download or install
  updates. Use `checkupdates=0` to opt out.

This is a desktop update; no production daemon upgrade is required. Consensus,
wallet format, mining rewards and pool accounting are unchanged. Back up your
wallet and exit it normally before installing. Verify the OpenPGP-signed
checksums. The Windows installer is not Authenticode-signed; keep endpoint
protection enabled.

Release signing key: `4F4F AD72 FB96 8937 E91F B946 A431 01DB 0F93 B0EA`.
