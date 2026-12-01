// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_QT_GAMEPAYMENTBROKER_H
#define AGRARIAN_QT_GAMEPAYMENTBROKER_H

#include <memory>

class CWallet;

// An opt-in local Qt service for mainnet and regtest. Never exposes the wallet's RPC cookie.
class GamePaymentBroker
{
public:
    explicit GamePaymentBroker(CWallet& wallet);
    ~GamePaymentBroker();
    bool Start();
    static bool IsEnabledForCurrentNetwork();

private:
    struct State;
    std::unique_ptr<State> state;
};
#endif
