// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_WALLET_GAMEPAYMENTPROTOCOL_H
#define AGRARIAN_WALLET_GAMEPAYMENTPROTOCOL_H

#include "allocators.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gamepay {

constexpr size_t MAX_FRAME = 65536;
using Secret = std::vector<unsigned char, secure_allocator<unsigned char>>;
using MonotonicTime = std::chrono::steady_clock::time_point;

enum class FrameResult { NeedMore, Complete, Invalid };

// Own one decoder per connection. The caller consumes only the reported input
// bytes and must close the connection on Invalid. Never buffer an unbounded
// stream or an unbounded queue above the decoder.
class FrameDecoder
{
public:
    FrameResult Consume(const unsigned char* bytes, size_t count, size_t& consumed, std::string& payload);

private:
    std::array<unsigned char, 4> header{};
    size_t headerSize{0};
    size_t expected{0};
    std::string body;
    bool failed{false};
};

struct Request {
    std::string id;
    std::string method;
    std::vector<std::pair<std::string, std::string>> params;
};

bool EncodeFrame(const std::string& payload, std::vector<unsigned char>& out);
bool ParseRequest(const std::string& payload, Request& out);
bool IsUnauthenticatedMethod(const std::string& method);

struct Challenge {
    std::string serverNonce;
    std::string serverProof;
};

// One handshake is issued on one already peer-checked local connection. Store
// the pairing/authorization scope separately; never authenticate another socket
// with this instance. Revocation is enforced by the connection owner.
class Handshake
{
public:
    Handshake() = default;
    ~Handshake();
    Handshake(const Handshake&) = delete;
    Handshake& operator=(const Handshake&) = delete;
    bool Issue(const Secret& secret, const std::string& pairingId, const std::string& clientNonce,
        MonotonicTime now, Challenge& out);
    bool Verify(const std::string& pairingId, const std::string& clientProof, MonotonicTime now);

private:
    bool active{false};
    bool issued{false};
    std::string pairingId;
    std::array<unsigned char, 32> expectedClient{};
    MonotonicTime issuedAt{};
};

// Pure calculation for client interoperability and fixed test vectors.
bool MakeSessionProof(const Secret& secret, bool server, const std::string& pairingId,
    const std::string& clientNonce, const std::string& serverNonce, std::array<unsigned char, 32>& out);

struct WalletScope {
    std::string walletId;
    std::string network;
};

struct PairingGrant {
    std::string id;
    Secret secret;
};

// Bind exactly one to the lifetime of an OS-authenticated local socket.
class LocalSession
{
    friend class PairingRegistry;
    Handshake handshake;
    std::string pendingId;
    std::string authenticatedId;
};

enum class DispatchResult { Allowed, PairingRequired, PairingRevoked, WrongWallet, WrongNetwork, Invalid };

// Memory-only registry scoped to one network. Run on the broker's single event thread.
// The OS peer check and the wallet-owned confirmation must have happened before
// calling IssueAfterConsent. A future persistent store must protect the secrets
// with per-user OS facilities, never a plaintext file or the generic RPC cookie.
class PairingRegistry
{
public:
    explicit PairingRegistry(std::string chain = "regtest") : network(std::move(chain)) {}
    PairingRegistry(const PairingRegistry&) = delete;
    PairingRegistry& operator=(const PairingRegistry&) = delete;
    bool IssueAfterConsent(const WalletScope& scope, PairingGrant& out);
    bool Begin(LocalSession& session, const std::string& id, const std::string& clientNonce,
        MonotonicTime now, Challenge& out) const;
    bool Authenticate(LocalSession& session, const std::string& id, const std::string& proof,
        MonotonicTime now) const;
    bool Revoke(const std::string& id);
    DispatchResult Authorize(const LocalSession& session, const Request& request, WalletScope& out) const;

private:
    struct Record {
        WalletScope scope;
        Secret secret;
    };
    const std::string network;
    std::map<std::string, Record> records;
};

#if defined(__linux__)
// Local transport only; this does not start on its own or dispatch wallet calls.
class LinuxLocalListener
{
public:
    LinuxLocalListener() = default;
    ~LinuxLocalListener();
    LinuxLocalListener(const LinuxLocalListener&) = delete;
    LinuxLocalListener& operator=(const LinuxLocalListener&) = delete;
    bool Start(const std::string& runtimeDir);
    // Returns a nonblocking descriptor owned by the caller, or -1. A peer UID
    // check is not application authentication; perform the session handshake.
    int AcceptOwnUser() const;
    int Descriptor() const { return listener; }
    const std::string& Path() const { return path; }

private:
    int listener{-1};
    int directory{-1};
    int lease{-1};
    unsigned long long device{0};
    unsigned long long inode{0};
    std::string path;
    void Close();
};

bool IsOwnUserSocket(int fd);
#endif

} // namespace gamepay
#endif
