// SRE-INTEL launcher: a dark, minimal Win32 GUI over the real SRE-INTEL
// runtime. It calls the runtime in-process for a safe "load" and spawns the
// SRE-INTEL CLI (not larp.exe) for controlled entry execution, streaming the
// real log output. It never pretends the game started when the runtime fails.
// Licensed under GNU GPL-3.0-or-later (see LICENSE).

#include "sre/runtime.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

enum : int {
    ID_PATH_EDIT = 100,
    ID_BROWSE,
    ID_CPU_ONLY,
    ID_EXECUTE_ENTRY,
    ID_START,
    ID_LOG,
    ID_STATUS,
    ID_TIMER_DRAIN = 1,
};

HWND g_title = nullptr;
HWND g_experimental = nullptr;
HWND g_path_edit = nullptr;
HWND g_browse = nullptr;
HWND g_cpu_only = nullptr;
HWND g_exec_entry = nullptr;
HWND g_start = nullptr;
HWND g_log = nullptr;
HWND g_status = nullptr;

HFONT g_font_title = nullptr;
HFONT g_font_body = nullptr;
HFONT g_font_mono = nullptr;
HBRUSH g_bg = nullptr;

std::mutex g_log_mutex;
std::vector<std::string> g_pending;
std::atomic<bool> g_running{false};
bool g_was_running = false;

constexpr COLORREF k_bg = RGB(22, 22, 26);
constexpr COLORREF k_text = RGB(220, 220, 224);
constexpr COLORREF k_accent = RGB(255, 170, 60);
constexpr COLORREF k_log_bg = RGB(14, 14, 16);
constexpr COLORREF k_log_text = RGB(170, 220, 170);
constexpr COLORREF k_error = RGB(255, 110, 110);

void push_log(std::string line) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_pending.push_back(std::move(line));
}

void drain_log() {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        lines.swap(g_pending);
    }
    if (lines.empty()) return;
    std::string joined;
    for (auto& l : lines) {
        joined += l;
        joined += "\r\n";
    }
    // Append at the end.
    const int len = GetWindowTextLengthA(g_log);
    SendMessageA(g_log, EM_SETSEL, len, len);
    SendMessageA(g_log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(joined.c_str()));
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0,
                                     nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n > 0 ? n - 1 : 0), '\0');
    if (n > 1) {
        WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), n, nullptr,
                            nullptr);
    }
    return out;
}

std::wstring get_window_text(HWND h) {
    const int n = GetWindowTextLengthW(h);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    GetWindowTextW(h, out.data(), n + 1);
    out.resize(static_cast<std::size_t>(n));
    return out;
}

