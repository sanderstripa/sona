#pragma once

#include <windows.h>
#include "examples/sonect/extensions_panel.h"
#include "examples/sonect/chrome_tab_host.h"
#include "examples/sonect/extension_service.h"

#include <string>
#include <vector>
#include <memory>
#include <map>
#include <set>
#include <functional>
#include "examples/sonect/profile_data.h"
#include "examples/sonect/history_store.h"
#include "examples/sonect/browser_import.h"

#include "include/cef_browser.h"
#include "examples/sonect/shell_surface.h"
#include "examples/sonect/settings_overlay.h"
#include "include/cef_download_item.h"
#include "include/cef_registration.h"
#include "include/cef_request_context.h"
#include "include/cef_values.h"
#include "include/wrapper/cef_message_router.h"

namespace sonect {
class BrowserWindow final : public CefBaseRefCounted {
 public:
  static void Create();
  static void OpenExternal(const std::string& url);

  bool IsHistoryUi(const std::string& url) const;
  void OpenHistory(bool clear = false);
  void RecordHistory(int id);
  void UpdateHistory(int id);
  void ResetHistoryVisit(int id);
  void HandleHistoryBridge(int id, const std::string& request,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  bool IsHomeUi(const std::string& url) const;
  bool IsOnboardingUi(const std::string& url) const;
  bool OpenDefaultBrowserSettings();
  void HandleOnboardingBridge(int id, const std::string& request,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  void HandleHomeBridge(int id, const std::string& request,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  bool HandlePageShortcut(int id, int key, bool control, bool alt);
  bool HandleFullscreenKey(int key);
  void ContentFullscreen(int id, bool fullscreen);
  bool BufferHomeInput(const CefKeyEvent& event);
  void RefreshHomePages(int id = 0);
  void MigrateHomePreferences(CefRefPtr<CefDictionaryValue> saved);
  void ContentPageLoaded(int id);
  bool ValidateHomePatch(CefRefPtr<CefDictionaryValue> patch,
      CefRefPtr<CefDictionaryValue> config,std::string& error) const;
  bool ValidatePagePatch(CefRefPtr<CefDictionaryValue> patch) const;
  void AttachShell(CefRefPtr<CefBrowser> browser);
  void AttachContent(int tab_id, CefRefPtr<CefBrowser> browser);
  void AttachChromePopup(CefRefPtr<CefBrowser>,CefRefPtr<ChromeTabHost>);
  void BrowserClosed(CefRefPtr<CefBrowser> browser, int tab_id, bool shell);
  void UpdateTitle(int tab_id, const std::string& title);
  void UpdateAddress(int tab_id, const std::string& url);
  void UpdateFavicon(int tab_id, const std::string& url);
  void UpdateLoading(int tab_id, bool loading, bool can_go_back);
  void UpdateMediaAccess(int id, bool camera, bool microphone);
  void UpdatePlayback(int id, const std::string& frame, bool playing);
  bool DeferMedia(int id) const;
  void SaveWindowPlacement();
  void DismissAddressSuggestions();
  void CancelHomeFocus();
  void ApplyPerformancePolicy(bool immediate = false);
  void SetTabFrozen(int id, bool frozen);
  void CompleteTabFreeze(int id, int generation, bool frozen, bool success, const std::string& error);
  void ActivateMedia(int id);
  void StoreThumbnail(int id, const std::string& url, const std::string& data);
  void UpdateDownload(int tab_id, CefRefPtr<CefDownloadItem> item);
  void HandleBridge(const std::string& request,
                    CefRefPtr<CefMessageRouterBrowserSide::Callback> callback, bool settings_source = false);

  bool HandleExtensionBridge(const std::string&,CefRefPtr<CefValue>,CefRefPtr<CefMessageRouterBrowserSide::Callback>,bool);
  CefRefPtr<ExtensionService> ExtensionsForProfile(const std::string&);
  std::map<std::string,CefRefPtr<ExtensionService>> extension_services_;
  bool extension_services_closing_=false,extension_services_closed_=false;
  HWND hwnd() const { return hwnd_; }
  bool MenuDark() const;
  bool MenuEnglish() const;
  bool MenuTabActive(int id) const { return !closing_ && (id == 0 || id == active_tab_id_); }
  std::string MenuTranslationTarget(int id) const;
  bool MenuReaderAvailable(int id) const;
  void MenuReader(int id);
  void MenuTranslate(int id);
  void MenuQR(int id);
  void SearchSelection(int id,CefRefPtr<CefBrowser> source,const std::string& text);
  void OpenLinkWindow(int id,CefRefPtr<CefBrowser> source,const std::string& url,bool incognito);
  bool HandleTranslationBridge(const std::string& action,CefRefPtr<CefValue> payload,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  CefRefPtr<ShellSurface> surface() const { return surface_; }
  CefRefPtr<ShellSurface> settings_surface() const {
    return settings_overlay_ ? settings_overlay_->surface() : nullptr;
  }
  void ApplyContentTheme();
  void PageScroll(int tab_id,double y);
  void HandleVideoRequest(int,CefRefPtr<CefFrame>,int,const std::string&);
  void HandleVideoSettings(CefRefPtr<CefDictionaryValue>,CefRefPtr<CefMessageRouterBrowserSide::Callback>);
  void OpenIncognitoLink(int source_id, CefRefPtr<CefBrowser> source,
                         const std::string& url);
  int PreparePopup(int source_id, const std::string& url, bool background,
                   CefWindowInfo& info);
  void AbortPopup(int tab_id);
  void OpenTabFrom(int source_id, CefRefPtr<CefBrowser> source,
                   const std::string& url, bool background);
  void CookieStoreFlushed();
  void RequestContextInitialized(CefRefPtr<CefRequestContext> context);
  bool IsTrustedUi(const std::string& url) const;
  bool HandleSettingsBridge(int id, const std::string& request,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  bool GuardSettingsNavigation(int id, const std::string& url);
  void AttachSettings(CefRefPtr<CefBrowser> browser);
  void SettingsClosed(CefRefPtr<CefBrowser> browser);
  bool SettingsOverlayActive() const { return settings_overlay_ != nullptr; }
  void FocusSettings();
  bool IsSettingsUrl(const std::string& url) const;
  bool IsIncognitoTab(int id);
  std::shared_ptr<SitePolicy> PolicyForTab(int id);
  bool AllowSite(int id, const std::string& origin, const std::string& permission);
  void RequestSitePermissions(int id, const std::string& origin,
      const std::vector<std::string>& permissions, std::function<void(bool)> done,
      uint64_t cef_request = 0);
  void CancelSitePermissions(int id, uint64_t cef_request = 0, bool notify = true);
  void RefreshSitePermissions();
  void ApplySiteSound();
  void RequestFind();
  void ReaderDocumentNavigation(int id);
  void ReaderDocumentLoaded(int id);
  void FinishReader(int id, const std::string& url, int generation, bool enter,
      CefRefPtr<CefDictionaryValue> article,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  void SyncSitePolicy(int id, const std::string& url);
  void FillSavedForm(int id,int x,int y,bool prefer_credentials=false);
  void OfferCredential(int id, CefRefPtr<CefFrame> frame,
                       const std::string& username, std::string password,
                       const std::string& submitted_url);

 private:
  struct Tab {
    int id = 0;
    CefRefPtr<CefBrowser> browser;
    CefRefPtr<ChromeTabHost> chrome_host;
    std::string title = "New Tab";
    std::string url = "about:blank";
    std::string favicon;
    std::string thumbnail;
    std::string history_visit;
    std::string profile_id = "personal";
    bool incognito = false;
    bool pinned = false;
    bool closing = false;
    double scroll_y = 0, glass_inset = -1;
    bool activate_on_attach = false;
    bool focus_address_on_attach = false;
    bool focus_home_on_load = false;
    bool home_controls_ready = false;
    std::wstring pending_home_input;
    bool pending_home_submit = false;
    bool loading = false;
    bool frozen = false, lifecycle_pending = false, manually_paused = false;
    ULONGLONG hidden_since = 0;
    bool suspension_eligible = false;
    std::string suspension_error;
    bool defer_media = false, muted = false;
    bool camera_active = false, microphone_active = false;
    std::set<std::string> playing_frames;
    bool can_go_back = false;
    bool reader_active = false;
    bool main_loading = false;
    int document_generation = 0;
    int home_voice_generation = 0;
    int translation_generation = 0;
    bool translation_active = false;
    bool translation_resetting = false;
    CefRefPtr<CefDictionaryValue> translation_preferences;
    CefRefPtr<CefDictionaryValue> reader_article;
  };

  struct Profile {
    std::string id;
    std::string name;
    CefRefPtr<CefRequestContext> context;
  };

  BrowserWindow();
  ~BrowserWindow() override { if(current_==this)current_=nullptr; }
  inline static BrowserWindow* current_ = nullptr;
  inline static std::vector<BrowserWindow*> windows_;
  struct TabDropSlot { int id; RECT rect; };
  RECT tab_drop_band_{};
  std::vector<TabDropSlot> tab_drop_slots_;
  bool tab_drag_shell_ = false;
  bool close_empty_after_drag_ = false;
  struct WindowTabDrag;
  static std::unique_ptr<WindowTabDrag> window_tab_drag_;
  void SetTabDropLayout(CefRefPtr<CefDictionaryValue> data);
  void StartWindowTabDrag(CefRefPtr<CefDictionaryValue> data);
  void TickWindowTabDrag();
  bool MoveTabToWindow(int id, BrowserWindow* destination);
  void FinishWindowTabDrag();
  void ReorderTab(int id, int target);
  std::string secondary_url_,secondary_profile_;
  bool secondary_incognito_=false;
  CefRefPtr<CefRequestContext> secondary_context_;
  std::string pending_external_url_;
  static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
  bool CreateNativeWindow();
  void CreateShellBrowser();
  void OpenSettingsOverlay();
  void CloseSettingsOverlay();
  void FinishSettingsTransition();
  void BlockSettingsBackground(bool block);
  void RefreshSettingsProfile();
  void InitializeProfiles();
  void CreateProfile(const std::string& name, const std::string& requested_id = "", bool existing = false, bool save_catalog = true);
  bool NeedsOnboarding() const;
  CefRefPtr<CefDictionaryValue> OnboardingState() const;
  bool SaveOnboarding(CefRefPtr<CefDictionaryValue> state);
  void SaveProfiles() const;
  void LoadSettings();
  bool SaveBookmarks(CefRefPtr<CefListValue> rows) const;
  void CaptureThumbnail();
  bool BookmarksBarVisible() const;
  bool SaveSettings() const;
  CefRefPtr<CefDictionaryValue> EffectiveSettings() const;
  CefRefPtr<CefDictionaryValue> SettingsSnapshot();
  bool CommitVpnSettings(CefRefPtr<CefDictionaryValue> next, std::string& error);
  bool SaveSettingsSnapshot(CefRefPtr<CefDictionaryValue> requested, std::string& error);
  void RefreshSettingsAppearance();
  bool GuardSettingsClose(int id, bool all = false);
  int AdjacentTab(int id) const;
  void SwitchProfile(const std::string& id);
  void LoadProfileSettings();
  void ReleaseIncognito();
  Profile* ActiveProfile();
  CefRefPtr<CefRequestContext> ContextForNewTab(bool incognito);
  void ApplyProxy(CefRefPtr<CefRequestContext> context);
  void ApplyWindowAppearance();
  CefRefPtr<CefDictionaryValue> SendVpnHelper(
      CefRefPtr<CefDictionaryValue> request) const;
  bool NewTab(const std::string& url = "", bool incognito = false,
              bool foreground = true, CefRefPtr<CefRequestContext> context = nullptr,
              const std::string& profile_id = "");
  std::string PageUrl(const std::string& kind, CefRefPtr<CefDictionaryValue> settings) const;
  std::string InternalUrl(const std::string& url) const;
  CefRefPtr<CefDictionaryValue> PageSettings(const Tab& tab) const;
  void NavigateHome(Tab& tab);
  CefRefPtr<CefDictionaryValue> HomeState(const Tab& tab) const;
  void SaveSession();
  bool RestoreSession();
  bool RestoreProfileTabs(const std::string& profile_id, bool restore_all,
                          CefRefPtr<CefRequestContext> context, bool activate);
  void ReplaceLastTab(bool incognito, const std::string& profile);
  void CloseTab(int id);
  void SwitchTab(int id);
  void Navigate(const std::string& value);
  void FocusAddress();
  void Layout();
  void UpdateFullscreen();
  void SetCaptionPressed(bool pressed);
  void SetCaptionHover(bool hovered);
  void FitFullscreenMonitor();
  bool Fullscreen() const { return browser_fullscreen_ || content_fullscreen_id_ != 0; }
  bool browser_fullscreen_ = false;
  int content_fullscreen_id_ = 0;
  bool fullscreen_applied_ = false;
  bool caption_pressed_ = false;
  bool caption_hovered_ = false;
  int restored_show_ = SW_SHOWNORMAL;
  WINDOWPLACEMENT fullscreen_placement_ = {sizeof(WINDOWPLACEMENT)};
  RECT fullscreen_bounds_ = {};
  LONG_PTR fullscreen_style_ = 0;
  struct Geometry {
    int width, height, toolbar, shell_height, panel;
    float scale;
    CefRect content;
  };
  Geometry CurrentGeometry() const;
  void SyncAdaptiveToolbar();
  void UpdateShellFrameRate();
  void KeepShellMotionFor(int duration);
  ULONGLONG shell_motion_until_ = 0;
  unsigned shell_motion_generation_ = 0;
  unsigned right_panel_generation_ = 0;
  int shell_frame_rate_ = 0;
  void AdvanceAdaptiveToolbar(unsigned generation);
  CefRefPtr<CefDictionaryValue> AdaptiveToolbarState() const;
  bool adaptive_initialized_ = false, adaptive_expanded_ = false, adaptive_running_ = false;
  unsigned adaptive_generation_ = 0;
  int adaptive_revision_ = 0;
  ULONGLONG adaptive_started_ = 0;
  double adaptive_height_ = 68, adaptive_progress_ = 0;
  double adaptive_from_height_ = 68, adaptive_from_progress_ = 0;
  int adaptive_duration_ = 320;

  void ShowWhenReady();
  void CloseAll();
  void FinishClose();
  Tab* ActiveTab();
  Tab* FindTab(int id);
  void FocusContent(Tab* tab);
  std::string VisibleProfileId() const;
  std::string NormalizeAddress(const std::string& value, const std::string& engine_override = "") const;
  CefRefPtr<CefDictionaryValue> State() const;
  CefRefPtr<CefListValue> ProfileBookmarks() const;
  CefRefPtr<CefListValue> ProfileDownloads() const;
  std::string Json(CefRefPtr<CefValue> value) const;
  std::string Json(CefRefPtr<CefDictionaryValue> value) const;
  void Reply(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback,
             CefRefPtr<CefValue> value);
  void Reply(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback,
             CefRefPtr<CefDictionaryValue> value);
  void ReplyEmpty(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  void Emit(const std::string& event, CefRefPtr<CefValue> value);
  void EmitState();
  void SetSetting(const std::string& key, CefRefPtr<CefValue> value);
  bool HandleSiteAction(const std::string& action, CefRefPtr<CefValue> payload,
      CefRefPtr<CefMessageRouterBrowserSide::Callback> callback);
  CefRefPtr<CefDictionaryValue> SiteSnapshot(int id = 0);
  CefRefPtr<CefDictionaryValue> ReaderPreferences(const Tab& tab);
  std::map<std::string, CefRefPtr<CefDictionaryValue>> reader_preferences_;
  struct PermissionRequest {
    int id, tab_id, generation;
    uint64_t cef_request;
    std::string url, origin;
    std::vector<std::string> permissions;
    std::function<void(bool)> done;
  };
  std::vector<PermissionRequest> permission_requests_;
  int next_permission_id_ = 1;
  std::string find_text_;
  int find_browser_id_ = 0;

  std::map<std::string, std::shared_ptr<HistoryStore>> histories_;
  std::shared_ptr<HistoryStore> HistoryFor(const std::string& profile);
  bool clearing_data_ = false;
  bool close_after_clear_ = false;
  std::set<int> history_clear_tabs_;
  HWND hwnd_ = nullptr;
  HWND resize_border_ = nullptr;
  bool native_blur_ = false;
  bool shell_frame_ready_ = false;
  CefRefPtr<CefBrowser> shell_;
  CefRefPtr<ShellSurface> surface_;
  std::vector<Tab> tabs_;
  std::vector<Profile> profiles_;
  CefRefPtr<CefRequestContext> incognito_context_;
  CefRefPtr<CefDictionaryValue> settings_;
  CefRefPtr<CefDictionaryValue> initial_settings_;
  CefRefPtr<CefDictionaryValue> settings_loaded_;
  static constexpr int kSettingsSession = -1;
  int settings_session_id_ = 0;
  CefRefPtr<ExtensionsPanel> extensions_panel_;
  CefRefPtr<CefBrowser> settings_browser_;
  std::unique_ptr<SettingsOverlay> settings_overlay_;
  HWND settings_previous_focus_ = nullptr;
  std::map<HWND, bool> settings_input_state_;
  bool settings_browser_pending_ = false;
  std::string settings_profile_;
  bool settings_close_all_ = false;
  std::string settings_pending_url_;
  CefRefPtr<CefDictionaryValue> private_page_settings_;
  std::string private_home_profile_;
  std::map<std::string, std::shared_ptr<SitePolicy>> policies_;
  CefRefPtr<CefDictionaryValue> vpn_settings_;
  CefRefPtr<CefListValue> bookmarks_;
  CefRefPtr<CefListValue> downloads_;
  std::string active_profile_id_ = "personal";
  inline static int next_tab_id_ = 1;
  int active_tab_id_ = 0;
  int shown_content_tab_id_ = 0;
  std::map<std::string, int> last_normal_active_;
  int right_panel_width_ = 0;
  int suggestions_height_ = 0;
  bool sidebar_visible_ = false;
  bool bookmarks_sidebar_ = false;
  bool sidebar_motion_ = false;

  unsigned sidebar_motion_generation_ = 0;
  void StartBookmarksMotion(bool open);
  void AdvanceBookmarksMotion(unsigned generation);
  double BookmarksWidth(double client_width) const;
  unsigned bookmarks_motion_generation_ = 0;
  bool bookmarks_motion_running_ = false;
  int bookmarks_motion_duration_ = 0;
  double bookmarks_motion_start_ = 0;
  double bookmarks_motion_epoch_ = 0;
  double bookmarks_motion_from_ = 0;
  double bookmarks_motion_to_ = 0;
  bool overview_visible_ = false;
  bool popover_visible_ = false;
  bool reported_maximized_ = false;
  bool bookmarks_auto_visible_ = false;
  bool vpn_enabled_ = false;
  std::string vpn_active_profile_id_;
  std::string settings_requested_section_;
  bool closing_ = false;
  bool importing_ = false;
  bool credential_prompt_open_ = false;
  std::shared_ptr<ImportControl> import_control_;
  std::map<std::string, ImportSource> import_portable_;
  std::map<std::string, std::filesystem::path> import_files_;
  bool close_after_import_ = false;
  bool flushing_cookies_ = false;
  int pending_cookie_flushes_ = 0;
  IMPLEMENT_REFCOUNTING(BrowserWindow);
};
}

