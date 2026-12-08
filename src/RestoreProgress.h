#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <memory>
#include <mutex>
#include <thread>

namespace mic_daw
{
// A VST factory or device driver may occupy the JUCE message thread for seconds.
// Keep its progress surface on an independent Windows queue. In particular, do
// not parent an HWND across these threads or dispatch the application's messages.
class RestoreProgress final
{
public:
    RestoreProgress(const juce::String& title, juce::Component* owner)
    {
        auto* peer = owner != nullptr ? owner->getPeer() : nullptr;
        if (peer == nullptr || !owner->isShowing()) return;
        const auto mainWindow = static_cast<HWND>(peer->getNativeHandle());
        RECT bounds {};
        if (mainWindow == nullptr || !GetWindowRect(mainWindow, &bounds)) return;
        MONITORINFO monitor { sizeof(MONITORINFO) };
        if (!GetMonitorInfoW(MonitorFromWindow(mainWindow, MONITOR_DEFAULTTONEAREST), &monitor)) return;

        state = std::make_shared<State>();
        if (state->stop == nullptr) { state.reset(); return; }
        try
        {
            thread = std::thread([data = state, title, mainWindow, bounds, work = monitor.rcWork,
                                  scale = peer->getPlatformScaleFactor()]
            {
                try { run(*data, title, mainWindow, bounds, work, scale); }
                catch (...) {} // An optional indicator must never terminate an audio session.
            });
        }
        catch (const std::system_error&) { state.reset(); }
    }

    ~RestoreProgress()
    {
        if (!thread.joinable()) return;
        SetEvent(state->stop);
        // On a hung system UI hook, the independent thread retains its data
        // and closes its own HWND once the hook returns. It has no JUCE peer.
        if (WaitForSingleObject(thread.native_handle(), 500) == WAIT_OBJECT_0) thread.join();
        else thread.detach();
    }

    void update(const juce::String& stage, int completed, int total)
    {
        if (!state) return;
        const std::lock_guard lock(state->mutex);
        state->status = { stage, completed, total };
    }

private:
    struct Status
    {
        juce::String stage = "Preparing...";
        int completed = 0, total = 0;
    };

