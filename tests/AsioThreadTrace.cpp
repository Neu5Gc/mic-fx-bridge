#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <dbghelp.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <string>
#include <array>
#include <cstdlib>
#include <cwchar>

// Diagnostic helper only. The supervisor passes its own child PID and exact
// executable path; never attach to the user's normal audio application.
static int traceThreads(int argc, wchar_t** argv)
{
    if (argc != 5) return 2;
    wchar_t* end = nullptr;
    const auto pid = std::wcstoul(argv[1], &end, 10);
    if (!end || *end || pid == 0 || pid == GetCurrentProcessId()) return 2;
    HANDLE process = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!process) return 3;
    struct HandleClose { HANDLE value; ~HandleClose() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); } } processClose {process};
    FILETIME created {}, exited {}, kernel {}, user {};
    if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 3;
    const auto creation = (static_cast<unsigned long long>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    const auto expectedCreation = std::wcstoull(argv[4], &end, 10);
    if (!end || *end || creation != expectedCreation) return 4; // PID reuse must not attach elsewhere
    std::array<wchar_t, 32768> image {};
    DWORD imageSize = static_cast<DWORD>(image.size());
    if (!QueryFullProcessImageNameW(process, 0, image.data(), &imageSize)) return 3;
    const std::filesystem::path expected(argv[2]);
    if (expected.filename() != L"MainRoutingUiTests.exe"
        || _wcsicmp(std::filesystem::weakly_canonical(expected).c_str(),
                    std::filesystem::weakly_canonical(std::filesystem::path(image.data())).c_str()) != 0) return 4;

    const auto reportPath = std::filesystem::path(argv[3]);
    if (std::filesystem::exists(reportPath)) return 5;
    std::ofstream report(reportPath);
    if (!report) return 5;
    report << "Owned diagnostic child native thread stacks (no heap/audio dump)\n";
    SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
    // Search only beside the diagnostic executable; do not inherit symbol
    // server environment paths or request downloads.
    if (!SymInitializeW(process, expected.parent_path().c_str(), TRUE)) { report << "SymInitialize failed\n"; return 6; }
    struct SymbolsClose { HANDLE value; ~SymbolsClose() { SymCleanup(value); } } symbolsClose {process};
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 7;
    HandleClose snapshotClose {snapshot};
    THREADENTRY32 entry {}; entry.dwSize = sizeof(entry);
    int captured = 0;
    if (Thread32First(snapshot, &entry)) do
    {
        if (entry.th32OwnerProcessID != pid || captured >= 64) continue;
        HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                                   FALSE, entry.th32ThreadID);
        if (!thread) continue;
        HandleClose threadClose {thread};
        if (GetProcessIdOfThread(thread) != pid) continue; // revalidate after thread-ID reuse
        if (SuspendThread(thread) == static_cast<DWORD>(-1)) continue;
        struct Resume { HANDLE value; ~Resume() { ResumeThread(value); } } resume {thread};
        CONTEXT context {}; context.ContextFlags = CONTEXT_FULL;
        if (!GetThreadContext(thread, &context)) continue;
        STACKFRAME64 frame {};
        frame.AddrPC.Offset = context.Rip; frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = context.Rbp; frame.AddrFrame.Mode = AddrModeFlat;
        frame.AddrStack.Offset = context.Rsp; frame.AddrStack.Mode = AddrModeFlat;
        report << "THREAD " << entry.th32ThreadID << '\n';
        ++captured;
        for (int depth = 0; depth < 64 && frame.AddrPC.Offset != 0; ++depth)
        {
            const auto address = frame.AddrPC.Offset;
            IMAGEHLP_MODULEW64 module {}; module.SizeOfStruct = sizeof(module);
            report << "  #" << depth << " 0x" << std::hex << address << std::dec;
            if (SymGetModuleInfoW64(process, address, &module))
            {
                report << ' ' << std::filesystem::path(module.ImageName[0] ? module.ImageName : module.ModuleName).filename().string()
                       << "+0x" << std::hex << address - module.BaseOfImage << std::dec;
            }
            alignas(SYMBOL_INFO) std::array<char, sizeof(SYMBOL_INFO) + MAX_SYM_NAME> symbolStorage {};
            auto* symbol = reinterpret_cast<SYMBOL_INFO*>(symbolStorage.data());
            symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = MAX_SYM_NAME;
            DWORD64 displacement = 0;
            if (SymFromAddr(process, address, &displacement, symbol))
                report << ' ' << symbol->Name << "+0x" << std::hex << displacement << std::dec;
            report << '\n';
            if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &context,
                            nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr)) break;
            if (depth > 0 && frame.AddrPC.Offset == address) break;
        }
        report.flush();
    } while (Thread32Next(snapshot, &entry));
    report << "Captured threads: " << captured << '\n';
    return captured > 0 ? 0 : 8;
}

int wmain(int argc, wchar_t** argv)
{
    try { return traceThreads(argc, argv); }
    catch (...) { return 9; } // unwind every suspended-thread guard before exit
}
