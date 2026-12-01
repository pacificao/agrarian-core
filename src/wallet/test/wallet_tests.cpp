// Copyright (c) 2012-2014 The Bitcoin Core developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "wallet/wallet.h"
#include "wallet/gamepaymentprotocol.h"
#include "chainparams.h"
#include "hash.h"
#include "protocol.h"
#include "script/sign.h"
#include "script/standard.h"
#include "utilstrencodings.h"
#include "wallet/walletdb.h"

#include <set>
#include <stdint.h>
#include <utility>
#include <vector>

#include <boost/test/unit_test.hpp>
#include <boost/filesystem.hpp>
#include "test_agrarian.h"

#if defined(__linux__)
#include <cstring>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

BOOST_AUTO_TEST_CASE(game_payment_linux_local_listener)
{
    if (geteuid() == 0) {
        BOOST_TEST_MESSAGE("Linux game transport intentionally does not run as root");
        return;
    }
    namespace fs = boost::filesystem;
    struct RuntimeFixture {
        const fs::path path = fs::temp_directory_path() / fs::unique_path("agr-app-%%%%-%%%%-%%%%");
        RuntimeFixture() { BOOST_REQUIRE(mkdir(path.c_str(), 0700) == 0); }
        ~RuntimeFixture()
        {
            boost::system::error_code error;
            fs::remove_all(path, error);
        }
    } runtime;
    struct Descriptor {
        int value;
        ~Descriptor() { if (value >= 0) close(value); }
    };
    const auto path = runtime.path.string();

    gamepay::LinuxLocalListener invalid;
    BOOST_CHECK(!invalid.Start("relative"));
    BOOST_REQUIRE(mkdir((path + "/public").c_str(), 0755) == 0);
    BOOST_CHECK(!invalid.Start(path + "/public"));
    BOOST_REQUIRE(symlink(path.c_str(), (path + "/runtime-link").c_str()) == 0);
    BOOST_CHECK(!invalid.Start(path + "/runtime-link"));
    const auto socketPath = path + "/agrarian/gamepay-v1.sock";
    {
        gamepay::LinuxLocalListener broker;
        BOOST_REQUIRE(broker.Start(path));
        BOOST_CHECK_EQUAL(broker.Path(), socketPath);
        BOOST_CHECK(!invalid.Start(path)); // Do not unlink another listener's socket.
        BOOST_CHECK_EQUAL(broker.AcceptOwnUser(), -1);

        struct stat info{};
        BOOST_REQUIRE(lstat(socketPath.c_str(), &info) == 0);
        BOOST_CHECK(S_ISSOCK(info.st_mode));
        BOOST_CHECK_EQUAL(info.st_mode & 0777, 0600);

        Descriptor client{socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)};
        BOOST_REQUIRE(client.value >= 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        BOOST_REQUIRE(socketPath.size() < sizeof(address.sun_path));
        std::memcpy(address.sun_path, socketPath.c_str(), socketPath.size() + 1);
        BOOST_REQUIRE(connect(client.value, reinterpret_cast<sockaddr*>(&address),
            offsetof(sockaddr_un, sun_path) + socketPath.size() + 1) == 0);
        Descriptor server{broker.AcceptOwnUser()};
        BOOST_REQUIRE(server.value >= 0);
        BOOST_CHECK(gamepay::IsOwnUserSocket(client.value));
        BOOST_CHECK(gamepay::IsOwnUserSocket(server.value));
    }
    struct stat removed{};
    BOOST_CHECK(lstat(socketPath.c_str(), &removed) != 0);
    {
        Descriptor abandoned{socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)};
        BOOST_REQUIRE(abandoned.value >= 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        BOOST_REQUIRE(socketPath.size() < sizeof(address.sun_path));
        std::memcpy(address.sun_path, socketPath.c_str(), socketPath.size() + 1);
        BOOST_REQUIRE(bind(abandoned.value, reinterpret_cast<sockaddr*>(&address),
            offsetof(sockaddr_un, sun_path) + socketPath.size() + 1) == 0);
        BOOST_REQUIRE(chmod(socketPath.c_str(), 0600) == 0);
    }
    BOOST_REQUIRE(lstat(socketPath.c_str(), &removed) == 0 && S_ISSOCK(removed.st_mode));
    {
        gamepay::LinuxLocalListener restarted;
        BOOST_REQUIRE(restarted.Start(path));
        BOOST_CHECK_EQUAL(restarted.Path(), socketPath);
    }
    BOOST_CHECK(lstat(socketPath.c_str(), &removed) != 0);
    BOOST_REQUIRE(symlink("missing", socketPath.c_str()) == 0);
    BOOST_CHECK(!invalid.Start(path));
    BOOST_REQUIRE(lstat(socketPath.c_str(), &removed) == 0);
    BOOST_CHECK(S_ISLNK(removed.st_mode));
}
#endif

