#include "Runtime/Adapters/Presentation/Dofus/DofusAccountsUiAdapter.h"

#include <cstdlib>
#include <iostream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace single_window::adapters::presentation::dofus {

namespace {

using core::sessions::SessionKey;
constexpr SessionKey a{{1u}, {1u}, {1u}};
constexpr SessionKey b{{1u}, {2u}, {2u}};
int failures = 0;

#define CHECK(expr) do { if (!(expr)) { ++failures; std::cerr << "FAIL: " #expr "\n"; } } while (false)

struct FakeTabs {
    int current = 0;
    int releases = 0;
    int failed_tab = 0;
    bool fail_handle = false;
    int objects[3]{};
};

}  // namespace

struct AccountsUiAdapterProbe {
    static void CheckInheritedTextInput() {
        DofusUiBindings api{};
        static int leaf, parent;
        api.ve_get_panel = api.ipanel_get_focus_ctrl = api.focus_ctrl_get_focused = &leaf;
        api.runtime_invoke = [](const void*, void* node, void**, void**) -> void* { return node; };
        api.object_get_class = [](void* node) { return node; };
        api.class_get_name = [](const void* cls) { return cls == &parent ? "TextField" : "CustomEditor"; };
        api.class_get_parent = [](void* cls) -> void* { return cls == &leaf ? &parent : nullptr; };
        CHECK(IsTextInputFocusedInPanel(api, &leaf));
        api.class_get_parent = [](void*) -> void* { return nullptr; };
        CHECK(!IsTextInputFocusedInPanel(api, &leaf));
    }

    static void CheckChildCountAllocations() {
        DofusUiBindings api{};
        static int boxes = 0;
        static std::int32_t count = 3;
        static auto getter = +[](void* node, const void*) -> std::int32_t {
            return *static_cast<std::int32_t*>(node);
        };
        api.ve_get_child_count = &getter;
        api.ve_cls = &count;
        api.class_get_methods = [](void*, void** iter) -> const void* {
            if (*iter) return nullptr;
            return *iter = &getter;
        };
        api.method_get_name = [](const void*) { return "get_childCount"; };
        api.method_get_param_count = [](const void*) -> std::uint32_t { return 0u; };
        api.method_get_flags = [](const void*, std::uint32_t*) -> std::uint32_t { return 0u; };
        api.method_get_return_type = [](const void*) -> const void* { return &count; };
        api.class_from_type = [](const void*) -> void* { return &count; };
        api.class_get_name = [](const void*) { return "Int32"; };
        api.class_get_namespace = [](const void*) { return "System"; };
        BindChildCount(api);
        api.runtime_invoke = [](const void*, void* node, void**, void**) -> void* {
            ++boxes;
            return node;
        };
        api.object_unbox = [](void* boxed) -> void* { return boxed; };
        for (int frame = 0; frame < 20; ++frame) {
            for (int i = 0; i < 500; ++i) {
                count = i % 17;
                CHECK(GetChildCount(api, &count) == count);
            }
        }
        CHECK(boxes == 0);
        api.class_get_name = [](const void*) { return "Int64"; };
        BindChildCount(api);
        CHECK(!api.child_count);
        CHECK(GetChildCount(api, &count) == count);
        CHECK(boxes == 1);
    }

    static void CheckDocumentNames() {
        DofusUiBindings api{};
        int token = 0;
        api.ve_get_name = &token;
        api.runtime_invoke = [](const void*, void* node, void**, void**) -> void* { return node; };
        api.string_length = [](void* node) {
            return static_cast<std::int32_t>(std::char_traits<char16_t>::length(static_cast<char16_t*>(node)));
        };
        api.string_chars = [](void* node) -> const char16_t* { return static_cast<char16_t*>(node); };
        char16_t renamed[] = u"renamed_document_anchor";
        char16_t other[] = u"renamed_document_anch\u00f6r";
        char16_t unnamed[] = u"";
        CHECK(FindElementByName(api, renamed, "renamed_document_anchor") == renamed);
        CHECK(FindElementByName(api, other, "renamed_document_anch?r") == nullptr);
        CHECK(FindElementByName(api, unnamed, "") == nullptr);
    }

