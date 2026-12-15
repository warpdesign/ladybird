/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/Process.h>
#include <UI/PowerOS/BrowserWindow.h>
#include <UI/PowerOS/HubConnection.h>

namespace Ladybird {

static HubConnection* s_the;

HubConnection::HubConnection(NonnullOwnPtr<IPC::Transport> transport)
    : IPC::ConnectionToServer<HubClientEndpoint, HubServerEndpoint>(*this, move(transport))
{
    s_the = this;
}

HubConnection::~HubConnection()
{
    if (s_the == this)
        s_the = nullptr;
}

HubConnection& HubConnection::the()
{
    return *s_the;
}

void HubConnection::did_initialize()
{
    m_did_initialize = true;
    set_peer_owns_this_process(true);
}

void HubConnection::die()
{
    // NB: A Hub that ends before answering initialize() has found that there is nothing for us to do.
    if (!m_did_initialize)
        return;
    // The UI has nothing left to show without the Hub.
    Core::Process::terminate_immediately(1);
}

template<typename Callback, typename Otherwise>
void HubConnection::with_tab(u64 view_id, Callback callback, Otherwise otherwise)
{
    if (auto* tab = m_window ? m_window->tab_for(view_id) : nullptr)
        callback(*m_window, *tab);
    else
        otherwise();
}

void HubConnection::crash_reports_changed() { }

void HubConnection::request_finished(u64, bool, Optional<u32>, Vector<HTTP::Header>, ByteString) { }

// A window of its own is a tab here: the UI has one window.
void HubConnection::app_open_new_tab(Vector<URL::URL> urls)
{
    if (!m_window)
        return;
    if (urls.is_empty())
        urls.append(URL::URL::about("newtab"sv));
    for (size_t i = 0; i < urls.size(); ++i)
        m_window->open_tab(urls[i], i == 0);
}

void HubConnection::app_open_new_window(Vector<URL::URL> urls, WebView::IsPrivate)
{
    app_open_new_tab(move(urls));
}

void HubConnection::view_selected_text(u64, u64, Optional<ByteString>) { }

void HubConnection::view_close_preflight_finished(u64, u64, bool) { }

void HubConnection::view_page_dumps(u64, u64, Optional<String>) { }

void HubConnection::platform_features_description(u64, ByteString) { }

void HubConnection::pip_open(u64, u64, Gfx::IntSize) { }

void HubConnection::pip_hide(u64) { }

void HubConnection::pip_set_video_size(u64, Gfx::IntSize) { }

void HubConnection::pip_close(u64) { }

void HubConnection::notification_show(u64 id, u64, Optional<u64>, Web::NotificationsAPI::NotificationData, String, Optional<Gfx::ShareableBitmap>)
{
    async_notification_failed(id);
}

void HubConnection::notification_close(u64) { }

void HubConnection::media_session_update(Optional<Web::MediaSession::MediaSessionState>) { }

void HubConnection::geolocation_start() { }

void HubConnection::geolocation_request_position(u64) { }

void HubConnection::geolocation_cancel_position_request(u64) { }

void HubConnection::geolocation_start_watching(u64) { }

void HubConnection::geolocation_stop_watching(u64) { }

void HubConnection::translator_detect_language(u64, Web::TranslationLanguageSample) { }

void HubConnection::translator_target_languages(u64, String, Vector<String>) { }

void HubConnection::translator_create_session(u64, String, String, bool) { }

void HubConnection::translator_choose_session_model_again(u64, bool) { }

void HubConnection::translator_close_session(u64) { }

void HubConnection::translator_translate(u64, u64, Web::TranslationUnit) { }

void HubConnection::translator_open_language_download_settings() { }

// There is no camera nor microphone to capture from: a page that asks is refused.
void HubConnection::capture_request_authorization(WebView::CaptureDevice device)
{
    async_capture_authorization_changed(device, WebView::CaptureAuthorization::Denied);
}

void HubConnection::default_browser_make_default() { }

void HubConnection::gamepad_start(bool) { }

void HubConnection::gamepad_set_polling(bool) { }

void HubConnection::gamepad_rumble(u32, u16, u16, u32) { }

void HubConnection::gamepad_rumble_triggers(u32, u16, u16, u32) { }

void HubConnection::spell_checker_close_document(i64) { }

void HubConnection::spell_checker_check(u64, i64, Utf16String) { }

void HubConnection::spell_checker_guesses(u64, i64, Utf16String) { }

void HubConnection::spell_checker_ignore(i64, Utf16String) { }

void HubConnection::spell_checker_learn(i64, Utf16String) { }

void HubConnection::spell_checker_suggest(u64, i64, Utf16String, u32) { }

void HubConnection::spell_checker_find_text_replacement(u64, i64, Utf16String) { }

void HubConnection::app_focus_view_from_notification(u64) { }

void HubConnection::app_open_url_in_new_tab_from_notification(URL::URL url, Optional<u64>, WebView::IsPrivate)
{
    if (m_window)
        m_window->open_tab(url, true);
}

void HubConnection::external_url_resolve_handler(u64 request_id, URL::URL)
{
    async_external_url_handler_resolved(request_id, Optional<u64> {}, String {}, false);
}

void HubConnection::external_url_launch(u64, u64 request_id, URL::URL)
{
    async_external_url_launched(request_id, false);
}

void HubConnection::external_url_release_handler(u64) { }

void HubConnection::download_added(Hub::DownloadState) { }

void HubConnection::download_updated(Hub::DownloadState) { }

void HubConnection::download_removed(u64, WebView::IsPrivate) { }

void HubConnection::app_open_url_in_new_tab(URL::URL url, Web::HTML::ActivateTab activate_tab, Optional<u64>, WebView::IsPrivate)
{
    if (m_window)
        m_window->open_tab(url, activate_tab == Web::HTML::ActivateTab::Yes);
}

void HubConnection::app_open_url_in_new_window(URL::URL url, WebView::IsPrivate)
{
    if (m_window)
        m_window->open_tab(url, true);
}

// A navigation - a form posted to a new tab, say - goes to a new tab's view in place of its first page.
void HubConnection::app_open_navigation_in_new_tab(Web::HTML::PreparedNavigationDescriptor navigation, Web::HTML::ActivateTab activate_tab, Optional<u64>, WebView::IsPrivate)
{
    if (!m_window)
        return;
    auto& tab = m_window->open_tab(URL::URL::about("blank"sv), activate_tab == Web::HTML::ActivateTab::Yes);
    async_view_load_navigation(tab.view_id, move(navigation));
}

void HubConnection::app_open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor navigation, WebView::IsPrivate)
{
    app_open_navigation_in_new_tab(move(navigation), Web::HTML::ActivateTab::Yes, {}, WebView::IsPrivate::No);
}

