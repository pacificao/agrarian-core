// Distributed under the MIT software license, see COPYING.
#include "wallet/gamepaymentwinpipe.h"

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>

#include <cstring>
#include <iostream>

namespace {
struct Handle {
    HANDLE value;
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
};

bool Transfer(HANDLE pipe, bool write, char* data, DWORD bytes)
{
    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!event.value) return false;
    OVERLAPPED operation{};
    operation.hEvent = event.value;
    DWORD transferred = 0;
    const BOOL ready = write ? WriteFile(pipe, data, bytes, &transferred, &operation) :
                              ReadFile(pipe, data, bytes, &transferred, &operation);
    if (!ready) {
        if (GetLastError() != ERROR_IO_PENDING) return false;
        if (WaitForSingleObject(event.value, 5000) != WAIT_OBJECT_0) {
            CancelIoEx(pipe, &operation);
            GetOverlappedResult(pipe, &operation, &transferred, TRUE);
            return false;
        }
        if (!GetOverlappedResult(pipe, &operation, &transferred, FALSE)) return false;
    }
    return transferred == bytes;
}

bool ExerciseConnection(gamepay::WindowsLocalPipe& listener, const std::wstring& name)
{
    Handle client{CreateFileW(name.c_str(), FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE,
        0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr)};
    if (client.value == INVALID_HANDLE_VALUE || WaitForSingleObject(listener.ConnectEvent(), 5000) != WAIT_OBJECT_0 ||
        listener.Poll() != gamepay::WinPipeState::Connected || !listener.ConnectedHandle()) return false;
    char request[] = "hello";
    char reply[] = "world";
    char area[sizeof(request)]{};
    static_assert(sizeof(request) == sizeof(reply));
    constexpr DWORD bytes = static_cast<DWORD>(sizeof(request));
    if (!(Transfer(client.value, true, request, bytes) &&
        Transfer(listener.ConnectedHandle(), false, area, bytes) && std::strcmp(area, request) == 0 &&
        Transfer(listener.ConnectedHandle(), true, reply, bytes) &&
        Transfer(client.value, false, area, bytes) && std::strcmp(area, reply) == 0)) return false;

    Handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!event.value) return false;
    OVERLAPPED pending{};
    pending.hEvent = event.value;
    DWORD ignored = 0;
    if (ReadFile(listener.ConnectedHandle(), area, bytes, &ignored, &pending) ||
        GetLastError() != ERROR_IO_PENDING) return false;
    listener.CancelAndDrain(&pending);
    if (GetOverlappedResult(listener.ConnectedHandle(), &pending, &ignored, FALSE) ||
        GetLastError() != ERROR_OPERATION_ABORTED) return false;
    return Transfer(client.value, true, request, bytes) &&
        Transfer(listener.ConnectedHandle(), false, area, bytes) && std::strcmp(area, request) == 0;
}
} // namespace

int main()
{
    const auto name = gamepay::WindowsLogonPipeName();
    if (name.rfind(L"\\\\.\\pipe\\Agrarian.Core.GamePay.v1.S-1-5-5-", 0) != 0) {
        std::cerr << "Expected a logon-SID-scoped pipe name\n";
        return 1;
    }
    {
        gamepay::WindowsLocalPipe listener, competing;
        if (!listener.Start() || competing.Start() || listener.Poll() != gamepay::WinPipeState::Waiting ||
            listener.ConnectedHandle()) {
            std::cerr << "The listener did not claim a unique nonblocking instance\n";
            return 2;
        }
        if (!ExerciseConnection(listener, name) || !listener.Rearm() || !ExerciseConnection(listener, name) ||
            !listener.Rearm()) {
            std::cerr << "The local connection, bidirectional byte transfer, or rearm failed\n";
            return 3;
        }
        // Destructor cancels its pending accept. The OS should release the name.
    }
    gamepay::WindowsLocalPipe reopened;
    if (!reopened.Start() || !ExerciseConnection(reopened, name)) {
        std::cerr << "Pipe name or connection did not recover after shutdown\n";
        return 4;
    }
    std::cout << "Windows local pipe: first instance, bidirectional I/O, read cancellation, reconnect and restart passed\n";
    return 0;
}
