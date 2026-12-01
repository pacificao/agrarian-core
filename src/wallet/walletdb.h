// Copyright (c) 2009-2010 Satoshi Nakamoto
// Copyright (c) 2009-2013 The Bitcoin developers
// Copyright (c) 2016-2019 The PIVX developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#ifndef BITCOIN_WALLETDB_H
#define BITCOIN_WALLETDB_H

#include "amount.h"
#include "wallet/db.h"
#include "key.h"
#include "keystore.h"
#include "zagr/zerocoin.h"
#include "libzerocoin/Accumulator.h"
#include "libzerocoin/Denominations.h"
#include "zagr/zagrtracker.h"

#include <list>
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>

class CAccount;
class CAccountingEntry;
class CBitcoinAddress;
class CChainParams;
struct CBlockLocator;
class CKeyPool;
class CMasterKey;
class CTransaction;
class CScript;

// Internal quote built from wallet-resolved input values and change, never
// amounts or change ownership asserted by the game.
struct GamePaymentQuote {
    std::string tradeId;
    uint256 intentHash;
    uint256 templateHash;
    uint256 quoteId;
    CAmount sellerAtoms{0};
    CAmount feeAtoms{0};
    CAmount debitAtoms{0};
    int64_t issuedAt{0};
    int64_t expiresAt{0};
};

bool BuildRegtestGamePaymentQuote(const CChainParams& chain, const std::string& tradeId,
    const CScript& seller, CAmount sellerAtoms, const CScript& walletChange,
    const CTransaction& unsignedTx, const std::vector<CAmount>& walletInputValues,
    CAmount maximumFee, int64_t now, int64_t expiresAt, GamePaymentQuote& out);

bool MatchesRegtestGamePaymentApproval(const GamePaymentQuote& quote,
    const uint256& approvedQuoteId, const CTransaction& signedTx, int64_t now);
bool IsGamePaymentWalletNetworkEnabled(const CChainParams& chain);

uint256 GetGamePaymentIntent(const CChainParams& chain, const std::string& tradeId,
    const CScript& seller, CAmount sellerAtoms);

// Internal recovery evidence. Never expose signedBytes over the game interface.
struct GamePaymentSeal {
    uint256 intentHash;
    uint256 quoteId;
    uint256 txid;
    std::vector<unsigned char> signedBytes;

    ADD_SERIALIZE_METHODS;
    template <typename Stream, typename Operation>
    inline void SerializationOp(Stream& s, Operation ser_action, int nType, int nVersion)
    {
        READWRITE(intentHash);
        READWRITE(quoteId);
        READWRITE(txid);
        READWRITE(signedBytes);
    }
};

enum class GamePaymentJournalResult { Stored, Existing, Missing, Conflict, Invalid, StorageError, WalletLocked, AuthFailed, InsufficientFunds };
class CWallet;
class CWalletTx;
class CDeterministicMint;
class CZerocoinMint;
class CZerocoinSpend;
class uint160;
class uint256;

/** Error statuses for the wallet database */
enum DBErrors {
    DB_LOAD_OK,
    DB_CORRUPT,
    DB_NONCRITICAL_ERROR,
    DB_TOO_NEW,
    DB_LOAD_FAIL,
    DB_NEED_REWRITE
};

class CKeyMetadata
{
public:
    static const int CURRENT_VERSION = 1;
    int nVersion;
    int64_t nCreateTime; // 0 means unknown

    CKeyMetadata()
    {
        SetNull();
    }
    CKeyMetadata(int64_t nCreateTime_)
    {
        nVersion = CKeyMetadata::CURRENT_VERSION;
        nCreateTime = nCreateTime_;
    }

    ADD_SERIALIZE_METHODS;

    template <typename Stream, typename Operation>
    inline void SerializationOp(Stream& s, Operation ser_action, int nType, int nVersion)
    {
        READWRITE(this->nVersion);
        nVersion = this->nVersion;
        READWRITE(nCreateTime);
    }

    void SetNull()
    {
        nVersion = CKeyMetadata::CURRENT_VERSION;
        nCreateTime = 0;
    }
};

/** Access to the wallet database (wallet.dat) */
class CWalletDB : public CDB
{
public:
    CWalletDB(const std::string& strFilename, const char* pszMode = "r+") : CDB(strFilename, pszMode)
    {
    }

    bool WriteName(const std::string& strAddress, const std::string& strName);
    bool EraseName(const std::string& strAddress);