BOOST_AUTO_TEST_CASE(game_payment_local_framing_and_session)
{
    using namespace gamepay;
    const std::string payload = R"({"id":"discover1","method":"discover","params":{}})";
    std::vector<unsigned char> frame;
    BOOST_REQUIRE(EncodeFrame(payload, frame));
    FrameDecoder decoder;
    size_t consumed = 0;
    std::string received;
    for (size_t i = 0; i + 1 < frame.size(); ++i) {
        BOOST_CHECK(decoder.Consume(frame.data() + i, 1, consumed, received) == FrameResult::NeedMore);
        BOOST_CHECK_EQUAL(consumed, 1U);
    }
    BOOST_CHECK(decoder.Consume(frame.data() + frame.size() - 1, 1, consumed, received) == FrameResult::Complete);
    BOOST_CHECK_EQUAL(received, payload);
    const auto oneFrame = frame;
    frame.insert(frame.end(), oneFrame.begin(), oneFrame.end());
    BOOST_CHECK(decoder.Consume(frame.data(), frame.size(), consumed, received) == FrameResult::Complete);
    BOOST_CHECK_EQUAL(consumed, oneFrame.size());
    BOOST_CHECK(decoder.Consume(frame.data() + consumed, frame.size() - consumed, consumed, received) == FrameResult::Complete);
    BOOST_CHECK_EQUAL(received, payload);
    const unsigned char oversized[] = {1, 0, 1, 0}; // 65,537 in little-endian
    BOOST_CHECK(decoder.Consume(oversized, sizeof(oversized), consumed, received) == FrameResult::Invalid);
    BOOST_CHECK(decoder.Consume(oneFrame.data(), oneFrame.size(), consumed, received) == FrameResult::Invalid);
    FrameDecoder zero;
    const unsigned char empty[] = {0, 0, 0, 0};
    BOOST_CHECK(zero.Consume(empty, sizeof(empty), consumed, received) == FrameResult::Invalid);
    BOOST_CHECK(!EncodeFrame(std::string(MAX_FRAME + 1, 'x'), frame));

    Request request;
    BOOST_REQUIRE(ParseRequest(payload, request));
    BOOST_CHECK_EQUAL(request.method, "discover");
    BOOST_CHECK(IsUnauthenticatedMethod(request.method));
    BOOST_REQUIRE(ParseRequest(R"({"id":"p1","method":"receive","params":{"trade_id":"trade","wallet_id":"w","network":"regtest","challenge":"a"}})", request));
    BOOST_CHECK(!IsUnauthenticatedMethod(request.method));
    BOOST_CHECK(!ParseRequest(R"({"id":"x","method":"dumpprivkey","params":{"wallet_id":"w"}})", request));
    BOOST_CHECK(!ParseRequest(R"({"id":"x","method":"discover","method":"approve","params":{}})", request));
    BOOST_CHECK(!ParseRequest(R"({"id":"x","method":"approve","params":{"trade_id":"t","trade_id":"overridden"}})", request));
    BOOST_CHECK(!ParseRequest(R"({"id":"x","method":"approve","params":{"trade_id":"t","quote_id":"q","passphrase":"unused"}})", request));
    BOOST_CHECK(!ParseRequest(R"({"id":"x","method":"prepare","params":{"trade_id":"t","wallet_id":"w","network":"regtest","seller_address":"x","amount_atoms":1.3}})", request));
    BOOST_CHECK(!ParseRequest(payload + std::string(1, '\0') + "tail", request));
    BOOST_CHECK(!ParseRequest(payload + "{}", request));

    const Secret secret(32, 0x44);
    const Secret wrongSecret(32, 0x45);
    const std::string pairingId(32, '1'), clientNonce(64, '2'), serverNonce(64, '3');
    std::array<unsigned char, 32> proof{};
    BOOST_REQUIRE(MakeSessionProof(secret, true, pairingId, clientNonce, serverNonce, proof));
    BOOST_CHECK_EQUAL(HexStr(proof), "e870f5210a02ee6cd828564d12deffe93de77eb6c69405fdaa952df7674147c8");
    BOOST_REQUIRE(MakeSessionProof(secret, false, pairingId, clientNonce, serverNonce, proof));
    BOOST_CHECK_EQUAL(HexStr(proof), "8a7c61e842b2787c54f4f3305d31389bc23fb80ccaee875bd58ea859570aa02a");
    BOOST_CHECK(!MakeSessionProof(secret, true, pairingId, clientNonce, clientNonce, proof));

    const auto now = MonotonicTime{} + std::chrono::seconds(40);
    Challenge challenge;
    Handshake session;
    BOOST_REQUIRE(session.Issue(secret, pairingId, clientNonce, now, challenge));
    BOOST_REQUIRE(MakeSessionProof(secret, true, pairingId, clientNonce, challenge.serverNonce, proof));
    BOOST_CHECK_EQUAL(HexStr(proof), challenge.serverProof);
    BOOST_REQUIRE(MakeSessionProof(secret, false, pairingId, clientNonce, challenge.serverNonce, proof));
    BOOST_CHECK(session.Verify(pairingId, HexStr(proof), now));
    BOOST_CHECK(!session.Verify(pairingId, HexStr(proof), now));
    BOOST_CHECK(!session.Issue(secret, pairingId, clientNonce, now, challenge));
    Handshake expired;
    BOOST_REQUIRE(expired.Issue(secret, pairingId, clientNonce, now, challenge));
    BOOST_REQUIRE(MakeSessionProof(secret, false, pairingId, clientNonce, challenge.serverNonce, proof));
    BOOST_CHECK(!expired.Verify(pairingId, HexStr(proof), now + std::chrono::seconds(30)));
    Handshake rejected;
    BOOST_REQUIRE(rejected.Issue(secret, pairingId, clientNonce, now, challenge));
    BOOST_REQUIRE(MakeSessionProof(wrongSecret, false, pairingId, clientNonce, challenge.serverNonce, proof));
    BOOST_CHECK(!rejected.Verify(pairingId, HexStr(proof), now));
    BOOST_REQUIRE(MakeSessionProof(secret, false, pairingId, clientNonce, challenge.serverNonce, proof));
    BOOST_CHECK(!rejected.Verify(pairingId, HexStr(proof), now));
    Handshake reflected;
    BOOST_REQUIRE(reflected.Issue(secret, pairingId, clientNonce, now, challenge));
    BOOST_CHECK(!reflected.Verify(pairingId, challenge.serverProof, now));
}

BOOST_AUTO_TEST_CASE(game_payment_pairing_scope_and_revocation)
{
    using namespace gamepay;
    PairingRegistry registry;
    PairingGrant grant, other;
    BOOST_CHECK(!registry.IssueAfterConsent({"seller-a", "main"}, grant));
    BOOST_REQUIRE(registry.IssueAfterConsent({"seller-a", "regtest"}, grant));
    BOOST_REQUIRE(registry.IssueAfterConsent({"seller-b", "regtest"}, other));
    BOOST_CHECK_NE(grant.id, other.id);

    const auto now = MonotonicTime{} + std::chrono::seconds(40);
    const std::string nonce(64, 'd');
    LocalSession socket, secondSocket;
    Request request;
    WalletScope route;
    BOOST_CHECK(!ParseRequest(R"({"id":"a","method":"balance","params":{"wallet_id":"seller-b"}})", request));
    BOOST_REQUIRE(ParseRequest(R"({"id":"a","method":"balance","params":{}})", request));
    BOOST_CHECK(!IsUnauthenticatedMethod(request.method));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::PairingRequired);
    BOOST_CHECK(route.walletId.empty());

    Challenge challenge, secondChallenge;
    BOOST_REQUIRE(registry.Begin(socket, grant.id, nonce, now, challenge));
    BOOST_REQUIRE(registry.Begin(secondSocket, grant.id, nonce, now, secondChallenge));
    std::array<unsigned char, 32> proof{};
    BOOST_REQUIRE(MakeSessionProof(grant.secret, false, grant.id, nonce, challenge.serverNonce, proof));
    BOOST_CHECK(!registry.Authenticate(secondSocket, grant.id, HexStr(proof), now));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::PairingRequired);
    BOOST_REQUIRE(registry.Authenticate(socket, grant.id, HexStr(proof), now));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::Allowed);
    BOOST_CHECK_EQUAL(route.walletId, "seller-a");
    BOOST_CHECK_EQUAL(route.network, "regtest");

    BOOST_REQUIRE(ParseRequest(R"({"id":"a","method":"receive","params":{"trade_id":"trade","wallet_id":"seller-b","network":"regtest","challenge":"a"}})", request));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::WrongWallet);
    BOOST_CHECK(route.walletId.empty());
    BOOST_REQUIRE(ParseRequest(R"({"id":"a","method":"receive","params":{"trade_id":"trade","wallet_id":"seller-a","network":"main","challenge":"a"}})", request));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::WrongNetwork);
    BOOST_REQUIRE(ParseRequest(R"({"id":"a","method":"receive","params":{"trade_id":"trade","wallet_id":"seller-a","network":"regtest","challenge":"a"}})", request));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::Allowed);

    LocalSession pending;
    BOOST_REQUIRE(registry.Begin(pending, grant.id, nonce, now, challenge));
    BOOST_REQUIRE(MakeSessionProof(grant.secret, false, grant.id, nonce, challenge.serverNonce, proof));
    BOOST_CHECK(registry.Revoke(grant.id));
    BOOST_REQUIRE(ParseRequest(R"({"id":"b","method":"balance","params":{}})", request));
    BOOST_CHECK(registry.Authorize(socket, request, route) == DispatchResult::PairingRevoked);
    BOOST_CHECK(route.walletId.empty());
    BOOST_CHECK(!registry.Authenticate(pending, grant.id, HexStr(proof), now));
    LocalSession afterRevoke;
    BOOST_CHECK(!registry.Begin(afterRevoke, grant.id, nonce, now, challenge));
}

