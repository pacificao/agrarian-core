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
    if (method == "discover") valid = ExactKeys(params, {});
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
} // namespace gamepay
