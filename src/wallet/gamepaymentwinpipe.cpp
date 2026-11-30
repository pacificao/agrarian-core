// Distributed under the MIT software license, see COPYING.
#include "wallet/gamepaymentwinpipe.h"

#if defined(_WIN32)
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <sddl.h>

#include <cstddef>
#include <vector>

namespace gamepay {
namespace {
struct Handle {
    HANDLE value{nullptr};
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle() = default;
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

std::wstring LogonSid()
{
    Handle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value)) return {};
    DWORD bytes = 0;
    if (GetTokenInformation(token.value, TokenLogonSid, nullptr, 0, &bytes) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes < sizeof(TOKEN_GROUPS) || bytes > 65536)
        return {};
    // Keep the storage suitably aligned for the typed Win32 reply.
    std::vector<std::max_align_t> buffer((bytes + sizeof(std::max_align_t) - 1) / sizeof(std::max_align_t));
    if (!GetTokenInformation(token.value, TokenLogonSid, buffer.data(), bytes, &bytes)) return {};
    const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(buffer.data());
    if (groups->GroupCount != 1 || (groups->Groups[0].Attributes & SE_GROUP_LOGON_ID) != SE_GROUP_LOGON_ID ||
        !IsValidSid(groups->Groups[0].Sid)) return {};
    LPWSTR sid = nullptr;
    if (!ConvertSidToStringSidW(groups->Groups[0].Sid, &sid)) return {};
    try {
        const std::wstring value(sid);
        LocalFree(sid);
        return value;
    } catch (...) {
        LocalFree(sid);
        throw;
    }
}

std::wstring PipeName(const std::wstring& sid)
{
    return sid.empty() ? std::wstring{} : L"\\\\.\\pipe\\Agrarian.Core.GamePay.v1." + sid;
}
} // namespace

std::wstring WindowsLogonPipeName()
{
    return PipeName(LogonSid());
}

struct WindowsLocalPipe::Impl {
    Handle pipe;
    Handle event;
    OVERLAPPED connect{};
    DWORD session{0};
    bool pending{false};
    bool connected{false};
    bool completed{false};
    bool failed{false};

    ~Impl()
    {
        if (pending) {
            CancelIoEx(pipe.value, &connect);
            DWORD ignored = 0;
            GetOverlappedResult(pipe.value, &connect, &ignored, TRUE);
        }
    }

    bool Arm()
    {
        if (pending || connected || !ResetEvent(event.value)) return false;
        connect = OVERLAPPED{};
        connect.hEvent = event.value;
        completed = false;
        if (ConnectNamedPipe(pipe.value, &connect)) {
            completed = true;
            return SetEvent(event.value) != 0;
        }
        switch (GetLastError()) {
        case ERROR_IO_PENDING:
            pending = true;
            return true;
        case ERROR_PIPE_CONNECTED: // Client beat ConnectNamedPipe to the new instance.
            completed = true;
            return SetEvent(event.value) != 0;
        default:
            return false;
        }
    }
};

WindowsLocalPipe::WindowsLocalPipe() = default;
WindowsLocalPipe::~WindowsLocalPipe() = default;

bool WindowsLocalPipe::Start()
{
    if (impl) return false;
    const auto sid = LogonSid();
    const auto name = PipeName(sid);
    if (name.empty()) return false;
    auto next = std::make_unique<Impl>();
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &next->session)) return false;
    next->event.value = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!next->event.value) return false;

    // Protected DACL: only SYSTEM and this logon SID. Duplex server access
    // needs file generic rights; the single-instance limit prevents a second
    // server binding while the original instance is alive.
    const auto acl = L"D:P(A;;GA;;;SY)(A;;0x0012019f;;;" + sid + L")";
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl.c_str(), SDDL_REVISION_1,
            &descriptor, nullptr)) return false;
    SECURITY_ATTRIBUTES security{static_cast<DWORD>(sizeof(SECURITY_ATTRIBUTES)), descriptor, FALSE};
    next->pipe.value = CreateNamedPipeW(name.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 64 * 1024, 64 * 1024, 0, &security);
    LocalFree(descriptor);
    if (next->pipe.value == INVALID_HANDLE_VALUE || !next->Arm()) return false;
    impl = std::move(next);
    return true;
}

WinPipeState WindowsLocalPipe::Poll()
{
    if (!impl || impl->failed) return WinPipeState::Failed;
    auto& state = *impl;
    if (state.connected) return WinPipeState::Connected;
    if (state.pending) {
        DWORD ignored = 0;
        if (!GetOverlappedResult(state.pipe.value, &state.connect, &ignored, FALSE)) {
            const DWORD error = GetLastError();
            if (error == ERROR_IO_INCOMPLETE) return WinPipeState::Waiting;
            state.pending = false;
            if (error == ERROR_NO_DATA || error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED) {
                return Rearm() ? WinPipeState::Rejected : WinPipeState::Failed;
            }
            state.failed = true;
            return WinPipeState::Failed;
        }
        state.pending = false;
        state.completed = true;
    }
    if (!state.completed) return WinPipeState::Waiting;
    ULONG clientSession = 0;
    if (!GetNamedPipeClientSessionId(state.pipe.value, &clientSession) || clientSession != state.session)
        return Rearm() ? WinPipeState::Rejected : WinPipeState::Failed;
    state.connected = true;
    return WinPipeState::Connected;
}

bool WindowsLocalPipe::Rearm()
{
    if (!impl || impl->pending || impl->failed) return false;
    auto& state = *impl;
    if (!DisconnectNamedPipe(state.pipe.value) && GetLastError() != ERROR_PIPE_NOT_CONNECTED) {
        state.failed = true;
        return false;
    }
    state.connected = false;
    if (!state.Arm()) {
        state.failed = true;
        return false;
    }
    return true;
}

void WindowsLocalPipe::CancelAndDrain(void* overlapped) const
{
    const auto handle = ConnectedHandle();
    if (!handle || !overlapped) return;
    auto* operation = static_cast<OVERLAPPED*>(overlapped);
    CancelIoEx(handle, operation);
    // Even when cancellation races a completion, wait for the OS to stop
    // referencing the caller's OVERLAPPED and its buffer.
    DWORD ignored = 0;
    GetOverlappedResult(handle, operation, &ignored, TRUE);
}

void* WindowsLocalPipe::ConnectEvent() const
{
    return impl ? impl->event.value : nullptr;
}

void* WindowsLocalPipe::ConnectedHandle() const
{
    return impl && impl->connected && !impl->failed ? impl->pipe.value : nullptr;
}
} // namespace gamepay
#endif