BOOST_FIXTURE_TEST_CASE(game_payment_journal_disk_reopen, BasicTestingSetup)
{
    struct DiskWallet {
        const boost::filesystem::path path = boost::filesystem::temp_directory_path() /
            boost::filesystem::unique_path("agrarian-journal-%%%%-%%%%-%%%%-%%%%");
        DiskWallet() { BOOST_REQUIRE(boost::filesystem::create_directory(path)); }
        ~DiskWallet()
        {
            bitdb.Flush(true);
            bitdb.Reset();
            boost::system::error_code ec;
            boost::filesystem::remove_all(path, ec);
        }
    } disk;

    using Result = GamePaymentJournalResult;
    const auto& chain = Params(CBaseChainParams::REGTEST);
    const auto& otherChain = Params(CBaseChainParams::TESTNET);
    BOOST_CHECK(chain.HashGenesisBlock() == otherChain.HashGenesisBlock());
    const std::string tradeId = "bb9f93f3-4e95-4410-a041-5bdfec971f64";
    const auto intent = uint256S("01");
    const auto quote = uint256S("02");
    const auto otherIntent = uint256S("03");
    const auto otherQuote = uint256S("04");
    CMutableTransaction candidate;
    candidate.vin.emplace_back(uint256S("05"), 0, CScript() << OP_1);
    candidate.vout.emplace_back(COIN, CScript() << OP_1);
    const CTransaction original(candidate); // Structural fixture, not a valid spend or a broadcast.
    candidate.vout.front().nValue -= 1;
    const CTransaction replacement(candidate);
    GamePaymentSeal record;

    BOOST_REQUIRE(bitdb.Open(disk.path));
    {
        CWalletDB db("journal-test.dat", "cr+");
        BOOST_CHECK(db.ReadGamePayment(chain, tradeId, intent, record) == Result::Missing);
        BOOST_CHECK(db.SealGamePayment(chain, "malformed", intent, quote, original, record) == Result::Invalid);
        candidate.vin.front().scriptSig.clear();
        BOOST_CHECK(db.SealGamePayment(chain, tradeId, intent, quote, CTransaction(candidate), record) == Result::Invalid);
        BOOST_REQUIRE(db.SealGamePayment(chain, tradeId, intent, quote, original, record) == Result::Stored);
        BOOST_CHECK(record.txid == original.GetHash());
    }
    bitdb.Flush(true);
    bitdb.Reset();
    BOOST_REQUIRE(bitdb.Open(disk.path));
    {
        CWalletDB db("journal-test.dat");
        BOOST_REQUIRE(db.SealGamePayment(chain, tradeId, intent, otherQuote, replacement, record) == Result::Existing);
        BOOST_CHECK(record.quoteId == quote);
        BOOST_CHECK(record.txid == original.GetHash());
        CDataStream bytes(SER_NETWORK, PROTOCOL_VERSION);
        bytes << original;
        const std::vector<unsigned char> expected(bytes.begin(), bytes.end());
        BOOST_CHECK(record.signedBytes == expected);
        BOOST_CHECK(db.SealGamePayment(chain, tradeId, otherIntent, quote, replacement, record) == Result::Conflict);
        BOOST_CHECK(record.signedBytes.empty());
        BOOST_CHECK(db.ReadGamePayment(otherChain, tradeId, intent, record) == Result::Missing);
        CWalletDB otherWallet("journal-test-other.dat", "cr+");
        BOOST_CHECK(otherWallet.ReadGamePayment(chain, tradeId, intent, record) == Result::Missing);
    }
}

