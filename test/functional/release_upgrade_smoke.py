#!/usr/bin/env python3
"""Test old/new loopback peers and an encrypted regtest wallet across upgrade and rollback."""

import argparse
import base64
from contextlib import contextmanager
import json
from pathlib import Path
import secrets
import socket
import subprocess
import tempfile
from urllib.error import HTTPError
from urllib.request import ProxyHandler, Request, build_opener

from desktop_package_smoke import wait_for


class Node:
    def __init__(self, path, rpc_port):
        self.path = path
        self.port = rpc_port
        path.mkdir()
        password = secrets.token_hex(32)
        (path / "agrarian.conf").write_text(
            f"rpcuser=upgrade-test\nrpcpassword={password}\n", encoding="ascii"
        )
        self.auth = base64.b64encode(f"upgrade-test:{password}".encode()).decode()
        self.opener = build_opener(ProxyHandler({}))

    def rpc(self, method, *params, timeout=20):
        req = Request(f"http://127.0.0.1:{self.port}/", headers={
            "Authorization": f"Basic {self.auth}", "Content-Type": "application/json",
        }, data=json.dumps({"id": "upgrade", "method": method, "params": params}).encode())
        try:
            response = self.opener.open(req, timeout=timeout)
        except HTTPError as exc:
            response = exc
        with response:
            body = json.load(response)
        if body["error"]:
            raise RuntimeError(f"{method}: {body['error']['message']}")
        return body["result"]

    @contextmanager
    def running(self, binary, *options):
        with (self.path / "console.log").open("ab") as log:
            proc = subprocess.Popen([
                binary, "-regtest", f"-datadir={self.path}", "-server=1", "-dnsseed=0",
                "-discover=0", "-upnp=0", "-listenonion=0", "-staking=0", "-par=1",
                f"-rpcport={self.port}", "-rpcbind=127.0.0.1", *options,
            ], stdout=log, stderr=subprocess.STDOUT)
            try:
                assert wait_for(lambda: self.rpc("getblockchaininfo"), proc)["chain"] == "regtest"
                yield proc
            except Exception:
                debug = self.path / "regtest" / "debug.log"
                if debug.is_file():
                    print("\n".join(debug.read_text(errors="replace").splitlines()[-25:]))
                raise
            finally:
                if proc.poll() is None:
                    try:
                        self.rpc("stop")
                        proc.wait(timeout=25)
                    finally:
                        if proc.poll() is None:
                            proc.terminate()
                            proc.wait(timeout=15)


def ports():
    with socket.socket() as a, socket.socket() as b, socket.socket() as c:
        for listener in (a, b, c):
            listener.bind(("127.0.0.1", 0))
        return tuple(listener.getsockname()[1] for listener in (a, b, c))


def smoke(old, new, root):
    wallet_port, peer_port, p2p_port = ports()
    wallet = Node(root / "wallet", wallet_port)
    peer = Node(root / "peer", peer_port)
    passphrase = secrets.token_hex(32)
    message = "Agrarian isolated wallet upgrade test"
    offline = ("-listen=0", "-connect=0")
    with wallet.running(old, f"-port={p2p_port}", "-listen=1", "-bind=127.0.0.1", "-connect=0") as old_proc:
        assert wallet.rpc("getinfo")["version"] == 2010800
        address = wallet.rpc("getnewaddress")
        wallet.rpc("generate", 101, timeout=90)
        txid = wallet.rpc("sendtoaddress", address, 1)
        wallet.rpc("generate", 1)
        with peer.running(new, "-listen=0", "-disablewallet=1", f"-connect=127.0.0.1:{p2p_port}") as proc:
            def tip_from_old_peer():
                if peer.rpc("getbestblockhash") != wallet.rpc("getbestblockhash"):
                    raise RuntimeError("Waiting for mixed-version peer sync")
                return peer.rpc("getpeerinfo")

            assert "/Agrarian Core:2.1.8/" in wait_for(tip_from_old_peer, proc)[0]["subver"]
        balance = wallet.rpc("getbalance")
        signature = wallet.rpc("signmessage", address, message)
        wallet.rpc("encryptwallet", passphrase, timeout=90)
        assert old_proc.wait(timeout=45) == 0

    for binary, version in ((new, 2010900), (old, 2010800)):
        with wallet.running(binary, *offline):
            assert wallet.rpc("getinfo")["version"] == version
            assert wallet.rpc("getwalletinfo")["unlocked_until"] == 0
            assert wallet.rpc("getbalance") == balance
            assert wallet.rpc("gettransaction", txid)["confirmations"] == 1
            wallet.rpc("walletpassphrase", passphrase, 30)
            assert wallet.rpc("signmessage", address, message) == signature
    print("Mixed-version sync, encrypted 2.1.8 -> 2.1.9 wallet upgrade and rollback passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--old", type=Path, required=True)
    parser.add_argument("--new", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="agrarian-upgrade-test-") as directory:
        smoke(args.old.resolve(strict=True), args.new.resolve(strict=True), Path(directory))