    struct State
    {
        HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::mutex mutex;
        Status status;
        ~State() { if (stop != nullptr) CloseHandle(stop); }
    };

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_CLOSE) return 0;
        if (message == WM_NCHITTEST)
        {
            const auto hit = DefWindowProcW(window, message, wp, lp);
            return hit == HTCAPTION ? HTCLIENT : hit;
        }
        return DefWindowProcW(window, message, wp, lp);
    }

    static void run(State& state, const juce::String& title, HWND mainWindow,
                    const RECT& bounds, const RECT& work, double scale)
    {
        const auto started = GetTickCount64();
        if (WaitForSingleObject(state.stop, 350) != WAIT_TIMEOUT) return;
        const INITCOMMONCONTROLSEX controls { sizeof(INITCOMMONCONTROLSEX), ICC_PROGRESS_CLASS };
        if (!InitCommonControlsEx(&controls)) return;
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW wc {};
        wc.style = CS_NOCLOSE;
        wc.lpfnWndProc = windowProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
        wc.lpszClassName = L"MicFxBridgeRestoreProgress";
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

        const auto px = [scale](int value) { return juce::roundToInt(value * scale); };
        constexpr DWORD style = WS_POPUP | WS_CAPTION;
        constexpr DWORD exStyle = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        RECT frame { 0, 0, px(400), px(104) };
        AdjustWindowRectEx(&frame, style, FALSE, exStyle);
        const LONG width = frame.right - frame.left, height = frame.bottom - frame.top;
        const auto x = juce::jmax(work.left, juce::jmin(work.right - width, (bounds.left + bounds.right - width) / 2));
        const auto y = juce::jmax(work.top, juce::jmin(work.bottom - height, (bounds.top + bounds.bottom - height) / 2));
        const auto window = CreateWindowExW(exStyle, wc.lpszClassName, title.toWideCharPointer(), style,
            x, y, width, height, nullptr, nullptr, instance, nullptr);
        if (window == nullptr) return;

        const auto child = [&](const wchar_t* type, DWORD flags, int top, int h)
        {
            return CreateWindowExW(0, type, L"", WS_CHILD | WS_VISIBLE | flags, px(16), px(top),
                px(368), px(h), window, nullptr, instance, nullptr);
        };
        const auto label = child(L"STATIC", SS_NOPREFIX | SS_ENDELLIPSIS | SS_CENTERIMAGE, 10, 28);
        const auto bar = child(PROGRESS_CLASSW, PBS_MARQUEE, 45, 12);
        const auto count = child(L"STATIC", SS_NOPREFIX | SS_CENTERIMAGE, 66, 22);
        const auto font = CreateFontW(-px(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        const auto displayFont = reinterpret_cast<WPARAM>(font != nullptr ? font : GetStockObject(DEFAULT_GUI_FONT));
        SendMessageW(label, WM_SETFONT, displayFont, FALSE);
        SendMessageW(count, WM_SETFONT, displayFont, FALSE);
        SendMessageW(bar, PBM_SETMARQUEE, TRUE, 40);

        juce::String lastLabel, lastCount;
        int lastTotal = 0, lastPosition = -1;
        while (WaitForSingleObject(state.stop, 0) == WAIT_TIMEOUT)
        {
            Status current;
            {
                const std::lock_guard lock(state.mutex);
                current = state.status;
            }
            if (current.stage != lastLabel)
            {
                SetWindowTextW(label, current.stage.toWideCharPointer());
                lastLabel = current.stage;
            }
            const auto position = juce::jlimit(0, juce::jmax(0, current.total), current.completed);
            const auto seconds = static_cast<juce::int64>((GetTickCount64() - started) / 1000);
            const auto detail = (current.total > 0 ? juce::String(position) + " / " + juce::String(current.total) + "   |   " : juce::String())
                                + juce::String(seconds) + " s elapsed";
            if (detail != lastCount) { SetWindowTextW(count, detail.toWideCharPointer()); lastCount = detail; }
            if ((current.total > 0) != (lastTotal > 0))
            {
                const auto flags = GetWindowLongPtrW(bar, GWL_STYLE);
                SetWindowLongPtrW(bar, GWL_STYLE, current.total > 0 ? flags & ~PBS_MARQUEE : flags | PBS_MARQUEE);
                SendMessageW(bar, PBM_SETMARQUEE, current.total <= 0, 40);
            }
            if (current.total > 0 && (lastPosition != position || current.total != lastTotal))
            {
                if (current.total != lastTotal) SendMessageW(bar, PBM_SETRANGE32, 0, current.total);
                SendMessageW(bar, PBM_SETPOS, position, 0);
            }
            lastPosition = position;
            lastTotal = current.total;
            if (!IsWindow(mainWindow)) break;
            const bool visible = IsWindowVisible(window) != FALSE;
            if (IsIconic(mainWindow) || !IsWindowVisible(mainWindow))
            {
                if (visible) ShowWindow(window, SW_HIDE);
            }
            else
            {
                // Respect other applications and plugin-owned prompts above the
                // console. This also works during launch before focus is assigned.
                auto above = GetWindow(mainWindow, GW_HWNDPREV);
                if (!visible || (GetForegroundWindow() == mainWindow && above != window))
                {
                    if (above == window) above = GetWindow(window, GW_HWNDPREV);
                    if (above == nullptr || (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0)
                        above = HWND_TOP;
                    SetWindowPos(window, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE
                        | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
                }
            }

            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (MsgWaitForMultipleObjectsEx(1, &state.stop, 180, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) break;
        }
        DestroyWindow(window);
        if (font != nullptr) DeleteObject(font);
    }

    std::shared_ptr<State> state;
    std::thread thread;
};
}