    static void CheckAmbiguousMethod() {
        static int methods[2]{};
        DofusUiBindings api{};
        api.class_get_method = [](void*, const char*, int) -> const void* { return &methods[0]; };
        api.class_get_methods = [](void*, void** iter) -> const void* {
            if (*iter == &methods[1]) return nullptr;
            *iter = *iter ? &methods[1] : &methods[0];
            return *iter;
        };
        api.method_get_name = [](const void*) { return "fixture_setter"; };
        api.method_get_param_count = [](const void*) -> std::uint32_t { return 1u; };
        CHECK(FindMethodInHierarchy(api, methods, "fixture_setter", 1) == nullptr);
        api.method_get_name = [](const void* item) { return item == methods ? "previous" : "renamed"; };
        CHECK(FindMethodInHierarchy(api, methods, "renamed", 1) == &methods[1]);
        CHECK(FindMethodInHierarchy(api, methods, "renamed", 0) == nullptr);
    }

#ifdef _WIN32
    static void CheckMouseShortcutCapture() {
        DofusAccountsUiAdapter adapter;
        WNDPROC sink = [](HWND, UINT, WPARAM, LPARAM) -> LRESULT { return 42; };
        adapter.orig_wndproc_ = reinterpret_cast<void*>(sink);
        adapter.input_ready_ = true;
        adapter.capturing_shortcut_mirror_ = true;
        const auto side = MAKEWPARAM(MK_CONTROL | MK_SHIFT, XBUTTON1);
        CHECK(adapter.HandleWindowMessage(nullptr, WM_XBUTTONDOWN, side, 0) == TRUE);
        CHECK(adapter.queued_events_.has_key_down);
        CHECK(adapter.queued_events_.key_down.key_code == VK_XBUTTON1);
        CHECK(adapter.queued_events_.key_down.ctrl && adapter.queued_events_.key_down.shift);
        adapter.queued_events_ = {};
        adapter.capturing_shortcut_mirror_ = false;
        CHECK(adapter.HandleWindowMessage(nullptr, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON1), 0) == TRUE);
        CHECK(!adapter.queued_events_.has_key_down);
        CHECK(adapter.HandleWindowMessage(nullptr, WM_XBUTTONDOWN, side, 0) == 42);
        CHECK(adapter.HandleWindowMessage(nullptr, WM_XBUTTONUP, side, 0) == 42);
        adapter.queued_events_.next_shortcut_pill_clicked = true;
        CHECK(adapter.HandleWindowMessage(nullptr, WM_MBUTTONDOWN, MK_MBUTTON, 0) == 0);
        CHECK(adapter.queued_events_.has_key_down && adapter.queued_events_.key_down.key_code == VK_MBUTTON);
        CHECK(adapter.HandleWindowMessage(nullptr, WM_MBUTTONUP, 0, 0) == 0);
        CHECK(!adapter.queued_events_.close_key.IsValid());
        adapter.queued_events_ = {};
        adapter.capturing_shortcut_mirror_ = true;
        CHECK(adapter.HandleWindowMessage(nullptr, WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2), 0) == TRUE);
        CHECK(adapter.queued_events_.has_key_down && adapter.queued_events_.key_down.key_code == VK_XBUTTON2);
        adapter.RevokeTransientInput();
        CHECK(adapter.HandleWindowMessage(nullptr, WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2), 0) == TRUE);
        CHECK(!adapter.queued_events_.has_key_down);
        CHECK(adapter.FormatShortcutText({VK_MBUTTON}) == "Souris 3");
        CHECK(adapter.FormatShortcutText({VK_XBUTTON1, true}) == "Ctrl+Souris 4");
        CHECK(adapter.FormatShortcutText({VK_XBUTTON2, false, true}) == "Alt+Souris 5");
    }

    static void CheckMouseShortcutRouting() {
        DofusAccountsUiAdapter adapter;
        WNDPROC sink = [](HWND, UINT, WPARAM, LPARAM) -> LRESULT { return 42; };
        adapter.orig_wndproc_ = reinterpret_cast<void*>(sink);
        adapter.input_ready_ = true;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        DofusUiFrameInput input{};
        input.prev_shortcut = {VK_XBUTTON1, false, alt};
        input.next_shortcut = {VK_XBUTTON2, true, alt};
        input.slot_count = 1u;
        input.slots[0].key = a;
        input.slots[0].shortcut = {VK_MBUTTON, false, alt, true};
        adapter.PublishMouseShortcutsLocked(input);
        auto send = [&](UINT msg, WPARAM wp) {
            return adapter.HandleWindowMessage(nullptr, msg, wp, 0);
        };
        const auto side1 = MAKEWPARAM(0, XBUTTON1);
        const auto side2 = MAKEWPARAM(MK_CONTROL, XBUTTON2);
        for (int i = 0; i < 20; ++i) {
            CHECK(send(WM_XBUTTONDOWN, side1) == TRUE);
            CHECK(adapter.queued_events_.key_down.key_code == VK_XBUTTON1);
            adapter.queued_events_ = {};
            CHECK(send(WM_XBUTTONUP, side1) == TRUE);
            CHECK(!adapter.queued_events_.has_key_down);
            CHECK(send(WM_XBUTTONDBLCLK, side2) == TRUE);
            CHECK(adapter.queued_events_.key_down.key_code == VK_XBUTTON2);
            CHECK(send(WM_XBUTTONUP, MAKEWPARAM(0, XBUTTON2)) == TRUE);
            CHECK(send(WM_MBUTTONDOWN, MK_SHIFT) == 0);
            CHECK(adapter.queued_events_.key_down.key_code == VK_MBUTTON);
            CHECK(send(WM_MBUTTONUP, 0) == 0);
            adapter.queued_events_ = {};
        }
        CHECK(send(WM_XBUTTONDOWN, MAKEWPARAM(0, XBUTTON2)) == 42);
        CHECK(send(WM_MBUTTONDOWN, 0) == 42);
        CHECK(send(WM_RBUTTONDOWN, 0) == 42);
        adapter.card_drag_active_ = true;
        CHECK(send(WM_XBUTTONDOWN, side1) == 42);
        adapter.card_drag_active_ = false;
        adapter.modal_covering_menu_ = true;
        CHECK(send(WM_XBUTTONDOWN, side1) == 42);
        adapter.modal_covering_menu_ = false;
        CHECK(!adapter.queued_events_.has_key_down);
        adapter.text_input_active_mirror_ = true;
        CHECK(send(WM_XBUTTONDOWN, side1) == 42);
        adapter.capturing_shortcut_mirror_ = true;
        CHECK(send(WM_IME_STARTCOMPOSITION, 0) == 42);
        CHECK(send(WM_XBUTTONDOWN, side1) == 42);
        CHECK(send(WM_IME_ENDCOMPOSITION, 0) == 42);
        CHECK(!adapter.queued_events_.has_key_down);
        CHECK(send(WM_KILLFOCUS, 0) == 42);
        CHECK(send(WM_XBUTTONDOWN, side1) == 42);
        CHECK(!adapter.queued_events_.has_key_down);
    }

    static void CheckMouseShortcutRetirement() {
        DofusAccountsUiAdapter adapter;
        WNDPROC sink = [](HWND, UINT, WPARAM, LPARAM) -> LRESULT { return 42; };
        adapter.orig_wndproc_ = reinterpret_cast<void*>(sink);
        adapter.input_ready_ = true;
        DofusUiFrameInput frame{};
        frame.slot_count = 2u;
        frame.slots[0].key = a;
        frame.slots[1].key = b;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        frame.slots[0].shortcut = {VK_XBUTTON1, false, alt};
        frame.slots[1].shortcut = {VK_XBUTTON2, false, alt};
        auto send = [&](UINT msg, WORD button) {
            return adapter.HandleWindowMessage(nullptr, msg, MAKEWPARAM(0, button), 0);
        };
        auto& current = frame.slots[1].key;
        for (int cycle = 0; cycle < 20; ++cycle) {
            adapter.PublishMouseShortcutsLocked(frame);
            CHECK(send(WM_XBUTTONDOWN, XBUTTON2) == TRUE);
            CHECK(adapter.queued_events_.has_key_down);
            const auto closed = current;
            adapter.OnSessionClosed(closed, 0u);
            CHECK(!adapter.queued_events_.has_key_down);
            CHECK(send(WM_XBUTTONUP, XBUTTON2) == TRUE);
            CHECK(send(WM_XBUTTONDOWN, XBUTTON2) == 42);
            CHECK(send(WM_XBUTTONUP, XBUTTON2) == 42);
            CHECK(send(WM_XBUTTONDOWN, XBUTTON1) == TRUE);
            CHECK(send(WM_XBUTTONUP, XBUTTON1) == TRUE);
            adapter.queued_events_ = {};
            ++current.generation.value;
            adapter.PublishMouseShortcutsLocked(frame);
            CHECK(send(WM_XBUTTONDOWN, XBUTTON2) == TRUE);
            adapter.OnSessionClosed(closed, 0u);
            adapter.ValidateMouseShortcutLocked(frame);
            CHECK(adapter.queued_events_.has_key_down);
            CHECK(send(WM_XBUTTONUP, XBUTTON2) == TRUE);
            adapter.queued_events_ = {};

            CHECK(send(WM_XBUTTONDOWN, XBUTTON2) == TRUE);
            auto reordered = frame;
            std::swap(reordered.slots[0].key, reordered.slots[1].key);
            adapter.ValidateMouseShortcutLocked(reordered);
            CHECK(!adapter.queued_events_.has_key_down);
            CHECK(send(WM_XBUTTONUP, XBUTTON2) == TRUE);
            adapter.queued_events_ = {};

            frame.capturing_shortcut_key = current;
            adapter.capturing_shortcut_mirror_ = true;
            adapter.PublishMouseShortcutsLocked(frame);
            CHECK(send(WM_XBUTTONDOWN, XBUTTON1) == TRUE);
            adapter.OnSessionClosed(current, 0u);
            CHECK(!adapter.queued_events_.has_key_down && !adapter.capturing_shortcut_mirror_);
            CHECK(send(WM_XBUTTONUP, XBUTTON1) == TRUE);
            frame.capturing_shortcut_key = {};
            ++current.generation.value;
        }
    }

    static void CheckWindowInput() {
        DofusAccountsUiAdapter adapter;
        // Call the adapter directly. No desktop window or input is created.
        static int forwarded = 0;
        WNDPROC sink = [](HWND, UINT, WPARAM, LPARAM) -> LRESULT { ++forwarded; return 42; };
        adapter.orig_wndproc_ = reinterpret_cast<void*>(sink);
        for (int cycle = 0; cycle < 20; ++cycle) {
            adapter.input_ready_ = true;
            adapter.queued_events_.has_key_down = true;
            adapter.capturing_shortcut_mirror_ = true;
            CHECK(adapter.HandleWindowMessage(nullptr, WM_IME_STARTCOMPOSITION, 0, 0) == 42);
            CHECK(!adapter.queued_events_.has_key_down);
            CHECK(adapter.HandleWindowMessage(nullptr, WM_KEYDOWN, 'A', 0) == 42);
            CHECK(!adapter.queued_events_.has_key_down);
            CHECK(adapter.HandleWindowMessage(nullptr, WM_IME_ENDCOMPOSITION, 0, 0) == 42);
            adapter.middle_down_key_ = a;
            adapter.queued_events_.select_key = b;
            CHECK(adapter.HandleWindowMessage(nullptr, WM_KILLFOCUS, 0, 0) == 42);
            CHECK(!adapter.input_ready_ && !adapter.queued_events_.select_key.IsValid());
            CHECK(!adapter.middle_down_key_.IsValid());
            CHECK(adapter.HandleWindowMessage(nullptr, WM_SETFOCUS, 0, 0) == 42);
            CHECK(!adapter.input_ready_);
            const auto focus = adapter.TakeWindowFocus();
            CHECK(focus.lost_since_poll && focus.focused);
            CHECK(!adapter.TakeWindowFocus().lost_since_poll);
        }
        CHECK(forwarded == 100);
    }

    static void CheckActivationClickAfterOsFocusLoss() {
        HWND desktop = GetDesktopWindow();
        RECT cr{};
        if (!desktop || !GetClientRect(desktop, &cr) || cr.right <= 10 || cr.bottom <= 10) return;

        DofusAccountsUiAdapter adapter;
        WNDPROC sink = [](HWND, UINT, WPARAM, LPARAM) -> LRESULT { return 42; };
        adapter.orig_wndproc_ = reinterpret_cast<void*>(sink);
        const float rw = static_cast<float>(cr.right);
        const float rh = static_cast<float>(cr.bottom);
        const LPARAM btn_pos = MAKELPARAM(cr.right / 4, cr.bottom / 4);
        const LPARAM tab_pos = MAKELPARAM((cr.right * 3) / 4, cr.bottom / 4);
        const UnityRect btn_rect{rw * 0.20f, rh * 0.20f, rw * 0.10f, rh * 0.10f};
        const UnityRect tab_rect{rw * 0.70f, rh * 0.20f, rw * 0.10f, rh * 0.10f};

        auto seed_layout = [&]() {
            adapter.mounted_layout_.valid = true;
            adapter.mounted_layout_.root_rect = {0.0f, 0.0f, rw, rh};
            adapter.mounted_layout_.hits = {
                {DofusAccountsUiAdapter::HitKind::GameMenuButton, {}, 1u, btn_rect},
                {DofusAccountsUiAdapter::HitKind::WidgetTab, b, 2u, tab_rect},
            };
        };

        // An explicit capture wins over tab close, otherwise the tab owns middle-click.
        seed_layout();
        adapter.input_ready_ = true;
        adapter.root_rect_ = adapter.mounted_layout_.root_rect;
        adapter.hits_ = adapter.mounted_layout_.hits;
        DofusUiFrameInput input{};
        input.next_shortcut = {VK_MBUTTON, false, (GetKeyState(VK_MENU) & 0x8000) != 0};
        adapter.PublishMouseShortcutsLocked(input);
        adapter.capturing_shortcut_mirror_ = true;
        CHECK(adapter.HandleWindowMessage(desktop, WM_MBUTTONDOWN, MK_MBUTTON, tab_pos) == 0);
        adapter.capturing_shortcut_mirror_ = false;
        CHECK(adapter.HandleWindowMessage(desktop, WM_MBUTTONUP, 0, tab_pos) == 0);
        CHECK(adapter.queued_events_.has_key_down && !adapter.queued_events_.close_key.IsValid());
        adapter.queued_events_ = {};
        CHECK(adapter.HandleWindowMessage(desktop, WM_MBUTTONDOWN, MK_MBUTTON, tab_pos) == 0);
        CHECK(adapter.HandleWindowMessage(desktop, WM_MBUTTONUP, 0, tab_pos) == 0);
        CHECK(!adapter.queued_events_.has_key_down && adapter.queued_events_.close_key == b);
        adapter.queued_events_ = {};

        // Lose OS focus and poll the unfocused frame (simulating window sitting in background).
        seed_layout();
        adapter.input_ready_ = true;
        CHECK(adapter.HandleWindowMessage(desktop, WM_KILLFOCUS, 0, 0) == 42);
        CHECK(!adapter.input_ready_);
        CHECK(adapter.TakeWindowFocus().lost_since_poll);
        adapter.RevokeTransientInput();

        // While still unfocused, stray clicks must NOT trigger menu open.
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONDOWN, MK_LBUTTON, btn_pos) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONUP, 0, btn_pos) == 42);
        CHECK(!adapter.queued_events_.toggle_menu);

        // Activation click on unfocused window: WM_SETFOCUS -> WM_LBUTTONDOWN -> WM_LBUTTONUP
        // before the next Unity Tick() MUST open the Accounts menu on the first click.
        CHECK(adapter.HandleWindowMessage(desktop, WM_SETFOCUS, 0, 0) == 42);
        CHECK(!adapter.input_ready_);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONDOWN, MK_LBUTTON, btn_pos) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONUP, 0, btn_pos) == 42);
        CHECK(adapter.queued_events_.toggle_menu);
        adapter.queued_events_ = {};

        // Closing session B while unfocused removes its cached tab hit so activation click ignores it.
        adapter.OnSessionClosed(b, 0u);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONDOWN, MK_LBUTTON, tab_pos) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONUP, 0, tab_pos) == 42);
        CHECK(!adapter.queued_events_.select_key.IsValid());

        // Window resize or explicit layout invalidation blocks stale activation clicks until next Tick().
        seed_layout();
        CHECK(adapter.HandleWindowMessage(desktop, WM_SIZE, 0, 0) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONDOWN, MK_LBUTTON, btn_pos) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONUP, 0, btn_pos) == 42);
        CHECK(!adapter.queued_events_.toggle_menu);

        seed_layout();
        adapter.InvalidateMountedLayout();
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONDOWN, MK_LBUTTON, btn_pos) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONUP, 0, btn_pos) == 42);
        CHECK(!adapter.queued_events_.toggle_menu);

        // Regression: WM_ACTIVATE(WA_INACTIVE) revokes focus, and WM_ACTIVATE(WA_CLICKACTIVE)
        // restores focus so clicking the Accounts button works even if WM_SETFOCUS is absent.
        seed_layout();
        adapter.input_ready_ = true;
        CHECK(adapter.HandleWindowMessage(desktop, WM_ACTIVATE, WA_INACTIVE, 0) == 42);
        CHECK(!adapter.input_ready_);
        const auto after_inact = adapter.TakeWindowFocus();
        CHECK(!after_inact.focused && after_inact.lost_since_poll);
        CHECK(adapter.HandleWindowMessage(desktop, WM_ACTIVATE, WA_CLICKACTIVE, 0) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONDOWN, MK_LBUTTON, btn_pos) == 42);
        CHECK(adapter.HandleWindowMessage(desktop, WM_LBUTTONUP, 0, btn_pos) == 42);
        CHECK(adapter.queued_events_.toggle_menu);
        adapter.queued_events_ = {};

        // Regression: WM_KILLFOCUS transferring focus within the same top-level window
        // must not wedge OS focus to unfocused or revoke input.
        adapter.input_ready_ = true;
        CHECK(adapter.HandleWindowMessage(
                  desktop, WM_KILLFOCUS, reinterpret_cast<unsigned long long>(desktop), 0) == 42);
        CHECK(adapter.input_ready_);
        const auto after_internal = adapter.TakeWindowFocus();
        CHECK(after_internal.focused && !after_internal.lost_since_poll);
    }
