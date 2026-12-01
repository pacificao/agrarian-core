// Distributed under the MIT software license, see COPYING.
#include "gamepaymentbroker.h"

#include "chainparams.h"
#include "support/cleanse.h"
#include "utilmoneystr.h"
#include "utilstrencodings.h"
#include "wallet/gamepaymentprotocol.h"
#include "wallet/gamepaymentwinpipe.h"
#include "wallet/wallet.h"

#include <QApplication>
#include <QDateTime>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPointer>
#include <QTimer>
#include <univalue.h>

#include <array>
#include <chrono>

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <cerrno>
#include <cstdlib>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {
constexpr char WALLET_ID[] = "desktop-wallet";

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

bool PromptForApproval(CWallet& wallet, const QString& title, const QString& summary, SecureString& passphrase)
{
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

bool ApproveSeller(CWallet& wallet, const std::string& tradeId, const QString& network, SecureString& passphrase)
{
    // The wallet separately validates the UUID before reading or signing.
    if (tradeId.size() != 36 || tradeId.find_first_not_of("0123456789abcdef-") != std::string::npos) return false;
    return PromptForApproval(wallet, QObject::tr("Approve a game receiving address"),
        QObject::tr("Allow this local game to request proof of a receiving address on %1?\n\nTrade: %2\nNo funds will be sent.")
            .arg(network, QString::fromStdString(tradeId)), passphrase);
}

bool ParseGameAmount(const std::string& text, CAmount& amount)
{
    amount = 0;
    if (text.empty() || text.front() == '0') return false;
    const CAmount limit = Params().MaxMoneyOut();
    for (const char digit : text) {
        if (digit < '0' || digit > '9' || amount > (limit - (digit - '0')) / 10) return false;
        amount = amount * 10 + digit - '0';
    }
    return amount > 0;
}

UniValue PaymentStatus(const std::string& trade, const uint256& txid, GamePaymentRelayResult state)
{
    UniValue result(UniValue::VOBJ);
    result.pushKV("trade_id", trade);
    result.pushKV("txid", txid.GetHex());
    result.pushKV("status", state == GamePaymentRelayResult::Confirmed ? "confirmed" :
        state == GamePaymentRelayResult::Broadcast ? "broadcast" : "broadcast_unknown");
    return Success(result);
}
} // namespace