void HubConnection::app_set_clipboard_text(String, WebView::Application::ClipboardType) { }

void HubConnection::app_insert_clipboard_item(Web::Clipboard::SystemClipboardItem) { }

void HubConnection::app_update_tabs_display() { }

void HubConnection::app_did_clear_history_since(UnixDateTime) { }

void HubConnection::app_quit_for_signal()
{
    if (m_window) m_window->quit();
}

void HubConnection::app_did_enable_devtools(u16) { }

void HubConnection::app_did_disable_devtools() { }

void HubConnection::app_gpu_painting_changed(bool) { }

void HubConnection::app_open_urls_in_new_tabs(Vector<URL::URL> urls)
{
    if (!m_window)
        return;
    for (size_t i = 0; i < urls.size(); ++i)
        m_window->open_tab(urls[i], i == 0);
}

void HubConnection::app_activate_or_open_tab_with_url(URL::URL url)
{
    if (!m_window)
        return;
    if (auto* tab = m_window->tab_with_url(url))
        m_window->activate_tab(*tab);
    else
        m_window->open_tab(url, true);
}

void HubConnection::app_open_view_in_new_tab(u64, Optional<u64>, WebView::IsPrivate, Web::HTML::ActivateTab) { }

void HubConnection::app_display_error_dialog(String) { }

void HubConnection::app_display_openssl_mismatch(String, String) { }

void HubConnection::app_display_update_check_result(WebView::UpdateCheckResult::Kind, Optional<String>, Optional<URL::URL>, WebView::InstallMethod, WebView::UpdateCheckTrigger) { }

