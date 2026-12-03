#pragma once

#include <map>
#include <mutex>

#include "include/cef_client.h"
#include "include/cef_permission_handler.h"
#include "include/cef_jsdialog_handler.h"
#include "include/cef_resource_request_handler.h"
#include "examples/sonect/profile_data.h"
#include <memory>
#include "include/wrapper/cef_message_router.h"

namespace sonect {
class BrowserWindow;

enum class BrowserRole { kShell, kSettings, kContent };

class BrowserClient final : public CefClient,
                            public CefDisplayHandler,
                            public CefDownloadHandler,
                            public CefLifeSpanHandler,
                            public CefLoadHandler,
                            public CefRequestHandler,
                            public CefPermissionHandler,
                            public CefContextMenuHandler,
                            public CefKeyboardHandler,
                            public CefFocusHandler,
                            public CefJSDialogHandler {
 public:
  BrowserClient(CefRefPtr<BrowserWindow> owner, BrowserRole role, int tab_id = 0);

  int tab_id() const { return tab_id_; }
  bool CanMoveTab() const;
  void MoveTabTo(CefRefPtr<BrowserWindow> owner);

  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
  CefRefPtr<CefKeyboardHandler> GetKeyboardHandler() override { return this; }
  CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
  bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString&, JSDialogType,
                  const CefString&, const CefString&, CefRefPtr<CefJSDialogCallback>, bool&) override;
  bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString&, bool,
                            CefRefPtr<CefJSDialogCallback>) override;
  void OnResetDialogState(CefRefPtr<CefBrowser>) override;
  CefRefPtr<CefDictionaryValue> AdBlockSnapshot();
  void RefreshAdBlock(CefRefPtr<CefBrowser> browser);
  CefRefPtr<CefFocusHandler> GetFocusHandler() override { return this; }
  void OnGotFocus(CefRefPtr<CefBrowser>) override;
  bool OnTooltip(CefRefPtr<CefBrowser>,CefString&) override;
  void OnMediaAccessChange(CefRefPtr<CefBrowser>,bool,bool) override;
  void OnFullscreenModeChange(CefRefPtr<CefBrowser>, bool fullscreen) override;
  bool OnPreKeyEvent(CefRefPtr<CefBrowser>, const CefKeyEvent&, CefEventHandle, bool*) override;
  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(
      CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>,
      bool, bool, const CefString&, bool&) override;
  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
      const CefString&, uint32_t, CefRefPtr<CefMediaAccessCallback>) override;
  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t, const CefString&,
      uint32_t, CefRefPtr<CefPermissionPromptCallback>) override;
  void OnDismissPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t,
      cef_permission_request_result_t) override;
  void OnLoadEnd(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int) override;
  bool OnBeforeBrowse(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
      CefRefPtr<CefRequest>, bool, bool) override;
  void OnBeforeContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
      CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel>) override;
  bool RunContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
      CefRefPtr<CefContextMenuParams>, CefRefPtr<CefMenuModel>,
      CefRefPtr<CefRunContextMenuCallback>) override;
  bool OnContextMenuCommand(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
      CefRefPtr<CefContextMenuParams>, int, EventFlags) override;
  using WindowOpenDisposition = cef_window_open_disposition_t;
  bool OnOpenURLFromTab(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                       const CefString&, WindowOpenDisposition, bool) override;
  bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int,
                     const CefString&, const CefString&, WindowOpenDisposition,
                     bool, const CefPopupFeatures&, CefWindowInfo&,
                     CefRefPtr<CefClient>&, CefBrowserSettings&,
                     CefRefPtr<CefDictionaryValue>&, bool*) override;
  void OnBeforePopupAborted(CefRefPtr<CefBrowser>, int) override;
  CefRefPtr<CefRenderHandler> GetRenderHandler() override;
  bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle cursor, cef_cursor_type_t, const CefCursorInfo&) override;

  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser,
                                CefRefPtr<CefFrame> frame,
                                CefProcessId source_process,
                                CefRefPtr<CefProcessMessage> message) override;
  void OnAfterCreated(CefRefPtr<CefBrowser> browser) override;
  bool DoClose(CefRefPtr<CefBrowser> browser) override;
  void OnBeforeClose(CefRefPtr<CefBrowser> browser) override;
  void OnTitleChange(CefRefPtr<CefBrowser> browser, const CefString& title) override;
  void OnAddressChange(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                       const CefString& url) override;
  void OnFaviconURLChange(CefRefPtr<CefBrowser> browser,
                          const std::vector<CefString>& icon_urls) override;
  void OnLoadingStateChange(CefRefPtr<CefBrowser> browser, bool is_loading,
                            bool can_go_back, bool can_go_forward) override;
  bool OnBeforeDownload(CefRefPtr<CefBrowser> browser,
                        CefRefPtr<CefDownloadItem> download_item,
                        const CefString& suggested_name,
                        CefRefPtr<CefBeforeDownloadCallback> callback) override;
  void OnDownloadUpdated(CefRefPtr<CefBrowser> browser,
                         CefRefPtr<CefDownloadItem> download_item,
                         CefRefPtr<CefDownloadItemCallback> callback) override;

 private:
  friend class AdBlockResourceHandler;
  bool FilterResource(CefRefPtr<CefRequest>,const std::string& url,
      const std::string& top,const std::string& source,uint64_t generation,bool& recorded);
  std::mutex adblock_mutex_;
  std::string adblock_top_;
  uint64_t adblock_blocked_ = 0, adblock_checked_ = 0, adblock_generation_ = 0;
  uint64_t adblock_policy_revision_ = 0;
  double adblock_filter_update_ = -1;
  CefRefPtr<CefListValue> adblock_hits_ = CefListValue::Create();
  CefRefPtr<BrowserWindow> owner_;
  const BrowserRole role_;
  const int tab_id_;
  CefRefPtr<CefMessageRouterBrowserSide> router_;
  std::unique_ptr<CefMessageRouterBrowserSide::Handler> bridge_;
  std::map<int, int> pending_popups_;
  std::shared_ptr<SitePolicy> policy_;
  CefRefPtr<BrowserClient> popup_opener_;
  int opener_popup_id_ = -1;
  bool js_dialog_open_ = false;
  IMPLEMENT_REFCOUNTING(BrowserClient);
};
}

