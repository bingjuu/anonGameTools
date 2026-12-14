// Copyright 2026 anonGameTools contributors
// SPDX-License-Identifier: Apache-2.0
// Minimal 32-bit helper executable for injecting speedhack_x86.dll into WOW64 x86 target processes.
// Usage:
//   speedhack_inject_x86.exe <pid> <dllPath>
//   speedhack_inject_x86.exe --unload <pid> <dllBaseName>

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstdlib>
#include <cwchar>

namespace {

int injectDll(DWORD pid, const wchar_t *dllPath)
{
    HANDLE hProc = OpenProcess(
        PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
        FALSE,
        pid);
    if (!hProc) {
        std::fprintf(stderr, "OpenProcess(%lu) failed: %lu\n",
                     static_cast<unsigned long>(pid),
                     static_cast<unsigned long>(GetLastError()));
        return 2;
    }

    const size_t bytes = (std::wcslen(dllPath) + 1) * sizeof(wchar_t);
    LPVOID remoteBuf = VirtualAllocEx(hProc, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteBuf) {
        std::fprintf(stderr, "VirtualAllocEx failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        CloseHandle(hProc);
        return 3;
    }

    SIZE_T written = 0;
    if (!WriteProcessMemory(hProc, remoteBuf, dllPath, bytes, &written) || written != bytes) {
        std::fprintf(stderr, "WriteProcessMemory failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        return 4;
    }

    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto loadLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(hKernel32, "LoadLibraryW"));
    if (!loadLib) {
        std::fprintf(stderr, "GetProcAddress(LoadLibraryW) failed\n");
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        return 5;
    }

    HANDLE hThread = CreateRemoteThread(hProc, nullptr, 0, loadLib, remoteBuf, 0, nullptr);
    if (!hThread) {
        std::fprintf(stderr, "CreateRemoteThread failed: %lu\n", static_cast<unsigned long>(GetLastError()));
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
        CloseHandle(hProc);
        return 6;
    }

    const DWORD waitRc = WaitForSingleObject(hThread, 5000);
    DWORD exitCode = 0;
    if (waitRc == WAIT_OBJECT_0) {
        GetExitCodeThread(hThread, &exitCode);
        VirtualFreeEx(hProc, remoteBuf, 0, MEM_RELEASE);
    }
    CloseHandle(hThread);
    CloseHandle(hProc);

    if (waitRc != WAIT_OBJECT_0 || exitCode == 0) {
        std::fprintf(stderr, "Remote LoadLibraryW failed (wait=%lu, exit=%lu)\n",
                     static_cast<unsigned long>(waitRc),
                     static_cast<unsigned long>(exitCode));
        return 7;
    }
    return 0;
}

int unloadDll(DWORD pid, const wchar_t *moduleName)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) {
        return 10;
    }
    HMODULE foundMod = nullptr;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    if (Module32FirstW(snap, &me)) {
        do {
            if (_wcsicmp(me.szModule, moduleName) == 0) {
                foundMod = me.hModule;
                break;
            }
        } while (Module32NextW(snap, &me));
    }
    CloseHandle(snap);
    if (!foundMod) {
        return 0; // Already unloaded
    }

    HANDLE hProc = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!hProc) {
        return 11;
    }
    HMODULE hKernel32 = GetModuleHandleW(L"kernel32.dll");
    auto freeLib = reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(hKernel32, "FreeLibrary"));
    HANDLE hThread = freeLib ? CreateRemoteThread(hProc, nullptr, 0, freeLib, foundMod, 0, nullptr) : nullptr;
    if (!hThread) {
        CloseHandle(hProc);
        return 12;
    }
    WaitForSingleObject(hThread, 5000);
    CloseHandle(hThread);
    CloseHandle(hProc);
    return 0;
}

} // namespace

int wmain(int argc, wchar_t **argv)
{
    if (argc == 4 && std::wcscmp(argv[1], L"--unload") == 0) {
        const DWORD pid = static_cast<DWORD>(std::wcstoul(argv[2], nullptr, 10));
        if (pid == 0) return 1;
        return unloadDll(pid, argv[3]);
    }
    if (argc != 3) {
        std::fprintf(stderr, "Usage: speedhack_inject_x86.exe <pid> <dllPath>\n");
        return 1;
    }
    const DWORD pid = static_cast<DWORD>(std::wcstoul(argv[1], nullptr, 10));
    if (pid == 0) return 1;
    return injectDll(pid, argv[2]);
}