    bool WritePurpose(const std::string& strAddress, const std::string& purpose);
    bool ErasePurpose(const std::string& strAddress);

    bool WriteTx(uint256 hash, const CWalletTx& wtx);
    bool EraseTx(uint256 hash);

    // Scope is the current wallet file, network ID and genesis, not the pairing/session.
    GamePaymentJournalResult ReadGamePaymentRecord(const CChainParams& chain, const std::string& tradeId,
        GamePaymentSeal& out);
    GamePaymentJournalResult PinGamePaymentIntent(const CChainParams& chain, const std::string& tradeId,
        const uint256& intentHash);
    GamePaymentJournalResult ReadGamePayment(const CChainParams& chain, const std::string& tradeId,
        const uint256& intentHash, GamePaymentSeal& out);
    GamePaymentJournalResult SealGamePayment(const CChainParams& chain, const std::string& tradeId,
        const uint256& intentHash, const uint256& quoteId, const CTransaction& signedTx,
        GamePaymentSeal& out);
    // This entry point is only for a quote kept in Core's trusted local session.
    GamePaymentJournalResult SealRegtestGamePaymentApproval(const CChainParams& chain,
        const std::string& tradeId, const GamePaymentQuote& quote, const uint256& approvedQuoteId,
        const CTransaction& signedTx, int64_t now, GamePaymentSeal& out);
    GamePaymentJournalResult ReadRegtestGameReceiveKey(const CChainParams& chain,
        const std::string& tradeId, CKeyID& keyId);
    GamePaymentJournalResult StoreRegtestGameReceiveKey(const CChainParams& chain,
        const std::string& tradeId, int64_t poolIndex, const CKeyID& keyId);

    bool WriteKey(const CPubKey& vchPubKey, const CPrivKey& vchPrivKey, const CKeyMetadata& keyMeta);
    bool WriteCryptedKey(const CPubKey& vchPubKey, const std::vector<unsigned char>& vchCryptedSecret, const CKeyMetadata& keyMeta);
    bool WriteMasterKey(unsigned int nID, const CMasterKey& kMasterKey);

    bool WriteAutoConvertKey(const CBitcoinAddress& btcAddress);
    void LoadAutoConvertKeys(std::set<CBitcoinAddress>& setAddresses);

    bool WriteCScript(const uint160& hash, const CScript& redeemScript);

    bool WriteWatchOnly(const CScript& script);
    bool EraseWatchOnly(const CScript& script);

    bool WriteMultiSig(const CScript& script);
    bool EraseMultiSig(const CScript& script);

    bool WriteBestBlock(const CBlockLocator& locator);
    bool ReadBestBlock(CBlockLocator& locator);

    bool WriteOrderPosNext(int64_t nOrderPosNext);

    // presstab
    bool WriteStakeSplitThreshold(uint64_t nStakeSplitThreshold);
    bool WriteMultiSend(std::vector<std::pair<std::string, int> > vMultiSend);
    bool EraseMultiSend(std::vector<std::pair<std::string, int> > vMultiSend);
    bool WriteMSettings(bool fMultiSendStake, bool fMultiSendMasternode, int nLastMultiSendHeight);
    bool WriteMSDisabledAddresses(std::vector<std::string> vDisabledAddresses);
    bool EraseMSDisabledAddresses(std::vector<std::string> vDisabledAddresses);
    bool WriteAutoCombineSettings(bool fEnable, CAmount nCombineThreshold);

    bool WriteDefaultKey(const CPubKey& vchPubKey);

    bool ReadPool(int64_t nPool, CKeyPool& keypool);
    bool WritePool(int64_t nPool, const CKeyPool& keypool);
    bool ErasePool(int64_t nPool);

    bool WriteMinVersion(int nVersion);

    /// This writes directly to the database, and will not update the CWallet's cached accounting entries!
    /// Use wallet.AddAccountingEntry instead, to write *and* update its caches.
    bool WriteAccountingEntry_Backend(const CAccountingEntry& acentry);

    bool ReadAccount(const std::string& strAccount, CAccount& account);
    bool WriteAccount(const std::string& strAccount, const CAccount& account);

    /// Write destination data key,value tuple to database
    bool WriteDestData(const std::string& address, const std::string& key, const std::string& value);
    /// Erase destination data tuple from wallet database
    bool EraseDestData(const std::string& address, const std::string& key);