struct GamePaymentBroker::State {
    CWallet& wallet;
    const std::string network{Params().NetworkIDString()};
    QTimer timer;
    gamepay::PairingRegistry pairs{network};
    std::unique_ptr<gamepay::LocalSession> session;
    gamepay::FrameDecoder decoder;
    std::unique_ptr<GamePaymentDraft> draft;
    std::string draftAddress;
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
        if (!IsEnabledForCurrentNetwork() || network != Params().NetworkIDString()) return false;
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
                listener.CancelAndDrain(&operation);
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
        if (draft && GetTime() >= draft->quote.expiresAt) draft.reset();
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
        UniValue response;
        try {
            response = Dispatch(request, now);
        } catch (const std::exception&) {
            response = Failure("STORAGE_UNCERTAIN", "Wallet operation could not be verified. Check the original trade before retrying.");
        }
        if (!alive) return;
        response.pushKV("id", request.id);
        std::string encoded = response.write();
        if (!gamepay::EncodeFrame(encoded, reply)) return ClosePeer(true);
        memory_cleanse(&encoded[0], encoded.size());
        lastActivity = std::chrono::steady_clock::now();
        timer.start(20);
    }

    UniValue QuoteResponse() const
    {
        UniValue result(UniValue::VOBJ);
        const auto& quote = draft->quote;
        result.pushKV("status", "review_required");
        result.pushKV("trade_id", quote.tradeId);
        result.pushKV("quote_id", quote.quoteId.GetHex());
        result.pushKV("network", network);
        result.pushKV("seller_address", draftAddress);
        result.pushKV("amount_atoms", std::to_string(quote.sellerAtoms));
        result.pushKV("fee_atoms", std::to_string(quote.feeAtoms));
        result.pushKV("total_debit_atoms", std::to_string(quote.debitAtoms));
        result.pushKV("expires_at", QDateTime::fromSecsSinceEpoch(quote.expiresAt).toUTC().toString(Qt::ISODate).toStdString());
        return Success(result);
    }

    UniValue Buyer(const gamepay::Request& request)
    {
        using Result = GamePaymentJournalResult;
        const auto trade = Parameter(request, "trade_id");
        const auto quoteId = Parameter(request, "quote_id");
        GamePaymentSeal seal;
        const auto journal = wallet.ReadRegtestGamePaymentRecord(trade, seal);
        if (journal == Result::Invalid) return Failure("INVALID_TRADE", "A canonical trade UUID is required.");
        if (journal != Result::Existing && journal != Result::Missing)
            return Failure("STORAGE_UNCERTAIN", "Check the original trade before retrying.");
        const bool sealed = journal == Result::Existing;

        if (request.method == "prepare") {
            const auto text = Parameter(request, "seller_address");
            CBitcoinAddress address(text);
            CAmount amount = 0;
            if (!address.IsValid(Params()) || address.ToString() != text)
                return Failure("INVALID_ADDRESS", "Use a canonical recipient address on this wallet’s network.");
            if (!ParseGameAmount(Parameter(request, "amount_atoms"), amount))
                return Failure("INVALID_AMOUNT", "Enter a positive integer number of atoms.");
            const auto seller = GetScriptForDestination(address.Get());
            const auto intent = GetGamePaymentIntent(Params(), trade, seller, amount);
            if (sealed) {
                if (intent != seal.intentHash) return Failure("TRADE_CONFLICT", "This trade used different payment terms.");
                return PaymentStatus(trade, seal.txid, wallet.InspectRegtestGamePayment(seal.txid));
            }
            if (draft) {
                if (draft->quote.tradeId != trade) return Failure("REVIEW_BUSY", "Finish or cancel the active quote first.");
                if (draft->quote.intentHash != intent) return Failure("TRADE_CONFLICT", "This trade used different payment terms.");
                return QuoteResponse();
            }
            auto prepared = std::make_unique<GamePaymentDraft>();
            switch (wallet.DraftRegtestGamePayment(trade, seller, amount, *prepared)) {
            case Result::Stored: break;
            case Result::Conflict: return Failure("TRADE_CONFLICT", "This trade used different payment terms.");
            case Result::InsufficientFunds: return Failure("INSUFFICIENT_FUNDS", "Not enough confirmed wallet funds for the amount and fee.");
            case Result::WalletLocked: return Failure("ADDRESS_UNAVAILABLE", "No reserved change address is available in the wallet key pool.");
            case Result::Invalid: return Failure("INVALID_AMOUNT", "The requested payment is outside this wallet's fee or output policy.");
            default: return Failure("STORAGE_UNCERTAIN", "Check the original trade before retrying.");
            }
            draft = std::move(prepared);
            draftAddress = text;
            return QuoteResponse();
        }

        if (request.method == "status") {
            if (sealed) return PaymentStatus(trade, seal.txid, wallet.InspectRegtestGamePayment(seal.txid));
            if (draft && draft->quote.tradeId == trade) return QuoteResponse();
            UniValue result(UniValue::VOBJ);
            result.pushKV("trade_id", trade);
            result.pushKV("status", "not_found");
            return Success(result);
        }
        if (sealed) {
            if (request.method == "cancel") return Failure("ALREADY_SEALED", "Check payment status. A signed payment cannot be cancelled here.");
            if (quoteId != seal.quoteId.GetHex()) return Failure("TRADE_CONFLICT", "This payment already has a different approved quote.");
        } else {
            if (!draft || draft->quote.tradeId != trade || quoteId != draft->quote.quoteId.GetHex())
                return Failure("QUOTE_EXPIRED", "Prepare and review a new quote for the same trade.");
            if (request.method == "cancel") {
                draft.reset();
                UniValue result(UniValue::VOBJ);
                result.pushKV("trade_id", trade);
                result.pushKV("status", "cancelled");
                return Success(result);
            }

            const auto& quote = draft->quote;
            const QString heading = network == "main"
                ? QObject::tr("Mainnet payment: this spends real AGR and cannot be undone.")
                : QObject::tr("Regtest payment: no real AGR will be spent.");
            const QString summary = heading + QObject::tr("\n\nTrade: %1\nRecipient: %2\nAmount: %3 AGR\nNetwork fee: %4 AGR\nTotal debit: %5 AGR")
                .arg(QString::fromStdString(trade), QString::fromStdString(draftAddress),
                     QString::fromStdString(FormatMoney(quote.sellerAtoms)), QString::fromStdString(FormatMoney(quote.feeAtoms)),
                     QString::fromStdString(FormatMoney(quote.debitAtoms)));
            SecureString passphrase;
            const QPointer<QTimer> alive(&timer);
            const bool approved = PromptForApproval(wallet, QObject::tr("Approve Agrarian game payment"), summary, passphrase);
            if (!alive) return Failure("CANCELLED", "Payment prompt closed.");
            if (!approved) {
                draft.reset();
                return Failure("CANCELLED", "Payment was not signed.");
            }
            const auto signedStatus = wallet.SignAndSealRegtestGamePayment(quote, quote.quoteId, draft->seller,
                draft->change, draft->unsignedTx, seal, &passphrase, draft->reservedChange.get());
            if (signedStatus == Result::AuthFailed) return Failure("AUTH_FAILED", "Wallet passphrase did not match.");
            draft.reset();
            if (signedStatus == Result::Invalid) return Failure("QUOTE_CHANGED", "Payment was not signed. Prepare a new quote for this trade.");
            if (signedStatus != Result::Stored && signedStatus != Result::Existing)
                return Failure("STORAGE_UNCERTAIN", "Check the original trade before retrying.");
        }

        uint256 txid;
        const auto relay = wallet.RelaySealedRegtestGamePayment(trade, seal.intentHash, seal.quoteId, txid);
        if (txid.IsNull()) return Failure("STORAGE_UNCERTAIN", "The payment may have been sent. Check the original trade.");
        return PaymentStatus(trade, txid, relay);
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
            offered.pushKV("network", network);
            wallets.push_back(offered);
            result.pushKV("wallets", wallets);
            result.pushKV("protocol", "agr-game-pay/1");
        } else if (request.method == "pair") {
            if (Parameter(request, "wallet_id") != WALLET_ID) return Failure("WRONG_WALLET", "Select the running wallet.");
            const QPointer<QTimer> alive(&timer);
            const auto response = QMessageBox::question(QApplication::activeWindow(), QObject::tr("Pair local game with wallet"),
                    QObject::tr("Allow a program running under your Windows or Linux account to connect to this %1 wallet? Only approve if you just requested pairing in the game.").arg(QString::fromStdString(network)),
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
            if (!alive || response != QMessageBox::Yes)
                return Failure("CANCELLED", "Pairing was cancelled.");
            gamepay::PairingGrant grant;
            if (!pairs.IssueAfterConsent({WALLET_ID, network}, grant)) return Failure("PAIRING_UNAVAILABLE", "Pairing is unavailable.");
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
            case gamepay::DispatchResult::WrongNetwork: return Failure("WRONG_NETWORK", "This session is bound to a different network.");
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
                if (!ApproveSeller(wallet, trade, QString::fromStdString(network), passphrase) || !alive) return Failure("CANCELLED", "Address request cancelled.");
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
                return Buyer(request);
            }
        }
        return Success(result);
    }
};

GamePaymentBroker::GamePaymentBroker(CWallet& wallet) : state(std::make_unique<State>(wallet)) {}
GamePaymentBroker::~GamePaymentBroker() = default;
bool GamePaymentBroker::Start() { return state->Start(); }

bool GamePaymentBroker::IsEnabledForCurrentNetwork()
{
    const auto& chain = Params();
    return IsGamePaymentWalletNetworkEnabled(chain) &&
        (chain.NetworkID() == CBaseChainParams::MAIN || GetBoolArg("-gamepayregtest", false));
}
