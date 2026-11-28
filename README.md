# Agrarian Core

Agrarian Core is the open-source C++ node and desktop wallet for the Agrarian
(AGR) network. This GitHub repository is the official public home for source
code, issue tracking, contributions, and releases.

| Looking for | Start here |
| --- | --- |
| Project overview, whitepaper, explorer, web wallet | [AgrarianCoin.com](https://agrariancoin.com/) |
| Signed wallet and Linux daemon downloads | [Agrarian Core 2.1.8](https://github.com/pacificao/agrarian-core/releases/tag/v2.1.8) · [All releases](https://github.com/pacificao/agrarian-core/releases) |
| Node operators and exchange diligence | [Exchange integration guide](https://agrariancoin.com/exchange-integration) — native chain identity, deposit gates, supply methodology, and contacts |
| Build from source | [Desktop wallet guide](doc/build-wallets.md) · [Ubuntu guide](doc/build-ubuntu-24.md) · [Windows cross-build guide](doc/build-windows.md) |
| Report an issue or contribute | [Issues](https://github.com/pacificao/agrarian-core/issues) · [Contributing](CONTRIBUTING.md) |
| Report a vulnerability | [Security policy](SECURITY.md) |

## Build and review

Start with the platform guide above for toolchain and Qt requirements. Clone the
official repository and review the build helper before running it:

```sh
git clone https://github.com/pacificao/agrarian-core.git
cd agrarian-core
```

The documented desktop targets are Ubuntu 24.04 x86-64 and Windows x86-64.
See the [release checklist](doc/desktop-wallet-release.md) for what must be
verified before a build is offered as an official download. The default branch
contains the current released code and may have newer documentation. Verify
and pin the signed release tag for reproducible builds and production use.

Core 2.1.0 contains the mainnet consensus change scheduled at block 10,000.
Core 2.1.8 is the current integration reference; the Linux archive includes
`agrariand` and `agrarian-cli`. Release checks are not an independent audit.
See the exchange guide before considering production deposits.

- `src/`: core node, wallet, and Qt desktop interface
- `depends/`: pinned build dependencies
- `contrib/`: build, packaging, and smoke-test helpers
- `doc/`: developer and build documentation

Run `make check` in a build with tests enabled. Platform-specific smoke-test
instructions are in the [wallet build guide](doc/build-wallets.md).

## License

Agrarian Core is distributed under the [MIT license](COPYING).