    CAmount GetAccountCreditDebit(const std::string& strAccount);
    void ListAccountCreditDebit(const std::string& strAccount, std::list<CAccountingEntry>& acentries);

    DBErrors ReorderTransactions(CWallet* pwallet);
    DBErrors LoadWallet(CWallet* pwallet);
    DBErrors FindWalletTx(CWallet* pwallet, std::vector<uint256>& vTxHash, std::vector<CWalletTx>& vWtx);
    DBErrors ZapWalletTx(CWallet* pwallet, std::vector<CWalletTx>& vWtx);
    static bool Recover(CDBEnv& dbenv, std::string filename, bool fOnlyKeys);
    static bool Recover(CDBEnv& dbenv, std::string filename);

    bool WriteDeterministicMint(const CDeterministicMint& dMint);
    bool ReadDeterministicMint(const uint256& hashPubcoin, CDeterministicMint& dMint);
    bool EraseDeterministicMint(const uint256& hashPubcoin);
    bool WriteZerocoinMint(const CZerocoinMint& zerocoinMint);
    bool EraseZerocoinMint(const CZerocoinMint& zerocoinMint);
    bool ReadZerocoinMint(const CBigNum &bnPubcoinValue, CZerocoinMint& zerocoinMint);
    bool ReadZerocoinMint(const uint256& hashPubcoin, CZerocoinMint& mint);
    bool ArchiveMintOrphan(const CZerocoinMint& zerocoinMint);
    bool ArchiveDeterministicOrphan(const CDeterministicMint& dMint);
    bool UnarchiveZerocoinMint(const uint256& hashPubcoin, CZerocoinMint& mint);
    bool UnarchiveDeterministicMint(const uint256& hashPubcoin, CDeterministicMint& dMint);
    std::list<CZerocoinMint> ListMintedCoins();
    std::list<CDeterministicMint> ListDeterministicMints();
    std::list<CZerocoinSpend> ListSpentCoins();
    std::list<CBigNum> ListSpentCoinsSerial();
    std::list<CZerocoinMint> ListArchivedZerocoins();
    std::list<CDeterministicMint> ListArchivedDeterministicMints();
    bool WriteZerocoinSpendSerialEntry(const CZerocoinSpend& zerocoinSpend);
    bool EraseZerocoinSpendSerialEntry(const CBigNum& serialEntry);
    bool ReadZerocoinSpendSerialEntry(const CBigNum& bnSerial);
    bool WriteCurrentSeedHash(const uint256& hashSeed);
    bool ReadCurrentSeedHash(uint256& hashSeed);
    bool WriteZAGRSeed(const uint256& hashSeed, const vector<unsigned char>& seed);
    bool ReadZAGRSeed(const uint256& hashSeed, vector<unsigned char>& seed);
    bool ReadZAGRSeed_deprecated(uint256& seed);
    bool EraseZAGRSeed();
    bool EraseZAGRSeed_deprecated();

    bool WriteZAGRCount(const uint32_t& nCount);
    bool ReadZAGRCount(uint32_t& nCount);
    std::map<uint256, std::vector<pair<uint256, uint32_t> > > MapMintPool();
    bool WriteMintPoolPair(const uint256& hashMasterSeed, const uint256& hashPubcoin, const uint32_t& nCount);

    void LoadPrecomputes(std::list<std::pair<uint256, CoinWitnessCacheData> >& itemList, std::map<uint256, list<std::pair<uint256, CoinWitnessCacheData> >::iterator>& itemMap);
    void LoadPrecomputes(set<uint256> setHashes);
    void EraseAllPrecomputes();
    bool WritePrecompute(const uint256& hash, const CoinWitnessCacheData& data);
    bool ReadPrecompute(const uint256& hash, CoinWitnessCacheData& data);
    bool ErasePrecompute(const uint256& hash);

private:
    CWalletDB(const CWalletDB&);
    void operator=(const CWalletDB&);

    bool WriteAccountingEntry(const uint64_t nAccEntryNum, const CAccountingEntry& acentry);
};

void NotifyBacked(const CWallet& wallet, bool fSuccess, string strMessage);
bool BackupWallet(const CWallet& wallet, const boost::filesystem::path& strDest, bool fEnableCustom = true);
bool AttemptBackupWallet(const CWallet& wallet, const boost::filesystem::path& pathSrc, const boost::filesystem::path& pathDest);


#endif // BITCOIN_WALLETDB_H
