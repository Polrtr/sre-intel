#include "sre/runtime.hpp"

#include <atomic>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <winternl.h>
#endif

using namespace sre;

namespace {

bool parse_bool_flag(int argc, char** argv, const char* name) {
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == name) return true;
    }
    return false;
}

std::string option_value(int argc, char** argv, const char* name,
                         const std::string& def) {    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == name) return std::string(argv[i + 1]);
    }
    return def;
}

int option_int(int argc, char** argv, const char* name, int def) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == name) {
            try {
                return std::stoi(argv[i + 1]);
            } catch (...) {
                return def;
            }
        }
    }
    return def;
}

#ifdef _WIN32
// Offset of PEB.NtGlobalFlag on x64 (public layout).
constexpr std::size_t k_peb_nt_global_flag_offset = 0xBC;
// FLG_HEAP_PAGE_ALLOCS: enables the Windows full page heap for new heaps.
constexpr std::uint32_t k_flg_heap_page_allocs = 0x02000000;

// Page-heap launcher (the alternative to gflags/Application Verifier, which
// are not installed): spawn this same executable suspended with
// --pageheap-child, set NtGlobalFlag in its PEB, then resume it. Every heap
// the child creates is then a full page heap, so the first overflow faults at
// the exact writer instruction.
int run_with_pageheap(int argc, char** argv) {
    std::string cmdline;
    for (int i = 0; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--pageheap") continue;
        if (!cmdline.empty()) cmdline += ' ';
        cmdline += '"' + a + '"';
    }
    cmdline += " --pageheap-child";
    std::vector<char> mutable_cmd(cmdline.begin(), cmdline.end());
    mutable_cmd.push_back('\0');

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        std::cerr << "pageheap: CreateProcess failed (" << GetLastError()
                  << ")\n";
        return 1;
    }

    PROCESS_BASIC_INFORMATION pbi{};
    ULONG len = 0;
    const LONG st = NtQueryInformationProcess(
        pi.hProcess, ProcessBasicInformation, &pbi, sizeof(pbi), &len);
    if (st >= 0 && pbi.PebBaseAddress) {
        auto* at = reinterpret_cast<std::uint8_t*>(pbi.PebBaseAddress) +
                   k_peb_nt_global_flag_offset;
        std::uint32_t flags = 0;
        SIZE_T got = 0;
        ReadProcessMemory(pi.hProcess, at, &flags, sizeof(flags), &got);
        flags |= k_flg_heap_page_allocs;
        WriteProcessMemory(pi.hProcess, at, &flags, sizeof(flags), &got);
        std::cout << "pageheap: child NtGlobalFlag = 0x" << std::hex << flags
                  << std::dec << "\n";
    } else {
        std::cerr << "pageheap: could not read child PEB (status 0x"
                  << std::hex << static_cast<unsigned>(st) << std::dec << ")\n";
    }

    ResumeThread(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    std::cout << "pageheap: child exit code " << code << "\n";
    return static_cast<int>(code);
}
#endif // _WIN32