#endif

    static void CheckSharedMenuTextures() {
        using namespace core::sessions;
        SessionRegistry registry(HostIncarnation{10u});
        PortraitAssetProvider provider;
        shared_assets::loading::SharedAssetHost assets(registry, provider);
        DofusAccountsUiAdapter adapter;
        adapter.shared_assets_ = &assets;
        adapter.portrait_provider_ = &provider;
        static int released = 0;
        static bool missing = false;
        int texture = 0;
        provider.BindRuntime(
            [&](std::uint64_t id) { return id == kShowcaseAssetGlow ? &texture : nullptr; },
            [](void* value, bool) { return reinterpret_cast<std::uintptr_t>(value); },
            [](std::uintptr_t handle) { return missing ? nullptr : reinterpret_cast<void*>(handle); },
            [](std::uintptr_t) { ++released; });
        for (int cycle = 0; cycle < 20; ++cycle) {
            const auto one = registry.BeginOpen(OwnerTag{1u}).key;
            const auto two = registry.BeginOpen(OwnerTag{2u}).key;
            CHECK(registry.Publish(one) == TransitionStatus::Applied);
            CHECK(registry.Publish(two) == TransitionStatus::Applied);
            const auto before = provider.LoadsStarted();
            CHECK(adapter.ResolveSharedTexture(kShowcaseAssetGlow, one, 1u) == &texture);
            CHECK(adapter.ResolveSharedTexture(kShowcaseAssetGlow, two, 2u) == &texture);
            CHECK(provider.LoadsStarted() == before + 1u);
            CHECK(registry.Close(one) == CloseStatus::ClosedPhysically);
            adapter.OnSessionClosed(one, 3u);
            CHECK(provider.ActiveHandleCount() == 1u);
            adapter.CloseMenuWindow(4u);
            CHECK(provider.ActiveHandleCount() == 0u);
            CHECK(released == 2 * cycle + 1);
            CHECK(assets.HostLedger().duplicate_release_attempts == 0u);

            missing = true;
            CHECK(adapter.ResolveSharedTexture(kShowcaseAssetGlow, two, 5u) == nullptr);
            CHECK(provider.ActiveHandleCount() == 0u);
            missing = false;
            adapter.CloseMenuWindow(6u);
            CHECK(registry.Close(two) == CloseStatus::ClosedPhysically);
            CHECK(assets.HostLedger().IsDrained() && assets.Releases().PendingCount() == 0u);
        }
        CHECK(released == 40);
        provider.ClearRuntime();
    }

    static void CheckAmbiguousDocument() {
        DofusAccountsUiAdapter adapter;
        static int reads = 0;
        adapter.initialized_ = true;
        adapter.b_.gchandle_get_target = [](std::uintptr_t handle) -> void* {
            ++reads;
            return reinterpret_cast<void*>(handle);
        };
        adapter.b_.runtime_invoke = [](const void*, void*, void**, void**) -> void* { return nullptr; };
        DofusUiFrameInput input{};
        input.active_session = a;
        input.slot_count = 2u;
        input.slots[0].key = a;
        input.slots[1].key = b;
        input.slots[0].active = input.slots[1].active = true;
        input.slots[0].ui_doc_gchandle = input.slots[1].ui_doc_gchandle = 7u;
        adapter.queued_events_.close_key = b;
        adapter.Tick(input);
        CHECK(reads == 0);
        CHECK(!adapter.queued_events_.close_key.IsValid());
        input.slots[1].active = false;
        CHECK(input.ActiveDocument() == 0u);
        input.slots[1].ui_doc_gchandle = 8u;
        CHECK(input.ActiveDocument() == 7u);
        ++input.active_session.generation.value;
        CHECK(input.ActiveDocument() == 0u);
        input.active_session = a;
        input.slot_count = input.slots.size() + 1u;
        CHECK(input.ActiveDocument() == 0u);
    }

    static void CheckPartialRebuild() {
        DofusAccountsUiAdapter adapter;
        static FakeTabs tabs;
        auto& api = adapter.b_;
        api.runtime_invoke = [](const void*, void*, void**, void**) -> void* { return nullptr; };
        api.string_new = [](const char*) -> void* { return nullptr; };
        api.object_new = [](void*) -> void* {
            const auto index = ++tabs.current;
            return index == tabs.failed_tab && !tabs.fail_handle ? nullptr : &tabs.objects[index];
        };
        api.gchandle_new = [](void* value, bool) -> std::uintptr_t {
            if (tabs.fail_handle && tabs.current == tabs.failed_tab) return 0u;
            return reinterpret_cast<std::uintptr_t>(value);
        };
        api.gchandle_get_target = [](std::uintptr_t handle) { return reinterpret_cast<void*>(handle); };
        api.gchandle_free = [](std::uintptr_t) { ++tabs.releases; };
        adapter.widget_tabs_row_gch_ = reinterpret_cast<std::uintptr_t>(&tabs.objects[0]);
        adapter.rendered_accounts_.resize(2u);
        adapter.rendered_accounts_[0].key = a;
        adapter.rendered_accounts_[1].key = b;
        int acquired = 1;
        for (int cycle = 0; cycle < 20; ++cycle) {
            tabs.current = 0;
            tabs.failed_tab = cycle % 3;
            tabs.fail_handle = cycle % 2 != 0;
            adapter.RebuildWidgetTabs({}, nullptr);
            adapter.CollectHitTargets();
            const auto& hits = adapter.scratch_hits_;
            CHECK(hits.size() == (tabs.failed_tab ? 1u : 2u));
            for (const auto& hit : hits) {
                ++acquired;
                const auto* element = api.gchandle_get_target(hit.ve_gchandle);
                CHECK(hit.key == (element == &tabs.objects[1] ? a : b));
            }
        }
        adapter.DetachWidget();
        adapter.CollectHitTargets();
        CHECK(adapter.scratch_hits_.empty());
        CHECK(tabs.releases == acquired);
    }

    static void CheckInputRevocation() {
        DofusAccountsUiAdapter adapter;
        adapter.queued_events_.close_key = b;
        adapter.queued_events_.select_key = a;
        adapter.queued_events_.has_key_down = true;
        adapter.queued_events_.wheel_delta = 1;
        adapter.capturing_shortcut_mirror_ = true;
        adapter.hits_.push_back({DofusAccountsUiAdapter::HitKind::WidgetTab, b, 1u, {}});
        adapter.RevokeTransientInput();
        CHECK(!adapter.queued_events_.close_key.IsValid());
        CHECK(!adapter.queued_events_.select_key.IsValid());
        CHECK(!adapter.queued_events_.has_key_down && adapter.queued_events_.wheel_delta == 0);
        CHECK(!adapter.capturing_shortcut_mirror_);
        CHECK(adapter.hits_.empty());
    }

    static void CheckMountedDocumentRetirement() {
        DofusAccountsUiAdapter adapter;
        static int released = 0;
        adapter.b_.gchandle_free = [](std::uintptr_t) { ++released; };
        adapter.b_.gchandle_get_target = [](std::uintptr_t) -> void* { return nullptr; };
        auto old = a;
        auto current = a;
        for (int cycle = 0; cycle < 20; ++cycle) {
            ++current.generation.value;
            adapter.mounted_owner_ = current;
            adapter.active_doc_raw_ = &adapter;
            adapter.gamemenu_btn_gch_ = 1u;
            adapter.gamemenu_badge_lbl_gch_ = 2u;
            adapter.widget_tabs_row_gch_ = 3u;
            adapter.menu_grid_gch_ = 4u;
            adapter.OnSessionClosed(old, 0u);
            adapter.OnSessionClosed(b, 0u);
            CHECK(released == 4 * cycle);
            CHECK(adapter.mounted_owner_ == current);
            adapter.OnSessionClosed(current, 0u);
            adapter.OnSessionClosed(current, 0u);
            CHECK(!adapter.mounted_owner_.IsValid());
            CHECK(adapter.active_doc_raw_ == nullptr);
            CHECK(released == 4 * (cycle + 1));
            old = current;
        }
    }

    static void CheckTabRetirement() {
        DofusAccountsUiAdapter adapter;
        using Kind = DofusAccountsUiAdapter::HitKind;
        adapter.hits_ = {{Kind::WidgetTab, a, 1u, {}}, {Kind::MenuCardSelect, a, 2u, {}},
                         {Kind::WidgetTab, b, 3u, {}}};
        adapter.queued_events_.close_key = a;
        adapter.queued_events_.select_key = b;
        adapter.OnSessionClosed(a, 0u);
        CHECK(adapter.hits_.size() == 1u && adapter.hits_.front().key == b);
        CHECK(!adapter.queued_events_.close_key.IsValid());
        CHECK(adapter.queued_events_.select_key == b);
    }

    static void CheckMiddleClickOwnership() {
        DofusAccountsUiAdapter adapter;
        auto replacement = a;
        ++replacement.generation.value;
        adapter.HandleMiddleButtonLocked(true, a);
        adapter.HandleMiddleButtonLocked(false, replacement);
        CHECK(!adapter.queued_events_.close_key.IsValid());
        adapter.HandleMiddleButtonLocked(true, b);
        adapter.RevokeTransientInput();
        adapter.HandleMiddleButtonLocked(false, b);
        CHECK(!adapter.queued_events_.close_key.IsValid());
        adapter.HandleMiddleButtonLocked(true, b);
        adapter.HandleMiddleButtonLocked(false, b);
        CHECK(adapter.queued_events_.close_key == b);
    }

    static void CheckMenuFingerprintStableAcrossLookRefresh() {
        DofusAccountsUiAdapter adapter;
        adapter.rendered_accounts_.resize(2u);
        adapter.rendered_accounts_[0].key = a;
        adapter.rendered_accounts_[0].in_game = true;
        adapter.rendered_accounts_[0].breed_id = 10;
        adapter.rendered_accounts_[0].label = "PlayerA";
        adapter.rendered_accounts_[0].look_gchandle = 0u;

        adapter.rendered_accounts_[1].key = b;
        adapter.rendered_accounts_[1].in_game = true;
        adapter.rendered_accounts_[1].breed_id = 7;
        adapter.rendered_accounts_[1].label = "PlayerB";
        adapter.rendered_accounts_[1].look_gchandle = 1001u;

        const std::uint64_t fp_no_look = adapter.ComputeMenuFingerprint();
        adapter.rendered_accounts_[0].look_gchandle = 2001u;
        const std::uint64_t fp_with_look = adapter.ComputeMenuFingerprint();
        CHECK(fp_no_look != fp_with_look);

        // Replacing look_gchandle on map change (another non-zero handle) must keep the
        // menu fingerprint stable so 3D cards are not torn down and rebuilt.
        adapter.rendered_accounts_[0].look_gchandle = 9001u;
        adapter.rendered_accounts_[1].look_gchandle = 9002u;
        CHECK(adapter.ComputeMenuFingerprint() == fp_with_look);
    }

    static void CheckCachedUiAnchorsAndHandleCleanup() {
        DofusAccountsUiAdapter adapter;
        static int get_parent_tok = 1;
        static int get_panel_tok = 2;
        static int panel_a = 10;
        static int panel_b = 20;
        static int root_a = 30;
        static int elem_attached = 40;
        static int elem_detached = 50;
        static int elem_other_panel = 60;
        static int freed_handles = 0;
        static int alloc_handles = 0;
        freed_handles = 0;
        alloc_handles = 0;

        auto& api = adapter.b_;
        api.ve_get_parent = &get_parent_tok;
        api.ve_get_panel = &get_panel_tok;
        api.runtime_invoke = [](const void* m, void* obj, void**, void** exc) -> void* {
            if (exc) *exc = nullptr;
            if (m == &get_parent_tok) {
                return obj == &elem_detached ? nullptr : &root_a;
            }
            if (m == &get_panel_tok) {
                if (obj == &root_a || obj == &elem_attached) return &panel_a;
                if (obj == &elem_other_panel) return &panel_b;
                return nullptr;
            }
            return nullptr;
        };
        api.gchandle_new = [](void* obj, bool) -> std::uintptr_t {
            ++alloc_handles;
            return reinterpret_cast<std::uintptr_t>(obj);
        };
        api.gchandle_get_target = [](std::uintptr_t h) -> void* {
            return reinterpret_cast<void*>(h);
        };
        api.gchandle_free = [](std::uintptr_t) {
            ++freed_handles;
        };

        CHECK(adapter.IsElementAttachedToRoot(&elem_attached, &root_a));
        CHECK(!adapter.IsElementAttachedToRoot(&elem_detached, &root_a));
        CHECK(!adapter.IsElementAttachedToRoot(&elem_other_panel, &root_a));

        for (int cycle = 0; cycle < 20; ++cycle) {
            adapter.CacheElementHandle(adapter.cached_sibling_win_gch_, &elem_attached);
            adapter.CacheElementHandle(adapter.cached_hud_anchor_gch_, &elem_attached);
            adapter.CacheElementHandle(adapter.cached_widget_menu_gch_, &elem_other_panel);
            CHECK(adapter.ResolveCachedElement(adapter.cached_sibling_win_gch_, &root_a) == &elem_attached);
            // Stale panel element must automatically invalidate and release its GC handle.
            CHECK(adapter.ResolveCachedElement(adapter.cached_widget_menu_gch_, &root_a) == nullptr);
            CHECK(adapter.cached_widget_menu_gch_ == 0u);
            adapter.CacheElementHandle(adapter.cached_widget_menu_gch_, &elem_attached);

            adapter.session_caches_[a].hud_anchor_gch = api.gchandle_new(&elem_attached, false);
            adapter.OnSessionClosed(a, 0u);
            CHECK(adapter.session_caches_.find(a) == adapter.session_caches_.end());

            adapter.DetachFromActiveDocument();
            CHECK(adapter.cached_sibling_win_gch_ == 0u);
            CHECK(adapter.cached_hud_anchor_gch_ == 0u);
            CHECK(adapter.cached_widget_menu_gch_ == 0u);
        }
        CHECK(alloc_handles == freed_handles);
    }
};

}  // namespace single_window::adapters::presentation::dofus

