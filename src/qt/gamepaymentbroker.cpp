// Distributed under the MIT software license, see COPYING.
#include "gamepaymentbroker.h"

#include "chainparams.h"
#include "support/cleanse.h"
#include "utilstrencodings.h"
#include "wallet/gamepaymentprotocol.h"
#include "wallet/gamepaymentwinpipe.h"
#include "wallet/wallet.h"

#include <QApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>
#include <univalue.h>

#include <array>
#include <chrono>

#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <cstdlib>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
constexpr char WALLET_ID[] = "desktop-wallet";
constexpr char NETWORK[] = "regtest";

std::string Parameter(const gamepay::Request& request, const char* name)
{
    for (const auto& param : request.params) if (param.first == name) return param.second;
    return {};
}

UniValue Failure(const char* code, const char* message)
{
    UniValue error(UniValue::VOBJ);
    error.pushKV("code", code);
    error.pushKV("message", message);
    UniValue reply(UniValue::VOBJ);
    reply.pushKV("error", error);
    return reply;
}

UniValue Success(const UniValue& result)
{
    UniValue reply(UniValue::VOBJ);
    reply.pushKV("result", result);
    return reply;
}

bool ApproveSeller(CWallet& wallet, const std::string& tradeId, SecureString& passphrase)
{
    // Validates display text before it reaches a Qt label. The wallet adapter
    // separately validates the UUID before reading any records or signing.
    if (tradeId.size() != 36 || tradeId.find_first_not_of("0123456789abcdef-") != std::string::npos) return false;
    const auto title = QObject::tr("Approve a game receiving address");
    const auto summary = QObject::tr("Allow this local game to request proof of a receiving address on regtest?\n\nTrade: %1\nNo funds will be sent.")
        .arg(QString::fromStdString(tradeId));
    auto* parent = QApplication::activeWindow();
    if (!wallet.IsCrypted()) {
        return QMessageBox::question(parent, title, summary, QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) == QMessageBox::Yes;
    }
    bool approved = false;
    QString input = QInputDialog::getText(parent, title, summary + QObject::tr("\n\nWallet passphrase:"),
        QLineEdit::Password, QString(), &approved);
    if (approved) {
        QByteArray bytes = input.toUtf8();
        passphrase.assign(bytes.constData(), bytes.size());
        memory_cleanse(bytes.data(), bytes.size());
    }
    input.fill(QChar(0));
    return approved;
}
} // namespace

struct GamePaymentBroker::State {
    CWallet& wallet;
    QTimer timer;
    gamepay::PairingRegistry pairs;
    std::unique_ptr<gamepay::LocalSession> session;
    gamepay::FrameDecoder decoder;
    std::array<unsigned char, 4096> input{};
    std::vector<unsigned char> reply;
    size_t written{0};
    gamepay::MonotonicTime lastActivity;

#if defined(_WIN32)
    gamepay::WindowsLocalPipe listener;
    OVERLAPPED reader{};
    OVERLAPPED writer{};
    bool readPending{false};
    bool writePending{false};
#elif defined(__linux__)
    gamepay::LinuxLocalListener listener;
    int peer{-1};
#endif

    explicit State(CWallet& owner) : wallet(owner)
    {
        QObject::connect(&timer, &QTimer::timeout, &timer, [this] { Tick(); });
    }

    ~State()
    {
        timer.stop();
        ClosePeer(false);
#if defined(_WIN32)
        if (reader.hEvent) CloseHandle(reader.hEvent);
        if (writer.hEvent) CloseHandle(writer.hEvent);
#endif
    }