BOOST_FIXTURE_TEST_CASE(game_payment_quote_binds_exact_terms, TestingSetup)
{
    const auto& regtest = Params(CBaseChainParams::REGTEST);
    const auto& mainnet = Params(CBaseChainParams::MAIN);
    const std::string trade = "bb9f93f3-4e95-4410-a041-5bdfec971f64";
    CKey sellerKey, changeKey, unrelatedKey, inputKey;
    sellerKey.MakeNewKey(true);
    changeKey.MakeNewKey(true);
    unrelatedKey.MakeNewKey(true);
    inputKey.MakeNewKey(true);
    const auto seller = GetScriptForDestination(sellerKey.GetPubKey().GetID());
    const auto change = GetScriptForDestination(changeKey.GetPubKey().GetID());
    const auto unrelated = GetScriptForDestination(unrelatedKey.GetPubKey().GetID());
    const auto inputScript = GetScriptForDestination(inputKey.GetPubKey().GetID());
    CMutableTransaction tx;
    tx.vin.emplace_back(uint256S("05"), 0);
    tx.vout.emplace_back(COIN, seller);
    tx.vout.emplace_back(COIN - 1000, change);
    const CTransaction reviewed(tx);
    GamePaymentQuote quote;

    const auto build = [&](const CChainParams& chain, const CTransaction& candidate,
                           const std::vector<CAmount>& inputValues, CAmount maxFee, int64_t expiry) {
        return BuildRegtestGamePaymentQuote(chain, trade, seller, COIN, change,
            candidate, inputValues, maxFee, 1000, expiry, quote);
    };
    BOOST_CHECK(!build(mainnet, reviewed, {2 * COIN}, 2000, 1100));
    BOOST_CHECK(!build(regtest, reviewed, {COIN}, 2000, 1100));
    BOOST_CHECK(!build(regtest, reviewed, {2 * COIN}, 999, 1100));
    BOOST_CHECK(!build(regtest, reviewed, {2 * COIN}, 2000, 1301));
    tx.vout[1].scriptPubKey = unrelated;
    BOOST_CHECK(!build(regtest, CTransaction(tx), {2 * COIN}, 2000, 1100));
    tx = CMutableTransaction(reviewed);
    tx.vin.push_back(tx.vin.front());
    BOOST_CHECK(!build(regtest, CTransaction(tx), {COIN, COIN}, 2000, 1100));

    BOOST_REQUIRE(build(regtest, reviewed, {2 * COIN}, 2000, 1100));
    BOOST_CHECK_EQUAL(quote.sellerAtoms, COIN);
    BOOST_CHECK_EQUAL(quote.feeAtoms, 1000);
    BOOST_CHECK_EQUAL(quote.debitAtoms, COIN + 1000);
    BOOST_CHECK(!MatchesRegtestGamePaymentApproval(quote, quote.quoteId, reviewed, 1001));
    tx = CMutableTransaction(reviewed);
    CBasicKeyStore signingKeys;
    BOOST_REQUIRE(signingKeys.AddKey(inputKey));
    BOOST_REQUIRE(SignSignature(signingKeys, inputScript, tx, 0)); // Offline fixture; no real UTXO or broadcast.
    const CTransaction approved(tx);
    BOOST_CHECK(MatchesRegtestGamePaymentApproval(quote, quote.quoteId, CTransaction(tx), 1001));
    BOOST_CHECK(!MatchesRegtestGamePaymentApproval(quote, quote.quoteId, CTransaction(tx), 999));
    BOOST_CHECK(!MatchesRegtestGamePaymentApproval(quote, quote.quoteId, CTransaction(tx), 1100));
    BOOST_CHECK(!MatchesRegtestGamePaymentApproval(quote, uint256S("ff"), CTransaction(tx), 1001));
    tx.vout.front().scriptPubKey = unrelated;
    BOOST_CHECK(!MatchesRegtestGamePaymentApproval(quote, quote.quoteId, CTransaction(tx), 1001));
    tx.vout.front().scriptPubKey = seller;
    tx.vout.back().nValue -= 1;
    BOOST_CHECK(!MatchesRegtestGamePaymentApproval(quote, quote.quoteId, CTransaction(tx), 1001));

    using Result = GamePaymentJournalResult;
    CWalletDB db("game-quote-test.dat", "cr+");
    GamePaymentSeal seal;
    BOOST_CHECK(db.SealRegtestGamePaymentApproval(mainnet, trade, quote, quote.quoteId, approved, 1001, seal) == Result::Invalid);
    BOOST_CHECK(db.SealRegtestGamePaymentApproval(regtest, "aa9f93f3-4e95-4410-a041-5bdfec971f64",
        quote, quote.quoteId, approved, 1001, seal) == Result::Invalid);
    BOOST_CHECK(db.SealRegtestGamePaymentApproval(regtest, trade, quote, quote.quoteId,
        CTransaction(tx), 1001, seal) == Result::Invalid);
    BOOST_CHECK(db.SealRegtestGamePaymentApproval(regtest, trade, quote, quote.quoteId, approved, 1100, seal) == Result::Invalid);
    BOOST_REQUIRE(db.SealRegtestGamePaymentApproval(regtest, trade, quote, quote.quoteId, approved, 1001, seal) == Result::Stored);
    BOOST_CHECK(db.SealRegtestGamePaymentApproval(regtest, trade, quote, quote.quoteId,
        CTransaction(tx), 1100, seal) == Result::Existing);
    BOOST_CHECK(seal.txid == approved.GetHash());
    BOOST_REQUIRE(build(regtest, reviewed, {2 * COIN}, 2000, 1101));
    BOOST_CHECK(db.SealRegtestGamePaymentApproval(regtest, trade, quote, quote.quoteId, approved, 1001, seal) == Result::Conflict);
    BOOST_CHECK(seal.signedBytes.empty());
}

static void WriteGameEncryptedFixture(CWalletDB& storage, const SecureString& passphrase,
    const std::vector<CKey>& owned, const std::vector<CKey>& pool)
{
    CMasterKey record;
    record.vchSalt.assign(WALLET_CRYPTO_SALT_SIZE, 17);
    CKeyingMaterial master(WALLET_CRYPTO_KEY_SIZE, 23);
    CCrypter crypter;
    BOOST_REQUIRE(crypter.SetKeyFromPassphrase(passphrase, record.vchSalt, record.nDeriveIterations, record.nDerivationMethod));
    BOOST_REQUIRE(crypter.Encrypt(master, record.vchCryptedKey));
    BOOST_REQUIRE(storage.WriteMasterKey(1, record));
    const auto writeKey = [&](const CKey& key) {
        const auto pub = key.GetPubKey();
        const CKeyingMaterial raw(key.begin(), key.end());
        std::vector<unsigned char> ciphertext;
        BOOST_REQUIRE(EncryptSecret(master, raw, pub.GetHash(), ciphertext));
        BOOST_REQUIRE(storage.WriteCryptedKey(pub, ciphertext, CKeyMetadata(GetTime())));
    };
    for (const auto& key : owned) writeKey(key);
    for (size_t i = 0; i < pool.size(); ++i) {
        writeKey(pool[i]);
        BOOST_REQUIRE(storage.WritePool(i + 1, CKeyPool(pool[i].GetPubKey())));
    }
}

