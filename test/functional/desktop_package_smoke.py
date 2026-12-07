#!/usr/bin/env python3
"""Offline smoke test for an installed Agrarian desktop package on Linux or Windows."""

import argparse
import base64
import hashlib
import json
import os
import re
import secrets
import shutil
import socket
import struct
import subprocess
import tempfile
import time
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.request import ProxyHandler, Request, build_opener


def wait_for(check, proc, timeout=90):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"Agrarian exited unexpectedly: {proc.returncode}")
        try:
            return check()
        except (URLError, ConnectionError, TimeoutError, RuntimeError):
            time.sleep(0.5)
    raise RuntimeError("Timed out waiting for wallet")


def test(qt, daemon, root, installer=None):
    expected_version = os.environ.get("AGRARIAN_EXPECTED_VERSION")
    if expected_version:
        assert re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+(?:\.[0-9]+)?", expected_version), "Invalid expected version"
        # The legacy daemon's informational -version path prints normally
        # but returns 1. Require the exact banner and reject unexpected errors.
        version = subprocess.run([str(daemon), "-version"], capture_output=True, text=True, timeout=15)
        assert version.returncode in (0, 1) and not version.stderr.strip(), (version.returncode, version.stderr)
        version_output = version.stdout.splitlines()
        assert version_output and version_output[0] == f"Agrarian Core Daemon version {expected_version}", version_output[:1]
        print(f"Packaged wallet/daemon build version: {expected_version}")

    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    password = secrets.token_hex(32)
    passphrase = secrets.token_hex(32)
    credential = base64.b64encode(f"package-test:{password}".encode()).decode()
    opener = build_opener(ProxyHandler({}))

    def rpc(method, *params, timeout=5):
        request = Request(f"http://127.0.0.1:{port}/", headers={
            "Authorization": f"Basic {credential}", "Content-Type": "application/json",
        }, data=json.dumps({"id": "package-test", "method": method, "params": params}).encode())
        try:
            response = opener.open(request, timeout=timeout)
        except HTTPError as exc:
            response = exc
        with response:
            message = json.load(response)
        if message["error"]:
            raise RuntimeError(f"{method}: {message['error']['message']}")
        return message["result"]

    runtime_directory = root / "runtime"
    runtime_directory.mkdir(mode=0o700)

    def start(binary, path, *extra, chain="regtest"):
        assert chain in ("main", "regtest")
        network_arg = ["-regtest"] if chain == "regtest" else []
        return subprocess.Popen([str(binary), *network_arg, f"-datadir={path}",
            "-server=1", "-listen=0", "-connect=0", "-dnsseed=0", "-discover=0",
            "-upnp=0", "-listenonion=0", "-staking=0", "-keypool=5", "-par=1",
            "-rpcbind=127.0.0.1", f"-rpcport={port}", *extra],
            env={**os.environ, "XDG_RUNTIME_DIR": str(runtime_directory)})

    def stop(proc):
        if proc.poll() is None:
            try:
                rpc("stop")
                proc.wait(timeout=25)
            except (URLError, ConnectionError, TimeoutError, RuntimeError, subprocess.TimeoutExpired):
                proc.kill()
                proc.wait(timeout=15)

    def datadir(name):
        path = root / name
        path.mkdir()
        (path / "agrarian.conf").write_text(f"rpcuser=package-test\nrpcpassword={password}\n")
        return path

    def install_again(expected):
        # Without /D, the installer must reuse the path from the first install.
        result = subprocess.run([str(installer), "/S"], timeout=90)
        assert result.returncode == expected, f"Installer returned {result.returncode}, expected {expected}"

    def digest(path):
        return hashlib.sha256(path.read_bytes()).digest()

    def exercise_mainnet_discovery():
        # Empty datadirs with outbound and inbound P2P disabled. The only IPC
        # request is unauthenticated discovery; this test cannot submit AGR.
        if os.name == "nt":
            identity = subprocess.check_output(["whoami", "/logonid"], text=True, timeout=10)
            sid = re.search(r"S-1-5-5-[0-9]+-[0-9]+", identity)
            assert sid, "Could not identify the Windows logon session"
            pipe = r"\\.\pipe\Agrarian.Core.GamePay.v1." + sid.group()

        def connect():
            if os.name == "nt":
                return open(pipe, "r+b", buffering=0)
            sock = socket.socket(socket.AF_UNIX)
            try:
                sock.settimeout(5)
                sock.connect(str(runtime_directory / "agrarian" / "gamepay-v1.sock"))
                return sock
            except OSError:
                sock.close()
                raise

        # A regtest opt-in must never enable a mainnet listener.
        disabled = start(qt, datadir("main-disabled"), "-choosedatadir=0", "-gamepayregtest=1", chain="main")
        try:
            wait_for(lambda: rpc("getwalletinfo"), disabled)
            assert rpc("getblockchaininfo")["chain"] == "main"
            try:
                with connect():
                    raise AssertionError("Mainnet broker started without opt-in")
            except FileNotFoundError:
                pass
        finally:
            stop(disabled)

        active = start(qt, datadir("main-enabled"), "-choosedatadir=0", "-gamepay=1", chain="main")
        try:
            wait_for(lambda: rpc("getwalletinfo"), active)
            assert rpc("getblockchaininfo")["chain"] == "main"
            assert rpc("getconnectioncount") == 0
            assert not rpc("listtransactions")
            request = b'{"id":"probe","method":"discover","params":{}}'
            packet = struct.pack("<I", len(request)) + request

            def connect_when_ready():
                try:
                    return connect()
                except OSError as exc:
                    raise ConnectionError("Local broker is not ready") from exc

            with wait_for(connect_when_ready, active) as conn:
                if os.name == "nt":
                    assert conn.write(packet) == len(packet)
                    reader = conn.read
                else:
                    conn.sendall(packet)
                    reader = conn.recv

                def read_exact(n):
                    data = bytearray()
                    while len(data) < n:
                        part = reader(n - len(data))
                        assert part, "Broker closed during discovery"
                        data.extend(part)
                    return data

                count = struct.unpack("<I", read_exact(4))[0]
                assert 0 < count <= 65536
                response = json.loads(read_exact(count))
                assert response["id"] == "probe"
                assert response["result"]["protocol"] == "agr-game-pay/1"
                assert response["result"]["wallets"] == [{"wallet_id": "desktop-wallet", "network": "main"}]
        finally:
            stop(active)
        print("Packaged mainnet game broker: opt-in and discovery passed with no funds or peers")

    gui_directory = datadir("gui")
    gui = start(qt, gui_directory, "-choosedatadir=0")
    try:
        wait_for(lambda: rpc("getwalletinfo"), gui)
        assert rpc("getblockchaininfo")["chain"] == "regtest"
        gui_address = rpc("getnewaddress")
        assert rpc("validateaddress", gui_address)["ismine"]
        if installer:
            binary_hashes = (digest(qt), digest(daemon))
            install_again(2)
            assert gui.poll() is None
            assert (digest(qt), digest(daemon)) == binary_hashes
    finally:
        stop(gui)

    if installer:
        import winreg

        def wallet_setting():
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Agrarian\Agrarian-Qt-testnet") as key:
                return winreg.QueryValueEx(key, "fHideZeroBalances")

        def install_path():
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Agrarian Core (64-bit)") as key:
                location, _ = winreg.QueryValueEx(key, "Path")
                return Path(location).resolve()

        wallet_file = gui_directory / "regtest" / "wallet.dat"
        config_file = gui_directory / "agrarian.conf"
        data_hashes = (digest(wallet_file), digest(config_file))
        display_setting = wallet_setting()
        assert install_path() == qt.parent, "First install did not record the custom folder"
        # Remove only the disposable executable from the expected destination
        # so a reinstall into the wrong folder cannot pass this test.
        old_binary = qt.with_suffix(".exe.previous")
        qt.rename(old_binary)
        install_again(0)
        assert install_path() == qt.parent, "Upgrade changed the registered install folder"
        assert qt.is_file(), "Upgrade did not put the wallet back in its original folder"
        assert digest(qt) == digest(old_binary), "Reinstalled wallet executable has an unexpected hash"
        assert (digest(wallet_file), digest(config_file)) == data_hashes
        assert wallet_setting() == display_setting
        gui = start(qt, gui_directory, "-choosedatadir=0")
        try:
            wait_for(lambda: rpc("getwalletinfo"), gui)
            assert rpc("validateaddress", gui_address)["ismine"]
        finally:
            stop(gui)

    path = datadir("wallet")
    backup = root / "encrypted-wallet.dat"
    proc = start(daemon, path)
    try:
        wait_for(lambda: rpc("getwalletinfo"), proc)
        assert rpc("getblockchaininfo")["chain"] == "regtest"
        if installer:
            install_again(2)
            assert proc.poll() is None
        address = rpc("getnewaddress")
        empty_rate = rpc("getpowhashrate", 10)
        assert empty_rate["pow_blocks"] == 0 and empty_rate["hashes_per_second"] is None, empty_rate
        assert len(rpc("generate", 101, timeout=90)) == 101
        mined_rate = rpc("getpowhashrate", 10)
        assert mined_rate["end_height"] == 101 and mined_rate["pow_blocks"] == 10, mined_rate
        txid = rpc("sendtoaddress", address, 1)
        rpc("generate", 1)
        assert rpc("gettransaction", txid)["confirmations"] == 1
        rpc("encryptwallet", passphrase, timeout=180)
        assert proc.wait(timeout=45) == 0
        proc = start(daemon, path)
        wait_for(lambda: rpc("getwalletinfo"), proc)
        assert rpc("getwalletinfo")["unlocked_until"] == 0
        rpc("walletpassphrase", passphrase, 60)
        signature = rpc("signmessage", address, "Agrarian release test")
        assert rpc("verifymessage", address, signature, "Agrarian release test")
        rpc("backupwallet", str(backup))
        assert backup.stat().st_size > 0
    finally:
        stop(proc)

    if os.environ.get("AGRARIAN_TEST_MAINNET_GAMEPAY") == "1":
        exercise_mainnet_discovery()

    shutil.copyfile(backup, path / "regtest" / "wallet.dat")
    proc = start(daemon, path)
    try:
        wait_for(lambda: rpc("getwalletinfo"), proc)
        assert rpc("getwalletinfo")["unlocked_until"] == 0
        assert rpc("gettransaction", txid)["confirmations"] == 1
        rpc("walletpassphrase", passphrase, 60)
        assert rpc("signmessage", address, "Agrarian release test") == signature
    finally:
        stop(proc)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt", required=True, type=Path)
    parser.add_argument("--daemon", required=True, type=Path)
    parser.add_argument("--installer", type=Path, help="Also test Windows upgrade checks")
    args = parser.parse_args()
    # The Windows candidate job starts this test from its downloaded artifact
    # directory after installing the same package into RUNNER_TEMP.
    if args.installer is None and os.name == "nt" and os.environ.get("GITHUB_JOB") == "windows-package":
        installers = list(Path.cwd().glob("*-win64-setup.exe"))
        if len(installers) != 1:
            parser.error("Expected exactly one Windows candidate installer in the artifact directory")
        args.installer = installers[0]
    with tempfile.TemporaryDirectory(prefix="agrarian-package-test-") as directory:
        test(args.qt.resolve(strict=True), args.daemon.resolve(strict=True), Path(directory),
             args.installer.resolve(strict=True) if args.installer else None)
    print("Packaged GUI launch, transaction, encryption, restart and backup restore passed")
    if args.installer:
        print("Install upgrade checks, custom folder reuse and wallet preservation passed")