    bool Start()
    {
        if (Params().NetworkIDString() != NETWORK || !GetBoolArg("-gamepayregtest", false)) return false;
#if defined(_WIN32)
        reader.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        writer.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!reader.hEvent || !writer.hEvent || !listener.Start()) return false;
#elif defined(__linux__)
        const char* runtime = std::getenv("XDG_RUNTIME_DIR");
        if (!runtime || !listener.Start(runtime)) return false;
#else
        return false;
#endif
        timer.start(20);
        return true;
    }

    void ClosePeer(bool rearm)
    {
#if defined(_WIN32)
        HANDLE handle = listener.ConnectedHandle();
        if (handle) {
            auto drain = [&](OVERLAPPED& operation, bool& pending) {
                if (!pending) return;
                CancelIoEx(handle, &operation);
                DWORD ignored = 0;
                GetOverlappedResult(handle, &operation, &ignored, TRUE);
                pending = false;
            };
            drain(reader, readPending);
            drain(writer, writePending);
            if (rearm && !listener.Rearm()) timer.stop();
        }
#elif defined(__linux__)
        (void)rearm;
        if (peer >= 0) close(peer);
        peer = -1;
#else
        (void)rearm;
#endif
        session.reset();
        decoder = gamepay::FrameDecoder{};
        memory_cleanse(input.data(), input.size());
        ClearReply();
    }

    void ClearReply()
    {
        if (!reply.empty()) memory_cleanse(reply.data(), reply.size());
        reply.clear();
        written = 0;
    }

    void Tick()
    {
        const auto now = std::chrono::steady_clock::now();
        if (!session) {
#if defined(_WIN32)
            const auto state = listener.Poll();
            if (state == gamepay::WinPipeState::Failed) timer.stop();
            if (state != gamepay::WinPipeState::Connected) return;
#elif defined(__linux__)
            peer = listener.AcceptOwnUser();
            if (peer < 0) return;
#else
            return;
#endif
            session = std::make_unique<gamepay::LocalSession>();
            lastActivity = now;
        }
        if (now - lastActivity >= std::chrono::seconds(60)) return ClosePeer(true);
        if (!reply.empty()) {
            const int bytes = Transfer(true);
            if (bytes < 0) return ClosePeer(true);
            written += bytes;
            if (written == reply.size()) ClearReply();
            return;
        }

        const int bytes = Transfer(false);
        if (bytes < 0) return ClosePeer(true);
        if (bytes == 0) return;
        lastActivity = now;
        std::string payload;
        size_t consumed = 0;
        const auto status = decoder.Consume(input.data(), bytes, consumed, payload);
        if (status == gamepay::FrameResult::Invalid || consumed != static_cast<size_t>(bytes)) return ClosePeer(true);
        if (status == gamepay::FrameResult::NeedMore) return;
        gamepay::Request request;
        if (!gamepay::ParseRequest(payload, request)) return ClosePeer(true);

        // Qt modal prompts run a nested event loop. Stop polling until the
        // current decision finishes to prevent a second request reentering it.
        timer.stop();
        const QPointer<QTimer> alive(&timer);
        auto response = Dispatch(request, now);
        if (!alive) return;
        response.pushKV("id", request.id);
        std::string encoded = response.write();
        if (!gamepay::EncodeFrame(encoded, reply)) return ClosePeer(true);
        memory_cleanse(&encoded[0], encoded.size());
        lastActivity = std::chrono::steady_clock::now();
        timer.start(20);
    }

    int Transfer(bool send)
    {
        auto* data = send ? reply.data() + written : input.data();
        const size_t length = send ? reply.size() - written : input.size();
#if defined(_WIN32)
        HANDLE handle = listener.ConnectedHandle();
        if (!handle) return -1;
        auto& operation = send ? writer : reader;
        auto& pending = send ? writePending : readPending;
        DWORD bytes = 0;
        if (pending) {
            if (!GetOverlappedResult(handle, &operation, &bytes, FALSE)) {
                if (GetLastError() == ERROR_IO_INCOMPLETE) return 0;
                pending = false;
                return -1;
            }
            pending = false;
        } else {
            const auto event = operation.hEvent;
            if (!ResetEvent(event)) return -1;
            operation = OVERLAPPED{};
            operation.hEvent = event;
            const auto count = static_cast<DWORD>(length);
            if (!(send ? WriteFile(handle, data, count, &bytes, &operation) :
                         ReadFile(handle, data, count, &bytes, &operation))) {
                if (GetLastError() != ERROR_IO_PENDING) return -1;
                pending = true;
                return 0;
            }
        }
        return bytes ? static_cast<int>(bytes) : -1;
#elif defined(__linux__)
        const auto bytes = send ? ::send(peer, data, length, MSG_NOSIGNAL) : recv(peer, data, length, 0);
        if (bytes < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
        return bytes > 0 ? static_cast<int>(bytes) : -1;
#else
        return -1;
#endif
    }

    UniValue Dispatch(const gamepay::Request& request, gamepay::MonotonicTime now)
    {
        UniValue result(UniValue::VOBJ);
        if (request.method == "discover") {
            UniValue offered(UniValue::VOBJ), wallets(UniValue::VARR);
            offered.pushKV("wallet_id", WALLET_ID);
            offered.pushKV("network", NETWORK);
            wallets.push_back(offered);
            result.pushKV("wallets", wallets);
            result.pushKV("protocol", "agr-game-pay/1");
        } else if (request.method == "pair") {
            if (Parameter(request, "wallet_id") != WALLET_ID) return Failure("WRONG_WALLET", "Select the running wallet.");
            const QPointer<QTimer> alive(&timer);
            const auto response = QMessageBox::question(QApplication::activeWindow(), QObject::tr("Pair local game with wallet"),
                    QObject::tr("Allow a program running under your Windows or Linux account to connect to this regtest wallet? Only approve if you just requested pairing in the game."),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (!alive || response != QMessageBox::Yes)
                return Failure("CANCELLED", "Pairing was cancelled.");
            gamepay::PairingGrant grant;
            if (!pairs.IssueAfterConsent({WALLET_ID, NETWORK}, grant)) return Failure("PAIRING_UNAVAILABLE", "Pairing is unavailable.");
            result.pushKV("status", "paired");
            result.pushKV("wallet_id", WALLET_ID);
            result.pushKV("pairing_id", grant.id);
            result.pushKV("pairing_secret", HexStr(grant.secret));
        } else if (request.method == "session_challenge") {
            gamepay::Challenge challenge;
            if (!pairs.Begin(*session, Parameter(request, "pairing_id"), Parameter(request, "client_nonce"), now, challenge))
                return Failure("PAIRING_REQUIRED", "Pair or reconnect to the wallet.");
            result.pushKV("server_nonce", challenge.serverNonce);
            result.pushKV("server_proof", challenge.serverProof);
        } else if (request.method == "open_session") {
            if (!pairs.Authenticate(*session, Parameter(request, "pairing_id"), Parameter(request, "client_proof"), now))
                return Failure("PAIRING_REQUIRED", "Pair or reconnect to the wallet.");
            result.pushKV("status", "authenticated");
        } else {
            gamepay::WalletScope scope;
            switch (pairs.Authorize(*session, request, scope)) {
            case gamepay::DispatchResult::Allowed: break;
            case gamepay::DispatchResult::WrongWallet: return Failure("WRONG_WALLET", "This session is bound to another wallet.");
            case gamepay::DispatchResult::WrongNetwork: return Failure("WRONG_NETWORK", "This session is bound to regtest.");
            case gamepay::DispatchResult::PairingRevoked: return Failure("PAIRING_REVOKED", "Pair the wallet again.");
            default: return Failure("PAIRING_REQUIRED", "Pair and authenticate first.");
            }
            result.pushKV("wallet_id", scope.walletId);
            result.pushKV("network", scope.network);
            if (request.method == "balance") {
                GameWalletBalance balance;
                if (!wallet.GetRegtestGameWalletBalance(balance)) return Failure("WALLET_UNAVAILABLE", "Wallet balance is unavailable.");
                result.pushKV("wallet_balance_atoms", std::to_string(balance.walletAtoms));
                result.pushKV("game_available_atoms", std::to_string(balance.gameAvailableAtoms));
            } else if (request.method == "receive") {
                const auto trade = Parameter(request, "trade_id");
                SecureString passphrase;
                const QPointer<QTimer> alive(&timer);
                if (!ApproveSeller(wallet, trade, passphrase) || !alive) return Failure("CANCELLED", "Address request cancelled.");
                GameReceiveProof proof;
                switch (wallet.GetRegtestGameReceiveProof(trade, Parameter(request, "challenge"), proof, &passphrase)) {
                case GameReceiveResult::Ready: break;
                case GameReceiveResult::AuthFailed: return Failure("AUTH_FAILED", "Wallet passphrase did not match.");
                case GameReceiveResult::StorageError: return Failure("STORAGE_UNCERTAIN", "Could not read the trade's wallet record.");
                case GameReceiveResult::Invalid: return Failure("INVALID_CHALLENGE", "The trade or challenge is invalid.");
                default: return Failure("ADDRESS_UNAVAILABLE", "No receiving address is available.");
                }
                result.pushKV("status", "ready");
                result.pushKV("trade_id", trade);
                result.pushKV("seller_address", proof.address);
                result.pushKV("proof_scheme", "agr-game-receive/1");
                result.pushKV("address_proof", proof.compactSignature);
            } else {
                return Failure("UNSUPPORTED_OPERATION", "Buyer approvals are not enabled in this development build.");
            }
        }
        return Success(result);
    }
};

GamePaymentBroker::GamePaymentBroker(CWallet& wallet) : state(std::make_unique<State>(wallet)) {}
GamePaymentBroker::~GamePaymentBroker() = default;
bool GamePaymentBroker::Start() { return state->Start(); }
