// Distributed under the MIT software license, see COPYING.
#ifndef AGRARIAN_WALLET_GAMEPAYMENTWINPIPE_H
#define AGRARIAN_WALLET_GAMEPAYMENTWINPIPE_H

#if defined(_WIN32)
#include <memory>
#include <string>

namespace gamepay {

// Derive the local name from this process's logon token, never remote input.
std::wstring WindowsLogonPipeName();

enum class WinPipeState { Waiting, Connected, Rejected, Failed };

// One local named pipe instance. The caller owns overlapped read/write
// operations and must cancel and drain them before Rearm or destruction.
// This is transport only. The caller must authenticate before wallet access.
class WindowsLocalPipe
{
public:
    WindowsLocalPipe();
    ~WindowsLocalPipe();
    WindowsLocalPipe(const WindowsLocalPipe&) = delete;
    WindowsLocalPipe& operator=(const WindowsLocalPipe&) = delete;

    bool Start();
    WinPipeState Poll();
    bool Rearm();
    // The caller supplies an outstanding OVERLAPPED operation on this pipe.
    void CancelAndDrain(void* overlapped) const;
    void* ConnectEvent() const;
    void* ConnectedHandle() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace gamepay
#endif
#endif