void HubConnection::app_display_download_confirmation_dialog(String, ByteString) { }

void HubConnection::app_read_clipboard_text(u64 request_id, WebView::Application::ClipboardType)
{
    async_answer_clipboard_text(request_id, Utf16String {});
}

void HubConnection::app_read_clipboard_item(u64 request_id)
{
    async_answer_clipboard_item(request_id, {});
}

void HubConnection::app_ask_user_for_download_path(u64 request_id, ByteString)
{
    async_answer_download_path(request_id, {});
}

void HubConnection::settings_changed(ByteString, u64) { }

void HubConnection::web_ui_opened(u64, String, WebView::IsPrivate) { }

void HubConnection::web_ui_message(u64, String, JsonValue) { }

void HubConnection::web_ui_closed(u64) { }

void HubConnection::view_request_context_menu(u64, WebView::ContextMenuRequest) { }

void HubConnection::view_did_make_link_to_highlight(u64, Optional<URL::URL>) { }

void HubConnection::view_session_history_changed(u64, WebView::SessionHistorySnapshot, URL::URL) { }

void HubConnection::view_visited_page(u64, URL::URL, Optional<String>, WebView::HistoryVisitTransition) { }

void HubConnection::view_visited_page_title_change(u64, URL::URL, String) { }

void HubConnection::view_favicon_change(u64 view_id, Optional<Gfx::ShareableBitmap> favicon, Optional<URL::URL>, Vector<URL::URL>)
{
    RefPtr<Gfx::Bitmap> bitmap;
    if (favicon.has_value() && favicon->is_valid())
        bitmap = favicon->bitmap();
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_favicon(tab, move(bitmap)); });
}

void HubConnection::view_request_before_unload(u64 view_id, u64 answer_id, String)
{
    async_view_answer(view_id, answer_id, true);
}

void HubConnection::view_request_external_url_confirmation(u64 view_id, u64 answer_id, URL::URL, URL::Origin, String)
{
    async_view_answer(view_id, answer_id, false);
}

void HubConnection::view_request_permission(u64 view_id, u64 answer_id, WebView::PermissionPromptRequest)
{
    async_view_answer_permission_request(view_id, answer_id, Web::Permissions::PromptOutcome::Dismissed);
}

void HubConnection::view_request_passkey_choice(u64 view_id, u64 answer_id, WebView::PasskeyChoiceKind, String, Vector<Utf16String>)
{
    async_view_answer_passkey_choice(view_id, answer_id, {});
}

void HubConnection::view_request_security_key_prompt(u64, u64, WebView::SecurityKeyPromptKind, String, ByteBuffer) { }

void HubConnection::view_update_phone_prompt(u64, WebView::PhonePromptState) { }

void HubConnection::view_dismiss_passkey_prompt(u64) { }

void HubConnection::view_request_pin(u64 view_id, u64 answer_id, WebView::PinPromptReason, String)
{
    async_view_answer_pin(view_id, answer_id, {});
}

void HubConnection::view_show_passkey_message(u64, WebView::PasskeyMessage, String) { }

void HubConnection::view_request_date_picker(u64 view_id, Utf16String, Utf16String, Utf16String, Utf16String)
{
    async_view_date_picker_closed(view_id, {});
}

void HubConnection::view_request_dictionary_lookup(u64, WebView::DictionaryLookup, Gfx::IntPoint) { }

// A page's window.open(), or a link to a new window: a tab beside the page's own.
void HubConnection::view_open_new_view(u64 view_id, u64 new_view_id, Hub::ViewState new_view_state, Web::HTML::ActivateTab activate_tab, Web::HTML::WebViewHints)
{
    if (!m_window) {
        async_destroy_view(new_view_id);
        return;
    }
    m_window->adopt_view(view_id, new_view_id, new_view_state, activate_tab == Web::HTML::ActivateTab::Yes);
}

void HubConnection::view_update_zoom(u64) { }

void HubConnection::view_navigation_load_start(u64, URL::URL) { }

void HubConnection::view_navigation_load_finish(u64, URL::URL) { }