BOOST_FIXTURE_TEST_CASE(game_payment_wallet_rechecks_funding_before_signing, TestingSetup)
{
    struct RegtestOnly {
        RegtestOnly() { SelectParams(CBaseChainParams::REGTEST); }
        ~RegtestOnly() { SelectParams(CBaseChainParams::UNITTEST); }
    } network;
    struct MempoolCleanup {
        ~MempoolCleanup() { mempool.clear(); }
    } mempoolCleanup;
    CWalletDB storage("game-funding.dat", "cr+");
    CWallet spending("game-funding.dat");
    LOCK2(cs_main, spending.cs_wallet);
    BOOST_REQUIRE(chainActive.Tip());
    CKey buyer, seller, changeKey;
    buyer.MakeNewKey(true);
    seller.MakeNewKey(true);
    changeKey.MakeNewKey(true);
    const SecureString passphrase("regtest buyer fixture only"), wrong("wrong fixture password");
    WriteGameEncryptedFixture(storage, passphrase, {buyer}, {changeKey});
    bool firstRun = false;
    BOOST_REQUIRE(spending.LoadWallet(firstRun) == DB_LOAD_OK);
    BOOST_REQUIRE(spending.IsLocked());
    const auto buyerScript = GetScriptForDestination(buyer.GetPubKey().GetID());
    const auto sellerScript = GetScriptForDestination(seller.GetPubKey().GetID());
    const auto change = GetScriptForDestination(changeKey.GetPubKey().GetID());

    CMutableTransaction funding;
    funding.vin.emplace_back(uint256S("42"), 0);
    funding.vout.emplace_back(2 * COIN, buyerScript);
    CWalletTx knownFunding(&spending, CTransaction(funding));
    // Synthetic confirmed wallet record in the isolated chainstate fixture.
    knownFunding.hashBlock = chainActive.Tip()->GetBlockHash();
    knownFunding.nIndex = 0;
    knownFunding.fMerkleVerified = true;
    const auto fundingId = knownFunding.GetHash();
    spending.mapWallet.emplace(fundingId, knownFunding);
    pcoinsTip->ModifyCoins(fundingId)->FromTx(knownFunding, chainActive.Height());
    GameWalletBalance balance;
    BOOST_REQUIRE(spending.GetRegtestGameWalletBalance(balance));
    BOOST_CHECK_EQUAL(balance.walletAtoms, spending.GetBalance());
    BOOST_CHECK_EQUAL(balance.gameAvailableAtoms, 2 * COIN);
    BOOST_CHECK(spending.IsLocked());

    using Result = GamePaymentJournalResult;
    const std::string trade = "112d3965-1b44-4d7b-b49c-ae3dae10bd8c";
    GamePaymentDraft draft;
    BOOST_CHECK(spending.DraftRegtestGamePayment(trade, sellerScript, 3 * COIN, draft) == Result::InsufficientFunds);
    BOOST_REQUIRE(spending.DraftRegtestGamePayment(trade, sellerScript, COIN, draft) == Result::Stored);
    BOOST_REQUIRE(draft.reservedChange);
    BOOST_CHECK(draft.change == change);
    draft = GamePaymentDraft{}; // Cancel: release the change key but keep the intent pinned.
    BOOST_CHECK(spending.DraftRegtestGamePayment(trade, sellerScript, COIN + 1, draft) == Result::Conflict);
    BOOST_REQUIRE(spending.DraftRegtestGamePayment(trade, sellerScript, COIN, draft) == Result::Stored);
    BOOST_REQUIRE(draft.reservedChange);
    const auto& quote = draft.quote;
    const auto& unsignedTx = draft.unsignedTx;
    BOOST_CHECK(quote.feeAtoms > 0);
    BOOST_CHECK_EQUAL(quote.debitAtoms, COIN + quote.feeAtoms);

    GamePaymentSeal seal;
    auto outpoint = unsignedTx.vin.front().prevout;
    spending.LockCoin(outpoint);
    BOOST_REQUIRE(spending.GetRegtestGameWalletBalance(balance));
    BOOST_CHECK_EQUAL(balance.walletAtoms, 2 * COIN);
    BOOST_CHECK_EQUAL(balance.gameAvailableAtoms, 0);
    BOOST_CHECK(spending.SignAndSealRegtestGamePayment(quote, quote.quoteId, sellerScript, change, unsignedTx, seal, &passphrase) == Result::Invalid);
    spending.UnlockCoin(outpoint);
    BOOST_CHECK(spending.SignAndSealRegtestGamePayment(quote, quote.quoteId, sellerScript, change, unsignedTx, seal) == Result::WalletLocked);
    BOOST_CHECK(spending.SignAndSealRegtestGamePayment(quote, quote.quoteId, sellerScript, change, unsignedTx, seal, &wrong) == Result::AuthFailed);
    BOOST_CHECK(spending.IsLocked());
    BOOST_CHECK(seal.txid.IsNull());

    CMutableTransaction proposed(unsignedTx);
    proposed.vout.front().nValue -= 1;
    BOOST_CHECK(spending.SignAndSealRegtestGamePayment(quote, quote.quoteId, sellerScript, change, CTransaction(proposed), seal, &passphrase) == Result::Invalid);
    CKeyPool poolEntry;
    BOOST_CHECK(storage.ReadPool(1, poolEntry));
    BOOST_REQUIRE(spending.SignAndSealRegtestGamePayment(quote, quote.quoteId, sellerScript, change,
        unsignedTx, seal, &passphrase, draft.reservedChange.get()) == Result::Stored);
    BOOST_CHECK(!storage.ReadPool(1, poolEntry));
    CKey stillLocked;
    BOOST_CHECK(spending.IsLocked());
    BOOST_CHECK(!spending.GetKey(buyer.GetPubKey().GetID(), stillLocked));
    const auto txid = seal.txid;
    BOOST_REQUIRE(spending.ReadRegtestGamePaymentRecord(trade, seal) == Result::Existing);
    BOOST_CHECK(seal.txid == txid);
    BOOST_CHECK(spending.InspectRegtestGamePayment(txid) == GamePaymentRelayResult::BroadcastUnknown);
    BOOST_CHECK(!mempool.exists(txid)); // The wallet adapter never broadcasts.
    using RelayResult = GamePaymentRelayResult;
    uint256 submitted;
    BOOST_CHECK(spending.RelaySealedRegtestGamePayment(trade, quote.intentHash, uint256S("ff"), submitted) == RelayResult::Invalid);
    BOOST_CHECK(submitted.IsNull());
    BOOST_CHECK(!mempool.exists(txid));
    BOOST_REQUIRE(spending.RelaySealedRegtestGamePayment(trade, quote.intentHash, quote.quoteId, submitted) == RelayResult::Broadcast);
    BOOST_CHECK(submitted == txid);
    BOOST_CHECK(mempool.exists(txid));
    BOOST_CHECK(spending.InspectRegtestGamePayment(txid) == RelayResult::Broadcast);
    BOOST_REQUIRE(spending.GetRegtestGameWalletBalance(balance));
    BOOST_CHECK_EQUAL(balance.gameAvailableAtoms, 0);
    const auto mempoolSize = mempool.size();
    BOOST_CHECK(spending.RelaySealedRegtestGamePayment(trade, quote.intentHash, quote.quoteId, submitted) == RelayResult::Broadcast);
    BOOST_CHECK(submitted == txid);
    BOOST_CHECK_EQUAL(mempool.size(), mempoolSize);

    mempool.clear();
    pcoinsTip->ModifyCoins(fundingId)->Spend(0);
    BOOST_CHECK(spending.SignAndSealRegtestGamePayment(quote, quote.quoteId, sellerScript, change, unsignedTx, seal) == Result::Existing);
    BOOST_CHECK(seal.txid == txid);
    BOOST_CHECK(spending.RelaySealedRegtestGamePayment(trade, quote.intentHash, quote.quoteId, submitted) == RelayResult::BroadcastUnknown);
    BOOST_CHECK(submitted == txid);
    BOOST_CHECK_EQUAL(mempool.size(), 0U);
}