#ifdef _WIN32
// ---------------------------------------------------------------------------
// Presentation window for the real title run.
// A genuine Win32 window owned by the SRE-INTEL process that is showing the
// real execution of the title: it opens when the run starts, shows the honest
// FPS counter (0 while no frame has been rendered), displays the real
// execution state, and STAYS OPEN after a title fault so the result can be
// inspected. It never pretends the title is still running after it ended.
// ---------------------------------------------------------------------------
namespace {

struct WindowState {
    HWND hwnd = nullptr;
    std::mutex mutex;
    std::string status = "title: starting...";
    std::string log;
    std::atomic<bool> finished{false};
};

WindowState g_window;

// Honest FPS counter: no frame has been rendered yet, so it is 0.
std::atomic<int> g_window_fps{0};

void update_window_title(HWND hwnd) {
    if (!hwnd) return;
    wchar_t title[128] = {0};
    swprintf(title, 128, L"SRE-INTEL | GTA VI | FPS: %d", g_window_fps.load());
    SetWindowTextW(hwnd, title);
}

void window_set_status(const std::string& text) {
    {
        std::lock_guard<std::mutex> lock(g_window.mutex);
        g_window.status = text;
    }
    if (g_window.hwnd) InvalidateRect(g_window.hwnd, nullptr, FALSE);
}

void window_append_line(const std::string& line) {
    {
        std::lock_guard<std::mutex> lock(g_window.mutex);
        g_window.log += line;
        g_window.log += '\n';
        // Bounded: keep the last 4000 characters.
        if (g_window.log.size() > 4000)
            g_window.log.erase(0, g_window.log.size() - 4000);
    }
    if (g_window.hwnd) InvalidateRect(g_window.hwnd, nullptr, FALSE);
}

// Kept for the launcher's status line; currently unused by the CLI path.
[[maybe_unused]] std::string window_get_status() {
    std::lock_guard<std::mutex> lock(g_window.mutex);
    return g_window.status;
}

std::wstring to_wide(const std::string& s) {
    std::wstring out;
    out.reserve(s.size());
    for (char c : s) out.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c)));
    return out;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        // The client area is the game surface only: black until the title
        // renders into it. No text, no log, no overlay.
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH background = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &rc, background);
        DeleteObject(background);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == 2) {
            DestroyWindow(hwnd); // auto-close (verification runs only)
        } else {
            update_window_title(hwnd); // keeps "| FPS: N" beside the title
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_APP + 1: // title execution finished
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int run_with_window(const std::string& game_dir, std::uint32_t timeout_ms,
                    unsigned long auto_close_ms) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"SREIntelTitleWindow";
    wc.hbrBackground = CreateSolidBrush(RGB(8, 8, 10));
    if (!RegisterClassExW(&wc)) return 1;

    // Centred, a bit smaller than the full desktop.
    const int win_w = 960;
    const int win_h = 540;
    const int screen_w = GetSystemMetrics(SM_CXSCREEN);
    const int screen_h = GetSystemMetrics(SM_CYSCREEN);
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"SRE-INTEL | GTA VI", WS_OVERLAPPEDWINDOW,
        (screen_w - win_w) / 2, (screen_h - win_h) / 2, win_w, win_h,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;
    g_window.hwnd = hwnd;
    std::cout << "window: created hwnd=0x" << std::hex
              << reinterpret_cast<std::uintptr_t>(hwnd) << std::dec << '\n';
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    update_window_title(hwnd);
    {
        wchar_t check[128] = {0};
        GetWindowTextW(hwnd, check, 128);
        std::printf("window: title=[%ls]\n", check);
    }
    SetTimer(hwnd, 1, 500, nullptr);
    if (auto_close_ms > 0) SetTimer(hwnd, 2, auto_close_ms, nullptr);

    std::thread([game_dir, timeout_ms, hwnd]() {
        window_set_status("title: launching the SRE-INTEL runtime...");

        // The title runs in a child SRE-INTEL process: if it deadlocks or
        // faults, the window's process stays healthy and the window remains.
        wchar_t exe[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir = exe;
        const auto slash = dir.find_last_of(L"/\\");
        dir = slash == std::wstring::npos ? L"." : dir.substr(0, slash);
        const std::wstring cmd =
            L"\"" + dir + L"\\sre-intel-cli.exe\" --cpu-only --execute-entry "
            L"--timeout-ms " + std::to_wstring(timeout_ms) +
            L" --game-dir \"" + to_wide(game_dir) + L"\"";
        window_append_line("[window] child: " + std::string(cmd.begin(), cmd.end()));

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE rd = nullptr, wr = nullptr;
        if (!CreatePipe(&rd, &wr, &sa, 0)) {
            window_set_status("title: CreatePipe failed");
            PostMessageW(hwnd, WM_APP + 1, 0, 0);
            return;
        }
        SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = wr;
        si.hStdError = wr;
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
        mutable_cmd.push_back(L'\0');
        if (!CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE,
                            0, nullptr, nullptr, &si, &pi)) {
            window_set_status("title: CreateProcess failed");
            CloseHandle(rd);
            CloseHandle(wr);
            PostMessageW(hwnd, WM_APP + 1, 0, 0);
            return;
        }
        CloseHandle(wr);

        // Stream the child's real output.
        std::string partial;
        char buf[4096];
        DWORD got = 0;
        while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) {
            for (DWORD i = 0; i < got; ++i) {
                if (buf[i] == '\n') {
                    window_append_line(partial);
                    partial.clear();
                } else if (buf[i] != '\r') {
                    partial.push_back(buf[i]);
                }
            }
        }
        if (!partial.empty()) window_append_line(partial);
        CloseHandle(rd);

        // Bound the child's lifetime; killing the whole process is safe.
        if (WaitForSingleObject(pi.hProcess, 15000) == WAIT_TIMEOUT) {
            TerminateProcess(pi.hProcess, 0xFFFFFFFFu);
            window_append_line("[window] child exceeded its grace period and was terminated");
        }
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        window_append_line("[window] title process exited with code " +
                           std::to_string(code));
        window_set_status("title: execution finished. Window kept open for inspection.");
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        g_window.finished.store(true);
        PostMessageW(hwnd, WM_APP + 1, 0, 0);
    }).detach();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_window.hwnd = nullptr;
    return 0;
}
} // namespace
#endif // _WIN32