std::wstring exe_dir() {
    wchar_t path[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p = path;
    const auto pos = p.find_last_of(L"/\\");
    return pos == std::wstring::npos ? L"." : p.substr(0, pos);
}

std::wstring game_dir_of(const std::wstring& exe_path) {
    const auto pos = exe_path.find_last_of(L"/\\");
    return pos == std::wstring::npos ? L"" : exe_path.substr(0, pos);
}

void set_status(const std::wstring& text, bool error = false) {
    SetWindowTextW(g_status, text.c_str());
    InvalidateRect(g_status, nullptr, TRUE);
    (void)error;
}

// In-process runtime run: initialise the CPU-only software device and load
// the title's PE (no entry-point execution here; that is the CLI's guarded
// job). Real errors are surfaced in the log.
void run_in_process(std::wstring exe_path, bool cpu_only) {
    const std::string dir = wide_to_utf8(game_dir_of(exe_path));
    push_log("[launcher] in-process runtime: init + load (no entry execution)");
    push_log("[launcher] game dir: " + dir);
    push_log("[launcher] cpu-only: " + std::string(cpu_only ? "yes" : "no"));

    sre::Config config;
    config.cpu_only = cpu_only;
    config.width = 320;
    config.height = 180;
    config.game_dir = dir;

    sre::Runtime runtime;
    sre::Result r = runtime.init(config);
    if (!r.ok) {
        push_log("[error] init: " + r.message);
        return;
    }
    push_log("[ok] " + r.message);
    push_log(std::string("[state] hardware GPU created: ") +
             (runtime.hardware_gpu_created() ? "yes" : "no"));

    r = runtime.load_game(dir);
    if (!r.ok) {
        push_log("[error] load_game: " + r.message);
        runtime.shutdown();
        return;
    }
    push_log("[ok] " + r.message);
    push_log(std::string("[state] PE loaded: ") +
             (runtime.game_info().pe_loaded ? "yes" : "no") +
             " entry=0x" + std::to_string(runtime.game_info().entry_point_64) +
             " image_base=0x" + std::to_string(runtime.game_info().image_base) +
             " size_of_image=" +
             std::to_string(runtime.game_info().size_of_image));
    push_log(std::string("[state] IAT scanned=") +
             std::to_string(runtime.game_info().iat_scanned) +
             " hle=" + std::to_string(runtime.game_info().iat_resolved_hle) +
             " host=" + std::to_string(runtime.game_info().iat_resolved_host) +
             " unresolved=" + std::to_string(runtime.game_info().iat_unresolved));
    push_log("[launcher] entry point NOT executed in this mode");
    (void)runtime.shutdown();
    push_log("[launcher] runtime shut down");
}

// Controlled entry execution through our own CLI (never larp.exe), so a crash
// in the title cannot take the launcher down. Its real output is captured.
void run_entry_execution(std::wstring exe_path, bool cpu_only) {
    const std::wstring dir = game_dir_of(exe_path);
    const std::wstring cli = exe_dir() + L"\\sre-intel-cli.exe";
    push_log("[launcher] spawning SRE-INTEL CLI for controlled entry execution");
    push_log("[launcher] cli: " + wide_to_utf8(cli));

    std::wstring cmd = L"\"" + cli + L"\"";
    if (cpu_only) cmd += L" --cpu-only";
    cmd += L" --execute-entry --timeout-ms 3000 --game-dir \"" + dir + L"\"";
    push_log("[launcher] cmd: " + wide_to_utf8(cmd));

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        push_log("[error] CreatePipe failed");
        return;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> mutable_cmd(cmd.begin(), cmd.end());
    mutable_cmd.push_back(L'\0');
    if (!CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, TRUE, 0,
                        nullptr, nullptr, &si, &pi)) {
        push_log("[error] CreateProcess failed (" +
                 std::to_string(GetLastError()) + ")");
        CloseHandle(rd);
        CloseHandle(wr);
        return;
    }
    CloseHandle(wr);

    std::string partial;
    char buf[4096];
    DWORD got = 0;
    while (ReadFile(rd, buf, sizeof(buf), &got, nullptr) && got > 0) {
        for (DWORD i = 0; i < got; ++i) {
            const char c = buf[i];
            if (c == '\n') {
                push_log(partial);
                partial.clear();
            } else if (c != '\r') {
                partial.push_back(c);
            }
        }
    }
    if (!partial.empty()) push_log(partial);
    CloseHandle(rd);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exit_code = 0;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    push_log("[launcher] child exited with code " + std::to_string(exit_code));
}

void worker(std::wstring exe_path, bool cpu_only, bool execute_entry) {
    if (execute_entry) {
        run_entry_execution(std::move(exe_path), cpu_only);
    } else {
        run_in_process(std::move(exe_path), cpu_only);
    }
    g_running.store(false);
}

