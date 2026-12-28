#include "Runtime/Adapters/Presentation/Dofus/DofusAccountsUiAdapter.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <utility>

namespace single_window::adapters::presentation::dofus {

namespace {

bool RectContains(const UnityRect& r, float x, float y) noexcept {
    return r.width > 0.5f && r.height > 0.5f &&
           x >= r.x && x <= (r.x + r.width) &&
           y >= r.y && y <= (r.y + r.height);
}

#ifdef _WIN32
bool SameChord(const UiShortcutBindingView& a, const UiShortcutBindingView& b) noexcept {
    return a.key_code == b.key_code && a.ctrl == b.ctrl && a.alt == b.alt && a.shift == b.shift;
}

HWND FindProcessUnityWindow() noexcept {
    HWND wnd = nullptr;
    const DWORD pid = GetCurrentProcessId();
    while ((wnd = FindWindowExW(nullptr, wnd, L"UnityWndClass", nullptr)) != nullptr) {
        DWORD owner_pid = 0;
        GetWindowThreadProcessId(wnd, &owner_pid);
        if (owner_pid == pid && IsWindowVisible(wnd)) return wnd;
    }
    return nullptr;
}

bool ClientToPanelCoords(HWND hwnd, int cx, int cy, const UnityRect& root_rect,
                         float& out_x, float& out_y) noexcept {
    RECT cr{};
    if (!hwnd || !GetClientRect(hwnd, &cr) || cr.right <= 0 || cr.bottom <= 0) return false;
    if (root_rect.width <= 1.0f || root_rect.height <= 1.0f) return false;
    out_x = root_rect.x + (static_cast<float>(cx) / static_cast<float>(cr.right)) * root_rect.width;
    out_y = root_rect.y + (static_cast<float>(cy) / static_cast<float>(cr.bottom)) * root_rect.height;
    return true;
}

#endif

}  // namespace

#ifdef _WIN32
long long __stdcall DofusUiWndProcThunk(void* hwnd, unsigned int msg,
                                        unsigned long long wp, long long lp) {
    if (auto* owner = DofusAccountsUiAdapter::active_wndproc_owner_.load(std::memory_order_acquire)) {
        return owner->HandleWindowMessage(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(reinterpret_cast<HWND>(hwnd), msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
}
#endif

void DofusAccountsUiAdapter::EnsureWindowSubclassed() noexcept {
#ifdef _WIN32
    HWND wnd = FindProcessUnityWindow();
    if (!wnd) return;
    if (hwnd_ == wnd && orig_wndproc_ != nullptr) return;
    UnsubclassWindow();
    active_wndproc_owner_.store(this, std::memory_order_release);
    hwnd_ = wnd;
    orig_wndproc_ = reinterpret_cast<void*>(
        SetWindowLongPtrW(wnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&DofusUiWndProcThunk)));
    if (orig_wndproc_) {
        const bool os_focused = GetForegroundWindow() == wnd && IsIconic(wnd) == 0;
        std::lock_guard<std::mutex> lock(input_mutex_);
        window_focus_.focused = os_focused;
        window_focus_.lost_since_poll |= !os_focused;
    }
#endif
}

void DofusAccountsUiAdapter::UnsubclassWindow() noexcept {
#ifdef _WIN32
    if (hwnd_ && orig_wndproc_ && IsWindow(reinterpret_cast<HWND>(hwnd_))) {
        SetWindowLongPtrW(
            reinterpret_cast<HWND>(hwnd_),
            GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(orig_wndproc_));
    }
    DofusAccountsUiAdapter* expected = this;
    active_wndproc_owner_.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
#endif
    hwnd_ = nullptr;
    orig_wndproc_ = nullptr;
}

bool DofusAccountsUiAdapter::CancelPressLocked() noexcept {
    down_valid_ = false;
    down_kind_ = HitKind::None;
    down_key_ = {};
    dragging_card_key_ = {};
    return std::exchange(card_drag_active_, false);
}

DofusAccountsUiAdapter::WindowFocus DofusAccountsUiAdapter::TakeWindowFocus() noexcept {
#ifdef _WIN32
    HWND wnd = reinterpret_cast<HWND>(hwnd_);
    const bool has_live_window = wnd != nullptr && IsWindow(wnd) != 0;
    const bool os_fg = has_live_window && GetForegroundWindow() == wnd && IsIconic(wnd) == 0;
#endif
    std::lock_guard<std::mutex> lock(input_mutex_);
#ifdef _WIN32
    // Reconcile against live Win32 foreground state so a missed WM_SETFOCUS/WM_KILLFOCUS
    // (e.g. startup activation behind launcher or child-window focus) can never wedge UI input.
    if (has_live_window && window_focus_.focused != os_fg) {
        window_focus_.focused = os_fg;
        if (!os_fg) {
            window_focus_.lost_since_poll = true;
            consumed_mouse_buttons_ = 0u;
            ime_composing_ = false;
        }
    }
#endif
    const auto sample = window_focus_;
    window_focus_.lost_since_poll = false;
    return sample;
}

void DofusAccountsUiAdapter::ReleaseDragCapture() noexcept {
#ifdef _WIN32
    // ReleaseCapture can synchronously re-enter the window procedure.
    if (hwnd_ && GetCapture() == reinterpret_cast<HWND>(hwnd_)) ReleaseCapture();
#endif
}

void DofusAccountsUiAdapter::InvalidateMountedLayout() noexcept {
    std::lock_guard<std::mutex> lock(input_mutex_);
    mounted_layout_.valid = false;
    mounted_layout_.hits.clear();
    mounted_layout_.root_rect = {};
    mounted_layout_.popover_rect = {};
    mounted_layout_.menu_rect = {};
    mounted_layout_.menu_open = false;
    mounted_layout_.popover_open = false;
    mounted_layout_.modal_covering_menu = false;
}

void DofusAccountsUiAdapter::RevokeTransientInput() noexcept {
    bool release_drag = false;
    {
        std::lock_guard<std::mutex> lock(input_mutex_);
        release_drag = CancelPressLocked();
        middle_down_key_ = {};
        input_ready_ = false;
        queued_events_ = {};
#ifdef _WIN32
        queued_mouse_owner_ = {};
        mouse_capture_owner_ = {};
        mouse_shortcut_count_ = 0u;
#endif
        hits_.clear();
        root_rect_ = {};
        widget_rect_ = {};
        popover_rect_ = {};
        menu_rect_ = {};
        menu_open_mirror_ = false;
        popover_open_mirror_ = false;
        capturing_shortcut_mirror_ = false;
        text_input_active_mirror_ = false;
        modal_covering_menu_ = false;
        hover_card_key_ = {};
        hover_close_key_ = {};
    }
    if (release_drag) ReleaseDragCapture();
}

bool DofusAccountsUiAdapter::HandleMiddleButtonLocked(bool pressed, core::sessions::SessionKey tab) noexcept {
    if (pressed) {
        middle_down_key_ = tab;
        return tab.IsValid();
    }
    const auto origin = std::exchange(middle_down_key_, core::sessions::SessionKey{});
    if (!origin.IsValid()) return false;
    if (origin == tab) queued_events_.close_key = origin;
    return true;
}

#ifdef _WIN32
void DofusAccountsUiAdapter::PublishMouseShortcutsLocked(const DofusUiFrameInput& input) noexcept {
    mouse_shortcut_count_ = 0u;
    mouse_capture_owner_ = input.capturing_shortcut_key;
    auto add = [this](const UiShortcutBindingView& sc, core::sessions::SessionKey owner) {
        if (sc.key_code == VK_MBUTTON || sc.key_code == VK_XBUTTON1 || sc.key_code == VK_XBUTTON2) {
            mouse_shortcuts_[mouse_shortcut_count_++] = {sc, owner};
        }
    };
    add(input.prev_shortcut, {});
    add(input.next_shortcut, {});
    for (std::size_t i = 0; i < input.slot_count && i < input.slots.size(); ++i) {
        if (input.slots[i].key.IsValid()) add(input.slots[i].shortcut, input.slots[i].key);
    }
}

void DofusAccountsUiAdapter::RetireMouseShortcutsLocked(core::sessions::SessionKey key) noexcept {
    for (std::size_t i = 0; i < mouse_shortcut_count_; ++i) {
        if (mouse_shortcuts_[i].owner == key) mouse_shortcuts_[i] = {};
    }
    if (mouse_capture_owner_ == key) {
        mouse_capture_owner_ = {};
        capturing_shortcut_mirror_ = false;
    }
    if (queued_mouse_owner_ == key) {
        queued_mouse_owner_ = {};
        queued_events_.has_key_down = false;
    }
}

void DofusAccountsUiAdapter::ValidateMouseShortcutLocked(const DofusUiFrameInput& input) noexcept {
    // Bindings follow visual order. A queued press must never follow a reassigned
    // slot to another account, even if the same session ID was reopened.
    const auto owner = std::exchange(queued_mouse_owner_, core::sessions::SessionKey{});
    if (!owner.IsValid() || !queued_events_.has_key_down) return;
    for (std::size_t i = 0; i < input.slot_count && i < input.slots.size(); ++i) {
        if (input.slots[i].key != owner) continue;
        if (queued_mouse_capture_) {
            if (input.capturing_shortcut_key == owner || queued_events_.shortcut_pill_click_key == owner) return;
        } else if (SameChord(input.slots[i].shortcut, queued_events_.key_down)) {
            return;
        }
    }
    queued_events_.has_key_down = false;
}

bool DofusAccountsUiAdapter::IsMouseCaptureRequestedLocked() const noexcept {
    // The host processes a shortcut pill click before the chord in the same frame.
    if (queued_events_.shortcut_pill_click_key.IsValid()) return !queued_events_.shortcut_pill_double_click;
    if (queued_events_.prev_shortcut_pill_clicked) return !queued_events_.prev_shortcut_pill_double_click;
    if (queued_events_.next_shortcut_pill_clicked) return !queued_events_.next_shortcut_pill_double_click;
    return capturing_shortcut_mirror_;
}

bool DofusAccountsUiAdapter::HandleMouseShortcutLocked(
    std::uint32_t button, bool pressed, unsigned int flags) noexcept {
    if (button < VK_MBUTTON || button > VK_XBUTTON2) return false;
    const auto index = button - VK_MBUTTON;
    const auto bit = static_cast<std::uint8_t>(1u << index);
    // A tab switch may replace the document or end capture before the matching release.
    const bool consumed = (consumed_mouse_buttons_ & bit) != 0u;
    consumed_mouse_buttons_ &= static_cast<std::uint8_t>(~bit);
    if (!pressed) return consumed;
    if (!input_ready_ || !window_focus_.focused || window_focus_.lost_since_poll ||
        ime_composing_ || card_drag_active_ || modal_covering_menu_) return false;
    const UiShortcutBindingView chord{button, (flags & MK_CONTROL) != 0,
        (GetKeyState(VK_MENU) & 0x8000) != 0, (flags & MK_SHIFT) != 0};
    const bool capturing = IsMouseCaptureRequestedLocked();
    core::sessions::SessionKey owner{};
    if (capturing) {
        if (queued_events_.shortcut_pill_click_key.IsValid()) owner = queued_events_.shortcut_pill_click_key;
        else if (!queued_events_.prev_shortcut_pill_clicked && !queued_events_.next_shortcut_pill_clicked)
            owner = mouse_capture_owner_;
    } else {
        if (text_input_active_mirror_) return false;
        std::size_t i = 0;
        while (i < mouse_shortcut_count_ && !SameChord(mouse_shortcuts_[i].chord, chord)) ++i;
        if (i == mouse_shortcut_count_) return false;
        owner = mouse_shortcuts_[i].owner;
    }
    queued_mouse_owner_ = owner;
    queued_mouse_capture_ = capturing;
    queued_events_.key_down = chord;
    queued_events_.has_key_down = true;
    consumed_mouse_buttons_ |= bit;
    return true;
}
#endif

long long DofusAccountsUiAdapter::HandleWindowMessage(
    void* hwnd_raw, unsigned int msg, unsigned long long wp, long long lp) noexcept {
#ifdef _WIN32
    HWND hwnd = reinterpret_cast<HWND>(hwnd_raw);
    WNDPROC orig = reinterpret_cast<WNDPROC>(orig_wndproc_);

    if (msg == WM_SIZE) {
        std::lock_guard<std::mutex> lock(input_mutex_);
        mounted_layout_.valid = false;
    }
    if (msg == WM_KILLFOCUS || msg == WM_SETFOCUS || msg == WM_ACTIVATE) {
        bool should_revoke = false;
        bool ignore_internal_killfocus = false;
        if (msg == WM_KILLFOCUS && hwnd != nullptr && wp != 0u) {
            HWND next_focus = reinterpret_cast<HWND>(wp);
            if (next_focus == hwnd || GetAncestor(next_focus, GA_ROOT) == hwnd) {
                // Keyboard focus moved to a child/IME window inside the same Unity top-level window.
                ignore_internal_killfocus = true;
            }
        }
        if (!ignore_internal_killfocus) {
            const bool gained =
                msg == WM_SETFOCUS || (msg == WM_ACTIVATE && LOWORD(wp) != WA_INACTIVE);
            {
                std::lock_guard<std::mutex> lock(input_mutex_);
                window_focus_.focused = gained;
                // A loss and recovery can both occur before the next Unity frame.
                if (!gained) {
                    window_focus_.lost_since_poll = true;
                    consumed_mouse_buttons_ = 0u;
                    ime_composing_ = false;
                    should_revoke = true;
                }
            }
            if (should_revoke) RevokeTransientInput();
        }
    }
    if (msg == WM_IME_STARTCOMPOSITION || msg == WM_IME_ENDCOMPOSITION) {
        std::lock_guard<std::mutex> lock(input_mutex_);
        // Unity owns the text. Never consume a composition key as a shortcut.
        ime_composing_ = msg == WM_IME_STARTCOMPOSITION;
        if (ime_composing_) queued_events_.has_key_down = false;
    }

    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        const std::uint32_t vk = static_cast<std::uint32_t>(wp);
        const bool is_repeat = (lp & 0x40000000) != 0;
        const bool is_mod_only = (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT ||
                                  vk == VK_LCONTROL || vk == VK_RCONTROL ||
                                  vk == VK_LMENU || vk == VK_RMENU ||
                                  vk == VK_LSHIFT || vk == VK_RSHIFT ||
                                  vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS);
        if (!is_mod_only && !is_repeat) {
            std::lock_guard<std::mutex> lock(input_mutex_);
            const bool capturing = capturing_shortcut_mirror_;
            const bool text_active = text_input_active_mirror_;
            const bool close_ui = (menu_open_mirror_ || popover_open_mirror_) && !modal_covering_menu_;
            if (input_ready_ && !ime_composing_ &&
                (capturing || (!text_active && (vk != VK_ESCAPE || close_ui)))) {
                queued_events_.has_key_down = true;
                queued_mouse_owner_ = {};
                queued_events_.key_down.key_code = vk;
                queued_events_.key_down.ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                queued_events_.key_down.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
                queued_events_.key_down.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                if (capturing || (vk == VK_ESCAPE && close_ui)) {
                    return 0;
                }
            }
        }
    }

    if (msg == WM_XBUTTONDOWN || msg == WM_XBUTTONDBLCLK || msg == WM_XBUTTONUP) {
        const auto side = HIWORD(wp);
        if (side == XBUTTON1 || side == XBUTTON2) {
            std::lock_guard<std::mutex> lock(input_mutex_);
            if (HandleMouseShortcutLocked(side == XBUTTON1 ? VK_XBUTTON1 : VK_XBUTTON2,
                                          msg != WM_XBUTTONUP, LOWORD(wp))) return TRUE;
        }
    }

    if (msg == WM_MOUSEWHEEL) {
        POINT pt{static_cast<int>(static_cast<short>(LOWORD(lp))),
                 static_cast<int>(static_cast<short>(HIWORD(lp)))};
        ScreenToClient(hwnd, &pt);
        bool over_widget = false;
        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            float px = 0.0f;
            float py = 0.0f;
            if (input_ready_ && ClientToPanelCoords(hwnd, pt.x, pt.y, root_rect_, px, py) &&
                RectContains(widget_rect_, px, py)) {
                over_widget = true;
                const short delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (delta != 0) queued_events_.wheel_delta += (delta > 0 ? -1 : 1);
            }
        }
        if (over_widget) return 0;
        return orig ? CallWindowProcW(orig, hwnd, msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp))
                    : DefWindowProcW(hwnd, msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
    }

    if (msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE) {
        std::lock_guard<std::mutex> lock(input_mutex_);
        middle_down_key_ = {};
        if (msg == WM_CANCELMODE) consumed_mouse_buttons_ = 0u;
        if (card_drag_active_ || msg == WM_CANCELMODE) CancelPressLocked();
    }

    if (msg == WM_MOUSEMOVE) {
        const int cx = static_cast<int>(static_cast<short>(LOWORD(lp)));
        const int cy = static_cast<int>(static_cast<short>(HIWORD(lp)));
        bool consume = false;
        bool start_capture = false;
        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            if (input_ready_ && menu_open_mirror_ && !modal_covering_menu_) {
                float px = 0.0f;
                float py = 0.0f;
                core::sessions::SessionKey hovered_card{};
                core::sessions::SessionKey hovered_close{};
                if (ClientToPanelCoords(hwnd, cx, cy, root_rect_, px, py)) {
                    for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
                        if (RectContains(it->rect, px, py)) {
                            if (it->kind == HitKind::MenuCardDisconnect) {
                                hovered_close = it->key;
                                hovered_card = it->key;
                                break;
                            }
                            if (it->kind == HitKind::MenuCardSelect || it->kind == HitKind::MenuCardShortcut) {
                                hovered_card = it->key;
                                break;
                            }
                        }
                    }
                    hover_card_key_ = hovered_card;
                    hover_close_key_ = hovered_close;

                    if (down_valid_ && down_kind_ == HitKind::MenuCardSelect && down_key_.IsValid()) {
                        drag_cur_px_ = px;
                        drag_cur_py_ = py;
                        const float dx = px - down_px_;
                        const float dy = py - down_py_;
                        if (!card_drag_active_ && (dx * dx + dy * dy) >= 36.0f) {
                            card_drag_active_ = true;
                            dragging_card_key_ = down_key_;
                            start_capture = true;
                        }
                        if (card_drag_active_) consume = true;
                    }
                }
            }
        }
        if (start_capture) SetCapture(hwnd);
        if (consume) return 0;
    }

    const bool middle_down = msg == WM_MBUTTONDOWN || msg == WM_MBUTTONDBLCLK;
    if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK || msg == WM_LBUTTONUP ||
        middle_down || msg == WM_MBUTTONUP) {
        const int cx = static_cast<int>(static_cast<short>(LOWORD(lp)));
        const int cy = static_cast<int>(static_cast<short>(HIWORD(lp)));
        auto is_accounts_menu_hit = [](HitKind k) noexcept {
            return k >= HitKind::MenuCloseButton && k <= HitKind::MenuToggleWidget;
        };
        auto is_menu_or_popover_hit = [](HitKind k) noexcept {
            return k == HitKind::WidgetDotsButton ||
                   (k >= HitKind::PopoverOrientH && k <= HitKind::MenuToggleWidget);
        };

        bool release_capture = false;
        bool consume = false;
        {
            std::unique_lock<std::mutex> lock(input_mutex_);
            if (msg == WM_MBUTTONUP && HandleMouseShortcutLocked(VK_MBUTTON, false, 0u)) return 0;
            // When the user clicks a mounted control on an unfocused window, Windows sends
            // WM_SETFOCUS followed immediately by WM_LBUTTONDOWN/WM_LBUTTONUP before the next
            // Unity Tick() republishes hits_. Allow activation clicks against the still-mounted
            // document's hit geometry once OS focus is restored and no unprocessed focus loss remains.
            const bool use_activation_layout =
                !input_ready_ && window_focus_.focused &&
                !window_focus_.lost_since_poll && mounted_layout_.valid;
            if (!input_ready_ && !use_activation_layout) {
                lock.unlock();
                return orig ? CallWindowProcW(orig, hwnd, msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp))
                            : DefWindowProcW(hwnd, msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
            }
            const UnityRect& eff_root_rect = use_activation_layout ? mounted_layout_.root_rect : root_rect_;
            const UnityRect& eff_popover_rect = use_activation_layout ? mounted_layout_.popover_rect : popover_rect_;
            const UnityRect& eff_menu_rect = use_activation_layout ? mounted_layout_.menu_rect : menu_rect_;
            const bool eff_menu_open = use_activation_layout ? mounted_layout_.menu_open : menu_open_mirror_;
            const bool eff_popover_open = use_activation_layout ? mounted_layout_.popover_open : popover_open_mirror_;
            const bool eff_modal_covering = use_activation_layout ? mounted_layout_.modal_covering_menu : modal_covering_menu_;
            const auto& eff_hits = use_activation_layout ? mounted_layout_.hits : hits_;
            HitKind hit_kind = HitKind::None;
            core::sessions::SessionKey hit_key{};
            UnityRect hit_rect{};
            bool inside_popover = false;
            bool inside_menu_body = false;
            float px = 0.0f;
            float py = 0.0f;
            if (ClientToPanelCoords(hwnd, cx, cy, eff_root_rect, px, py)) {
                inside_popover = !eff_modal_covering && RectContains(eff_popover_rect, px, py);
                if (!eff_modal_covering && eff_menu_open && RectContains(eff_menu_rect, px, py) &&
                    py > (eff_menu_rect.y + 46.0f)) {
                    inside_menu_body = true;
                }
                for (auto it = eff_hits.rbegin(); it != eff_hits.rend(); ++it) {
                    if (eff_modal_covering && (is_accounts_menu_hit(it->kind) ||
                                               (it->kind >= HitKind::PopoverOrientH &&
                                                it->kind <= HitKind::PopoverHideWidget))) {
                        continue;
                    }
                    if (RectContains(it->rect, px, py)) {
                        hit_kind = it->kind;
                        hit_key = it->key;
                        hit_rect = it->rect;
                        break;
                    }
                }
            }

            if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
                if (msg == WM_LBUTTONDBLCLK && hit_kind == HitKind::MenuCardShortcut && hit_key.IsValid()) {
                    down_valid_ = false;
                    down_key_ = {};
                    queued_events_.shortcut_pill_click_key = hit_key;
                    queued_events_.shortcut_pill_double_click = true;
                    consume = true;
                } else if (msg == WM_LBUTTONDBLCLK && hit_kind == HitKind::MenuPrevShortcut) {
                    down_valid_ = false;
                    down_key_ = {};
                    queued_events_.prev_shortcut_pill_clicked = true;
                    queued_events_.prev_shortcut_pill_double_click = true;
                    consume = true;
                } else if (msg == WM_LBUTTONDBLCLK && hit_kind == HitKind::MenuNextShortcut) {
                    down_valid_ = false;
                    down_key_ = {};
                    queued_events_.next_shortcut_pill_clicked = true;
                    queued_events_.next_shortcut_pill_double_click = true;
                    consume = true;
                } else {
                    if (eff_popover_open && !inside_popover && hit_kind != HitKind::WidgetDotsButton) {
                        queued_events_.close_popover = true;
                    }
                    card_drag_active_ = false;
                    dragging_card_key_ = {};
                    if (hit_kind != HitKind::None) {
                        down_valid_ = true;
                        down_kind_ = hit_kind;
                        down_key_ = hit_key;
                        down_px_ = px;
                        down_py_ = py;
                        drag_cur_px_ = px;
                        drag_cur_py_ = py;
                        drag_grab_off_x_ = px - hit_rect.x;
                        drag_grab_off_y_ = py - hit_rect.y;
                    } else {
                        down_valid_ = false;
                        down_key_ = {};
                    }
                    if (is_menu_or_popover_hit(hit_kind) || inside_menu_body) consume = true;
                }
            } else if (msg == WM_LBUTTONUP && down_valid_) {
                const HitKind k = down_kind_;
                const core::sessions::SessionKey key = down_key_;
                const float dx = px - down_px_;
                const float dy = py - down_py_;
                release_capture = CancelPressLocked();

                if (release_capture && k == HitKind::MenuCardSelect) {
                    consume = true;
                } else if (k == hit_kind && key == hit_key && (dx * dx + dy * dy) < 144.0f) {
                    switch (k) {
                        case HitKind::GameMenuButton: queued_events_.toggle_menu = true; break;
                        case HitKind::MenuCloseButton: queued_events_.close_menu = true; break;
                        case HitKind::WidgetManagerToggle:
                        case HitKind::MenuToggleWidget: queued_events_.toggle_widget = true; break;
                        case HitKind::WidgetDotsButton: queued_events_.toggle_popover = true; break;
                        case HitKind::PopoverOrientH: queued_events_.set_orient_horizontal = true; break;
                        case HitKind::PopoverOrientV: queued_events_.set_orient_vertical = true; break;
                        case HitKind::PopoverStyleFull: queued_events_.set_density_full = true; break;
                        case HitKind::PopoverStyleCompact: queued_events_.set_density_compact = true; break;
                        case HitKind::PopoverToggleShortcuts: queued_events_.toggle_show_shortcuts = true; break;
                        case HitKind::PopoverOpenFullMenu: queued_events_.open_menu_from_popover = true; break;
                        case HitKind::PopoverHideWidget: queued_events_.hide_widget_from_popover = true; break;
                        case HitKind::WidgetTab:
                        case HitKind::MenuCardSelect:
                            if (key.IsValid()) queued_events_.select_key = key;
                            break;
                        case HitKind::MenuCardDisconnect:
                            if (key.IsValid()) queued_events_.close_key = key;
                            break;
                        case HitKind::MenuCardShortcut:
                            if (key.IsValid()) {
                                queued_events_.shortcut_pill_click_key = key;
                                queued_events_.shortcut_pill_double_click = false;
                            }
                            break;
                        case HitKind::MenuPrevShortcut:
                            queued_events_.prev_shortcut_pill_clicked = true;
                            queued_events_.prev_shortcut_pill_double_click = false;
                            break;
                        case HitKind::MenuNextShortcut:
                            queued_events_.next_shortcut_pill_clicked = true;
                            queued_events_.next_shortcut_pill_double_click = false;
                            break;
                        default: break;
                    }
                    if (is_menu_or_popover_hit(k)) consume = true;
                }
                if (inside_menu_body) consume = true;
            } else if (middle_down || msg == WM_MBUTTONUP) {
                // Keep middle-click to close on a tab, except while assigning a shortcut.
                const bool capturing = IsMouseCaptureRequestedLocked();
                if (middle_down && (capturing || hit_kind != HitKind::WidgetTab) &&
                    HandleMouseShortcutLocked(VK_MBUTTON, true, LOWORD(wp))) {
                    middle_down_key_ = {};
                    consume = true;
                } else {
                    consume = HandleMiddleButtonLocked(middle_down,
                        hit_kind == HitKind::WidgetTab && !capturing
                            ? hit_key : core::sessions::SessionKey{});
                }
            }
        }
        if (release_capture) ReleaseDragCapture();
        if (consume) return 0;
    }

    return orig ? CallWindowProcW(orig, hwnd, msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp))
                : DefWindowProcW(hwnd, msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp));
#else
    (void)hwnd_raw; (void)msg; (void)wp; (void)lp;
    return 0;
#endif
}

}  // namespace single_window::adapters::presentation::dofus