int main() {
    using namespace single_window::adapters::presentation::dofus;
#ifdef _WIN32
    AccountsUiAdapterProbe::CheckWindowInput();
    AccountsUiAdapterProbe::CheckMouseShortcutCapture();
    AccountsUiAdapterProbe::CheckMouseShortcutRouting();
    AccountsUiAdapterProbe::CheckMouseShortcutRetirement();
    AccountsUiAdapterProbe::CheckActivationClickAfterOsFocusLoss();
#endif
    AccountsUiAdapterProbe::CheckPartialRebuild();
    AccountsUiAdapterProbe::CheckAmbiguousMethod();
    AccountsUiAdapterProbe::CheckChildCountAllocations();
    AccountsUiAdapterProbe::CheckDocumentNames();
    AccountsUiAdapterProbe::CheckInheritedTextInput();
    AccountsUiAdapterProbe::CheckAmbiguousDocument();
    AccountsUiAdapterProbe::CheckInputRevocation();
    AccountsUiAdapterProbe::CheckMountedDocumentRetirement();
    AccountsUiAdapterProbe::CheckTabRetirement();
    AccountsUiAdapterProbe::CheckMiddleClickOwnership();
    AccountsUiAdapterProbe::CheckMenuFingerprintStableAcrossLookRefresh();
    AccountsUiAdapterProbe::CheckCachedUiAnchorsAndHandleCleanup();
    AccountsUiAdapterProbe::CheckSharedMenuTextures();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
