// Distributed under the MIT software license, see COPYING.
#if defined(__linux__)
#include "chainparams.h"
#include "guiinterface.h"
#include "qt/gamepaymentbroker.h"
#include "txdb.h"
#include "wallet/gamepaymentprotocol.h"
#include "wallet/wallet.h"
#include "utilstrencodings.h"

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QLocalSocket>
#include <QMessageBox>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <unistd.h>
#include <univalue.h>
#include <iostream>

static UniValue Exchange(QLocalSocket& socket, const std::string& request)
{
    std::vector<unsigned char> wire;
    if (!gamepay::EncodeFrame(request, wire)) return {};
    socket.write(reinterpret_cast<const char*>(wire.data()), wire.size());
    socket.flush();
    gamepay::FrameDecoder decoder;
    QElapsedTimer timeout;
    timeout.start();
    while (timeout.elapsed() < 3000) {
        QApplication::processEvents();
        const QByteArray data = socket.readAll();
        if (!data.isEmpty()) {
            size_t consumed = 0;
            std::string payload;
            const auto result = decoder.Consume(reinterpret_cast<const unsigned char*>(data.constData()), data.size(), consumed, payload);
            if (result == gamepay::FrameResult::Invalid) return {};
            if (result == gamepay::FrameResult::Complete) {
                UniValue response;
                if (response.read(payload)) return response;
                return {};
            }
        }
        QThread::msleep(4);
    }
    return {};
}

int runGamePaymentBrokerTests()
{
    if (geteuid() == 0) return 0; // The transport intentionally refuses to run as root.
    struct Restore {
        CBaseChainParams::Network network{Params().NetworkID()};
        CCoinsViewCache* coins{pcoinsTip};
        bool runtimeSet{qEnvironmentVariableIsSet("XDG_RUNTIME_DIR")};
        QByteArray runtime{qgetenv("XDG_RUNTIME_DIR")};
        bool quit{QApplication::quitOnLastWindowClosed()};
        std::map<std::string, std::string> args{mapArgs};
        ~Restore()
        {
            pcoinsTip = coins;
            mapArgs.swap(args);
            SelectParams(network);
            QApplication::setQuitOnLastWindowClosed(quit);
            if (runtimeSet) qputenv("XDG_RUNTIME_DIR", runtime);
            else qunsetenv("XDG_RUNTIME_DIR");
        }
    } restore;
    QApplication::setQuitOnLastWindowClosed(false);
    QTemporaryDir runtime;
    if (!runtime.isValid()) return 1;
    qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
    mapArgs.erase("-gamepay");
    mapArgs["-gamepayregtest"] = "1";
    CWallet empty("qa-virtual-wallet.dat");
    SelectParams(CBaseChainParams::MAIN);
    GamePaymentBroker disabled(empty);
    if (disabled.Start()) return 2;
    mapArgs["-gamepay"] = "1";
    {
        GamePaymentBroker live(empty);
        if (!live.Start()) return 14;
        QLocalSocket client;
        client.connectToServer(runtime.path() + "/agrarian/gamepay-v1.sock");
        if (!client.waitForConnected(1000)) return 15;
        const auto res = Exchange(client, R"({"id":"1","method":"discover","params":{}})");
        if (!res.isObject() || res["result"]["wallets"][0]["network"].getValStr() != "main") return 16;
        const auto unauth = Exchange(client, R"({"id":"2","method":"balance","params":{}})");
        if (!unauth.isObject() || unauth["error"]["code"].getValStr() != "PAIRING_REQUIRED") return 17;
    }
    SelectParams(CBaseChainParams::TESTNET);
    if (GamePaymentBroker::IsEnabledForCurrentNetwork()) return 18;
    SelectParams(CBaseChainParams::REGTEST);
    mapArgs.erase("-gamepayregtest");
    if (GamePaymentBroker::IsEnabledForCurrentNetwork()) return 19;
    mapArgs.erase("-gamepay");
    mapArgs["-gamepayregtest"] = "1";
    CCoinsView base;
    CCoinsViewCache cache(&base);
    pcoinsTip = &cache;
    GamePaymentBroker broker(empty);
    if (!broker.Start()) return 3;
    QLocalSocket client;
    client.connectToServer(runtime.path() + "/agrarian/gamepay-v1.sock");
    if (!client.waitForConnected(1000)) return 4;
    auto res = Exchange(client, R"({"id":"1","method":"discover","params":{}})");
    if (!res.isObject() || res["result"]["protocol"].getValStr() != "agr-game-pay/1") return 5;
    res = Exchange(client, R"({"id":"2","method":"balance","params":{}})");
    if (!res.isObject() || res["error"]["code"].getValStr() != "PAIRING_REQUIRED") return 6;
    QTimer consent;
    QObject::connect(&consent, &QTimer::timeout, &consent, [] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
            if (auto* yes = box->button(QMessageBox::Yes)) yes->click();
        }
    });
    consent.start(20);
    res = Exchange(client, R"({"id":"3","method":"pair","params":{"wallet_id":"desktop-wallet"}})");
    consent.stop();
    if (!res.isObject() || res["result"]["status"].getValStr() != "paired") return 7;
    const auto pair = res["result"]["pairing_id"].getValStr();
    const auto bytes = ParseHex(res["result"]["pairing_secret"].getValStr());
    const gamepay::Secret secret(bytes.begin(), bytes.end());
    const std::string nonce(64, '1');
    res = Exchange(client, "{\"id\":\"4\",\"method\":\"session_challenge\",\"params\":{\"pairing_id\":\"" + pair + "\",\"client_nonce\":\"" + nonce + "\"}}");
    if (!res.isObject() || !res["result"].isObject()) return 8;
    const auto serverNonce = res["result"]["server_nonce"].getValStr();
    std::array<unsigned char, 32> proof{};
    if (!gamepay::MakeSessionProof(secret, true, pair, nonce, serverNonce, proof) || HexStr(proof) != res["result"]["server_proof"].getValStr()) return 9;
    if (!gamepay::MakeSessionProof(secret, false, pair, nonce, serverNonce, proof)) return 10;
    res = Exchange(client, "{\"id\":\"5\",\"method\":\"open_session\",\"params\":{\"pairing_id\":\"" + pair + "\",\"client_proof\":\"" + HexStr(proof) + "\"}}");
    if (!res.isObject() || res["result"]["status"].getValStr() != "authenticated") return 11;
    res = Exchange(client, R"({"id":"6","method":"balance","params":{}})");
    if (!res.isObject() || res["result"]["wallet_balance_atoms"].getValStr() != "0") return 12;
    res = Exchange(client, R"({"id":"7","method":"prepare","params":{"trade_id":"unavailable","wallet_id":"desktop-wallet","network":"main","seller_address":"example","amount_atoms":"1"}})");
    if (!res.isObject() || res["error"]["code"].getValStr() != "WRONG_NETWORK") return 13;
    std::cout << "Qt broker: mainnet opt-in, network separation, discovery, pairing and balance passed\n";
    return 0;
}
#else
int runGamePaymentBrokerTests() { return 0; }
#endif