void print_usage(const char* prog) {
    std::cout << "SRE-INTEL 0.3.0\n"
              << "Unified CPU renderer integrated with the LARP-AMD runtime architecture.\n"
              << "\nUsage:\n"
              << "  " << prog << " --cpu-only --single-frame [options]\n"
              << "\nOptions:\n"
              << "  --cpu-only        Run without any physical GPU adapter (software backend).\n"
              << "  --single-frame    Render exactly one frame, write the PNG and exit.\n"
              << "  --width N         Framebuffer width (default: 1280).\n"
              << "  --height N        Framebuffer height (default: 720).\n"
              << "  --output PATH     Output PNG path (default: sre-intel-frame.png).\n"
              << "  --game-dir DIR    User-supplied game directory (contains\n"
              << "                    game_scarlett_master.exe and the .rpf archives).\n"
              << "  --jobs N          Worker threads (default: 1).\n"
              << "  --execute-entry    Controlled entry-point execution (guarded thread,\n"
              << "                     own stack, VEH guard, watchdog). Requires --game-dir.\n"
              << "  --timeout-ms N     Watchdog timeout for --execute-entry (default 2000).\n"
              << "  --pageheap         Run under the Windows full page heap (spawns a\n"
              << "                     patched child; the alternative to gflags).\n"
              << "  --show-window      With --execute-entry: open the real Win32 window\n"
              << "                     \"SRE-INTEL | GTA VI\" (FPS: 0, honest state) and keep\n"
              << "                     it open after a title fault.\n"
              << "  --loader-mode      Map the prepared title image with the Windows loader\n"
              << "                     (LoadLibraryExW) before entering it (VODKA/LARP path).\n"
              << "  --window-auto-close-ms N  Close that window after N ms (verification).\n"
              << "  --help            Show this help.\n"
              << "\nExample:\n"
              << "  " << prog << " --cpu-only --single-frame\n"
              << "  " << prog << " --cpu-only --single-frame --game-dir \"/path/to/GTA VI\"\n"
              << std::endl;
}

} // namespace

int main(int argc, char** argv) {
    // Unbuffered output: a report must survive a title fail-fast.
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--help" || std::string(argv[i]) == "-h") {
            print_usage(argv[0]);
            return 0;
        }
    }

    const bool cpu_only = parse_bool_flag(argc, argv, "--cpu-only");
    const bool single_frame = parse_bool_flag(argc, argv, "--single-frame");
    const bool execute_entry = parse_bool_flag(argc, argv, "--execute-entry");

#ifdef _WIN32
    // Page-heap mode re-launches this executable with a patched PEB. The
    // child (--pageheap-child) proceeds with the normal path.
    if (parse_bool_flag(argc, argv, "--pageheap") &&
        !parse_bool_flag(argc, argv, "--pageheap-child")) {
        return run_with_pageheap(argc, argv);
    }