void HubConnection::view_install_backing_stores(u64 view_id, u64 page_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_install_backing_stores(tab, page_id, move(bitmap_ids), move(backing_stores)); }, [&] { if (!bitmap_ids.is_empty()) async_release_backing_store(page_id, bitmap_ids[0]); });
}

void HubConnection::view_add_backing_stores(u64 view_id, Vector<i32> bitmap_ids, Vector<Gfx::SharedImage> backing_stores)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_add_backing_stores(tab, move(bitmap_ids), move(backing_stores)); });
}

void HubConnection::view_retire_backing_stores(u64 view_id, Vector<i32> bitmap_ids)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_retire_backing_stores(tab, bitmap_ids); });
}

void HubConnection::view_present_backing_store(u64 view_id, u64 page_id, i32 bitmap_id, Gfx::IntSize size, double device_pixel_ratio)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_present_backing_store(tab, page_id, bitmap_id, size, device_pixel_ratio); }, [&] { async_release_backing_store(page_id, bitmap_id); });
}

void HubConnection::view_accept_presented_backing_store(u64 view_id, i32 bitmap_id, Gfx::IntRect damage_rect)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_accept_backing_store(tab, bitmap_id, damage_rect); });
}

void HubConnection::view_keep_front_backing_store_as_backup(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.will_change_backing_stores(tab); tab.backing_stores.keep_front_as_backup(); });
}

void HubConnection::view_clear_backup_backing_store(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.will_change_backing_stores(tab); tab.backing_stores.clear_backup(); });
}

void HubConnection::view_clear_backing_stores(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.will_change_backing_stores(tab); tab.backing_stores.clear(); });
}

void HubConnection::view_set_remote_layer(u64, Compositing::RemoteLayerHostHandle) { }

void HubConnection::view_did_present_frame_in_remote_layer(u64, Gfx::IntSize, double) { }

void HubConnection::view_did_take_frame_snapshot(u64, u64, Optional<Gfx::ShareableBitmap>) { }

void HubConnection::view_did_hold_synchronized_resize_frame(u64, u64) { }

void HubConnection::view_did_commit_synchronized_resize(u64, u64) { }

void HubConnection::view_finish_handling_key_event(u64, u64, Web::KeyEvent) { }

void HubConnection::view_finish_handling_mouse_event(u64, u64, Web::MouseEvent, Web::EventResult) { }

void HubConnection::view_finish_handling_drag_event(u64, u64, Web::DragEvent) { }

void HubConnection::view_release_input(u64, u64) { }

void HubConnection::view_state_changed(u64 view_id, Hub::ViewState state)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_state(tab, state); });
}

void HubConnection::view_load_start(u64) { }

void HubConnection::view_load_finish(u64, URL::URL) { }

void HubConnection::view_activate_tab(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.activate_tab(tab); });
}

void HubConnection::view_close(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.close_tab(tab); });
}

void HubConnection::view_discard(u64) { }

void HubConnection::view_link_hover(u64, URL::URL) { }

void HubConnection::view_link_unhover(u64) { }

void HubConnection::view_title_change(u64 view_id, Utf16String title)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_title(tab, title); });
}

void HubConnection::view_url_change(u64 view_id, URL::URL url)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_url(tab, url); });
}

void HubConnection::view_loading_state_change(u64 view_id, bool is_loading)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_loading_state(tab, is_loading); });
}

void HubConnection::view_top_level_navigation_commit(u64) { }

void HubConnection::view_browser_history_traversal_complete(u64) { }

void HubConnection::view_cursor_change(u64 view_id, Gfx::Cursor cursor)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_cursor(tab, cursor); });
}

void HubConnection::view_input_method_state_change(u64) { }

void HubConnection::view_enter_tooltip_area(u64, ByteString) { }

void HubConnection::view_leave_tooltip_area(u64) { }

void HubConnection::view_content_blocking_change(u64, WebView::ContentBlockingSnapshot) { }

void HubConnection::view_request_alert(u64 view_id, Utf16String message)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.show_dialog(tab, Dialog::Kind::Alert, message, {}); }, [&] { async_view_alert_closed(view_id); });
}