BOOST_FIXTURE_TEST_CASE(game_payment_seller_proof_and_address_reopen, TestingSetup)
{
    struct RegtestOnly {
        RegtestOnly()
        {
            SelectParams(CBaseChainParams::REGTEST);
            mapArgs["-keypool"] = "2";
        }
        ~RegtestOnly()
        {
            mapArgs.erase("-keypool");
            SelectParams(CBaseChainParams::UNITTEST);
        }
    } network;
    using Result = GameReceiveResult;
    const std::string file = "game-receive-test.dat";
    const std::string trade = "112d3965-1b44-4d7b-b49c-ae3dae10bd8c";
    const std::string otherTrade = "212d3965-1b44-4d7b-b49c-ae3dae10bd8c";
    const std::string firstChallenge(64, '1'), nextChallenge(64, '2');
    const SecureString passphrase("regtest seller fixture only"), wrong("wrong fixture password");
    GameReceiveProof first;
    {
        CWalletDB db(file, "cr+");
        CWallet wallet(file);
        CKey addressA, addressB;
        addressA.MakeNewKey(true);
        addressB.MakeNewKey(true);
        WriteGameEncryptedFixture(db, passphrase, {}, {addressA, addressB});
        bool firstRun = false;
        BOOST_REQUIRE(wallet.LoadWallet(firstRun) == DB_LOAD_OK);
        GameReceiveProof rejected;
        BOOST_CHECK(wallet.GetRegtestGameReceiveProof(trade, std::string(64, 'A'), rejected) == Result::Invalid);
        BOOST_CHECK(wallet.GetRegtestGameReceiveProof("not a trade", firstChallenge, rejected) == Result::Invalid);
        BOOST_CHECK(rejected.address.empty());
        BOOST_CHECK(wallet.GetRegtestGameReceiveProof(trade, firstChallenge, rejected) == Result::WalletLocked);
        BOOST_CHECK(wallet.GetRegtestGameReceiveProof(trade, firstChallenge, rejected, &wrong) == Result::AuthFailed);
        CKeyID pinned;
        BOOST_CHECK(db.ReadRegtestGameReceiveKey(Params(), trade, pinned) == GamePaymentJournalResult::Missing);
        BOOST_REQUIRE(wallet.GetRegtestGameReceiveProof(trade, firstChallenge, first, &passphrase) == Result::Ready);
        BOOST_CHECK(wallet.IsLocked());
    }
    CWallet reopened(file);
    bool firstRun = false;
    BOOST_REQUIRE(reopened.LoadWallet(firstRun) == DB_LOAD_OK);
    GameReceiveProof second, other;
    BOOST_REQUIRE(reopened.GetRegtestGameReceiveProof(trade, nextChallenge, second, &passphrase) == Result::Ready);
    BOOST_CHECK_EQUAL(first.address, second.address);
    BOOST_CHECK_NE(first.compactSignature, second.compactSignature);
    BOOST_REQUIRE(reopened.GetRegtestGameReceiveProof(otherTrade, firstChallenge, other, &passphrase) == Result::Ready);
    BOOST_CHECK(reopened.IsLocked());
    BOOST_CHECK_NE(first.address, other.address);

    const auto verifies = [&](const GameReceiveProof& proof, const std::string& uuid, const std::string& nonce) {
        const std::string payload = "agr-game-receive/1\nregtest\n" + uuid + "\n" + proof.address + "\n" + nonce;
        bool malformed = false;
        const auto signature = DecodeBase64(proof.compactSignature.c_str(), &malformed);
        CPubKey recovered;
        return !malformed && signature.size() == 65 &&
            recovered.RecoverCompact(Hash(payload.begin(), payload.end()), signature) &&
            CBitcoinAddress(recovered.GetID()).ToString() == proof.address;
    };
    BOOST_CHECK(verifies(first, trade, firstChallenge));
    BOOST_CHECK(verifies(second, trade, nextChallenge));
    BOOST_CHECK(!verifies(first, trade, nextChallenge));
    BOOST_CHECK(!verifies(first, otherTrade, firstChallenge));
}

BOOST_FIXTURE_TEST_CASE(game_payment_mainnet_opt_in_and_network_separation, TestingSetup)
{
    struct Restore {
        CBaseChainParams::Network chain{Params().NetworkID()};
        std::map<std::string, std::string> args{mapArgs};
        ~Restore() { SelectParams(chain); mapArgs.swap(args); }
    } restore;
    SelectParams(CBaseChainParams::MAIN);
    mapArgs.erase("-gamepay");
    const std::string trade = "312d3965-1b44-4d7b-b49c-ae3dae10bd8c";
    const std::string challenge(64, '3');
    const SecureString passphrase("isolated mainnet unit-test fixture only");
    CWalletDB db("game-mainnet-fixture.dat", "cr+");
    CWallet wallet("game-mainnet-fixture.dat");
    CKey key;
    key.MakeNewKey(true);
    WriteGameEncryptedFixture(db, passphrase, {}, {key});
    bool firstRun = false;
    BOOST_REQUIRE(wallet.LoadWallet(firstRun) == DB_LOAD_OK);
    GameReceiveProof proof;
    BOOST_CHECK(wallet.GetRegtestGameReceiveProof(trade, challenge, proof, &passphrase) == GameReceiveResult::Unavailable);
    mapArgs["-gamepay"] = "1";
    BOOST_REQUIRE(wallet.GetRegtestGameReceiveProof(trade, challenge, proof, &passphrase) == GameReceiveResult::Ready);
    BOOST_CHECK(wallet.IsLocked());
    BOOST_CHECK(CBitcoinAddress(proof.address).IsValid(Params()));
    const auto signature = DecodeBase64(proof.compactSignature.c_str());
    const auto signedFor = [&](const std::string& network) {
        const std::string message = "agr-game-receive/1\n" + network + "\n" + trade + "\n" + proof.address + "\n" + challenge;
        CPubKey recovered;
        return recovered.RecoverCompact(Hash(message.begin(), message.end()), signature) &&
            CBitcoinAddress(recovered.GetID()).ToString() == proof.address;
    };
    BOOST_CHECK(signedFor("main"));
    BOOST_CHECK(!signedFor("regtest"));
    CKeyID regtestKey;
    BOOST_CHECK(db.ReadRegtestGameReceiveKey(Params(CBaseChainParams::REGTEST), trade, regtestKey) ==
        GamePaymentJournalResult::Missing);
    const auto script = GetScriptForDestination(key.GetPubKey().GetID());
    const auto mainIntent = GetGamePaymentIntent(Params(), trade, script, COIN);
    BOOST_CHECK(mainIntent != GetGamePaymentIntent(Params(CBaseChainParams::REGTEST), trade, script, COIN));
    BOOST_CHECK(db.PinGamePaymentIntent(Params(), trade, mainIntent) == GamePaymentJournalResult::Stored);
    SelectParams(CBaseChainParams::TESTNET);
    BOOST_CHECK(!IsGamePaymentWalletNetworkEnabled(Params()));
    BOOST_CHECK(!IsGamePaymentWalletNetworkEnabled(Params(CBaseChainParams::MAIN)));
}

