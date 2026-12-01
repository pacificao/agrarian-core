// Distributed under the MIT software license, see COPYING.
#include "wallet/gamepaymentprotocol.h"

#include "support/cleanse.h"
#include "utilstrencodings.h"
#include <univalue.h>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <set>

#if defined(__linux__)
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace gamepay {
namespace {
bool LowerHex(const std::string& value, size_t bytes)
{
    return value.size() == bytes * 2 && std::all_of(value.begin(), value.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool AsciiToken(const std::string& value, size_t max)
{
    return !value.empty() && value.size() <= max &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
}

bool ExactKeys(const UniValue& obj, std::initializer_list<const char*> keys)
{
    if (!obj.isObject() || obj.size() != keys.size()) return false;
    const auto& actual = obj.getKeys();
    const std::set<std::string> unique(actual.begin(), actual.end());
    return unique.size() == keys.size() && std::all_of(keys.begin(), keys.end(), [&](const char* key) {
        return unique.count(key) != 0;
    });
}
} // namespace

FrameResult FrameDecoder::Consume(const unsigned char* bytes, size_t count, size_t& consumed, std::string& payload)
{
    consumed = 0;
    payload.clear();
    if (failed || (count != 0 && !bytes)) return FrameResult::Invalid;
    while (headerSize < header.size() && consumed < count) header[headerSize++] = bytes[consumed++];
    if (headerSize != header.size()) return FrameResult::NeedMore;
    if (expected == 0) {
        uint32_t size = 0;
        for (size_t i = 0; i < header.size(); ++i) size |= uint32_t(header[i]) << (8 * i);
        if (size == 0 || size > MAX_FRAME) {
            failed = true;
            return FrameResult::Invalid;
        }
        expected = size;
        body.reserve(expected);
    }
    const auto length = std::min(count - consumed, expected - body.size());
    if (length != 0) body.append(reinterpret_cast<const char*>(bytes + consumed), length);
    consumed += length;
    if (body.size() != expected) return FrameResult::NeedMore;
    payload.swap(body);
    headerSize = 0;
    expected = 0;
    return FrameResult::Complete;
}

bool EncodeFrame(const std::string& payload, std::vector<unsigned char>& out)
{
    out.clear();
    if (payload.empty() || payload.size() > MAX_FRAME) return false;
    out.reserve(4 + payload.size());
    for (unsigned i = 0; i < 4; ++i) out.push_back((payload.size() >> (8 * i)) & 0xff);
    out.insert(out.end(), payload.begin(), payload.end());
    return true;
}

bool ParseRequest(const std::string& payload, Request& out)
{
    out = Request{};
    if (payload.empty() || payload.size() > MAX_FRAME || payload.find('\0') != std::string::npos) return false;
    UniValue obj;
    if (!obj.read(payload) || !ExactKeys(obj, {"id", "method", "params"}) ||
        !obj["id"].isStr() || !obj["method"].isStr() || !AsciiToken(obj["id"].getValStr(), 64))
        return false;

    const auto& method = obj["method"].getValStr();
    const auto& params = obj["params"];
    bool valid = false;
    if (method == "discover" || method == "balance") valid = ExactKeys(params, {});
    else if (method == "pair") valid = ExactKeys(params, {"wallet_id"});
    else if (method == "session_challenge") valid = ExactKeys(params, {"pairing_id", "client_nonce"});
    else if (method == "open_session") valid = ExactKeys(params, {"pairing_id", "client_proof"});
    else if (method == "prepare") valid = ExactKeys(params, {"trade_id", "wallet_id", "network", "seller_address", "amount_atoms"});
    else if (method == "receive") valid = ExactKeys(params, {"trade_id", "wallet_id", "network", "challenge"});
    else if (method == "approve" || method == "cancel") valid = ExactKeys(params, {"trade_id", "quote_id"});
    else if (method == "status") valid = ExactKeys(params, {"trade_id"});
    if (!valid) return false;

    Request decoded;
    decoded.method = method;
    decoded.id = obj["id"].getValStr();
    for (const auto& key : params.getKeys()) {
        const auto& value = params[key];
        if (!value.isStr() || !AsciiToken(value.getValStr(), 128)) return false;
        decoded.params.emplace_back(key, value.getValStr());
    }
    out = std::move(decoded);
    return true;
}

bool IsUnauthenticatedMethod(const std::string& method)
{
    return method == "discover" || method == "pair" || method == "session_challenge" || method == "open_session";
}

bool MakeSessionProof(const Secret& secret, bool server, const std::string& pairingId,
    const std::string& clientNonce, const std::string& serverNonce, std::array<unsigned char, 32>& out)
{
    out.fill(0);
    if (secret.size() != 32 || !LowerHex(pairingId, 16) || !LowerHex(clientNonce, 32) ||
        !LowerHex(serverNonce, 32) || clientNonce == serverNonce) return false;
    const std::string input = std::string("agr-game-pay/1 session\n") + (server ? "server\n" : "client\n") +
        pairingId + '\n' + clientNonce + '\n' + serverNonce;
    unsigned int bytes = 0;
    const bool ok = HMAC(EVP_sha256(), secret.data(), secret.size(),
        reinterpret_cast<const unsigned char*>(input.data()), input.size(), out.data(), &bytes) &&
        bytes == out.size();
    if (!ok) memory_cleanse(out.data(), out.size());
    return ok;
}

Handshake::~Handshake()
{
    memory_cleanse(expectedClient.data(), expectedClient.size());
}

bool Handshake::Issue(const Secret& secret, const std::string& id, const std::string& nonce,
    MonotonicTime now, Challenge& out)
{
    out = Challenge{};
    if (issued) return false;
    issued = true;
    std::array<unsigned char, 32> random{}, serverProof{};
    if (RAND_bytes(random.data(), random.size()) != 1) return false;
    const auto serverNonce = HexStr(random);
    if (!MakeSessionProof(secret, true, id, nonce, serverNonce, serverProof) ||
        !MakeSessionProof(secret, false, id, nonce, serverNonce, expectedClient)) return false;
    pairingId = id;
    issuedAt = now;
    active = true;
    out = {serverNonce, HexStr(serverProof)};
    return true;
}

bool Handshake::Verify(const std::string& id, const std::string& proof, MonotonicTime now)
{
    const bool eligible = active && id == pairingId && now >= issuedAt &&
        now - issuedAt < std::chrono::seconds(30) && LowerHex(proof, expectedClient.size());
    active = false;
    bool ok = false;
    if (eligible) {
        const auto decoded = ParseHex(proof);
        ok = CRYPTO_memcmp(decoded.data(), expectedClient.data(), expectedClient.size()) == 0;
    }
    memory_cleanse(expectedClient.data(), expectedClient.size());
    return ok;
}

bool PairingRegistry::IssueAfterConsent(const WalletScope& scope, PairingGrant& out)
{
    out = PairingGrant{};
    if ((network != "main" && network != "regtest") || scope.network != network ||
        !AsciiToken(scope.walletId, 128) || records.size() >= 32)
        return false;
    std::array<unsigned char, 16> bytes{};
    Secret secret(32);
    if (RAND_bytes(bytes.data(), bytes.size()) != 1 || RAND_bytes(secret.data(), secret.size()) != 1)
        return false;
    const auto id = HexStr(bytes);
    if (!records.emplace(id, Record{scope, secret}).second) return false;
    out = {id, std::move(secret)};
    return true;
}

bool PairingRegistry::Begin(LocalSession& session, const std::string& id, const std::string& clientNonce,
    MonotonicTime now, Challenge& out) const
{
    out = Challenge{};
    if (!session.pendingId.empty() || !session.authenticatedId.empty()) return false;
    auto it = records.find(id);
    if (it == records.end() || !session.handshake.Issue(it->second.secret, id, clientNonce, now, out))
        return false;
    session.pendingId = id;
    return true;
}

bool PairingRegistry::Authenticate(LocalSession& session, const std::string& id,
    const std::string& proof, MonotonicTime now) const
{
    if (!session.authenticatedId.empty()) return false;
    const bool matches = !session.pendingId.empty() && session.pendingId == id;
    session.pendingId.clear();
    const bool valid = session.handshake.Verify(id, proof, now);
    if (!matches || !valid || records.count(id) == 0) return false;
    session.authenticatedId = id;
    return true;
}

bool PairingRegistry::Revoke(const std::string& id)
{
    return records.erase(id) != 0;
}

DispatchResult PairingRegistry::Authorize(const LocalSession& session, const Request& request, WalletScope& out) const
{
    out = WalletScope{};
    const bool explicitScope = request.method == "prepare" || request.method == "receive";
    if (!explicitScope && request.method != "approve" && request.method != "status" &&
        request.method != "cancel" && request.method != "balance")
        return DispatchResult::Invalid;
    if (session.authenticatedId.empty()) return DispatchResult::PairingRequired;
    const auto it = records.find(session.authenticatedId);
    if (it == records.end()) return DispatchResult::PairingRevoked;
    const auto& scope = it->second.scope;
    // `approve`, `cancel`, `status`, and `balance` carry no client-selected wallet or
    // network. Always use the wallet bound to this connection.
    if (explicitScope) {
        const auto param = [&](const std::string& key) {
            return std::find_if(request.params.begin(), request.params.end(), [&](const auto& item) {
                return item.first == key;
            });
        };
        const auto wallet = param("wallet_id");
        const auto network = param("network");
        if (wallet == request.params.end() || network == request.params.end()) return DispatchResult::Invalid;
        if (wallet->second != scope.walletId) return DispatchResult::WrongWallet;
        if (network->second != scope.network) return DispatchResult::WrongNetwork;
    }
    out = scope;
    return DispatchResult::Allowed;
}

#if defined(__linux__)
namespace {
constexpr char GAME_SOCKET_NAME[] = "gamepay-v1.sock";
constexpr char GAME_SOCKET_LEASE[] = "gamepay-v1.lock";

bool IsPrivateDirectory(int fd)
{
    struct stat info{};
    return fd >= 0 && fstat(fd, &info) == 0 && S_ISDIR(info.st_mode) &&
        info.st_uid == geteuid() && (info.st_mode & 07777) == 0700;
}

bool RecoverStaleSocket(int directory, const sockaddr_un& address, socklen_t addressSize)
{
    struct stat original{};
    if (fstatat(directory, GAME_SOCKET_NAME, &original, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISSOCK(original.st_mode) || original.st_uid != geteuid() || (original.st_mode & 0777) != 0600)
        return false;
    const int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (probe < 0) return false;
    const auto connected = connect(probe, reinterpret_cast<const sockaddr*>(&address), addressSize);
    const int error = errno;
    close(probe);
    if (connected == 0 || error != ECONNREFUSED) return false; // Never displace a live or uncertain peer.
    struct stat current{};
    return fstatat(directory, GAME_SOCKET_NAME, &current, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISSOCK(current.st_mode) && current.st_uid == geteuid() && current.st_dev == original.st_dev &&
        current.st_ino == original.st_ino && unlinkat(directory, GAME_SOCKET_NAME, 0) == 0;
}
} // namespace

bool IsOwnUserSocket(int fd)
{
    struct ucred credential{};
    socklen_t size = sizeof(credential);
    return fd >= 0 && getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credential, &size) == 0 &&
        size == sizeof(credential) && credential.pid > 0 && credential.uid == geteuid();
}

LinuxLocalListener::~LinuxLocalListener()
{
    Close();
}

bool LinuxLocalListener::Start(const std::string& runtimeDir)
{
    if (listener >= 0 || directory >= 0 || runtimeDir.empty() || runtimeDir.front() != '/' ||
        runtimeDir.find('\0') != std::string::npos || geteuid() == 0) return false;
    const std::unique_ptr<char, decltype(&std::free)> canonical(realpath(runtimeDir.c_str(), nullptr), &std::free);
    if (!canonical || runtimeDir != canonical.get()) return false;
    const auto socketPath = runtimeDir + "/agrarian/" + GAME_SOCKET_NAME;
    sockaddr_un address{};
    if (socketPath.size() >= sizeof(address.sun_path)) return false;

    const int runtime = open(runtimeDir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (!IsPrivateDirectory(runtime) || (mkdirat(runtime, "agrarian", 0700) != 0 && errno != EEXIST)) {
        if (runtime >= 0) close(runtime);
        return false;
    }
    directory = openat(runtime, "agrarian", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    close(runtime);

    const auto fail = [&]() { Close(); return false; };
    if (!IsPrivateDirectory(directory)) return fail();
    lease = openat(directory, GAME_SOCKET_LEASE, O_CREAT | O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    struct stat lock{};
    if (lease < 0 || fstat(lease, &lock) != 0 || !S_ISREG(lock.st_mode) || lock.st_nlink != 1 ||
        lock.st_uid != geteuid() || (lock.st_mode & 07777) != 0600 || flock(lease, LOCK_EX | LOCK_NB) != 0)
        return fail();
    listener = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0) return fail();
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, socketPath.c_str(), socketPath.size() + 1);
    const auto addressSize = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + socketPath.size() + 1);
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), addressSize) != 0) {
        // Only the first active broker holds the separate lease. Verify any
        // leftover pathname is an owned, non-listening socket before recovery.
        if (errno != EADDRINUSE || !RecoverStaleSocket(directory, address, addressSize) ||
            bind(listener, reinterpret_cast<sockaddr*>(&address), addressSize) != 0) return fail();
    }

    struct stat info{};
    if (fstatat(directory, GAME_SOCKET_NAME, &info, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISSOCK(info.st_mode) || info.st_uid != geteuid()) return fail();
    device = info.st_dev;
    inode = info.st_ino;
    if (fchmodat(directory, GAME_SOCKET_NAME, 0600, 0) != 0 || listen(listener, 8) != 0) return fail();
    path = socketPath;
    return true;
}

int LinuxLocalListener::AcceptOwnUser() const
{
    if (listener < 0) return -1;
    const int peer = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (peer < 0) return -1;
    if (IsOwnUserSocket(peer)) return peer;
    close(peer);
    return -1;
}

void LinuxLocalListener::Close()
{
    if (directory >= 0 && inode != 0) {
        struct stat info{};
        if (fstatat(directory, GAME_SOCKET_NAME, &info, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISSOCK(info.st_mode) && info.st_dev == device && info.st_ino == inode)
            unlinkat(directory, GAME_SOCKET_NAME, 0);
    }
    if (listener >= 0) close(listener);
    if (directory >= 0) close(directory);
    if (lease >= 0) close(lease);
    listener = -1;
    directory = -1;
    lease = -1;
    device = inode = 0;
    path.clear();
}
#endif
} // namespace gamepay