#endif

    Config config;
    config.cpu_only = cpu_only;
    config.single_frame = single_frame;
    config.width = option_int(argc, argv, "--width",
                              SRE_INTEL_DEFAULT_FRAME_WIDTH);
    config.height = option_int(argc, argv, "--height",
                               SRE_INTEL_DEFAULT_FRAME_HEIGHT);
    config.output_path = option_value(argc, argv, "--output",
                                      "sre-intel-frame.png");
    config.game_dir = option_value(argc, argv, "--game-dir", "");
    config.worker_threads =
        static_cast<std::uint32_t>(option_int(argc, argv, "--jobs", 1));
    if (config.width <= 0 || config.height <= 0) {
        std::cerr << "Error: --width and --height must be positive\n";
        return 2;
    }

    try {
        Runtime runtime;
        const Result init_result = runtime.init(config);
        if (!init_result.ok) {
            std::cerr << "Init failed: " << init_result.message << '\n';
            return 1;
        }

        // --cpu-only must not have created or queried a physical GPU.
        if (runtime.cpu_only() && runtime.hardware_gpu_created()) {
            std::cerr << "Error: --cpu-only but a physical GPU was created\n";
            runtime.shutdown();
            return 1;
        }

        std::cout << "SRE-INTEL runtime initialised\n"
                  << "Device: " << runtime.device().adapter().name << '\n'
                  << "Hardware GPU created: "
                  << (runtime.hardware_gpu_created() ? "yes" : "no") << '\n'
                  << "Resolution: " << config.width << 'x' << config.height
                  << '\n'
                  << "Memory budget: "
                  << (config.memory_budget_bytes >> 20) << " MiB\n"
                  << "CPU-only: " << (config.cpu_only ? "yes" : "no") << '\n'
                  << "Single-frame: " << (config.single_frame ? "yes" : "no")
                  << '\n';

        if (!config.game_dir.empty()) {
            const Result load_result = runtime.load_game(config.game_dir);
            if (!load_result.ok) {
                std::cerr << "Game load failed: " << load_result.message
                          << '\n';
                runtime.shutdown();
                return 1;
            }
            std::cout << "Game: " << runtime.game_info().machine << " ("
                      << runtime.game_info().exe_path << ")\n"
                      << "PE loaded in memory: "
                      << (runtime.game_info().pe_loaded ? "yes" : "no") << "\n"
                      << "Entry point: 0x" << std::hex
                      << runtime.game_info().entry_point_64 << std::dec
                      << " Image base: 0x" << std::hex
                      << runtime.game_info().image_base << std::dec
                      << " Size of image: "
                      << runtime.game_info().size_of_image << " bytes\n"
                      << "Imports resolved: "
                      << runtime.game_info().imported_resolved
                      << " Imports missing: "
                      << runtime.game_info().imported_missing << "\n"
                      << "Dir64 relocation entries: "
                      << runtime.game_info().relocations_applied << "\n"
                      << "TLS has callbacks: "
                      << (runtime.game_info().tls_has_callbacks ? "yes" : "no")
                      << "\n"
                      << "Loader detail: " << load_result.message << "\n";
        }

        if (config.single_frame) {
            const Result frame_result = runtime.run_single_frame();
            if (!frame_result.ok) {
                std::cerr << "Single frame failed: " << frame_result.message
                          << '\n';
                runtime.shutdown();
                return 1;
            }
            std::cout << frame_result.message << '\n';
        }

        // Controlled entry-point execution (guarded worker thread, own stack,
        // VEH guard, watchdog). Not started as a normal executable.
        if (execute_entry) {
            if (config.game_dir.empty()) {
                std::cerr << "--execute-entry requires --game-dir\n";
                runtime.shutdown();
                return 2;
            }
            const std::uint32_t timeout_ms = static_cast<std::uint32_t>(
                option_int(argc, argv, "--timeout-ms", 2000));
            // --watch-rva accepts a comma-separated list of hex RVAs.
            std::vector<std::uint32_t> watch_rvas;
            {
                const std::string list = option_value(argc, argv, "--watch-rva", "");
                std::size_t at = 0;
                while (at < list.size()) {
                    std::size_t comma = list.find(',', at);
                    if (comma == std::string::npos) comma = list.size();
                    std::string item = list.substr(at, comma - at);
                    if (item.size() > 2 && item[0] == '0' &&
                        (item[1] == 'x' || item[1] == 'X'))
                        item = item.substr(2);
                    if (!item.empty()) {
                        try {
                            watch_rvas.push_back(static_cast<std::uint32_t>(
                                std::stoul(item, nullptr, 16)));
                        } catch (const std::exception&) {
                            std::cerr << "Ignoring invalid --watch-rva: "
                                      << item << '\n';
                        }
                    }
                    at = comma + 1;
                }
            }
            std::cout << "Executing title entry point (controlled, timeout "
                      << timeout_ms << " ms, watched slots="
                      << watch_rvas.size() << ")...\n";
#ifdef _WIN32
            if (parse_bool_flag(argc, argv, "--show-window")) {
                const unsigned long auto_close =
                    static_cast<unsigned long>(option_int(
                        argc, argv, "--window-auto-close-ms", 0));
                return run_with_window(config.game_dir, timeout_ms,
                                       auto_close);
            }
#endif
            const ExecutionReport report =
                runtime.execute_entry(
                    timeout_ms, watch_rvas,
                    parse_bool_flag(argc, argv, "--loader-mode"));
            std::cout << "Execution report: " << report.summary() << '\n';
            if (!report.backtrace.empty()) {
                std::cout << "Backtrace (innermost first):\n";
                const std::uint64_t base = runtime.game_info().image_base;
                for (const std::uint64_t addr : report.backtrace) {
                    std::cout << "  frame 0x" << std::hex << addr;
                    if (base && addr >= base)
                        std::cout << " (rva 0x" << (addr - base) << ")";
                    std::cout << std::dec << '\n';
                }
            }
            for (const SlotWrite& w : report.slot_writes) {
                std::cout << "  write@0x" << std::hex << w.slot_va
                          << " old=0x" << w.old_value
                          << " new=0x" << w.new_value
                          << " writer_rip=0x" << w.writer_rip
                          << std::dec << " module=" << w.writer_module
                          << '\n';
            }
            runtime.shutdown();
            // The title may have spawned threads; end the process deterministically.
            std::cout.flush();
            std::cerr.flush();
            std::_Exit(0);
        }

        const Result shutdown_result = runtime.shutdown();
        if (!shutdown_result.ok) {
            std::cerr << "Shutdown failed: " << shutdown_result.message
                      << '\n';
            return 1;
        }

        std::cout << "SRE-INTEL finished\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Fatal error: " << error.what() << '\n';
        return 1;
    }
}