// how many times to run all the tests to have a chance to catch errors that only show up with particular random shuffles
#define RUN_TESTS 100

// some tests fail 1% of the time due to bad luck.
// we repeat those tests this many times and only complain if all iterations of the test fail
#define RANDOM_REPEATS 5

using namespace std;

typedef set<pair<const CWalletTx*,unsigned int> > CoinSet;

BOOST_FIXTURE_TEST_SUITE(wallet_tests, TestingSetup)

static CWallet wallet;
static vector<COutput> vCoins;

static void add_coin(const CAmount& nValue, int nAge = 6*24, bool fIsFromMe = false, int nInput=0)
{
    static int nextLockTime = 0;
    CMutableTransaction tx;
    tx.nLockTime = nextLockTime++;        // so all transactions get different hashes
    tx.vout.resize(nInput+1);
    tx.vout[nInput].nValue = nValue;
    if (fIsFromMe) {
        // IsFromMe() returns (GetDebit() > 0), and GetDebit() is 0 if vin.empty(),
        // so stop vin being empty, and cache a non-zero Debit to fake out IsFromMe()
        tx.vin.resize(1);
    }
    CWalletTx* wtx = new CWalletTx(&wallet, tx);
    if (fIsFromMe)
    {
        wtx->fDebitCached = true;
        wtx->nDebitCached = 1;
    }
    COutput output(wtx, nInput, nAge, true);
    vCoins.push_back(output);
}

static void empty_wallet(void)
{
    for (COutput output : vCoins)
        delete output.tx;
    vCoins.clear();
}

static bool equal_sets(CoinSet a, CoinSet b)
{
    pair<CoinSet::iterator, CoinSet::iterator> ret = mismatch(a.begin(), a.end(), b.begin());
    return ret.first == a.end() && ret.second == b.end();
}