void HubConnection::view_request_confirm(u64 view_id, Utf16String message)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.show_dialog(tab, Dialog::Kind::Confirm, message, {}); }, [&] { async_view_confirm_closed(view_id, false); });
}

void HubConnection::view_request_prompt(u64 view_id, Utf16String message, Utf16String default_value)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.show_dialog(tab, Dialog::Kind::Prompt, message, default_value); }, [&] { async_view_prompt_closed(view_id, {}); });
}

void HubConnection::view_request_set_prompt_text(u64 view_id, Utf16String text)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.set_dialog_text(tab, text); });
}

void HubConnection::view_before_browser_initiated_navigation(u64) { }

void HubConnection::view_request_accept_dialog(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.accept_dialog(tab); });
}

void HubConnection::view_request_dismiss_dialog(u64 view_id)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.dismiss_dialog(tab); });
}

void HubConnection::view_request_website_issue_report(u64) { }

void HubConnection::view_request_screenshot(u64) { }

void HubConnection::view_accessibility_tree_received(u64, u64, WebView::EncodedAccessibilityTree) { }

void HubConnection::view_accessibility_tree_changed(u64, u64, u64, WebView::EncodedAccessibilityTreeDelta) { }

void HubConnection::view_accessibility_focus_changed(u64, i64) { }

void HubConnection::view_restore_window(u64) { }

void HubConnection::view_reposition_window(u64, Gfx::IntPoint) { }

void HubConnection::view_resize_window(u64, Gfx::IntSize) { }

void HubConnection::view_maximize_window(u64) { }

void HubConnection::view_minimize_window(u64) { }

void HubConnection::view_fullscreen_window(u64) { }

void HubConnection::view_exit_fullscreen_window(u64) { }

void HubConnection::view_request_color_picker(u64 view_id, Color)
{
    async_view_color_picker_update(view_id, {}, Web::HTML::ColorPickerUpdateState::Closed);
}

void HubConnection::view_cancel_permission_prompt(u64, WebView::PermissionPromptRequest) { }

void HubConnection::view_tab_indicator_change(u64, WebView::TabIndicator, bool) { }

void HubConnection::view_request_file_picker(u64 view_id, Web::HTML::FileFilter, Web::HTML::AllowMultipleFiles)
{
    async_view_file_picker_closed(view_id, {});
}

void HubConnection::view_show_validation_message(u64, Gfx::IntPoint, Utf16String) { }

void HubConnection::view_request_select_dropdown(u64 view_id, u64 request_id, Gfx::IntPoint, i32, Vector<Web::HTML::SelectItem>)
{
    async_view_select_dropdown_closed(view_id, request_id, {});
}

void HubConnection::view_close_select_dropdown(u64) { }

void HubConnection::view_picture_in_picture_control_activated(u64, Compositing::PictureInPictureControl) { }

void HubConnection::view_find_in_page(u64, size_t, Optional<size_t>) { }

void HubConnection::view_page_background_color_change(u64, Gfx::Color) { }

void HubConnection::view_screen_wake_lock_state_changed(u64, Web::ScreenWakeLockState) { }

void HubConnection::view_web_content_crashed(u64 view_id, WebView::ViewImplementation::WebContentCrashReason reason)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_crash(tab, reason == WebView::ViewImplementation::WebContentCrashReason::ExceededMemoryLimit); });
}

void HubConnection::view_crash_overlay_state_change(u64 view_id, bool active)
{
    with_tab(view_id, [&](auto& window, auto& tab) { window.did_change_crash_overlay(tab, active); });
}

void HubConnection::view_pointer_lock_change(u64, bool, String) { }

// No paste is confirmed without a way to ask: the page's read of the clipboard is refused.
void HubConnection::view_request_paste_confirmation(u64 view_id, u64 answer_id)
{
    async_view_answer(view_id, answer_id, false);
}

void HubConnection::view_cancel_paste_confirmation(u64) { }

void HubConnection::view_crash_report_saved(u64) { }

void HubConnection::view_performance_stats(u64, WebView::TabPerformanceStats) { }

void HubConnection::view_compositor_layers_change(u64, Compositing::CompositorLayersDescription) { }
}