void start_clicked() {
    if (g_running.load()) {
        set_status(L"A run is already in progress");
        return;
    }
    const std::wstring path = get_window_text(g_path_edit);
    if (path.empty()) {
        set_status(L"Select game_scarlett_master.exe first");
        push_log("[error] no game executable selected");
        return;
    }
    const bool cpu_only =
        SendMessageW(g_cpu_only, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const bool execute_entry =
        SendMessageW(g_exec_entry, BM_GETCHECK, 0, 0) == BST_CHECKED;

    g_running.store(true);
    g_was_running = true;
    set_status(execute_entry ? L"Executing entry point (controlled)..."
                             : L"Loading title...");
    SetWindowTextW(g_start, L"Running...");
    EnableWindow(g_start, FALSE);

    std::thread(worker, path, cpu_only, execute_entry).detach();
}

void browse_clicked(HWND hwnd) {
    wchar_t file[MAX_PATH] = {0};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter =
        L"game_scarlett_master.exe\0game_scarlett_master.exe\0"
        L"Executables (*.exe)\0*.exe\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        SetWindowTextW(g_path_edit, file);
        set_status(L"Game executable selected");
    }
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
        (void)inst;
        g_font_title = CreateFontW(-38, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH, L"Segoe UI");
        g_font_body = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH, L"Segoe UI");
        g_font_mono = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                  CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                  DEFAULT_PITCH, L"Consolas");
        g_bg = CreateSolidBrush(k_bg);

        HINSTANCE hi = reinterpret_cast<HINSTANCE>(GetModuleHandleW(nullptr));
        auto mk = [&](const wchar_t* cls, const wchar_t* text, DWORD style,
                      int x, int y, int w, int h, int id, HFONT font,
                      DWORD ex = 0) {
            HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style,
                                     x, y, w, h, hwnd,
                                     reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                     hi, nullptr);
            if (font) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return c;
        };

        g_title = mk(L"STATIC", L"SRE-INTEL", SS_LEFT, 24, 16, 400, 48, -1, g_font_title);
        g_experimental = mk(L"STATIC", L"EXPERIMENTAL", SS_LEFT, 26, 62, 400, 22, -1, g_font_body);
        g_path_edit = mk(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL, 24, 104, 700, 28, ID_PATH_EDIT, g_font_body);
        g_browse = mk(L"BUTTON", L"Browse...", BS_PUSHBUTTON, 732, 104, 120, 28, ID_BROWSE, g_font_body);
        g_cpu_only = mk(L"BUTTON", L"CPU-only (no physical GPU)",
                        BS_AUTOCHECKBOX, 24, 144, 320, 24, ID_CPU_ONLY, g_font_body);
        SendMessageW(g_cpu_only, BM_SETCHECK, BST_CHECKED, 0);
        g_exec_entry = mk(L"BUTTON", L"Execute entry point (controlled)",
                          BS_AUTOCHECKBOX, 360, 144, 360, 24, ID_EXECUTE_ENTRY, g_font_body);
        g_start = mk(L"BUTTON", L"Start", BS_PUSHBUTTON, 732, 140, 120, 30, ID_START, g_font_body);
        g_status = mk(L"STATIC", L"Ready", SS_LEFT, 24, 180, 828, 22, ID_STATUS, g_font_body);
        g_log = mk(L"EDIT", L"",
                   WS_BORDER | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL |
                       WS_VSCROLL,
                   24, 212, 828, 330, ID_LOG, g_font_mono);

        SetTimer(hwnd, ID_TIMER_DRAIN, 100, nullptr);
        push_log("[launcher] SRE-INTEL launcher (EXPERIMENTAL)");
        push_log("[launcher] runtime: in-process load, or controlled entry execution via the SRE-INTEL CLI");
        return 0;
    }
    case WM_TIMER: {
        drain_log();
        if (!g_running.load() && g_was_running) {
            g_was_running = false;
            EnableWindow(g_start, TRUE);
            SetWindowTextW(g_start, L"Start");
            set_status(L"Run finished");
        }
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wp);
        HWND ctl = reinterpret_cast<HWND>(lp);
        SetTextColor(dc, ctl == g_experimental ? k_accent : k_text);
        SetBkColor(dc, k_bg);
        return reinterpret_cast<LRESULT>(g_bg);
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wp);
        HWND ctl = reinterpret_cast<HWND>(lp);
        if (ctl == g_log) {
            SetTextColor(dc, k_log_text);
            SetBkColor(dc, k_log_bg);
            static HBRUSH log_bg = CreateSolidBrush(k_log_bg);
            return reinterpret_cast<LRESULT>(log_bg);
        }
        SetTextColor(dc, RGB(0, 0, 0));
        SetBkColor(dc, RGB(255, 255, 255));
        static HBRUSH white = CreateSolidBrush(RGB(255, 255, 255));
        return reinterpret_cast<LRESULT>(white);
    }
    case WM_ERASEBKGND: {
        HDC dc = reinterpret_cast<HDC>(wp);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, g_bg);
        return 1;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == ID_BROWSE) browse_clicked(hwnd);
        else if (id == ID_START) start_clicked();
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER_DRAIN);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    // Dark title bar where supported.
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)); // IDC_ARROW
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"SREIntelLauncherWindow";
    if (!RegisterClassExW(&wc)) return 1;

    // Centre a 900x600 window.
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"SRE-INTEL Launcher", WS_OVERLAPPEDWINDOW,
        (sw - 900) / 2, (sh - 600) / 2, 900, 600, nullptr, nullptr, inst,
        nullptr);
    if (!hwnd) return 1;

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}