BOOST_AUTO_TEST_CASE(coin_selection_tests)
{
    CoinSet setCoinsRet, setCoinsRet2;
    CAmount nValueRet;

    LOCK(wallet.cs_wallet);

    // test multiple times to allow for differences in the shuffle order
    for (int i = 0; i < RUN_TESTS; i++)
    {
        empty_wallet();

        // with an empty wallet we can't even pay one cent
        BOOST_CHECK(!wallet.SelectCoinsMinConf( 1 * CENT, 1, 6, vCoins, setCoinsRet, nValueRet));

        add_coin(1*CENT, 4);        // add a new 1 cent coin

        // with a new 1 cent coin, we still can't find a mature 1 cent
        BOOST_CHECK(!wallet.SelectCoinsMinConf( 1 * CENT, 1, 6, vCoins, setCoinsRet, nValueRet));

        // but we can find a new 1 cent
        BOOST_CHECK( wallet.SelectCoinsMinConf( 1 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1 * CENT);

        add_coin(2*CENT);           // add a mature 2 cent coin

        // we can't make 3 cents of mature coins
        BOOST_CHECK(!wallet.SelectCoinsMinConf( 3 * CENT, 1, 6, vCoins, setCoinsRet, nValueRet));

        // we can make 3 cents of new  coins
        BOOST_CHECK( wallet.SelectCoinsMinConf( 3 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 3 * CENT);

        add_coin(5*CENT);           // add a mature 5 cent coin,
        add_coin(10*CENT, 3, true); // a new 10 cent coin sent from one of our own addresses
        add_coin(20*CENT);          // and a mature 20 cent coin

        // now we have new: 1+10=11 (of which 10 was self-sent), and mature: 2+5+20=27.  total = 38

        // we can't make 38 cents only if we disallow new coins:
        BOOST_CHECK(!wallet.SelectCoinsMinConf(38 * CENT, 1, 6, vCoins, setCoinsRet, nValueRet));
        // we can't even make 37 cents if we don't allow new coins even if they're from us
        BOOST_CHECK(!wallet.SelectCoinsMinConf(38 * CENT, 6, 6, vCoins, setCoinsRet, nValueRet));
        // but we can make 37 cents if we accept new coins from ourself
        BOOST_CHECK( wallet.SelectCoinsMinConf(37 * CENT, 1, 6, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 37 * CENT);
        // and we can make 38 cents if we accept all new coins
        BOOST_CHECK( wallet.SelectCoinsMinConf(38 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 38 * CENT);

        // try making 34 cents from 1,2,5,10,20 - we can't do it exactly
        BOOST_CHECK( wallet.SelectCoinsMinConf(34 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_GT(nValueRet, 34 * CENT);         // but should get more than 34 cents
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 3U);     // the best should be 20+10+5.  it's incredibly unlikely the 1 or 2 got included (but possible)

        // when we try making 7 cents, the smaller coins (1,2,5) are enough.  We should see just 2+5
        BOOST_CHECK( wallet.SelectCoinsMinConf( 7 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 7 * CENT);
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 2U);

        // when we try making 8 cents, the smaller coins (1,2,5) are exactly enough.
        BOOST_CHECK( wallet.SelectCoinsMinConf( 8 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK(nValueRet == 8 * CENT);
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 3U);

        // when we try making 9 cents, no subset of smaller coins is enough, and we get the next bigger coin (10)
        BOOST_CHECK( wallet.SelectCoinsMinConf( 9 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 10 * CENT);
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 1U);

        // now clear out the wallet and start again to test choosing between subsets of smaller coins and the next biggest coin
        empty_wallet();

        add_coin( 6*CENT);
        add_coin( 7*CENT);
        add_coin( 8*CENT);
        add_coin(20*CENT);
        add_coin(30*CENT); // now we have 6+7+8+20+30 = 71 cents total

        // check that we have 71 and not 72
        BOOST_CHECK( wallet.SelectCoinsMinConf(71 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK(!wallet.SelectCoinsMinConf(72 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));

        // now try making 16 cents.  the best smaller coins can do is 6+7+8 = 21; not as good at the next biggest coin, 20
        BOOST_CHECK( wallet.SelectCoinsMinConf(16 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 20 * CENT); // we should get 20 in one coin
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 1U);

        add_coin( 5*CENT); // now we have 5+6+7+8+20+30 = 75 cents total

        // now if we try making 16 cents again, the smaller coins can make 5+6+7 = 18 cents, better than the next biggest coin, 20
        BOOST_CHECK( wallet.SelectCoinsMinConf(16 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 18 * CENT); // we should get 18 in 3 coins
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 3U);

        add_coin( 18*CENT); // now we have 5+6+7+8+18+20+30

        // and now if we try making 16 cents again, the smaller coins can make 5+6+7 = 18 cents, the same as the next biggest coin, 18
        BOOST_CHECK( wallet.SelectCoinsMinConf(16 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 18 * CENT);  // we should get 18 in 1 coin
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 1U); // because in the event of a tie, the biggest coin wins

        // now try making 11 cents.  we should get 5+6
        BOOST_CHECK( wallet.SelectCoinsMinConf(11 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 11 * CENT);
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 2U);

        // check that the smallest bigger coin is used
        add_coin( 1*COIN);
        add_coin( 2*COIN);
        add_coin( 3*COIN);
        add_coin( 4*COIN); // now we have 5+6+7+8+18+20+30+100+200+300+400 = 1094 cents
        BOOST_CHECK( wallet.SelectCoinsMinConf(95 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1 * COIN);  // we should get 1 BTC in 1 coin
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 1U);

        BOOST_CHECK( wallet.SelectCoinsMinConf(195 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 2 * COIN);  // we should get 2 BTC in 1 coin
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 1U);

        // empty the wallet and start again, now with fractions of a cent, to test sub-cent change avoidance
        empty_wallet();
        add_coin(0.1*CENT);
        add_coin(0.2*CENT);
        add_coin(0.3*CENT);
        add_coin(0.4*CENT);
        add_coin(0.5*CENT);

        // try making 1 cent from 0.1 + 0.2 + 0.3 + 0.4 + 0.5 = 1.5 cents
        // we'll get sub-cent change whatever happens, so can expect 1.0 exactly
        BOOST_CHECK( wallet.SelectCoinsMinConf(1 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1 * CENT);

        // but if we add a bigger coin, making it possible to avoid sub-cent change, things change:
        add_coin(1111*CENT);

        // try making 1 cent from 0.1 + 0.2 + 0.3 + 0.4 + 0.5 + 1111 = 1112.5 cents
        BOOST_CHECK( wallet.SelectCoinsMinConf(1 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1 * CENT); // we should get the exact amount

        // if we add more sub-cent coins:
        add_coin(0.6*CENT);
        add_coin(0.7*CENT);

        // and try again to make 1.0 cents, we can still make 1.0 cents
        BOOST_CHECK( wallet.SelectCoinsMinConf(1 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1 * CENT); // we should get the exact amount

        // run the 'mtgox' test (see http://blockexplorer.com/tx/29a3efd3ef04f9153d47a990bd7b048a4b2d213daaa5fb8ed670fb85f13bdbcf)
        // they tried to consolidate 10 50k coins into one 500k coin, and ended up with 50k in change
        empty_wallet();
        for (int i = 0; i < 20; i++)
            add_coin(50000 * COIN);

        BOOST_CHECK( wallet.SelectCoinsMinConf(500000 * COIN, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 500000 * COIN); // we should get the exact amount
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 10U); // in ten coins

        // if there's not enough in the smaller coins to make at least 1 cent change (0.5+0.6+0.7 < 1.0+1.0),
        // we need to try finding an exact subset anyway

        // sometimes it will fail, and so we use the next biggest coin:
        empty_wallet();
        add_coin(0.5 * CENT);
        add_coin(0.6 * CENT);
        add_coin(0.7 * CENT);
        add_coin(1111 * CENT);
        BOOST_CHECK( wallet.SelectCoinsMinConf(1 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1111 * CENT); // we get the bigger coin
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 1U);

        // but sometimes it's possible, and we use an exact subset (0.4 + 0.6 = 1.0)
        empty_wallet();
        add_coin(0.4 * CENT);
        add_coin(0.6 * CENT);
        add_coin(0.8 * CENT);
        add_coin(1111 * CENT);
        BOOST_CHECK( wallet.SelectCoinsMinConf(1 * CENT, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1 * CENT);   // we should get the exact amount
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 2U); // in two coins 0.4+0.6

        // test avoiding sub-cent change
        empty_wallet();
        add_coin(0.0005 * COIN);
        add_coin(0.01 * COIN);
        add_coin(1 * COIN);

        // trying to make 1.0001 from these three coins
        BOOST_CHECK( wallet.SelectCoinsMinConf(1.0001 * COIN, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1.0105 * COIN);   // we should get all coins
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 3U);

        // but if we try to make 0.999, we should take the bigger of the two small coins to avoid sub-cent change
        BOOST_CHECK( wallet.SelectCoinsMinConf(0.999 * COIN, 1, 1, vCoins, setCoinsRet, nValueRet));
        BOOST_CHECK_EQUAL(nValueRet, 1.01 * COIN);   // we should get 1 + 0.01
        BOOST_CHECK_EQUAL(setCoinsRet.size(), 2U);

        // test randomness
        {
            empty_wallet();
            for (int i2 = 0; i2 < 100; i2++)
                add_coin(COIN);

            // picking 50 from 100 coins doesn't depend on the shuffle,
            // but does depend on randomness in the stochastic approximation code
            BOOST_CHECK(wallet.SelectCoinsMinConf(50 * COIN, 1, 6, vCoins, setCoinsRet , nValueRet));
            BOOST_CHECK(wallet.SelectCoinsMinConf(50 * COIN, 1, 6, vCoins, setCoinsRet2, nValueRet));
            BOOST_CHECK(!equal_sets(setCoinsRet, setCoinsRet2));

            int fails = 0;
            for (int i = 0; i < RANDOM_REPEATS; i++)
            {
                // selecting 1 from 100 identical coins depends on the shuffle; this test will fail 1% of the time
                // run the test RANDOM_REPEATS times and only complain if all of them fail
                BOOST_CHECK(wallet.SelectCoinsMinConf(COIN, 1, 6, vCoins, setCoinsRet , nValueRet));
                BOOST_CHECK(wallet.SelectCoinsMinConf(COIN, 1, 6, vCoins, setCoinsRet2, nValueRet));
                if (equal_sets(setCoinsRet, setCoinsRet2))
                    fails++;
            }
            BOOST_CHECK_NE(fails, RANDOM_REPEATS);

            // add 75 cents in small change.  not enough to make 90 cents,
            // then try making 90 cents.  there are multiple competing "smallest bigger" coins,
            // one of which should be picked at random
            add_coin( 5*CENT); add_coin(10*CENT); add_coin(15*CENT); add_coin(20*CENT); add_coin(25*CENT);

            fails = 0;
            for (int i = 0; i < RANDOM_REPEATS; i++)
            {
                // selecting 1 from 100 identical coins depends on the shuffle; this test will fail 1% of the time
                // run the test RANDOM_REPEATS times and only complain if all of them fail
                BOOST_CHECK(wallet.SelectCoinsMinConf(90*CENT, 1, 6, vCoins, setCoinsRet , nValueRet));
                BOOST_CHECK(wallet.SelectCoinsMinConf(90*CENT, 1, 6, vCoins, setCoinsRet2, nValueRet));
                if (equal_sets(setCoinsRet, setCoinsRet2))
                    fails++;
            }
            BOOST_CHECK_NE(fails, RANDOM_REPEATS);
        }
    }
    empty_wallet();
}

BOOST_AUTO_TEST_SUITE_END()
