// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_QT_GAMEPAYMENTBROKER_H
#define AGRARIAN_QT_GAMEPAYMENTBROKER_H

#include <memory>

class CWallet;

// An explicit regtest-only Qt service. Never exposes the wallet's RPC cookie.
class GamePaymentBroker
{
public:
    explicit GamePaymentBroker(CWallet& wallet);
    ~GamePaymentBroker();
    bool Start();

private:
    struct State;
    std::unique_ptr<State> state;
};
#endif
