#include "examples/sonect/nestable_tasks.h"
#include "examples/sonect/vpn_helper.h"
#include "examples/sonect/video_bridge.h"
#include "examples/sonect/sonect_menu.h"
#include "examples/sonect/isolated_page_job.h"
#include "examples/sonect/typography_native.h"
#include "examples/sonect/browser_window.h"
#include "examples/sonect/geometry.h"
#include "examples/sonect/home_system.h"
#include "examples/sonect/home_weather.h"
#include "examples/sonect/reader_preferences.h"
#include "app_version.h"
#include "examples/sonect/motion.h"
#include "examples/sonect/page_glass.h"
#include "examples/sonect/vpn_routing.h"
#include "examples/sonect/vpn_profiles.h"
#include "include/cef_app.h"
#include "include/cef_command_line.h"
#include "include/cef_devtools_message_observer.h"
#include "include/cef_image.h"

#include <windowsx.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <cstdint>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <stdexcept>
#include "include/cef_urlrequest.h"
#include "include/cef_task.h"
#include <dwmapi.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cctype>
#include <sstream>
#include <unordered_map>

#include "examples/sonect/browser_client.h"
#include "examples/sonect/adblock_bridge.h"
#include "examples/sonect/engine_version.h"
#include "examples/sonect/frosted_backdrop.h"
#include "examples/sonect/resource.h"
#include "include/cef_app.h"
#include "include/cef_cookie.h"
#include "include/cef_parser.h"
#include "include/cef_ssl_info.h"
#include "include/wrapper/cef_helpers.h"
#include <functional>
#include <set>

namespace sonect {
namespace {
RECT MaximizedWorkArea(const MONITORINFO& monitor) {
  RECT work = monitor.rcWork;
  // An auto-hidden appbar may leave rcWork equal to rcMonitor. Preserve only
  // its one-physical-pixel activation edge, not an invented taskbar height.
  for (UINT edge : {ABE_LEFT, ABE_TOP, ABE_RIGHT, ABE_BOTTOM}) {
    APPBARDATA bar = {sizeof(bar)};
    bar.uEdge = edge;
    bar.rc = monitor.rcMonitor;
    if (!SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar)) continue;
    if (edge == ABE_LEFT && work.left == monitor.rcMonitor.left) ++work.left;
    if (edge == ABE_TOP && work.top == monitor.rcMonitor.top) ++work.top;
    if (edge == ABE_RIGHT && work.right == monitor.rcMonitor.right) --work.right;
    if (edge == ABE_BOTTOM && work.bottom == monitor.rcMonitor.bottom) --work.bottom;
  }
  return work;
}
int CALLBACK FoundReaderFace(const LOGFONTW*,const TEXTMETRICW*,DWORD,LPARAM data) {
  *reinterpret_cast<bool*>(data)=true;return 0;
}
const std::vector<std::pair<std::string,std::string>>& ReaderFonts() {
  static const auto fonts=[] {
    std::vector<std::pair<std::string,std::string>> result={{"serif","Georgia"},{"sans","Arial"},{"system","Системный (Segoe UI)"}};
    const std::pair<const char*,const wchar_t*> candidates[]={
      {"cambria",L"Cambria"},{"calibri",L"Calibri"},{"times",L"Times New Roman"},
      {"palatino",L"Palatino Linotype"},{"verdana",L"Verdana"},{"trebuchet",L"Trebuchet MS"}};
    HDC dc=GetDC(nullptr);
    if(dc){for(const auto& [id,face]:candidates){LOGFONTW query={};query.lfCharSet=DEFAULT_CHARSET;
      wcsncpy_s(query.lfFaceName,face,_TRUNCATE);bool found=false;
      EnumFontFamiliesExW(dc,&query,FoundReaderFace,reinterpret_cast<LPARAM>(&found),0);
      if(found)result.emplace_back(id,CefString(face).ToString());}
      ReleaseDC(nullptr,dc);}
    return result;
  }();return fonts;
}
bool ReaderFontAvailable(const std::string& font) {
  for(const auto& item:ReaderFonts())if(item.first==font)return true;
  return false;
}
class FunctionTask final : public CefTask {
 public:
  explicit FunctionTask(std::function<void()> function):function_(std::move(function)){}
  void Execute() override {auto function=std::move(function_);function();}
 private:
  std::function<void()> function_;
  IMPLEMENT_REFCOUNTING(FunctionTask);
};
class BookmarkFaviconDownload final : public CefDownloadImageCallback {
 public:
  explicit BookmarkFaviconDownload(std::function<void(std::string)> done):done_(std::move(done)){}
  void OnDownloadImageFinished(const CefString&, int status, CefRefPtr<CefImage> image) override {
    if(status<200||status>=300||!image)return;
    int width=0,height=0;
    auto png=image->GetAsPNG(1.0f,true,width,height);
    if(!png||png->GetSize()>32*1024||width<=0||height<=0||width>64||height>64)return;
    std::string bytes(png->GetSize(),'\0');
    if(png->GetData(bytes.data(),bytes.size(),0)!=bytes.size())return;
    done_("data:image/png;base64,"+CefBase64Encode(bytes.data(),bytes.size()).ToString());
  }
 private:
  std::function<void(std::string)> done_;
  IMPLEMENT_REFCOUNTING(BookmarkFaviconDownload);
};
// Observe the actual lifecycle acknowledgement; never report a rejected freeze as applied.
class LifecycleJob final : public CefDevToolsMessageObserver {
 public:
  explicit LifecycleJob(std::function<void(bool,const std::string&)> done):done_(std::move(done)){}
  void Start(CefRefPtr<CefBrowser> browser,bool frozen){
    browser_=browser;registration_=browser->GetHost()->AddDevToolsMessageObserver(this);
    auto args=CefDictionaryValue::Create();args->SetString("state",frozen?"frozen":"active");
    // CEF may renumber a suggested ID and browser-process commands may reply
    // inline. Buffer replies until ExecuteDevToolsMethod returns its actual ID.
    dispatching_=true;
    message_=browser->GetHost()->ExecuteDevToolsMethod(0,"Page.setWebLifecycleState",args);
    dispatching_=false;
    if(!message_){Finish(false,"Protocol method rejected");return;}
    auto early=early_results_.find(message_);
    if(early!=early_results_.end()){const auto result=early->second;early_results_.clear();Finish(result.first,result.second);return;}
    early_results_.clear();
    CefRefPtr<LifecycleJob> self=this;
    CefPostDelayedTask(TID_UI,new FunctionTask([self]{self->Finish(false,"Protocol acknowledgement timed out");}),5000);
  }
  void OnDevToolsMethodResult(CefRefPtr<CefBrowser>,int id,bool success,const void* result,size_t size) override {
    const std::string error=success||!result?"":std::string(static_cast<const char*>(result),std::min<size_t>(size,2048));
    if(dispatching_){early_results_[id]={success,error};return;}
    if(id==message_)Finish(success,error);
  }
 private:
  void Finish(bool success,const std::string& error){if(!done_)return;auto done=std::move(done_);registration_=nullptr;browser_=nullptr;done(success,error);}
  bool dispatching_=false;std::map<int,std::pair<bool,std::string>> early_results_;
  std::function<void(bool,const std::string&)> done_;CefRefPtr<CefBrowser> browser_;CefRefPtr<CefRegistration> registration_;int message_=0;
  IMPLEMENT_REFCOUNTING(LifecycleJob);
};
// One operation owns its observer and deadline. Chromium's isolated world
// prevents page scripts from replacing Readability, DOM APIs or URL parsing.
class ReaderJob final : public CefDevToolsMessageObserver {
 public:
  ReaderJob(CefRefPtr<BrowserWindow> owner,int id,std::string url,int generation,bool enter,
      std::string script,CefRefPtr<CefMessageRouterBrowserSide::Callback> callback)
      :owner_(owner),id_(id),url_(std::move(url)),generation_(generation),enter_(enter),
       script_(std::move(script)),callback_(callback) {}
  void Start(CefRefPtr<CefBrowser> browser) {
    browser_=browser;registration_=browser->GetHost()->AddDevToolsMessageObserver(this);
    message_=browser->GetHost()->ExecuteDevToolsMethod(0,"Page.getFrameTree",nullptr);
    CefRefPtr<ReaderJob> self=this;
    CefPostDelayedTask(TID_UI,new FunctionTask([self]{self->Finish(nullptr);}),10000);
  }
  void OnDevToolsMethodResult(CefRefPtr<CefBrowser>,int id,bool success,const void* result,size_t size) override {
    if(!callback_||id!=message_)return;
    auto parsed=success?CefParseJSON(std::string(static_cast<const char*>(result),size),JSON_PARSER_RFC):nullptr;
    if(!parsed||parsed->GetType()!=VTYPE_DICTIONARY){Finish(nullptr);return;}
    auto data=parsed->GetDictionary();auto params=CefDictionaryValue::Create();
    if(stage_==0){
      auto tree=data->GetDictionary("frameTree");auto frame=tree?tree->GetDictionary("frame"):nullptr;
      if(!frame||frame->GetString("url")!=url_){Finish(nullptr);return;}
      params->SetString("frameId",frame->GetString("id"));params->SetString("worldName","SonectReader");
      stage_=1;message_=browser_->GetHost()->ExecuteDevToolsMethod(0,"Page.createIsolatedWorld",params);
    }else if(stage_==1){
      if(!data->HasKey("executionContextId")){Finish(nullptr);return;}
      params->SetInt("contextId",data->GetInt("executionContextId"));params->SetString("expression",script_);
      params->SetBool("returnByValue",true);params->SetBool("awaitPromise",false);
      stage_=2;message_=browser_->GetHost()->ExecuteDevToolsMethod(0,"Runtime.evaluate",params);
    }else{
      auto remote=data->GetDictionary("result");auto article=remote?remote->GetDictionary("value"):nullptr;
      Finish(data->HasKey("exceptionDetails")?nullptr:article);
    }
  }
 private:
  void Finish(CefRefPtr<CefDictionaryValue> article) {
    if(!callback_)return;auto callback=callback_;callback_=nullptr;
    owner_->FinishReader(id_,url_,generation_,enter_,article,callback);
    registration_=nullptr;browser_=nullptr;owner_=nullptr;
  }
  CefRefPtr<BrowserWindow> owner_;CefRefPtr<CefBrowser> browser_;CefRefPtr<CefRegistration> registration_;
  int id_,generation_,message_=0,stage_=0;std::string url_,script_;bool enter_;
  CefRefPtr<CefMessageRouterBrowserSide::Callback> callback_;
  IMPLEMENT_REFCOUNTING(ReaderJob);
};
class SiteStorageJob final : public CefDevToolsMessageObserver {
 public:
  explicit SiteStorageJob(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback):callback_(callback) {}
  void Start(CefRefPtr<CefBrowser> browser,const std::string& origin) {
    registration_=browser->GetHost()->AddDevToolsMessageObserver(this);
    auto params=CefDictionaryValue::Create();params->SetString("origin",origin);
    params->SetString("storageTypes","local_storage,indexeddb,cache_storage,service_workers");
    message_=browser->GetHost()->ExecuteDevToolsMethod(0,"Storage.clearDataForOrigin",params);
    CefRefPtr<SiteStorageJob> self=this;
    CefPostDelayedTask(TID_UI,new FunctionTask([self]{self->Finish(false);}),10000);
  }
  void OnDevToolsMethodResult(CefRefPtr<CefBrowser>,int id,bool success,const void*,size_t) override {
    if(id==message_)Finish(success);
  }
 private:
  void Finish(bool success){if(!callback_)return;auto cb=callback_;callback_=nullptr;
    if(success)cb->Success("{\"cleared\":true,\"cookiesRetained\":true}");else cb->Failure(500,"Не удалось подтвердить очистку хранилищ сайта");
    registration_=nullptr;}
  int message_=0;CefRefPtr<CefRegistration> registration_;
  CefRefPtr<CefMessageRouterBrowserSide::Callback> callback_;
  IMPLEMENT_REFCOUNTING(SiteStorageJob);
};
// Requests without a browser/frame (notably Service Worker network traffic)
// still traverse a profile-owned hook. Never consult mutable tab/UI state on IO.
class WorkerResourceHandler final : public CefResourceRequestHandler {
 public:
  WorkerResourceHandler(std::shared_ptr<SitePolicy> policy,std::string source)
    :policy_(std::move(policy)),source_(std::move(source)){}
  ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser>,CefRefPtr<CefFrame>,
      CefRefPtr<CefRequest> request,CefRefPtr<CefCallback>) override {
    CEF_REQUIRE_IO_THREAD();
    if(!policy_||!policy_->Blocking(source_)||WebOrigin(source_).empty()||WebOrigin(request->GetURL()).empty())return RV_CONTINUE;
    return MatchAdBlock(request->GetURL(),source_,request->GetResourceType(),request->GetMethod())?RV_CANCEL:RV_CONTINUE;
  }
 private:
  std::shared_ptr<SitePolicy> policy_;std::string source_;
  IMPLEMENT_REFCOUNTING(WorkerResourceHandler);
};
class ProfileContextHandler final : public CefRequestContextHandler {
 public:
  ProfileContextHandler(CefRefPtr<BrowserWindow> owner,std::shared_ptr<SitePolicy> policy)
      :owner_(owner),policy_(std::move(policy)){}
  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser> browser,
      CefRefPtr<CefFrame>,CefRefPtr<CefRequest>,bool navigation,bool download,
      const CefString& initiator,bool&) override {
    CEF_REQUIRE_IO_THREAD();
    if(browser||navigation||download||WebOrigin(initiator).empty())return nullptr;
    return new WorkerResourceHandler(policy_,initiator);
  }
  void OnRequestContextInitialized(CefRefPtr<CefRequestContext> context) override {
    CEF_REQUIRE_UI_THREAD();
    // Release the one-shot owner reference to avoid a profile/context cycle.
    auto owner = owner_;
    owner_ = nullptr;
    if (owner) owner->RequestContextInitialized(context);
  }
 private:
  CefRefPtr<BrowserWindow> owner_;
  std::shared_ptr<SitePolicy> policy_;
  IMPLEMENT_REFCOUNTING(ProfileContextHandler);
};

class CookieFlushCompletion final : public CefCompletionCallback {
 public:
  explicit CookieFlushCompletion(CefRefPtr<BrowserWindow> owner) : owner_(owner) {}
  void OnComplete() override { owner_->CookieStoreFlushed(); }
 private:
  CefRefPtr<BrowserWindow> owner_;
  IMPLEMENT_REFCOUNTING(CookieFlushCompletion);
};

// Images are fetched with the source tab's request context, never the shell's
// persistent context (especially when reading an incognito article).
class ReaderImageClient final : public CefURLRequestClient {
 public:
  explicit ReaderImageClient(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback):callback_(callback) {}
  void Timeout(CefRefPtr<CefURLRequest> request){if(callback_){request->Cancel();Fail();}}
  void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
    if(!callback_)return;auto response=request->GetResponse();
    const std::string type=response?response->GetMimeType().ToString():"";
    if(request->GetRequestStatus()!=UR_SUCCESS||!response||response->GetStatus()!=200||body_.empty()||
       (type!="image/png"&&type!="image/jpeg"&&type!="image/webp"&&type!="image/gif"&&type!="image/avif")){Fail();return;}
    auto value=CefValue::Create();value->SetString("data:"+type+";base64,"+CefBase64Encode(body_.data(),body_.size()).ToString());
    auto callback=callback_;callback_=nullptr;body_.clear();callback->Success(CefWriteJSON(value,JSON_WRITER_DEFAULT));
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>,int64_t,int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest> request,int64_t current,int64_t total) override {
    if(current>4*1024*1024||total>4*1024*1024){request->Cancel();Fail();}
  }
  void OnDownloadData(CefRefPtr<CefURLRequest> request,const void* data,size_t size) override {
    if(body_.size()+size>4*1024*1024){request->Cancel();Fail();return;}
    body_.append(static_cast<const char*>(data),size);
  }
  bool GetAuthCredentials(bool,const CefString&,int,const CefString&,const CefString&,CefRefPtr<CefAuthCallback>) override {return false;}
 private:
  void Fail(){if(!callback_)return;auto callback=callback_;callback_=nullptr;body_.clear();callback->Failure(422,"Изображение недоступно или превышает 4 МБ");}
  CefRefPtr<CefMessageRouterBrowserSide::Callback> callback_;std::string body_;
  IMPLEMENT_REFCOUNTING(ReaderImageClient);
};

class SuggestClient final : public CefURLRequestClient {
 public:
  SuggestClient(CefRefPtr<CefListValue> local, CefRefPtr<CefMessageRouterBrowserSide::Callback> reply)
      : rows_(local), reply_(reply) {}
  void ReplyNow() {
    if (!reply_) return;
    auto value = CefValue::Create(); value->SetList(rows_);
    reply_->Success(CefWriteJSON(value, JSON_WRITER_DEFAULT));
    reply_ = nullptr;
  }
  void OnRequestComplete(CefRefPtr<CefURLRequest>) override {
    if (!reply_) return;
    auto data = CefParseJSON(body_, JSON_PARSER_RFC);
    if (data && data->GetType() == VTYPE_LIST) {
      auto list = data->GetList();
      if (list->GetSize() > 1 && list->GetType(1) == VTYPE_LIST) {
        auto suggestions = list->GetList(1);
        for (size_t i = 0; i < suggestions->GetSize() && rows_->GetSize() < 9; ++i) {
          if (suggestions->GetType(i) != VTYPE_STRING) continue;
          const std::string text = suggestions->GetString(i);
          auto row = CefDictionaryValue::Create(); row->SetString("source", "search");
          row->SetString("title", text); row->SetString("query", text);
          rows_->SetDictionary(rows_->GetSize(), row);
        }
      }
    }
    ReplyNow();
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadData(CefRefPtr<CefURLRequest>, const void* data, size_t size) override {
    if (body_.size() + size <= 131072) body_.append(static_cast<const char*>(data), size);
  }
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&, CefRefPtr<CefAuthCallback>) override { return false; }
 private:
  std::string body_;
  CefRefPtr<CefListValue> rows_;
  CefRefPtr<CefMessageRouterBrowserSide::Callback> reply_;
  IMPLEMENT_REFCOUNTING(SuggestClient);
};
class SuggestTimeout final : public CefTask {
 public:
  explicit SuggestTimeout(CefRefPtr<SuggestClient> client) : client_(client) {}
  void Execute() override { client_->ReplyNow(); }
 private:
  CefRefPtr<SuggestClient> client_;
  IMPLEMENT_REFCOUNTING(SuggestTimeout);
};
// Native blur is explicit instead of the system acrylic's opaque fallback.
struct AccentPolicy { int state; int flags; DWORD tint; int animation; };
struct CompositionData { int attribute; void* data; SIZE_T size; };
using SetComposition = BOOL(WINAPI*)(HWND, CompositionData*);
int ResizeHit(HWND parent, POINT p) {
  RECT r={};GetWindowRect(parent,&r);
  const int edge=std::max(4,static_cast<int>(GetDpiForWindow(parent)*6/96));
  const bool l=p.x<r.left+edge, rr=p.x>=r.right-edge;
  const bool t=p.y<r.top+edge,b=p.y>=r.bottom-edge;
  if(t&&l)return HTTOPLEFT;if(t&&rr)return HTTOPRIGHT;
  if(b&&l)return HTBOTTOMLEFT;if(b&&rr)return HTBOTTOMRIGHT;
  return l?HTLEFT:rr?HTRIGHT:t?HTTOP:HTBOTTOM;
}
LRESULT CALLBACK ResizeProc(HWND window,UINT message,WPARAM wp,LPARAM lp){
  HWND parent=GetParent(window);POINT p={};GetCursorPos(&p);
  const int hit=ResizeHit(parent,p);
  if(message==WM_SETCURSOR){
    const auto cursor=(hit==HTLEFT||hit==HTRIGHT)?IDC_SIZEWE:(hit==HTTOP||hit==HTBOTTOM)?IDC_SIZENS:
      (hit==HTTOPLEFT||hit==HTBOTTOMRIGHT)?IDC_SIZENWSE:IDC_SIZENESW;
    SetCursor(LoadCursor(nullptr,cursor));return TRUE;
  }
  if(message==WM_LBUTTONDOWN){ReleaseCapture();SendMessageW(parent,WM_NCLBUTTONDOWN,hit,MAKELPARAM(p.x,p.y));return 0;}
  return DefWindowProcW(window,message,wp,lp);
}
constexpr wchar_t kWindowClass[] = L"SonectBrowserWindow";

std::string ExecutableDirectory() {
  wchar_t path[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  return CefString(std::filesystem::path(path).parent_path().wstring()).ToString();
}

std::filesystem::path UserDataDirectory() {
  const auto directory = DataRoot();
  std::filesystem::create_directories(directory);
  return directory;
}

std::string FileUrl(std::filesystem::path path) {
  std::string value = CefString(std::filesystem::absolute(path).wstring()).ToString();
  std::replace(value.begin(), value.end(), '\\', '/');
  std::string encoded;
  const char* hex="0123456789ABCDEF";
  for(unsigned char c:value){
    if((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='/'||c==':'||c=='-'||c=='_'||c=='.'||c=='~')encoded+=static_cast<char>(c);
    else {encoded+='%';encoded+=hex[c>>4];encoded+=hex[c&15];}
  }
  CefURLParts parts;const std::string url="file:///"+encoded;
  return CefParseURL(url,parts)?CefString(&parts.spec).ToString():url;
}

CefRefPtr<CefValue> Wrap(CefRefPtr<CefDictionaryValue> dictionary) {
  auto value = CefValue::Create();
  value->SetDictionary(dictionary);
  return value;
}

CefRefPtr<CefValue> Wrap(CefRefPtr<CefListValue> list) {
  auto value = CefValue::Create();
  value->SetList(list);
  return value;
}

CefRefPtr<CefValue> EmptyValue() {
  auto value = CefValue::Create();
  value->SetNull();
  return value;
}

bool IsWindowsDarkMode() {
  DWORD value = 1;
  DWORD size = sizeof(value);
  RegGetValueW(HKEY_CURRENT_USER,
               L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
               L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size);
  return value == 0;
}
}

bool IsReaderFontSupported(const std::string& font) {return ReaderFontAvailable(font);}
CefRefPtr<CefListValue> ReaderFontChoices() {
  auto fonts=CefListValue::Create();
  for(const auto& [id,label]:ReaderFonts()){auto item=CefDictionaryValue::Create();
    item->SetString("id",id);item->SetString("label",label);fonts->SetDictionary(fonts->GetSize(),item);}
  return fonts;
}

BrowserWindow::BrowserWindow()
    : settings_(CefDictionaryValue::Create()),
      vpn_settings_(CefDictionaryValue::Create()),
      bookmarks_(CefListValue::Create()), downloads_(CefListValue::Create()) {
  WSADATA winsock = {};
  WSAStartup(MAKEWORD(2, 2), &winsock);
  settings_->SetBool("saveHistory", true);
  settings_->SetBool("historyGroupDays", true);
  settings_->SetString("historyDefaultFilter", "all");
  settings_->SetString("layout", "compact");
  settings_->SetString("theme", "system");
  settings_->SetString("language", "ru");
  settings_->SetString("translationTarget", "ru");
  settings_->SetBool("mattePanel", false);
  settings_->SetString("searchEngine", "google");
  settings_->SetString("addressOpenMode", "current");
  settings_->SetString("addressPosition", "center");
  settings_->SetString("extensionsPosition", "left");
  settings_->SetBool("vpnToolbarVisible", true);
  settings_->SetBool("showSidebar", true);
  settings_->SetBool("showHome", true);
  settings_->SetString("performanceMode", "balanced");
  settings_->SetBool("freezeBackgroundTabs", false);
  settings_->SetBool("memorySaver", true);
  settings_->SetString("backgroundTabTimeout", "300");
  settings_->SetString("performanceExclusions", "");
  settings_->SetBool("showBack", true);
  settings_->SetBool("showFavorites", true);
  settings_->SetBool("showNewTab", true);
  settings_->SetBool("showDownloads", true);
  settings_->SetString("downloadsMode", "dynamic");
  settings_->SetString("startupMode", "sonect");
  settings_->SetString("startupUrl", "");
  settings_->SetString("newTabMode", "sonect");
  settings_->SetString("newTabUrl", "");
  settings_->SetString("homeMode", "sonect");
  settings_->SetString("homeUrl", "");
  for (const auto* key : {"homeShowLogo", "homeShowSearch", "homeShowWeather", "homeShowShortcuts", "homeShowBackground"})
    settings_->SetBool(key, true);
  settings_->SetString("homeWeatherCity", "");
  settings_->SetString("homeProvider", "google");
  settings_->SetString("homeWeatherMode", "automatic");
  settings_->SetString("homeWeatherUnits", "celsius");
  settings_->SetBool("videoTranslationEnabled",true);
  settings_->SetList("homeFavoriteIds", CefListValue::Create());
  settings_->SetList("homeShortcuts", CefListValue::Create());
  settings_->SetString("startPageMode", "blank");
  settings_->SetString("startPageUrl", "");
  settings_->SetBool("openStartPageAfterLastTab", false);
  settings_->SetBool("askDownloadLocation", true);
  settings_->SetString("downloadPath", "");
  settings_->SetString("updateChannel", "stable");
  settings_->SetBool("automaticUpdates", true);
  vpn_settings_->SetString("protocol", "vless");
  vpn_settings_->SetString("link", "");
  vpn_settings_->SetString("address", "");
  vpn_settings_->SetString("region", "");
  vpn_settings_->SetString("lastProfileId", "");
  vpn_settings_->SetString("directDomains", "");
  settings_->SetString("bookmarksBarMode", "newTab");
  settings_->SetString("bookmarksBarPosition", "above");
  settings_->SetBool("bookmarksIconsOnly", false);
  LoadSettings();
  {std::string error;NormalizeVpnProfiles(vpn_settings_,error);}
  initial_settings_ = settings_->Copy(false);
  initial_settings_->Remove("onboarding");
  std::ifstream marks(UserDataDirectory() / L"bookmarks.json", std::ios::binary);
  std::stringstream data; data << marks.rdbuf();
  auto saved = CefParseJSON(data.str(), JSON_PARSER_RFC);
  if (saved && saved->GetType() == VTYPE_LIST) bookmarks_ = saved->GetList()->Copy();
}

void BrowserWindow::LoadSettings() {
  std::ifstream file(UserDataDirectory() / L"settings.json", std::ios::binary);
  if (!file) { settings_->SetBool("matteDefaultV15", true); return; }
  std::stringstream buffer; buffer << file.rdbuf();
  auto parsed = CefParseJSON(buffer.str(), JSON_PARSER_RFC);
  if (!parsed || parsed->GetType() != VTYPE_DICTIONARY) return;
  auto root = parsed->GetDictionary();
  if (auto saved = root->GetDictionary("settings")) {
    if (!saved->HasKey("startupMode") && saved->HasKey("startPageMode")) {
      settings_->SetString("startupMode", saved->GetString("startPageMode"));
      settings_->SetString("startupUrl", saved->GetString("startPageUrl"));
    }
    if(saved->HasKey("homeWeatherCity")&&!saved->HasKey("homeWeatherMode")&&!saved->GetString("homeWeatherCity").empty())settings_->SetString("homeWeatherMode","configured");
    CefDictionaryValue::KeyList keys; saved->GetKeys(keys);
    for (const auto& key : keys) settings_->SetValue(key, saved->GetValue(key)->Copy());
  }
  if (auto saved = root->GetDictionary("vpn")) vpn_settings_ = saved->Copy(false);
  if (settings_->GetString("bookmarksBarPosition") == "below")
    settings_->SetString("bookmarksBarPosition", "above");
  if (settings_->GetString("bookmarksBarMode") == "never") {
    settings_->SetString("bookmarksBarPosition", "hidden");
    settings_->SetString("bookmarksBarMode", "always");
  } else if (settings_->GetString("bookmarksBarMode") == "auto") {
    settings_->SetString("bookmarksBarMode", "always");
  }
  settings_->SetBool("mattePanel", false);
}

bool BrowserWindow::SaveSettings() const {
  auto root = CefDictionaryValue::Create();
  root->SetDictionary("settings", settings_->Copy(false));
  root->SetDictionary("vpn", vpn_settings_->Copy(false));
  const auto profile = std::find_if(profiles_.begin(), profiles_.end(),
      [this](const Profile& p){return p.id==active_profile_id_;});
  if(profile!=profiles_.end()) {
    if(!WriteJson(ProfileRoot(profile->id)/L"soulu-settings.json",Wrap(settings_)))return false;
    // VPN remains owned by the legacy global file. Preserve its settings
    // migration template rather than copying the active profile into it.
    auto legacy=ReadJson(UserDataDirectory()/L"settings.json");
    if(legacy&&legacy->GetType()==VTYPE_DICTIONARY)
      root=legacy->GetDictionary()->Copy(false);
    else if(initial_settings_)
      root->SetDictionary("settings",initial_settings_->Copy(false));
    root->SetDictionary("vpn",vpn_settings_->Copy(false));
  }
  return WriteJson(UserDataDirectory()/L"settings.json",Wrap(root));
}

void BrowserWindow::LoadProfileSettings() {
  settings_=initial_settings_->Copy(false);
  auto saved=ReadJson(ProfileRoot(active_profile_id_)/L"soulu-settings.json");
  if(saved&&saved->GetType()==VTYPE_DICTIONARY){
    if (!saved->GetDictionary()->HasKey("startupMode") && saved->GetDictionary()->HasKey("startPageMode")) {
      settings_->SetString("startupMode", saved->GetDictionary()->GetString("startPageMode"));
      settings_->SetString("startupUrl", saved->GetDictionary()->GetString("startPageUrl"));
    }
    CefDictionaryValue::KeyList keys;saved->GetDictionary()->GetKeys(keys);
    for(const auto& key:keys)settings_->SetValue(key,saved->GetDictionary()->GetValue(key)->Copy());
  }
  for (const auto* key : {"startupMode", "newTabMode", "homeMode", "startPageMode"}) {
    if (settings_->GetString(key) == "soulu") settings_->SetString(key, "sonect");
  }
  settings_->SetBool("mattePanel", false);
  if (settings_->GetString("layout") == "classic") settings_->SetString("layout", "adaptive");
  MigrateHomePreferences(saved&&saved->GetType()==VTYPE_DICTIONARY?saved->GetDictionary():nullptr);
  SaveSettings();ApplyWindowAppearance();ApplyContentTheme();
}

bool BrowserWindow::MenuDark() const {
  const auto theme=EffectiveSettings()->GetString("theme").ToString();
  return theme=="dark"||(theme=="system"&&IsWindowsDarkMode());
}
bool BrowserWindow::MenuEnglish() const {return EffectiveSettings()->GetString("language")=="en";}

void BrowserWindow::Create() {
  CEF_REQUIRE_UI_THREAD();
  CefRefPtr<BrowserWindow> window = new BrowserWindow();
  current_=window.get();
  if (window->CreateNativeWindow()) window->CreateShellBrowser();
}

bool BrowserWindow::CreateNativeWindow() {
  WNDCLASSEXW wc = {sizeof(wc)};
  wc.style = 0;
  wc.lpfnWndProc = WindowProc;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hIcon = static_cast<HICON>(LoadImageW(wc.hInstance,
      MAKEINTRESOURCEW(IDI_SONECT), IMAGE_ICON,
      GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
  wc.hIconSm = static_cast<HICON>(LoadImageW(wc.hInstance,
      MAKEINTRESOURCEW(IDI_SONECT), IMAGE_ICON,
      GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));
  // A permanent white class brush shows through translucent CEF pixels even
  // after switching to dark mode. Paint the exposed native surface per theme.
  wc.hbrBackground = nullptr;
  wc.lpszClassName = kWindowClass;
  RegisterClassExW(&wc);

  RECT work = {};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const int width = std::min(1280L, work.right - work.left - 80L);
  const int height = std::min(820L, work.bottom - work.top - 60L);
  int x = work.left + (work.right - work.left - width) / 2;
  int y = work.top + (work.bottom - work.top - height) / 2;
  int restored_width=width,restored_height=height;
  if(windows_.empty())if(auto saved=ReadJson(UserDataDirectory()/L"window-placement.json");saved&&saved->GetType()==VTYPE_DICTIONARY){
    auto p=saved->GetDictionary();RECT rect={p->GetInt("left"),p->GetInt("top"),p->GetInt("right"),p->GetInt("bottom")};
    const int w=rect.right-rect.left,h=rect.bottom-rect.top;
    if(w>=480&&h>=320&&w<=32768&&h<=32768&&std::abs(rect.left)<100000&&std::abs(rect.top)<100000){
      MONITORINFO monitor={sizeof(monitor)};
      if(GetMonitorInfoW(MonitorFromRect(&rect,MONITOR_DEFAULTTONEAREST),&monitor)){
        restored_width=std::min(w,static_cast<int>(monitor.rcWork.right-monitor.rcWork.left));
        restored_height=std::min(h,static_cast<int>(monitor.rcWork.bottom-monitor.rcWork.top));
        x=std::clamp(static_cast<int>(rect.left),static_cast<int>(monitor.rcWork.left),static_cast<int>(monitor.rcWork.right)-restored_width);
        y=std::clamp(static_cast<int>(rect.top),static_cast<int>(monitor.rcWork.top),static_cast<int>(monitor.rcWork.bottom)-restored_height);
        restored_show_=p->GetBool("maximized")?SW_SHOWMAXIMIZED:SW_SHOWNORMAL;
      }
    }
  }
  hwnd_ = CreateWindowExW(0, kWindowClass, L"Sonect",
                          WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_CLIPCHILDREN |
                              WS_MAXIMIZEBOX | WS_SYSMENU,
                          x, y, restored_width, restored_height, nullptr, nullptr, wc.hInstance, this);
  if (!hwnd_) return false;
  windows_.push_back(this);

  WNDCLASSEXW edgeClass={sizeof(edgeClass)};
  edgeClass.lpfnWndProc=ResizeProc;edgeClass.hInstance=wc.hInstance;
  edgeClass.hbrBackground=static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  edgeClass.lpszClassName=L"SonectResizeHitArea";RegisterClassExW(&edgeClass);
  resize_border_=CreateWindowExW(WS_EX_LAYERED,edgeClass.lpszClassName,L"",WS_CHILD,
    0,0,width,height,hwnd_,nullptr,wc.hInstance,nullptr);
  // Alpha 1 keeps mouse hit testing enabled with no visible reserved frame.
  SetLayeredWindowAttributes(resize_border_,0,1,LWA_ALPHA);
  ApplyWindowAppearance();

  // Composition and both browser hosts are prepared while the window is
  // hidden. ShowWhenReady exposes the first composed shell/content layout.
  return true;
}

void BrowserWindow::CreateShellBrowser() {
  CefWindowInfo info;
  surface_ = new ShellSurface(hwnd_);
  Layout();
  info.SetAsWindowless(surface_->hwnd());
  info.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
  CefBrowserSettings settings;
  settings.background_color = CefColorSetARGB(0, 0, 0, 0);
  settings.windowless_frame_rate = motion::kShellIdleFrameRate;
  const auto url = FileUrl(std::filesystem::u8path(ExecutableDirectory()) / "ui" / "index.html");
  CefBrowserHost::CreateBrowser(info, new BrowserClient(this, BrowserRole::kShell),
                                url, settings, nullptr, nullptr);
}

void BrowserWindow::InitializeProfiles() {
  if (!profiles_.empty()) return;
  const auto file_path = UserDataDirectory() / L"profiles.json";
  std::ifstream file(file_path, std::ios::binary);
  if (file) {
    std::stringstream buffer;
    buffer << file.rdbuf();
    auto parsed = CefParseJSON(buffer.str(), JSON_PARSER_RFC);
    if (parsed && parsed->GetType() == VTYPE_LIST) {
      auto list = parsed->GetList();
      for (size_t i = 0; i < list->GetSize(); ++i) {
        auto profile = list->GetDictionary(i);
        if (profile)
          CreateProfile(profile->GetString("name"),
                        profile->GetString("id"), true);
      }
    }
  }
  if (profiles_.empty()) CreateProfile("Личный", "personal");
  active_profile_id_ = profiles_.front().id;
  LoadProfileSettings();
}

void BrowserWindow::CreateProfile(const std::string& name,
                                  const std::string& requested_id, bool existing, bool save_catalog) {
  std::string id = requested_id.empty()
      ? (profiles_.empty() ? "personal" : "profile-" + RandomId())
      : requested_id;
  if(!ValidProfileId(id) || std::any_of(profiles_.begin(),profiles_.end(),
       [&id](const Profile& p){return p.id==id;}))return;
  CefRequestContextSettings context_settings;
  auto profile_path = ProfileRoot(id);
  // Decide before CEF creates any cache files. Old profiles and legacy installs
  // never acquire a first-run prompt merely by upgrading.
  std::error_code probe;
  existing = existing || std::filesystem::exists(profile_path, probe) ||
      (id == "personal" && (std::filesystem::exists(UserDataDirectory()/L"settings.json", probe) ||
       std::filesystem::exists(UserDataDirectory()/L"bookmarks.json", probe)));
  // CEF's Windows context registry compares path strings. Match Chromium's
  // native initial-profile path so a restored last-used profile reuses its
  // context instead of opening the same databases a second time.
  profile_path.make_preferred();
  std::filesystem::create_directories(profile_path);
  CefString(&context_settings.cache_path) = profile_path.wstring();
  context_settings.persist_session_cookies = 1;

  Profile profile;
  profile.id = id;
  profile.name = name.empty() ? "Профиль" : name;
  policies_[id]=std::make_shared<SitePolicy>(id);
  profile.context = CefRequestContext::CreateContext(
      context_settings, new ProfileContextHandler(this,policies_[id]));
  profiles_.push_back(profile);
  auto saved=ReadJson(profile_path/L"soulu-settings.json");
  auto config=saved&&saved->GetType()==VTYPE_DICTIONARY?saved->GetDictionary()->Copy(false):initial_settings_->Copy(false);
  config->SetBool("mattePanel", false);
  if(existing&&(!saved||saved->GetType()!=VTYPE_DICTIONARY)&&config->GetList("homeShortcuts")&&config->GetList("homeShortcuts")->GetSize())config->Remove("homeFavoriteIds");
  if(!existing){
    // New profiles keep independent page intents after root legacy migration.
    for(const auto* key:{"startupMode","newTabMode","homeMode"})config->SetString(key,"sonect");
    for(const auto* key:{"startupUrl","newTabUrl","homeUrl","startPageUrl"})config->SetString(key,"");
    config->SetString("startPageMode","sonect");
    config->SetString("homeProvider","google");config->SetList("homeFavoriteIds",CefListValue::Create());config->SetList("homeShortcuts",CefListValue::Create());config->SetString("homeWeatherCity","");config->SetString("homeWeatherMode","automatic");
  }
  if(!config->GetDictionary("onboarding")) {
    auto flow=CefDictionaryValue::Create();flow->SetString("status",existing?"skipped":"not_started");
    flow->SetInt("step",1);config->SetDictionary("onboarding",flow);
    WriteJson(profile_path/L"soulu-settings.json",Wrap(config));
  }
  if(save_catalog)SaveProfiles();
}

void BrowserWindow::SaveProfiles() const {
  auto list = CefListValue::Create();
  for (size_t i = 0; i < profiles_.size(); ++i) {
    auto row = CefDictionaryValue::Create();
    row->SetString("id", profiles_[i].id);
    row->SetString("name", profiles_[i].name);
    list->SetDictionary(i, row);
  }
  auto value = CefValue::Create();
  value->SetList(list);
  std::ofstream file(UserDataDirectory() / L"profiles.json",
                     std::ios::binary | std::ios::trunc);
  file << CefWriteJSON(value, JSON_WRITER_DEFAULT);
}

BrowserWindow::Profile* BrowserWindow::ActiveProfile() {
  auto it = std::find_if(profiles_.begin(), profiles_.end(),
      [this](const Profile& profile) { return profile.id == active_profile_id_; });
  return it == profiles_.end() ? nullptr : &*it;
}

CefRefPtr<CefRequestContext> BrowserWindow::ContextForNewTab(bool incognito) {
  if (incognito) {
    if (!incognito_context_) {
      CefRequestContextSettings context_settings;
      auto private_policy=std::make_shared<SitePolicy>("__incognito__");
      auto normal=policies_[active_profile_id_];
      if(normal)private_policy->Replace(normal->Snapshot());
      policies_["__incognito__"]=private_policy;
      incognito_context_ = CefRequestContext::CreateContext(
          context_settings, new ProfileContextHandler(this,private_policy));
    }
    return incognito_context_;
  }
  if (auto* profile = ActiveProfile()) return profile->context;
  return CefRequestContext::GetGlobalContext();
}

void BrowserWindow::ApplyProxy(CefRefPtr<CefRequestContext> context) {
  if (!context) return;
  auto proxy = CefDictionaryValue::Create();
  // With Sonect's tunnel off, respect the user's existing system network route.
  // Forcing direct bypasses a configured Windows proxy and breaks reachable sites.
  proxy->SetString("mode", vpn_enabled_ ? "fixed_servers" : "system");
  if (vpn_enabled_) {
    proxy->SetString("server", "socks5://127.0.0.1:17890");
    proxy->SetString("bypass_list", VpnBypassList(vpn_settings_));
  }
  auto value = CefValue::Create();
  value->SetDictionary(proxy);
  CefString error;
  context->SetPreference("proxy", value, error);
}

void BrowserWindow::RequestContextInitialized(CefRefPtr<CefRequestContext> context) {
  CEF_REQUIRE_UI_THREAD();
  ApplyProxy(context);
  const auto theme=EffectiveSettings()->GetString("theme").ToString();
  context->SetChromeColorScheme(theme=="dark"?CEF_COLOR_VARIANT_DARK:theme=="light"?CEF_COLOR_VARIANT_LIGHT:CEF_COLOR_VARIANT_SYSTEM,0);
}

bool BrowserWindow::IsTrustedUi(const std::string& url) const {
  const auto ui=std::filesystem::u8path(ExecutableDirectory())/"ui";
  return url==FileUrl(ui/"index.html") || IsSettingsUrl(url);
}
bool BrowserWindow::IsIncognitoTab(int id) {auto* tab=FindTab(id);return tab&&tab->incognito;}
std::shared_ptr<SitePolicy> BrowserWindow::PolicyForTab(int id) {
  auto* tab=FindTab(id);if(!tab)return nullptr;
  auto profile=tab->incognito?"__incognito__":tab->profile_id;
  auto& policy=policies_[profile];
  if(!policy)policy=std::make_shared<SitePolicy>(profile);
  return policy;
}
void BrowserWindow::RequestSitePermissions(int id,const std::string& input,
    const std::vector<std::string>& permissions,std::function<void(bool)> done,uint64_t cef_request) {
  CEF_REQUIRE_UI_THREAD();
  auto* tab=FindTab(id);auto policy=PolicyForTab(id);const auto origin=input=="soulu://home"&&tab&&tab->browser&&IsHomeUi(tab->browser->GetMainFrame()->GetURL())?input:WebOrigin(input);
  if(!tab||!policy||origin.empty()||permissions.empty()||closing_){done(false);return;}
  bool ask=false;
  for(const auto& name:permissions){int rule=policy->Rule(origin,name);
    if(rule==2){done(false);return;}if(rule==1)ask=true;}
  if(!ask){done(true);return;}
  // A saved grant also applies in background tabs. Only new consent requires
  // the requesting tab to be active; never show it over another document.
  if(id!=active_tab_id_){done(false);return;}
  if(permission_requests_.size()>=8){done(false);return;}
  permission_requests_.push_back({next_permission_id_++,id,tab->document_generation,
      cef_request,tab->url,origin,permissions,std::move(done)});
  Layout();EmitState();
}
void BrowserWindow::CancelSitePermissions(int id,uint64_t cef_request,bool notify) {
  std::vector<PermissionRequest> cancelled;
  for(auto it=permission_requests_.begin();it!=permission_requests_.end();){
    if((!id||it->tab_id==id)&&(!cef_request||it->cef_request==cef_request)){
      cancelled.push_back(std::move(*it));it=permission_requests_.erase(it);
    }else ++it;
  }
  for(auto& request:cancelled)if(notify)request.done(false);
  if(!cancelled.empty()){Layout();EmitState();}
}
void BrowserWindow::RefreshSitePermissions() {
  std::vector<std::pair<PermissionRequest,bool>> completed;
  for(auto it=permission_requests_.begin();it!=permission_requests_.end();){
    auto* tab=FindTab(it->tab_id);auto policy=PolicyForTab(it->tab_id);
    bool valid=tab&&policy&&tab->id==active_tab_id_&&tab->url==it->url&&
      tab->document_generation==it->generation;
    bool ask=false,blocked=!valid;
    if(valid)for(const auto& name:it->permissions){int value=policy->Rule(it->origin,name);
      ask|=value==1;blocked|=value==2;}
    if(blocked||!ask){completed.emplace_back(std::move(*it),!blocked);
      it=permission_requests_.erase(it);}else ++it;
  }
  // Remove entries before invoking CEF; completion can synchronously dismiss a prompt.
  for(auto& [request,allowed]:completed)request.done(allowed);
}
bool BrowserWindow::AllowSite(int id,const std::string& origin,const std::string& permission) {
  auto policy=PolicyForTab(id);if(!policy||WebOrigin(origin).empty())return false;
  const int rule=policy->Rule(origin,permission);
  if(rule==1){
    // CEF's synchronous popup gate cannot keep the opener alive while awaiting UI.
    // Save the choice for the site's next attempt; do not manufacture a new window.
    RequestSitePermissions(id,origin,{permission},[](bool){});
  }
  return rule==0;
}
void BrowserWindow::ApplySiteSound() {
  for(auto& tab:tabs_)if(tab.browser){auto policy=PolicyForTab(tab.id);
    SyncSitePolicy(tab.id,tab.url);
    // Chrome's content-setting observer can change WebContents mute state.
    // Apply the explicit tab choice after synchronizing the site's rules.
    tab.browser->GetHost()->SetAudioMuted(tab.muted||(policy&&policy->Rule(tab.url,"sound")==2));
    auto client=static_cast<BrowserClient*>(tab.browser->GetHost()->GetClient().get());
    if(client)client->RefreshAdBlock(tab.browser);}
}
void BrowserWindow::SyncSitePolicy(int id,const std::string& url) {
  auto* tab=FindTab(id);auto policy=PolicyForTab(id);
  if(!tab||!tab->browser||!policy||WebOrigin(url).empty())return;
  auto context=tab->browser->GetHost()->GetRequestContext();
  const std::pair<const char*,cef_content_setting_types_t> types[]={
    {"geolocation",CEF_CONTENT_SETTING_TYPE_GEOLOCATION},
    {"camera",CEF_CONTENT_SETTING_TYPE_MEDIASTREAM_CAMERA},
    {"microphone",CEF_CONTENT_SETTING_TYPE_MEDIASTREAM_MIC},
    {"notifications",CEF_CONTENT_SETTING_TYPE_NOTIFICATIONS},
    {"downloads",CEF_CONTENT_SETTING_TYPE_AUTOMATIC_DOWNLOADS},
    {"sound",CEF_CONTENT_SETTING_TYPE_SOUND}};
  for(const auto& [name,type]:types){int rule=policy->Rule(url,name);
    auto value=rule==0?CEF_CONTENT_SETTING_VALUE_ALLOW:rule==2?CEF_CONTENT_SETTING_VALUE_BLOCK:CEF_CONTENT_SETTING_VALUE_ASK;
    if(std::string(name)=="sound"&&rule==1)value=CEF_CONTENT_SETTING_VALUE_ALLOW;
    // Rewriting an unchanged SOUND rule makes Chrome reapply its site-wide
    // mute decision, which would erase the independent tab mute choice.
    if(std::string(name)!="sound"||context->GetContentSetting(WebOrigin(url),WebOrigin(url),type)!=value)
      context->SetContentSetting(WebOrigin(url),WebOrigin(url),type,value);
  }
  // Chromium 154 stores approximate/precise geolocation as a website-setting
  // dictionary. The legacy integer setting alone leaves permission at Ask.
  // Schema: chromium/components/content_settings/core/browser/
  // geolocation_setting_delegate.cc (approved Chromium 154.0.8037.58).
  const int geo_rule=policy->Rule(url,"geolocation");
  const int geo_value=geo_rule==0?1:geo_rule==2?2:3;
  auto geo=CefDictionaryValue::Create();
  geo->SetInt("approximate",geo_value);geo->SetInt("precise",geo_value);
  context->SetWebsiteSetting(WebOrigin(url),WebOrigin(url),
      CEF_CONTENT_SETTING_TYPE_GEOLOCATION_WITH_OPTIONS,Wrap(geo));
  // Native popup gating lives in OnBeforePopup: allow Chromium to deliver the
  // request, retaining ordinary user-initiated target=_blank navigation.
  context->SetContentSetting(WebOrigin(url),WebOrigin(url),CEF_CONTENT_SETTING_TYPE_POPUPS,CEF_CONTENT_SETTING_VALUE_ALLOW);
}
void BrowserWindow::ReleaseIncognito() {
  if(std::any_of(tabs_.begin(),tabs_.end(),[](const Tab& t){return t.incognito;}))return;
  private_page_settings_=nullptr;private_home_profile_.clear();ForgetPrivateHomeWeather();ForgetPrivateVideoPreferences();
  incognito_context_=nullptr;policies_.erase("__incognito__");reader_preferences_.erase("__incognito__");
  auto retained=CefListValue::Create();
  for(size_t i=0;i<bookmarks_->GetSize();++i){auto row=bookmarks_->GetDictionary(i);
    if(row&&row->GetString("profileId")!="__incognito__")retained->SetDictionary(retained->GetSize(),row->Copy(false));}
  bookmarks_=retained;
  auto history=CefListValue::Create();
  for(size_t i=0;i<downloads_->GetSize();++i){auto row=downloads_->GetDictionary(i);
    if(row&&row->GetString("profileId")!="__incognito__")history->SetDictionary(history->GetSize(),row->Copy(false));}
  downloads_=history;
}
void BrowserWindow::FillSavedForm(int id,int x,int y,bool prefer_credentials) {
  auto* tab=FindTab(id);if(!tab||tab->incognito||!tab->browser||tab!=ActiveTab()||importing_)return;
  auto browser=tab->browser;const std::string profile=tab->profile_id,url=browser->GetMainFrame()->GetURL();
  if(WebOrigin(url).empty())return;
  const std::string locate="document.elementFromPoint("+std::to_string(x)+","+std::to_string(y)+")";
  const std::string query="(()=>{const e="+locate+R"JS(;if(!(e instanceof HTMLInputElement)||e.disabled||e.readOnly||!['text','email','tel','search','url','password'].includes(e.type)||e.autocomplete==='off'||e.autocomplete==='new-password'||e.autocomplete==='one-time-code'||e.autocomplete.includes('cc-'))return {};
    if(e.form&&new URL(e.form.action||location.href,location.href).origin!==location.origin)return {};
    return {name:e.name||e.id,type:e.type,id:e.id,login:e.type==='password'||!!e.form?.querySelector('input[type=password]:not([autocomplete=new-password])')||e.autocomplete==='username',autocomplete:e.autocomplete.split(/\s+/).at(-1),valid:true}})())JS";
  CefRefPtr<BrowserWindow> self=this;
  EvaluateTranslationPage(browser,url,query,[self,browser,id,profile,url,locate,prefer_credentials](CefRefPtr<CefDictionaryValue> field){
    auto* current=self->FindTab(id);if(!field||!field->GetBool("valid")||!current||current!=self->ActiveTab()||current->incognito||current->profile_id!=profile||browser->GetMainFrame()->GetURL()!=url)return;
    const bool password=field->GetString("type")=="password"||(prefer_credentials&&field->GetBool("login"));auto choices=CefListValue::Create();
    try{if(password){PasswordVault vault(profile);auto list=vault.List();for(size_t i=0;i<list->GetSize()&&choices->GetSize()<30;++i){auto r=list->GetDictionary(i);if(r&&r->GetString("origin")==WebOrigin(url))choices->SetDictionary(choices->GetSize(),r->Copy(false));}}
      else if(ValidAutofillField(field->GetString("name"))){auto list=ReadAutofill(profile);for(size_t i=0;i<list->GetSize()&&choices->GetSize()<30;++i){auto r=list->GetDictionary(i);if(r&&(r->GetString("name")==field->GetString("name")||r->GetString("name")=="autocomplete:"+field->GetString("autocomplete").ToString()))choices->SetDictionary(choices->GetSize(),r->Copy(false));}}
    }catch(...){return;}
    MenuModel menu;for(size_t i=0;i<choices->GetSize();++i){auto r=choices->GetDictionary(i);std::string label=password?r->GetString("username").ToString():r->GetString("value").ToString();if(label.empty())label=self->MenuEnglish()?"Saved login":"Сохранённый вход";
      std::replace(label.begin(),label.end(),'\n',' ');std::replace(label.begin(),label.end(),'\r',' ');if(label.size()>120)label=label.substr(0,120);menu.push_back(MenuItem{static_cast<int>(i)+1,CefString(label).ToWString()});}
    if(menu.empty())return;POINT point{};GetCursorPos(&point);const int selected=ShowSonectMenu(self->hwnd(),point,std::move(menu),{self->MenuDark()});
    current=self->FindTab(id);if(selected<1||static_cast<size_t>(selected)>choices->GetSize()||!current||current!=self->ActiveTab()||current->incognito||current->profile_id!=profile||browser->GetMainFrame()->GetURL()!=url)return;
    auto choice=choices->GetDictionary(selected-1);std::string value;
    if(password){PasswordVault vault(profile);if(!vault.Reveal(choice->GetString("id"),value))return;}else value=choice->GetString("value");
    auto data=field->Copy(false);data->SetBool("credential",password);data->SetString("value",value);data->SetString("username",password?choice->GetString("username"):CefString());
    const std::string json=CefWriteJSON(Wrap(data),JSON_WRITER_DEFAULT).ToString();
    std::string script="(()=>{const d="+json+",e="+locate+R"JS(;if(!(e instanceof HTMLInputElement)||e.disabled||e.readOnly||e.type!==d.type||(e.name||e.id)!==d.name||e.id!==d.id||e.autocomplete==='off'||e.autocomplete==='new-password'||e.autocomplete==='one-time-code'||e.autocomplete.includes('cc-')||e.autocomplete.split(/\s+/).at(-1)!==d.autocomplete)return {};
      if(e.form&&new URL(e.form.action||location.href,location.href).origin!==location.origin)return {};
      const put=(field,value)=>{Object.getOwnPropertyDescriptor(HTMLInputElement.prototype,'value').set.call(field,value);field.dispatchEvent(new Event('input',{bubbles:true}));field.dispatchEvent(new Event('change',{bubbles:true}));};
      if(d.credential){
        const fields=e.form?[...e.form.elements]:[e];
        const safe=f=>f instanceof HTMLInputElement&&!f.disabled&&!f.readOnly&&f.autocomplete!=='off';
        const users=fields.filter(f=>safe(f)&&['text','email'].includes(f.type)&&!['new-password','one-time-code'].includes(f.autocomplete));
        const user=users.find(f=>f.autocomplete==='username')||(users.includes(e)?e:users.length===1?users[0]:null);
        const passwords=fields.filter(f=>safe(f)&&f.type==='password'&&f.autocomplete!=='new-password');
        if(user)put(user,d.username);if(passwords.length===1)put(passwords[0],d.value);
        if(e.type==='password'&&!passwords.includes(e))put(e,d.value);
      }else put(e,d.value);return {filled:true}})())JS";
    EvaluateTranslationPage(browser,url,script,[](auto){});if(!value.empty())SecureZeroMemory(value.data(),value.size());
  });
}

void BrowserWindow::OfferCredential(int id,CefRefPtr<CefFrame> frame,
                                   const std::string& username,std::string password,
                                   const std::string& submitted_url) {
  auto* tab=FindTab(id);
  if(!hwnd_||closing_||credential_prompt_open_||!tab||!tab->browser||tab->incognito||!frame||!frame->IsMain()||importing_ ||
     WebOrigin(submitted_url).empty()||WebOrigin(submitted_url)!=WebOrigin(frame->GetURL())||
     username.size()>4096||password.size()>16384||password.empty()){
    if(!password.empty())SecureZeroMemory(password.data(),password.size());return;}
  const auto profile=tab->profile_id,origin=WebOrigin(submitted_url);
  PasswordVault vault(profile);bool exists=vault.Contains(origin,username);
  if(exists){auto rows=vault.List();for(size_t i=0;i<rows->GetSize();++i){auto row=rows->GetDictionary(i);
    if(row&&row->GetString("origin")==origin&&row->GetString("username")==username){
      std::string previous;bool same=vault.Reveal(row->GetString("id"),previous)&&previous==password;
      if(!previous.empty())SecureZeroMemory(previous.data(),previous.size());
      if(same){SecureZeroMemory(password.data(),password.size());return;}break;}}}
  const auto prompt=CefString(origin).ToWString()+L"\n"+
    (exists?L"Обновить сохранённый пароль после отправки формы входа?":L"Сохранить пароль после отправки формы входа?")+L"\nВход ещё может потребовать подтверждения на сайте.";
  credential_prompt_open_=true;
  if(TypographyMessageBox(hwnd_,prompt.c_str(),L"Пароли Sonect",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)==IDYES &&
     !vault.Put(origin,username,password,true))
    TypographyMessageBox(hwnd_,L"Не удалось сохранить пароль.",L"Sonect",MB_OK|MB_ICONERROR);
  if(auto* current=FindTab(id);current&&current==ActiveTab()&&current->browser)
    FocusContent(current);
  SecureZeroMemory(password.data(),password.size());
  credential_prompt_open_=false;
}

void BrowserWindow::ApplyWindowAppearance() {
  if (!hwnd_) return;
  const std::string theme = EffectiveSettings()->GetString("theme");
  const BOOL dark = theme == "dark" || (theme == "system" && IsWindowsDarkMode());
  DwmSetWindowAttribute(hwnd_, 20, &dark, sizeof(dark));

  const DWORD corner=Fullscreen()?1:2, noBorder=0xFFFFFFFE, noBackdrop=1;
  DwmSetWindowAttribute(hwnd_,33,&corner,sizeof(corner));
  DwmSetWindowAttribute(hwnd_,34,&noBorder,sizeof(noBorder));
  DwmSetWindowAttribute(hwnd_,38,&noBackdrop,sizeof(noBackdrop));
  const auto compose=reinterpret_cast<SetComposition>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"SetWindowCompositionAttribute"));
  AccentPolicy policy={0,0,0,0};
  CompositionData data={19,&policy,sizeof(policy)};
  if(compose)compose(hwnd_,&data);
  native_blur_=false;
  ConfigureFrostedBackdrop(hwnd_,false);
  const MARGINS glass={0,0,0,0};
  DwmExtendFrameIntoClientArea(hwnd_,&glass);
  // Keep the native redirection surface for layered child chrome, but expose
  // its transparent pixels to the desktop composition backdrop.
  HRGN region=CreateRectRgn(0,0,-1,-1);
  DWM_BLURBEHIND blur={};
  blur.dwFlags=DWM_BB_ENABLE|DWM_BB_BLURREGION;
  blur.fEnable=FALSE;
  blur.hRgnBlur=region;
  DwmEnableBlurBehindWindow(hwnd_,&blur);
  DeleteObject(region);
  Layout();
  RedrawWindow(hwnd_,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME);

}

CefRefPtr<CefDictionaryValue> BrowserWindow::SendVpnHelper(CefRefPtr<CefDictionaryValue> request) const {
  return VpnHelperRequest(request);
}

bool BrowserWindow::CommitVpnSettings(CefRefPtr<CefDictionaryValue> next,std::string& error){
  MergeLegacyVpnSelection(next,vpn_settings_);
  if(!NormalizeVpnRouting(next,error)||!NormalizeVpnProfiles(next,error))return false;
  auto rows=next->GetList("profiles");
  std::map<std::string,CefRefPtr<CefDictionaryValue>> old_by_id;auto previous_rows=vpn_settings_->GetList("profiles");if(previous_rows)for(size_t i=0;i<previous_rows->GetSize();++i){auto row=previous_rows->GetDictionary(i);old_by_id.emplace(row->GetString("id").ToString(),row);}
  for(size_t i=0;i<rows->GetSize();++i){auto row=rows->GetDictionary(i);auto found=old_by_id.find(row->GetString("id").ToString());CefRefPtr<CefDictionaryValue> old=found==old_by_id.end()?nullptr:found->second;if(old&&old->GetString("link")==row->GetString("link"))continue;auto command=CefDictionaryValue::Create();command->SetString("action","save_profile");command->SetString("id",row->GetString("id"));command->SetString("url",row->GetString("link"));auto result=SendVpnHelper(command);if(!result->GetBool("ok")){error="VPN: "+result->GetString("error").ToString();return false;}}
  auto previous=vpn_settings_;vpn_settings_=next;
  if(!SaveSettings()){vpn_settings_=previous;error="VPN: не удалось сохранить подключения.";return false;}
  bool removed_active=vpn_enabled_&&!vpn_active_profile_id_.empty()&&!VpnProfileById(next,vpn_active_profile_id_);
  if(removed_active){auto command=CefDictionaryValue::Create();command->SetString("action","disconnect");SendVpnHelper(command);}
  for(auto* window:windows_){window->vpn_settings_=next;if(removed_active){window->vpn_enabled_=false;window->vpn_active_profile_id_.clear();auto state=CefDictionaryValue::Create();state->SetString("state","disconnected");state->SetBool("connected",false);window->Emit("vpnState",Wrap(state));}for(auto& profile:window->profiles_)window->ApplyProxy(profile.context);window->ApplyProxy(window->incognito_context_);}
  return true;
}

void BrowserWindow::SwitchProfile(const std::string& id) {
  settings_loaded_=nullptr;
  const auto it = std::find_if(profiles_.begin(), profiles_.end(),
      [&id](const Profile& profile) { return profile.id == id; });
  if (it == profiles_.end()) return;
  CaptureThumbnail();
  active_profile_id_ = id;
  LoadProfileSettings();
  RefreshSettingsProfile();
  auto tab = std::find_if(tabs_.begin(), tabs_.end(),
      [&id](const Tab& item) { return !item.incognito && item.profile_id == id; });
  if (tab == tabs_.end()) {
    if (!RestoreSession()) NewTab();
    else { Layout(); EmitState(); }
  } else {
    active_tab_id_ = tab->id;
    last_normal_active_[tab->profile_id]=tab->id;
    Layout();
    EmitState();
  }
}

bool BrowserWindow::IsSettingsUrl(const std::string& url) const {
  const auto canonical = FileUrl(std::filesystem::u8path(ExecutableDirectory()) / "ui" / "settings.html");
  return url == "sonect://settings" || url.rfind("sonect://settings/", 0) == 0 ||
      url == canonical || url.rfind(canonical + "#", 0) == 0 || url.rfind(canonical + "?", 0) == 0;
}
void BrowserWindow::OpenSettingsOverlay() {
  CancelHomeFocus();
  CancelSitePermissions(active_tab_id_);
  if (closing_) return;
  if (settings_overlay_) { FocusSettings(); return; }
  settings_previous_focus_ = GetFocus();
  settings_overlay_ = std::make_unique<SettingsOverlay>(hwnd_,
      [this] { FinishSettingsTransition(); }, [this] { GuardSettingsClose(kSettingsSession); });
  if (!settings_overlay_->Create()) {
    settings_overlay_.reset();
    TypographyMessageBox(hwnd_, L"Не удалось создать слой настроек Windows Composition.", L"Sonect", MB_OK | MB_ICONERROR);
    return;
  }
  BlockSettingsBackground(true);
  CefWindowInfo info;
  info.SetAsWindowless(settings_overlay_->surface()->hwnd());
  info.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
  CefBrowserSettings config;
  config.windowless_frame_rate = motion::kShellMotionFrameRate;
  const std::string theme = EffectiveSettings()->GetString("theme");
  const bool dark = theme == "dark" || (theme == "system" && IsWindowsDarkMode());
  config.background_color = dark ? CefColorSetARGB(255,20,27,39) : CefColorSetARGB(255,255,255,255);
  settings_profile_ = active_profile_id_;
  settings_browser_pending_ = true;
  const auto url = FileUrl(std::filesystem::u8path(ExecutableDirectory()) / "ui" / "settings.html");
  if (!CefBrowserHost::CreateBrowser(info, new BrowserClient(this, BrowserRole::kSettings, kSettingsSession),
      url + "?host=overlay", config, nullptr, ContextForNewTab(false))) {
    settings_browser_pending_ = false;
    BlockSettingsBackground(false); settings_overlay_.reset();
  }
  EmitState();
}
void BrowserWindow::AttachSettings(CefRefPtr<CefBrowser> browser) {
  settings_browser_pending_ = false;
  settings_browser_ = browser;
  if (!settings_overlay_ || closing_) { browser->GetHost()->CloseBrowser(true); return; }
  settings_overlay_->Attach(browser);
  if (settings_overlay_->closing()) browser->GetHost()->CloseBrowser(true);
}
void BrowserWindow::FocusSettings() {
  if (settings_overlay_) settings_overlay_->Focus();
}
void BrowserWindow::BlockSettingsBackground(bool block) {
  if (block) {
    auto disable = [this](HWND child) {
      if (!child || !IsWindow(child)) return;
      if (!settings_input_state_.count(child)) settings_input_state_[child] = IsWindowEnabled(child) != FALSE;
      EnableWindow(child, FALSE);
    };
    if (surface_) disable(surface_->hwnd());
    for (auto& tab : tabs_) if (tab.browser) disable(tab.browser->GetHost()->GetWindowHandle());
  } else {
    for (const auto& [child, enabled] : settings_input_state_) if (IsWindow(child)) EnableWindow(child, enabled);
    settings_input_state_.clear();
  }
}
void BrowserWindow::CloseSettingsOverlay() {
  if (settings_overlay_) settings_overlay_->Close();
}
void BrowserWindow::FinishSettingsTransition() {
  if(extensions_panel_){
    auto panel=extensions_panel_;extensions_panel_=nullptr;
    CefRefPtr<BrowserWindow> self=this;
    panel->Close([self]{self->FinishSettingsTransition();});return;
  }
  if (settings_browser_) settings_browser_->GetHost()->CloseBrowser(true);
  else if (!settings_browser_pending_) SettingsClosed(nullptr);
}
void BrowserWindow::SettingsClosed(CefRefPtr<CefBrowser> browser) {
  if (browser && (!settings_browser_ || !settings_browser_->IsSame(browser))) return;
  settings_browser_ = nullptr; settings_session_id_ = 0;
  settings_loaded_ = nullptr;
  const bool all = settings_close_all_; settings_close_all_ = false;
  const auto pending = settings_pending_url_; settings_pending_url_.clear();
  settings_overlay_.reset();
  BlockSettingsBackground(false);
  const HWND previous = settings_previous_focus_; settings_previous_focus_ = nullptr;
  if (IsWindow(previous) && IsWindowEnabled(previous)) SetFocus(previous);
  else if (auto* tab = ActiveTab(); tab && tab->browser) FocusContent(tab);
  EmitState();
  if (all) CloseAll();
  else if (!pending.empty()) NewTab(pending);
}
void BrowserWindow::RefreshSettingsProfile() {
  if(extensions_panel_){extensions_panel_->Close();extensions_panel_=nullptr;}
  if (!settings_browser_) return;
  settings_profile_ = active_profile_id_;
  settings_loaded_ = nullptr;
  settings_browser_->GetMainFrame()->ExecuteJavaScript(
      "window.sonectSettingsProfileChanged&&window.sonectSettingsProfileChanged()",
      settings_browser_->GetMainFrame()->GetURL(), 0);
}

void BrowserWindow::OpenIncognitoLink(int source_id, CefRefPtr<CefBrowser> source,
                                       const std::string& url) {
  auto* tab = FindTab(source_id);
  if (!tab || !tab->browser || !tab->browser->IsSame(source) || closing_) return;
  // Reuse the existing memory-only incognito context and the same tab manager.
  NewTab(url, true);
}

void BrowserWindow::OpenTabFrom(int source_id, CefRefPtr<CefBrowser> source,
                                 const std::string& url, bool background) {
  auto* tab = FindTab(source_id);
  if (!tab || !tab->browser || !tab->browser->IsSame(source) || closing_) return;
  const bool incognito = tab->incognito;
  const std::string profile_id = tab->profile_id;
  NewTab(url, incognito, !background, source->GetHost()->GetRequestContext(), profile_id);
}

int BrowserWindow::PreparePopup(int source_id, const std::string& url,
                                bool background, CefWindowInfo& info) {
  auto* source = FindTab(source_id);
  if (!source || closing_) return 0;
  if (IsSettingsUrl(url)) { OpenSettingsOverlay(); return 0; }
  Tab tab;
  tab.id = next_tab_id_++;
  tab.url = url.empty() ? "about:blank" : url;
  tab.incognito = source->incognito;
  tab.profile_id = source->profile_id;
  tab.activate_on_attach = !background;
  tab.defer_media = background;
  if (!background) CaptureThumbnail();
  // Capture before push_back: adding a tab can invalidate the opener pointer.
  const bool chrome_popup=source->chrome_host!=nullptr;
  tabs_.push_back(tab);
  if(chrome_popup){
    // A native parent forces CEF's ChromeChildWindow delegate, even for a
    // Views-hosted opener. Keep this popup Views-hosted so our delegate can
    // attach its BrowserView to the existing Sonect tab and preserve opener.
    info=CefWindowInfo();
    info.runtime_style=CEF_RUNTIME_STYLE_CHROME;
  }else{
    info.SetAsChild(hwnd_, CurrentGeometry().content);
    info.runtime_style=CEF_RUNTIME_STYLE_ALLOY;
    info.style &= ~WS_VISIBLE;
  }
  EmitState();
  return tab.id;
}

void BrowserWindow::AbortPopup(int tab_id) {
  auto* tab = FindTab(tab_id);
  if (!tab || tab->browser) return;
  tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(),
      [tab_id](const Tab& item) { return item.id == tab_id; }), tabs_.end());
  if (closing_ && !shell_ && !settings_browser_ && !settings_browser_pending_ && tabs_.empty()) FinishClose();
  EmitState();
}

bool BrowserWindow::NewTab(const std::string& url, bool incognito,
                          bool foreground, CefRefPtr<CefRequestContext> context,
                          const std::string& profile_id) {
  InitializeProfiles();
  if (IsSettingsUrl(url)) { OpenSettingsOverlay(); return false; }
  if (!closing_) KeepShellMotionFor(360);
  const int id = next_tab_id_++;
  Tab tab;
  tab.id = id;
  if (incognito && !private_page_settings_) {private_page_settings_ = settings_->Copy(false);private_home_profile_=active_profile_id_;}
  tab.url = url.empty() ? PageUrl("newTab", incognito ? private_page_settings_ : settings_) : url;
  if(!incognito && foreground && (profile_id.empty()||profile_id==active_profile_id_) && NeedsOnboarding() &&
      std::none_of(tabs_.begin(),tabs_.end(),[this](const Tab& t){return !t.incognito&&t.profile_id==active_profile_id_;}))
    tab.url="sonect://onboarding";
  tab.defer_media = !foreground;
  tab.focus_address_on_attach = foreground && tab.url=="about:blank";
  tab.focus_home_on_load = foreground && tab.url=="soulu://home";
  tab.incognito = incognito;
  tab.profile_id = profile_id.empty() ? (incognito ? "__incognito__" : active_profile_id_) : profile_id;

  tabs_.push_back(tab);
  const int previous_active = active_tab_id_;
  if (foreground) { if(auto* previous=FindTab(previous_active);previous&&previous->browser)HomeCancelVoice(previous->browser->GetIdentifier());CancelSitePermissions(previous_active);CaptureThumbnail(); active_tab_id_ = id; if(!incognito)last_normal_active_[tab.profile_id]=id; }
  // Ctrl+T starts in the old Chrome renderer. Move native keyboard focus to
  // the persistent toolbar before hiding that renderer: Chrome discards input
  // sent to a hidden view. BufferHomeInput owns typing until Home is ready.
  if(foreground&&tab.focus_home_on_load&&surface_)surface_->Focus();

  CefWindowInfo info;
  info.SetAsChild(hwnd_, CurrentGeometry().content);
  info.runtime_style = CEF_RUNTIME_STYLE_ALLOY;
  // OnAfterCreated commits current bounds/visibility, including changes that
  // occurred while browser creation was in flight.
  info.style &= ~WS_VISIBLE;
  CefBrowserSettings browser_settings;
  const bool dark = settings_->GetString("theme") == "dark" || (settings_->GetString("theme") == "system" && IsWindowsDarkMode());
  browser_settings.background_color = dark && tab.url!="sonect://onboarding" ? CefColorSetARGB(255,8,9,11) :
      (tab.url=="soulu://home" ? CefColorSetARGB(255,255,255,255) : CefColorSetARGB(255,250,250,250));
  const BrowserRole role = BrowserRole::kContent;
  // Resolve/create the private context and its copied policy before the client
  // captures that policy; function-argument evaluation order is unspecified.
  auto request_context=context?context:ContextForNewTab(incognito);
  auto extra=CefDictionaryValue::Create();extra->SetBool("sonectIncognito",incognito);extra->SetBool("sonectDeferMedia",!foreground);
  auto chrome_host=CreateChromeTab(hwnd_,new BrowserClient(this,role,id),InternalUrl(tab.url),browser_settings,extra,request_context,[this](CefRefPtr<CefBrowser> browser,CefRefPtr<ChromeTabHost> host){AttachChromePopup(browser,host);},[this,id]{AbortPopup(id);});
  const bool created=chrome_host!=nullptr;
  if(auto* created_tab=FindTab(id))created_tab->chrome_host=chrome_host;
  Layout();
  if (!created) {
    AbortPopup(id);
    active_tab_id_ = previous_active;
    Layout();
    EmitState();
    return false;
  }
  EmitState();
  if (foreground && tab.url == "about:blank") FocusAddress();
  return true;
}

void BrowserWindow::AttachChromePopup(CefRefPtr<CefBrowser> browser,CefRefPtr<ChromeTabHost> host){
  // Chrome notifies the opener's Views delegate before OnAfterCreated().
  // Bind by the prepared client tab ID; tab.browser is still null here.
  auto* client=static_cast<BrowserClient*>(browser->GetHost()->GetClient().get());
  auto* tab=client?FindTab(client->tab_id()):nullptr;
  if(!tab||(tab->browser&&!tab->browser->IsSame(browser))){host->Close();return;}
  tab->chrome_host=host;
  if(tab->browser)Layout();
}

void BrowserWindow::AttachShell(CefRefPtr<CefBrowser> browser) {
  shell_ = browser;
  surface_->Attach(browser);
  SetTimer(hwnd_,7301,1000,nullptr);
  InitializeProfiles();
  if(tab_drag_shell_){
    if(close_empty_after_drag_){CloseAll();return;}
    Layout();
    EmitState();
    return;
  }
  if(!secondary_url_.empty()){
    NewTab(secondary_url_,secondary_incognito_,true,secondary_context_,secondary_profile_);
    secondary_url_.clear();secondary_context_=nullptr;Layout();return;
  }
  if (NeedsOnboarding() || !RestoreSession()) NewTab(PageUrl("startup", settings_));
  CefCommandLine::ArgumentList arguments;
  CefCommandLine::GetGlobalCommandLine()->GetArguments(arguments);
  for(const auto& argument:arguments)OpenExternal(argument.ToString());
  Layout();
  if(!NeedsOnboarding() && ActiveTab() && ActiveTab()->url=="about:blank")FocusAddress();
}

void BrowserWindow::AttachContent(int tab_id, CefRefPtr<CefBrowser> browser) {
  auto* tab = FindTab(tab_id);
  if (!tab || (tab->browser && !tab->browser->IsSame(browser))) {
    browser->GetHost()->CloseBrowser(true);
    return;
  }
  tab->browser = browser;
  const auto theme=EffectiveSettings()->GetString("theme").ToString();
  browser->GetHost()->GetRequestContext()->SetChromeColorScheme(theme=="dark"?CEF_COLOR_VARIANT_DARK:theme=="light"?CEF_COLOR_VARIANT_LIGHT:CEF_COLOR_VARIANT_SYSTEM,0);
  if(tab->focus_address_on_attach && active_tab_id_==tab_id){
    tab->focus_address_on_attach=false;FocusAddress();
  }
  if(tab_id==active_tab_id_)ActivateMedia(tab_id);
  ApplySiteSound();
  if (closing_) {
    browser->GetHost()->CloseBrowser(true);
    return;
  }
  if (tab->activate_on_attach) {
    active_tab_id_ = tab_id;
    ActivateMedia(tab_id);
    if(!tab->incognito)last_normal_active_[tab->profile_id]=tab_id;
    tab->activate_on_attach = false;
  }
  Layout();
  ShowWhenReady();
  EmitState();
}

void BrowserWindow::ShowWhenReady() {
  if (closing_ || !shell_frame_ready_ || IsWindowVisible(hwnd_)) return;
  const auto* tab = ActiveTab();
  if (!tab || !tab->browser) return;
  Layout();
  ShowWindow(hwnd_, tab_drag_shell_&&window_tab_drag_ ? SW_SHOWNOACTIVATE : restored_show_);
}

BrowserWindow::Tab* BrowserWindow::FindTab(int id) {
  auto it = std::find_if(tabs_.begin(), tabs_.end(), [id](const Tab& tab) { return tab.id == id; });
  return it == tabs_.end() ? nullptr : &*it;
}

void BrowserWindow::FocusContent(Tab* tab){
  if(!tab||!tab->browser)return;
  if(tab->chrome_host)tab->chrome_host->SetVisible(true,true);
  else tab->browser->GetHost()->SetFocus(true);
}

BrowserWindow::Tab* BrowserWindow::ActiveTab() { return FindTab(active_tab_id_); }

std::string BrowserWindow::VisibleProfileId() const {
  auto it = std::find_if(tabs_.begin(), tabs_.end(),
      [this](const Tab& tab) { return tab.id == active_tab_id_; });
  return it != tabs_.end() && it->incognito ? "__incognito__" : active_profile_id_;
}

void BrowserWindow::SwitchTab(int id) {
  DismissSonectMenus(hwnd_);
  auto* tab=FindTab(id);if(!tab||tab->closing)return;
  if (!closing_ && active_tab_id_ != id) KeepShellMotionFor(360);
  DismissAddressSuggestions();
  if (content_fullscreen_id_ && content_fullscreen_id_ != id) {
    if (auto* old = FindTab(content_fullscreen_id_); old && old->browser)
      old->browser->GetHost()->ExitFullscreen(!browser_fullscreen_);
    content_fullscreen_id_ = 0;
    UpdateFullscreen();
  }
  if(!tab->incognito&&tab->profile_id!=active_profile_id_){
    settings_loaded_=nullptr;
    active_profile_id_=tab->profile_id;LoadProfileSettings();RefreshSettingsProfile();
  }
  if (active_tab_id_ != id) {
    if (auto* old = ActiveTab(); old && old->browser && !old->closing) {
      HomeCancelVoice(old->browser->GetIdentifier());
      CaptureThumbnail();
    }
    CancelSitePermissions(active_tab_id_);
  }
  active_tab_id_ = id;
  SetTabFrozen(id,false);
  if(!tab->incognito)last_normal_active_[tab->profile_id]=id;
  ActivateMedia(id);
  if(tab->focus_home_on_load&&tab->browser&&!tab->browser->IsLoading())ContentPageLoaded(id);
  Layout();
  if(tab->browser&&!settings_overlay_&&!overview_visible_&&!popover_visible_)FocusContent(tab);
  EmitState();
}

int BrowserWindow::AdjacentTab(int id) const {
  const auto closed=std::find_if(tabs_.begin(),tabs_.end(),[id](const Tab& tab){return tab.id==id;});
  if(closed==tabs_.end())return 0;
  int previous=0;bool passed=false;
  for(const auto& tab:tabs_){
    if(tab.id==id){passed=true;continue;}
    if(tab.closing||tab.incognito!=closed->incognito||(!tab.incognito&&tab.profile_id!=closed->profile_id))continue;
    if(passed)return previous?previous:tab.id;
    previous=tab.id;
  }
  return previous;
}
void BrowserWindow::CloseTab(int id) {
  DismissSonectMenus(hwnd_);
  CancelSitePermissions(id);
  auto it = std::find_if(tabs_.begin(), tabs_.end(),
      [id](const Tab& tab) { return tab.id == id; });
  if (it == tabs_.end() || it->closing) return;
  if (!closing_) KeepShellMotionFor(360);

  if (it->browser) {
    auto browser = it->browser;
    const auto profile = VisibleProfileId();
    const bool visible = it->incognito ? profile == "__incognito__" : it->profile_id == profile;
    if (!closing_ && !Fullscreen() && adaptive_expanded_ && visible &&
        EffectiveSettings()->GetString("layout") == "adaptive" &&
        std::count_if(tabs_.begin(), tabs_.end(), [&](const Tab& tab) {
          return !tab.closing && tab.incognito == it->incognito &&
              (tab.incognito || tab.profile_id == it->profile_id);
        }) == 2) {
      const int adjacent = AdjacentTab(id);
      if (auto* remaining = FindTab(adjacent); remaining && remaining->browser) {
        // Commit the surviving tab and the collapse while both views still exist.
        // Keep the closing tab alive until CEF sends its destruction callback.
        it->closing = true;
        if (id == active_tab_id_) SwitchTab(adjacent);
        else {
          Layout();
          EmitState();
        }
      }
    }
    HomeCancelVoice(browser->GetIdentifier());
    browser->GetHost()->CloseBrowser(true);
    return;
  }
  if(it->chrome_host)it->chrome_host->Close();
  const bool active = id == active_tab_id_;
  const int adjacent=AdjacentTab(id);
  const bool incognito = it->incognito;
  const std::string profile = it->profile_id;
  tabs_.erase(it);
  if (active) {
    active_tab_id_ = 0;
    if(adjacent&&!closing_)SwitchTab(adjacent);else ReplaceLastTab(incognito, profile);
  }
  ReleaseIncognito();
  Layout();
  EmitState();
}

void BrowserWindow::BrowserClosed(CefRefPtr<CefBrowser> browser, int tab_id,
                                  bool shell) {
  HomeCancelVoice(browser->GetIdentifier());

  CancelSitePermissions(tab_id);
  if (shell) { if (surface_) surface_->Detach(); shell_ = nullptr; }
  else {
    auto* tab = FindTab(tab_id);
    // A popup/DevTools browser must never remove its opener's tab.
    if (!tab || !tab->browser || !tab->browser->IsSame(browser)) return;
    if (content_fullscreen_id_ == tab_id) {
      content_fullscreen_id_ = 0;
      if (!closing_) UpdateFullscreen();
    }
    const bool incognito = tab->incognito;
    const std::string profile = tab->profile_id;
    const int adjacent=AdjacentTab(tab_id);
    if (!closing_) KeepShellMotionFor(360);
    tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(),
        [tab_id](const Tab& tab) { return tab.id == tab_id; }), tabs_.end());
    if (active_tab_id_ == tab_id) {
      active_tab_id_ = 0;
      if(adjacent&&!closing_)SwitchTab(adjacent);else ReplaceLastTab(incognito, profile);
    }
    ReleaseIncognito();
  }
  if (closing_ && !shell_ && !settings_browser_ && !settings_browser_pending_ && tabs_.empty()) FinishClose();
  else { Layout(); EmitState(); }
}

void BrowserWindow::FocusAddress() {
  if (Fullscreen()) {
    if (content_fullscreen_id_) {
      if (auto* tab = FindTab(content_fullscreen_id_); tab && tab->browser)
        tab->browser->GetHost()->ExitFullscreen(true);
      content_fullscreen_id_ = 0;
    }
    browser_fullscreen_ = false;
    UpdateFullscreen();
  }
  if(auto* tab=ActiveTab()){tab->focus_home_on_load=false;tab->pending_home_input.clear();tab->pending_home_submit=false;}
  if (settings_overlay_) { FocusSettings(); return; }
  if (!shell_ || !shell_->GetMainFrame()) return;
  if (surface_) surface_->Focus();
  const std::string script =
      "setTimeout(()=>window.__sonectEmit&&window.__sonectEmit('focusAddress',null),0)";
  shell_->GetMainFrame()->ExecuteJavaScript(
      script, shell_->GetMainFrame()->GetURL(), 0);
}

void BrowserWindow::SearchSelection(int id,CefRefPtr<CefBrowser> source,const std::string& text){
  if(text.empty()||text.size()>16384)return;
  const std::string engine=EffectiveSettings()->GetString("searchEngine");
  const std::string base=engine=="yandex"?"https://yandex.ru/search/?text=":engine=="bing"?"https://www.bing.com/search?q=":engine=="duckduckgo"?"https://duckduckgo.com/?q=":"https://www.google.com/search?q=";
  OpenTabFrom(id,source,base+CefURIEncode(text,true).ToString(),false);
}
struct BrowserWindow::WindowTabDrag {
  CefRefPtr<BrowserWindow> owner;
  int id;
  POINT offset;
  POINT grab;
  int last_sort_x=0;
  bool detached = false;
  bool sorting_after_merge = false;
  bool updating = false;
  POINT traced_cursor{LONG_MIN,LONG_MIN};
};
std::unique_ptr<BrowserWindow::WindowTabDrag> BrowserWindow::window_tab_drag_;
namespace {
constexpr UINT_PTR kTabDragTimer=7303;
constexpr int kTabDetachDistance=25;

void TraceTabTransfer(const char* stage) {
  wchar_t enabled[12]={}, root[32768]={};
  if(GetEnvironmentVariableW(L"SONECT_UI_TEST_PORT",enabled,12)&&
     GetEnvironmentVariableW(L"SONECT_TAB_DRAG_TRACE",root,32768)<32768&&root[0])
    std::ofstream(std::filesystem::path(root)/L"tab-transfer.log",std::ios::app)<<stage<<'\n';
}

bool TabDragButtonDown() {
  return (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON)?VK_RBUTTON:VK_LBUTTON)&0x8000)!=0;
}
}

void BrowserWindow::SetTabDropLayout(CefRefPtr<CefDictionaryValue> data) {
  if(!data)return;
  const double scale=GetDpiForWindow(hwnd_)/96.0;
  const auto rect=[scale](CefRefPtr<CefDictionaryValue> value) {
    const auto pixel=[value,scale](const char* key) {
      return static_cast<LONG>(std::lround(std::clamp(value->GetInt(key),-32768,32768)*scale));
    };
    return RECT{pixel("left"),pixel("top"),pixel("right"),pixel("bottom")};
  };
  auto band=data->GetDictionary("band");
  auto slots=data->GetList("tabs");
  if(!band||!slots||slots->GetSize()>1000)return;
  tab_drop_band_=rect(band);
  tab_drop_slots_.clear();
  for(size_t i=0;i<slots->GetSize();++i)if(auto row=slots->GetDictionary(i)){
    if(FindTab(row->GetInt("id")))tab_drop_slots_.push_back({row->GetInt("id"),rect(row)});
  }
}

void BrowserWindow::StartWindowTabDrag(CefRefPtr<CefDictionaryValue> data) {
  if(!data||window_tab_drag_||!TabDragButtonDown()||Fullscreen()||settings_overlay_||NeedsOnboarding())return;
  auto* tab=FindTab(data->GetInt("id"));
  if(!tab||tab->profile_id!=VisibleProfileId())return;
  SetTabDropLayout(data->GetDictionary("layout"));
  POINT pointer{};
  RECT window{};
  if(!GetCursorPos(&pointer)||!GetWindowRect(hwnd_,&window))return;
  window_tab_drag_=std::make_unique<WindowTabDrag>();
  window_tab_drag_->owner=this;
  window_tab_drag_->id=tab->id;
  window_tab_drag_->offset={pointer.x-window.left,pointer.y-window.top};
  POINT local=pointer;
  ScreenToClient(hwnd_,&local);
  for(const auto& slot:tab_drop_slots_)if(slot.id==tab->id){
    window_tab_drag_->grab={local.x-slot.rect.left,local.y-slot.rect.top};
    break;
  }
  if(!SetTimer(hwnd_,kTabDragTimer,16,nullptr))window_tab_drag_.reset();
}

bool BrowserWindow::MoveTabToWindow(int id,BrowserWindow* destination) {
  const auto it=std::find_if(tabs_.begin(),tabs_.end(),[id](const Tab& tab){return tab.id==id;});
  if(it==tabs_.end()||!it->browser||!it->chrome_host||closing_||destination->closing_||
     settings_overlay_||destination->settings_overlay_||Fullscreen()||destination->Fullscreen())return false;
  auto* client=static_cast<BrowserClient*>(it->browser->GetHost()->GetClient().get());
  if(!client||!client->CanMoveTab())return false;
  TraceTabTransfer("reparent begin");
  if(!it->chrome_host->Reparent(destination->hwnd_,[destination](auto browser,auto host){
       destination->AttachChromePopup(browser,host);
     }))return false;
  TraceTabTransfer("reparent done");
  HomeCancelVoice(it->browser->GetIdentifier());
  CancelSitePermissions(id);
  const int adjacent=AdjacentTab(id);
  const bool was_active=id==active_tab_id_;
  const bool incognito=it->incognito;
  const auto profile=it->profile_id;
  client->MoveTabTo(destination);
  TraceTabTransfer("client moved");
  destination->tabs_.push_back(std::move(*it));
  tabs_.erase(it);
  for(auto& [key,last]:last_normal_active_)if(last==id)last=adjacent;
  if(was_active)active_tab_id_=adjacent;
  destination->active_tab_id_=id;
  if(!incognito)destination->last_normal_active_[profile]=id;
  if(!tabs_.empty()&&!active_tab_id_){
    if(incognito)ReleaseIncognito();
    auto replacement=std::find_if(tabs_.begin(),tabs_.end(),[&](const Tab& tab){
      return !tab.incognito&&tab.profile_id==active_profile_id_;
    });
    if(replacement==tabs_.end())NewTab();
    else active_tab_id_=replacement->id;
  }
  destination->ActivateMedia(id);
  TraceTabTransfer("media active");
  destination->Layout();
  TraceTabTransfer("destination layout done");
  destination->EmitState();
  TraceTabTransfer("destination state emitted");
  if(shell_){
    Emit("tabDragMoved",EmptyValue());
    Layout();
    EmitState();
  }
  TraceTabTransfer("source state emitted");
  return true;
}

void BrowserWindow::FinishWindowTabDrag() {
  if(!window_tab_drag_||window_tab_drag_->owner.get()!=this)return;
  CefRefPtr<BrowserWindow> self=this;
  KillTimer(hwnd_,kTabDragTimer);
  const bool native_drag=window_tab_drag_->detached||window_tab_drag_->sorting_after_merge;
  const int id=window_tab_drag_->id;
  window_tab_drag_.reset();
  if(native_drag&&FindTab(id)&&IsWindowVisible(hwnd_)){
    SetForegroundWindow(hwnd_);
    FocusContent(FindTab(id));
  }
}

void BrowserWindow::TickWindowTabDrag() {
  if(!window_tab_drag_||window_tab_drag_->owner.get()!=this){KillTimer(hwnd_,kTabDragTimer);return;}
  auto& drag=*window_tab_drag_;
  if(drag.updating)return;
  auto* tab=FindTab(drag.id);
  POINT cursor{};
  if(!TabDragButtonDown()||!tab||!GetCursorPos(&cursor)||closing_){FinishWindowTabDrag();return;}
  if(!tab->browser||!tab->chrome_host)return;
  struct DragUpdateScope {
    WindowTabDrag* drag;
    ~DragUpdateScope(){if(window_tab_drag_.get()==drag)drag->updating=false;}
  } update{&drag};
  drag.updating=true;
  const auto client_point=[&](BrowserWindow* window){
    POINT converted=cursor;
    ScreenToClient(window->hwnd_,&converted);
    return converted;
  };
  const int id=drag.id;
  if(drag.detached){
    const bool moved=drag.traced_cursor.x!=cursor.x||drag.traced_cursor.y!=cursor.y;
    drag.traced_cursor=cursor;
    // Merge before moving the detached window over the destination strip.
    for(auto* window:windows_){
      if(moved&&window!=this){
        const POINT p=client_point(window);
        const RECT b=window->tab_drop_band_;
        std::ostringstream trace;
        trace<<"target point "<<p.x<<","<<p.y<<" band "<<b.left<<","<<b.top<<","<<b.right<<","<<b.bottom
             <<" ready "<<window->shell_frame_ready_<<" closing "<<window->closing_
             <<" visible "<<IsWindowVisible(window->hwnd_)<<" iconic "<<IsIconic(window->hwnd_)
             <<" settings "<<bool(window->settings_overlay_)<<" onboarding "<<window->NeedsOnboarding()
             <<" same profile "<<(window->VisibleProfileId()==tab->profile_id);
        TraceTabTransfer(trace.str().c_str());
      }
      if(window==this||!window->shell_frame_ready_||window->closing_||!IsWindowVisible(window->hwnd_)||
         IsIconic(window->hwnd_)||window->settings_overlay_||window->NeedsOnboarding()||
         window->VisibleProfileId()!=tab->profile_id||
         (tab->incognito&&window->incognito_context_.get()!=incognito_context_.get()))continue;
      const POINT target_point=client_point(window);
      if(!PtInRect(&window->tab_drop_band_,target_point))continue;
      auto slot=std::find_if(window->tab_drop_slots_.begin(),window->tab_drop_slots_.end(),[&](const TabDropSlot& candidate){
        auto* item=window->FindTab(candidate.id);
        return item&&item->pinned==tab->pinned&&target_point.x<(candidate.rect.left+candidate.rect.right)/2;
      });
      const int before=slot==window->tab_drop_slots_.end()?0:slot->id;
      TraceTabTransfer("merge begin");
      if(!MoveTabToWindow(id,window))continue;
      if(before)window->ReorderTab(id,before);
      TraceTabTransfer("merge reordered");
      KillTimer(hwnd_,kTabDragTimer);
      drag.owner=window;
      drag.detached=false;
      drag.sorting_after_merge=true;
      drag.last_sort_x=target_point.x;
      if(!SetTimer(window->hwnd_,kTabDragTimer,16,nullptr))window->FinishWindowTabDrag();
      ShowWindow(hwnd_,SW_HIDE);
      TraceTabTransfer("merged source hidden");
      close_empty_after_drag_=true;
      // CEF teardown may dispatch window messages. Leave the transfer and
      // its timer callback before closing the now-empty shell.
      if(shell_)CefPostTask(TID_UI,new FunctionTask([self=CefRefPtr<BrowserWindow>(this)]{
        TraceTabTransfer("merged source close begin");
        self->CloseAll();
        TraceTabTransfer("merged source close dispatched");
      }));
      return;
    }
    if(shell_frame_ready_)for(const auto& slot:tab_drop_slots_)if(slot.id==id){
      POINT anchor{slot.rect.left+std::clamp(drag.grab.x,0L,std::max(0L,slot.rect.right-slot.rect.left-1)),
                   slot.rect.top+std::clamp(drag.grab.y,0L,std::max(0L,slot.rect.bottom-slot.rect.top-1))};
      RECT bounds{};
      if(ClientToScreen(hwnd_,&anchor)&&GetWindowRect(hwnd_,&bounds))
        drag.offset={anchor.x-bounds.left,anchor.y-bounds.top};
      break;
    }
    const LONG x=cursor.x-drag.offset.x,y=cursor.y-drag.offset.y;
    RECT current_bounds{};
    if(GetWindowRect(hwnd_,&current_bounds)&&(current_bounds.left!=x||current_bounds.top!=y))
      SetWindowPos(hwnd_,nullptr,x,y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
    return;
  }

  const POINT local=client_point(this);
  const int tolerance=MulDiv(kTabDetachDistance,GetDpiForWindow(hwnd_),96);
  if(local.y>=tab_drop_band_.top-tolerance&&local.y<=tab_drop_band_.bottom+tolerance){
    if(drag.sorting_after_merge&&local.x!=drag.last_sort_x){
      drag.last_sort_x=local.x;
      for(const auto& slot:tab_drop_slots_)if(PtInRect(&slot.rect,local)){
        ReorderTab(id,slot.id);
        break;
      }
    }
    return;
  }
  CefRefPtr<BrowserWindow> detached=new BrowserWindow();
  detached->profiles_=profiles_;
  detached->active_profile_id_=active_profile_id_;
  detached->settings_=settings_->Copy(false);
  detached->bookmarks_=bookmarks_->Copy();
  detached->policies_=policies_;
  detached->vpn_settings_=vpn_settings_;
  detached->vpn_enabled_=vpn_enabled_;
  detached->vpn_active_profile_id_=vpn_active_profile_id_;
  if(tab->incognito){
    detached->incognito_context_=incognito_context_;
    detached->private_page_settings_=private_page_settings_;
  }
  detached->tab_drag_shell_=true;
  if(!detached->CreateNativeWindow())return;
  if(!MoveTabToWindow(id,detached.get())){
    DestroyWindow(detached->hwnd_);
    FinishWindowTabDrag();
    return;
  }
  KillTimer(hwnd_,kTabDragTimer);
  drag.owner=detached;
  drag.detached=true;
  drag.sorting_after_merge=false;
  SetWindowPos(detached->hwnd_,nullptr,cursor.x-drag.offset.x,cursor.y-drag.offset.y,
    0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
  detached->CreateShellBrowser();
  ShowWindow(detached->hwnd_,SW_SHOWNOACTIVATE);
  if(!SetTimer(detached->hwnd_,kTabDragTimer,16,nullptr))detached->FinishWindowTabDrag();
  if(tabs_.empty()){
    close_empty_after_drag_=true;
    CloseAll();
  }
}

void BrowserWindow::ReorderTab(int id,int target) {
  auto* dragged=FindTab(id);
  auto* anchor=FindTab(target);
  if(!dragged||!anchor||dragged==anchor||dragged->profile_id!=anchor->profile_id||
     dragged->incognito!=anchor->incognito||dragged->pinned!=anchor->pinned)return;
  const size_t from=dragged-tabs_.data(),to=anchor-tabs_.data();
  if(from<to)std::rotate(tabs_.begin()+from,tabs_.begin()+from+1,tabs_.begin()+to+1);
  else std::rotate(tabs_.begin()+to,tabs_.begin()+from,tabs_.begin()+from+1);
  EmitState();
}

void BrowserWindow::OpenLinkWindow(int id,CefRefPtr<CefBrowser> source,const std::string& url,bool incognito){
  auto* tab=FindTab(id);if(!tab||!tab->browser||!tab->browser->IsSame(source)||WebOrigin(url).empty())return;
  CefRefPtr<BrowserWindow> window=new BrowserWindow();
  window->profiles_=profiles_;window->active_profile_id_=active_profile_id_;window->settings_=settings_->Copy(false);
  window->bookmarks_=bookmarks_;window->policies_=policies_;window->vpn_settings_=vpn_settings_;window->vpn_enabled_=vpn_enabled_;window->vpn_active_profile_id_=vpn_active_profile_id_;
  window->secondary_url_=url;window->secondary_incognito_=incognito||tab->incognito;
  window->secondary_profile_=window->secondary_incognito_?"__incognito__":tab->profile_id;
  window->secondary_context_=window->secondary_incognito_?ContextForNewTab(true):source->GetHost()->GetRequestContext();
  if(window->secondary_incognito_)window->incognito_context_=window->secondary_context_;
  if(window->CreateNativeWindow())window->CreateShellBrowser();
}

void BrowserWindow::Navigate(const std::string& value) {
  std::string url = NormalizeAddress(value);
  if (IsSettingsUrl(url)) { OpenSettingsOverlay(); return; }
  auto* tab = ActiveTab();
  if (!tab) return;
  if (settings_->GetString("addressOpenMode") == "newIfOccupied" &&
      tab->url != "about:blank" && tab->url != "soulu://home" && tab->url != url) {
    NewTab(url);
    return;
  }
  if (tab->browser) tab->browser->GetMainFrame()->LoadURL(InternalUrl(url));
}

std::string BrowserWindow::NormalizeAddress(const std::string& input,const std::string& engine_override) const {
  std::string value = input;
  value.erase(0, value.find_first_not_of(" \t\r\n"));
  value.erase(value.find_last_not_of(" \t\r\n") + 1);
  if (value.find("://") != std::string::npos || value.rfind("about:", 0) == 0) return value;
  if (value.find(' ') == std::string::npos && value.find('.') != std::string::npos)
    return "https://" + value;
  const std::string engine = engine_override.empty()?settings_->GetString("searchEngine").ToString():engine_override;
  const std::string base = engine == "yandex" ? "https://yandex.ru/search/?text=" :
      engine == "perplexity" ? "https://www.perplexity.ai/search?s=o&q=" :
      engine == "bing" ? "https://www.bing.com/search?q=" :
      engine == "duckduckgo" ? "https://duckduckgo.com/?q=" : "https://www.google.com/search?q=";
  return base + CefURIEncode(value, true).ToString();
}

void BrowserWindow::UpdateTitle(int id, const std::string& title) {
  if (auto* tab = FindTab(id)) tab->title = title.empty() ? "New Tab" : title;
  UpdateHistory(id);
  EmitState();
}
void BrowserWindow::UpdateAddress(int id, const std::string& url) {
  if (auto* tab = FindTab(id)) {
    const std::string next = IsHistoryUi(url) ? "sonect://history" : url == InternalUrl("about:blank") ? "about:blank" : (IsHomeUi(url) ? "soulu://home" : (IsOnboardingUi(url)?"sonect://onboarding":url));
    if (next != tab->url) {
      const bool reset=tab->translation_active||tab->translation_resetting;
      ++tab->translation_generation;tab->translation_active=false;tab->translation_resetting=reset;
      if(reset&&tab->browser){CefRefPtr<BrowserWindow> self=this;const int token=tab->translation_generation;
        EvaluateTranslationPage(tab->browser,url,"globalThis.__sonectTranslate?globalThis.__sonectTranslate.restore():({restored:true})",
          [self,id,token](CefRefPtr<CefDictionaryValue>){if(auto* current=self->FindTab(id);current&&current->translation_generation==token){current->translation_resetting=false;if(!self->closing_){self->Layout();self->EmitState();}}});
      }
      tab->thumbnail.clear();HomeCancelVoice(tab->browser?tab->browser->GetIdentifier():0);
      ++tab->document_generation;tab->reader_active=false;tab->reader_article=nullptr;
    }
    tab->url = next;
    if(next=="soulu://home")tab->loading=false;
    if(next!="soulu://home"){tab->focus_home_on_load=false;tab->pending_home_input.clear();tab->pending_home_submit=false;}
  }
  Layout();
  EmitState();
}
void BrowserWindow::UpdateFavicon(int id, const std::string& url) {
  auto* tab=FindTab(id);
  if(tab){
    tab->favicon=url;
    const std::string page=tab->url,profile=tab->profile_id;
    const auto needs_icon=[&](CefRefPtr<CefDictionaryValue> mark) {
      return mark&&mark->GetString("profileId")==profile&&mark->GetString("url")==page&&
        mark->GetString("favicon").ToString().rfind("data:",0)!=0;
    };
    if(!tab->incognito&&tab->browser&&!WebOrigin(url).empty()&&!WebOrigin(page).empty()){
      bool needed=false;
      for(size_t i=0;i<bookmarks_->GetSize()&&!needed;++i)needed=needs_icon(bookmarks_->GetDictionary(i));
      if(needed){
        CefRefPtr<BrowserWindow> self=this;
        tab->browser->GetHost()->DownloadImage(url,true,64,false,new BookmarkFaviconDownload(
          [self,profile,page](std::string data){
            if(self->closing_||std::any_of(windows_.begin(),windows_.end(),[](BrowserWindow* w){return w->importing_;}))return;
            auto rows=self->bookmarks_->Copy();
            bool changed=false;
            for(size_t i=0;i<rows->GetSize();++i){
              auto mark=rows->GetDictionary(i);
              if(mark&&mark->GetString("profileId")==profile&&mark->GetString("url")==page&&
                 mark->GetString("favicon").ToString().rfind("data:",0)!=0){
                mark->SetString("favicon",data);changed=true;
              }
            }
            if(changed&&self->SaveBookmarks(rows))for(auto* window:windows_){
              window->bookmarks_=rows->Copy();
              window->RefreshHomePages();
              window->EmitState();
            }
          }));
      }
    }
  }
  UpdateHistory(id);
  EmitState();
}
bool BrowserWindow::DeferMedia(int id) const {
  for(const auto& tab:tabs_)if(tab.id==id)return tab.defer_media;
  return false;
}
void BrowserWindow::ActivateMedia(int id) {
  auto* tab=FindTab(id);if(!tab||!tab->browser)return;
  tab->defer_media=false;
  std::vector<CefString> frames;tab->browser->GetFrameIdentifiers(frames);
  for(const auto& frame_id:frames)if(auto frame=tab->browser->GetFrameByIdentifier(frame_id))
    frame->SendProcessMessage(PID_RENDERER,CefProcessMessage::Create("sonect.media.activate"));
}
void BrowserWindow::UpdateMediaAccess(int id,bool camera,bool microphone){
  auto* tab=FindTab(id);if(!tab||closing_)return;
  if(tab->camera_active==camera&&tab->microphone_active==microphone)return;
  tab->camera_active=camera;tab->microphone_active=microphone;EmitState();
}
void BrowserWindow::UpdatePlayback(int id,const std::string& frame,bool playing){
  auto* tab=FindTab(id);if(!tab||closing_)return;
  const bool before=!tab->playing_frames.empty();
  if(playing)tab->playing_frames.insert(frame);else tab->playing_frames.erase(frame);
  if(before!=!tab->playing_frames.empty())EmitState();
}
void BrowserWindow::SetTabFrozen(int id,bool frozen){
  auto* tab=FindTab(id);if(!tab||!tab->browser||tab->lifecycle_pending||tab->frozen==frozen)return;
  tab->lifecycle_pending=true;
  const int generation=tab->document_generation;CefRefPtr<BrowserWindow> self=this;
  CefRefPtr<LifecycleJob> job=new LifecycleJob([self,id,generation,frozen](bool success,const std::string& error){self->CompleteTabFreeze(id,generation,frozen,success,error);});
  job->Start(tab->browser,frozen);
}
void BrowserWindow::CompleteTabFreeze(int id,int generation,bool frozen,bool success,const std::string& error){
  auto* tab=FindTab(id);if(!tab||closing_)return;
  tab->lifecycle_pending=false;tab->suspension_error=error;
  if(tab->document_generation!=generation){if(frozen&&success){tab->frozen=true;SetTabFrozen(id,false);}return;}
  if(!success)return;
  tab->frozen=frozen;if(!frozen)tab->manually_paused=false;
  if(frozen&&(id==active_tab_id_||tab->camera_active||tab->microphone_active||!tab->playing_frames.empty())){SetTabFrozen(id,false);return;}
  if(frozen){
    auto config=settings_;
    if(!tab->incognito&&tab->profile_id!=active_profile_id_){auto saved=ReadJson(ProfileRoot(tab->profile_id)/L"soulu-settings.json");config=saved&&saved->GetType()==VTYPE_DICTIONARY?saved->GetDictionary():initial_settings_;}
    if(config&&config->GetBool("memorySaver"))tab->browser->GetHost()->ExecuteDevToolsMethod(0,"HeapProfiler.collectGarbage",nullptr);
  }
  EmitState();
}
void BrowserWindow::ApplyPerformancePolicy(bool immediate){
  if(closing_)return;
  const auto now=GetTickCount64();
  std::map<std::string,CefRefPtr<CefDictionaryValue>> configs;configs[active_profile_id_]=settings_;
  for(auto& tab:tabs_){
    if(!tab.browser)continue;
    if(tab.id==active_tab_id_){tab.suspension_eligible=false;tab.hidden_since=0;tab.manually_paused=false;SetTabFrozen(tab.id,false);continue;}
    if(!tab.hidden_since)tab.hidden_since=now;
    // Profile-local policy is retained even while another profile is active.
    auto config=tab.incognito?settings_:configs[tab.profile_id];
    if(!config){auto saved=ReadJson(ProfileRoot(tab.profile_id)/L"soulu-settings.json");config=saved&&saved->GetType()==VTYPE_DICTIONARY?saved->GetDictionary():initial_settings_;configs[tab.profile_id]=config;}
    const std::string mode=config->GetString("performanceMode");
    bool eligible=mode!="performance"&&(immediate||tab.manually_paused||mode=="eco"||config->GetBool("freezeBackgroundTabs"));
    eligible=eligible&&!tab.pinned&&!tab.camera_active&&!tab.microphone_active&&tab.playing_frames.empty()&&!tab.loading&&!tab.main_loading&&WebOrigin(tab.url).size()>0;
    for(size_t i=0;i<downloads_->GetSize();++i){auto d=downloads_->GetDictionary(i);if(d&&d->GetInt("tabId")==tab.id&&d->GetString("state")=="progressing")eligible=false;}
    const auto host=SiteDomain(tab.url);std::istringstream lines(config->GetString("performanceExclusions").ToString());std::string domain;
    while(std::getline(lines,domain)){const auto first=domain.find_first_not_of(" \t\r"),last=domain.find_last_not_of(" \t\r");if(first==std::string::npos)continue;domain=domain.substr(first,last-first+1);std::transform(domain.begin(),domain.end(),domain.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});if(host==domain||(host.size()>domain.size()&&host.compare(host.size()-domain.size(),domain.size(),domain)==0&&host[host.size()-domain.size()-1]=='.'))eligible=false;}
    tab.suspension_eligible=eligible;
    if(!eligible){tab.manually_paused=false;SetTabFrozen(tab.id,false);continue;}
    const std::string timeout=config->GetString("backgroundTabTimeout");
    const ULONGLONG seconds=mode=="eco"||timeout=="60"?60:timeout=="900"?900:timeout=="1800"?1800:300;
    if(immediate)tab.manually_paused=true;
    if(tab.manually_paused||now-tab.hidden_since>=seconds*1000)SetTabFrozen(tab.id,true);
  }
}
void BrowserWindow::CancelHomeFocus(){
  if(auto* tab=ActiveTab()){tab->focus_home_on_load=false;tab->pending_home_input.clear();tab->pending_home_submit=false;}
}
void BrowserWindow::DismissAddressSuggestions(){
  if(!shell_)return;
  const bool resized=suggestions_height_!=0;suggestions_height_=0;
  // Cancel a pending query too, even before its popup has acquired a height.
  shell_->GetMainFrame()->ExecuteJavaScript("window.dispatchEvent(new Event('sonect-dismiss-address'))",shell_->GetMainFrame()->GetURL(),0);
  if(resized)Layout();
}
void BrowserWindow::UpdateLoading(int id, bool loading, bool can_go_back) {
  if (auto* tab = FindTab(id)) {
    tab->loading = loading&&tab->url!="soulu://home"&&!(tab->browser&&IsHomeUi(tab->browser->GetMainFrame()->GetURL())); tab->can_go_back = can_go_back;
    if(!loading)tab->main_loading=false;
  }
  if (!loading && overview_visible_ && id == active_tab_id_) CaptureThumbnail();
  EmitState();
}

void BrowserWindow::UpdateDownload(int tab_id, CefRefPtr<CefDownloadItem> item) {
  auto* tab=FindTab(tab_id);if(!tab)return;
  auto row = CefDictionaryValue::Create();
  row->SetInt("id", static_cast<int>(item->GetId()));
  row->SetInt("tabId",tab_id);
  row->SetString("filename", item->GetSuggestedFileName());
  row->SetDouble("receivedBytes", static_cast<double>(item->GetReceivedBytes()));
  row->SetDouble("totalBytes", static_cast<double>(item->GetTotalBytes()));
  row->SetString("state", item->IsComplete() ? "completed" : item->IsCanceled() ? "cancelled" : "progressing");
  row->SetString("profileId", tab->incognito?"__incognito__":tab->profile_id);
  bool replaced = false;
  for (size_t i = 0; i < downloads_->GetSize(); ++i) {
    auto current = downloads_->GetDictionary(i);
    if (current && current->GetInt("id") == static_cast<int>(item->GetId())) {
      downloads_->SetDictionary(i, row); replaced = true; break;
    }
  }
  if (!replaced) downloads_->SetDictionary(downloads_->GetSize(), row);
  Emit("downloads", Wrap(ProfileDownloads()));
}

CefRefPtr<CefListValue> BrowserWindow::ProfileBookmarks() const {
  auto result = CefListValue::Create();
  size_t output = 0;
  const std::string profile = VisibleProfileId();
  for (size_t i = 0; i < bookmarks_->GetSize(); ++i) {
    auto item = bookmarks_->GetDictionary(i);
    if (item && item->GetString("profileId") == profile)
      result->SetDictionary(output++, item->Copy(false));
  }
  return result;
}

CefRefPtr<CefListValue> BrowserWindow::ProfileDownloads() const {
  auto result = CefListValue::Create();
  size_t output = 0;
  const std::string profile = VisibleProfileId();
  for (size_t i = 0; i < downloads_->GetSize(); ++i) {
    auto item = downloads_->GetDictionary(i);
    if (item && item->GetString("profileId") == profile)
      result->SetDictionary(output++, item->Copy(false));
  }
  return result;
}

bool BrowserWindow::SaveBookmarks(CefRefPtr<CefListValue> rows) const {
  const auto path=UserDataDirectory()/L"bookmarks.json";
  const auto temp=UserDataDirectory()/L"bookmarks.json.tmp";
  {std::ofstream file(temp,std::ios::binary|std::ios::trunc); auto persistent=CefListValue::Create();
    for(size_t i=0;i<rows->GetSize();++i) {auto row=rows->GetDictionary(i);if(row && row->GetString("profileId")!="__incognito__") persistent->SetDictionary(persistent->GetSize(),row->Copy(false));}
    auto json=CefWriteJSON(Wrap(persistent),JSON_WRITER_PRETTY_PRINT);
    if(json.empty()||json.size()>32*1024*1024)return false;
    file<<json; file.flush(); if(!file.good()) return false;}
  return MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE;
}

bool BrowserWindow::BookmarksBarVisible() const {
  const auto mode=settings_->GetString("bookmarksBarMode").ToString();
  if(settings_->GetString("bookmarksBarPosition")=="hidden") return false;
  if(mode=="always") return true;
  if(mode=="auto") return bookmarks_auto_visible_;
  if(mode!="newTab" && mode!="home") return false;
  const auto* tab=const_cast<BrowserWindow*>(this)->ActiveTab();
  if(!tab) return false;
  if(mode=="newTab" && (tab->url.empty()||tab->url=="about:blank"))return true;
  const auto config=PageSettings(*tab);
  const auto expected=PageUrl(mode=="newTab"?"newTab":"home",config);
  if(tab->url==expected)return true;
  CefURLParts parts;
  return CefParseURL(expected,parts) && tab->url==CefString(&parts.spec).ToString();
}

void BrowserWindow::StoreThumbnail(int id, const std::string& url, const std::string& data) {
  auto* tab=FindTab(id);
  if(!tab || tab->url!=url || data.size()>2*1024*1024) return;
  tab->thumbnail=data;
  size_t bytes=0; for(const auto& item:tabs_) bytes+=item.thumbnail.size();
  for(auto& item:tabs_) {if(bytes<=24*1024*1024) break; if(item.id!=id) {bytes-=item.thumbnail.size();item.thumbnail.clear();}}
  if(overview_visible_) EmitState();
}

void BrowserWindow::CaptureThumbnail() {
  auto* tab=ActiveTab();
  if(!tab||!tab->browser||IsIconic(hwnd_))return;
  const HWND child=tab->browser->GetHost()->GetWindowHandle();
  RECT bounds={};
  if(!IsWindowVisible(child)||!GetClientRect(child,&bounds)||bounds.right<2||bounds.bottom<2)return;
  // Read the already composed, foreground viewport before hiding this tab.
  // Page.captureScreenshot keeps a capturer alive while awaiting a new frame;
  // switching a native Chrome child can strand that request in
  // HiddenButPainting, preventing its renderer from ever freezing.
  const HWND foreground=GetForegroundWindow();
  if(!foreground||GetAncestor(foreground,GA_ROOT)!=hwnd_)return;
  POINT origin={0,0};if(!ClientToScreen(child,&origin))return;
  const double scale=std::min({1.0,480.0/bounds.right,320.0/bounds.bottom});
  const int width=std::max(1,static_cast<int>(std::round(bounds.right*scale)));
  const int height=std::max(1,static_cast<int>(std::round(bounds.bottom*scale)));
  HDC screen=GetDC(nullptr);if(!screen)return;
  HDC memory=CreateCompatibleDC(screen);
  BITMAPINFO info={};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;
  info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
  void* pixels=nullptr;HBITMAP bitmap=memory?CreateDIBSection(screen,&info,DIB_RGB_COLORS,&pixels,nullptr,0):nullptr;
  std::string data;
  if(bitmap&&pixels){
    const auto previous=SelectObject(memory,bitmap);SetStretchBltMode(memory,HALFTONE);SetBrushOrgEx(memory,0,0,nullptr);
    if(StretchBlt(memory,0,0,width,height,screen,origin.x,origin.y,bounds.right,bounds.bottom,SRCCOPY|CAPTUREBLT)){
      const size_t size=static_cast<size_t>(width)*height*4;
      auto* bytes=static_cast<unsigned char*>(pixels);for(size_t i=3;i<size;i+=4)bytes[i]=255;
      auto image=CefImage::CreateImage();
      if(image->AddBitmap(1.0f,width,height,CEF_COLOR_TYPE_BGRA_8888,CEF_ALPHA_TYPE_OPAQUE,pixels,size)){
        int encoded_width=0,encoded_height=0;auto jpeg=image->GetAsJPEG(1.0f,70,encoded_width,encoded_height);
        if(jpeg&&jpeg->GetSize()<=2*1024*1024){std::vector<unsigned char> encoded(jpeg->GetSize());jpeg->GetData(encoded.data(),encoded.size(),0);
          data="data:image/jpeg;base64,"+CefBase64Encode(encoded.data(),encoded.size()).ToString();}
      }
    }
    SelectObject(memory,previous);
  }
  if(bitmap)DeleteObject(bitmap);if(memory)DeleteDC(memory);ReleaseDC(nullptr,screen);
  if(!data.empty())StoreThumbnail(tab->id,tab->url,data);
}

bool BrowserWindow::HandleFullscreenKey(int key) {
  if (key == VK_F11) {
    browser_fullscreen_ = !browser_fullscreen_;
    if (!browser_fullscreen_ && content_fullscreen_id_) {
      if (auto* tab = FindTab(content_fullscreen_id_); tab && tab->browser)
        tab->browser->GetHost()->ExitFullscreen(true);
      content_fullscreen_id_ = 0;
    }
    UpdateFullscreen();
    return true;
  }
  if (key == VK_ESCAPE && content_fullscreen_id_) {
    if (auto* tab = FindTab(content_fullscreen_id_); tab && tab->browser)
      tab->browser->GetHost()->ExitFullscreen(!browser_fullscreen_);
    return true;
  }
  if (key == VK_ESCAPE && browser_fullscreen_) {
    browser_fullscreen_ = false;
    UpdateFullscreen();
    return true;
  }
  return false;
}

void BrowserWindow::ContentFullscreen(int id, bool fullscreen) {
  CEF_REQUIRE_UI_THREAD();
  if (fullscreen && id != active_tab_id_) return;
  if (fullscreen) content_fullscreen_id_ = id;
  else if (content_fullscreen_id_ == id) content_fullscreen_id_ = 0;
  UpdateFullscreen();
}

void BrowserWindow::FitFullscreenMonitor() {
  MONITORINFO monitor = {sizeof(monitor)};
  if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return;
  const auto& r = monitor.rcMonitor;
  SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right-r.left, r.bottom-r.top,
      SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOCOPYBITS);
}

void BrowserWindow::SetCaptionHover(bool hovered) {
  if(caption_hovered_==hovered)return;
  caption_hovered_=hovered;
  if(shell_)shell_->GetMainFrame()->ExecuteJavaScript(
      hovered ? "document.body.dataset.nativeCaptionHover='true'" : "delete document.body.dataset.nativeCaptionHover", "", 0);
}
void BrowserWindow::SetCaptionPressed(bool pressed) {
  if (caption_pressed_ == pressed) return;
  caption_pressed_ = pressed;
  if (shell_) shell_->GetMainFrame()->ExecuteJavaScript(
      pressed ? "document.body.dataset.nativeCaptionPressed='true'"
              : "delete document.body.dataset.nativeCaptionPressed",
      shell_->GetMainFrame()->GetURL(), 0);
}

void BrowserWindow::UpdateFullscreen() {
  CEF_REQUIRE_UI_THREAD();
  const bool fullscreen = Fullscreen();
  if (fullscreen != fullscreen_applied_) {
    DismissSonectMenus(hwnd_);
    if (fullscreen) {
      fullscreen_placement_.length = sizeof(WINDOWPLACEMENT);
      if (!GetWindowPlacement(hwnd_, &fullscreen_placement_)) return;
      GetWindowRect(hwnd_, &fullscreen_bounds_);
      fullscreen_style_ = GetWindowLongPtrW(hwnd_, GWL_STYLE);
      fullscreen_applied_ = true;
      // Preserve the original placement once across nested HTML5/F11 changes.
      // Keep the window on its current monitor even when restoring a zoomed HWND.
      MONITORINFO monitor = {sizeof(monitor)};
      GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor);
      ShowWindow(hwnd_, SW_RESTORE);
      SetWindowLongPtrW(hwnd_, GWL_STYLE,
          fullscreen_style_ & ~(WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_MAXIMIZE));
      const auto& r = monitor.rcMonitor;
      SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right-r.left, r.bottom-r.top,
          SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOCOPYBITS);
    } else {
      fullscreen_applied_ = false;
      SetWindowLongPtrW(hwnd_, GWL_STYLE, fullscreen_style_ & ~WS_MAXIMIZE);
      SetWindowPlacement(hwnd_, &fullscreen_placement_);
      if (fullscreen_placement_.showCmd != SW_SHOWMAXIMIZED &&
          MonitorFromRect(&fullscreen_bounds_, MONITOR_DEFAULTTONULL)) {
        // Snapped restored windows can retain a different rcNormalPosition.
        // Restore their actual rectangle rather than the unsnapped placement.
        const auto& r = fullscreen_bounds_;
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right-r.left, r.bottom-r.top,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
      }
      SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
          SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
  }
  ApplyWindowAppearance();
  Layout();
  EmitState();
  if (auto* tab = ActiveTab(); fullscreen && tab && tab->browser)
    FocusContent(tab);
}

CefRefPtr<CefDictionaryValue> BrowserWindow::AdaptiveToolbarState() const {
  auto frame = CefDictionaryValue::Create();
  frame->SetBool("active", adaptive_initialized_);
  frame->SetDouble("height", adaptive_height_);
  frame->SetDouble("progress", adaptive_progress_);
  frame->SetBool("expanded", adaptive_expanded_);
  frame->SetBool("running", adaptive_running_);
  frame->SetInt("duration", adaptive_duration_);
  frame->SetInt("revision", adaptive_revision_);
  return frame;
}

void BrowserWindow::UpdateShellFrameRate() {
  if(!shell_)return;
  const bool animated=adaptive_running_||sidebar_motion_||bookmarks_motion_running_||GetTickCount64()<shell_motion_until_;
  const int rate=animated?motion::kShellMotionFrameRate:motion::kShellIdleFrameRate;
  if(rate==shell_frame_rate_)return;
  shell_frame_rate_=rate;
  shell_->GetHost()->SetWindowlessFrameRate(rate);
}

void BrowserWindow::KeepShellMotionFor(int duration) {
  const ULONGLONG until=GetTickCount64()+std::clamp(duration,0,600);
  if(until<=shell_motion_until_)return;
  shell_motion_until_=until;
  UpdateShellFrameRate();
  const auto generation=++shell_motion_generation_;
  CefRefPtr<BrowserWindow> self=this;
  CefPostDelayedTask(TID_UI,new FunctionTask([self,generation](){
    if(generation!=self->shell_motion_generation_)return;
    self->shell_motion_until_=0;
    self->UpdateShellFrameRate();
  }),std::clamp(duration,0,600));
}

void BrowserWindow::SyncAdaptiveToolbar() {
  if (EffectiveSettings()->GetString("layout") != "adaptive") {
    if (adaptive_initialized_) {
      ++adaptive_generation_;
      adaptive_initialized_ = adaptive_running_ = false;
      UpdateShellFrameRate();
    }
    return;
  }
  const std::string profile = VisibleProfileId();
  const auto count = std::count_if(tabs_.begin(), tabs_.end(), [&](const Tab& tab) {
    if(tab.closing)return false;
    return tab.incognito ? profile == "__incognito__" : tab.profile_id == profile;
  });
  const bool expanded = count > 1;
  const double target = expanded ? geometry::adaptiveExpandedToolbar : geometry::adaptiveSingleToolbar;
  if (!adaptive_initialized_ || Fullscreen()) {
    ++adaptive_generation_;
    adaptive_initialized_ = true;
    adaptive_expanded_ = expanded;
    adaptive_running_ = false;
    adaptive_height_ = target;
    adaptive_progress_ = expanded ? 1 : 0;
    ++adaptive_revision_;
    UpdateShellFrameRate();
    return;
  }
  if (expanded == adaptive_expanded_) return;
  adaptive_expanded_ = expanded;
  adaptive_from_height_ = adaptive_height_;
  adaptive_from_progress_ = adaptive_progress_;
  adaptive_started_ = 0; // Start the clock on the first runnable UI frame.
  BOOL animate = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
  adaptive_duration_ = animate ? motion::kAdaptiveToolbarMs : motion::kReducedAdaptiveToolbarMs;
  adaptive_running_ = true;
  ++adaptive_revision_;
  const unsigned generation = ++adaptive_generation_;
  UpdateShellFrameRate();
  CefRefPtr<BrowserWindow> self = this;
  CefPostDelayedTask(TID_UI, new FunctionTask([self,generation] {
    self->AdvanceAdaptiveToolbar(generation);
  }), 16);
}

void BrowserWindow::AdvanceAdaptiveToolbar(unsigned generation) {
  if (generation != adaptive_generation_ || closing_ || !hwnd_ || !adaptive_running_) return;
  if(!adaptive_started_)adaptive_started_=GetTickCount64();
  const double t = std::clamp(static_cast<double>(GetTickCount64() - adaptive_started_) /
      adaptive_duration_, 0.0, 1.0);
  const double remaining = 1 - t;
  const double eased = 1 - remaining * remaining * remaining;
  const double target = adaptive_expanded_ ? geometry::adaptiveExpandedToolbar : geometry::adaptiveSingleToolbar;
  adaptive_height_ = adaptive_from_height_ + (target - adaptive_from_height_) * eased;
  adaptive_progress_ = adaptive_from_progress_ + ((adaptive_expanded_ ? 1.0 : 0.0) - adaptive_from_progress_) * eased;
  adaptive_running_ = t < 1;
  ++adaptive_revision_;
  Layout();
  Emit("adaptiveGeometry", Wrap(AdaptiveToolbarState()));
  if (!adaptive_running_) {
    UpdateShellFrameRate();
    EmitState();
    return;
  }
  CefRefPtr<BrowserWindow> self = this;
  CefPostDelayedTask(TID_UI, new FunctionTask([self,generation] {
    self->AdvanceAdaptiveToolbar(generation);
  }), 16);
}

namespace {
double BookmarksDockWidth(double client_width) {
  return std::min({276.0, std::max(156.0, client_width - 510), client_width * .35});
}

double MonotonicMilliseconds() {
  return std::chrono::duration<double, std::milli>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

double UnixMilliseconds() {
  return std::chrono::duration<double, std::milli>(
      std::chrono::system_clock::now().time_since_epoch()).count();
}

constexpr int kBookmarksDurationMs = 220;
constexpr int kBookmarksStartDelayMs = 50;
}  // namespace

double BrowserWindow::BookmarksWidth(double client_width) const {
  if (Fullscreen()) return 0;
  const bool open = sidebar_visible_ && bookmarks_sidebar_;
  if (!bookmarks_motion_running_) return open ? BookmarksDockWidth(client_width) : 0;
  const double elapsed = MonotonicMilliseconds() - bookmarks_motion_start_;
  const double progress = std::clamp(elapsed / bookmarks_motion_duration_, 0.0, 1.0);
  const double eased = progress == 0 || progress == 1 ? progress : motion::EaseOut(static_cast<float>(progress));
  return bookmarks_motion_from_ + (bookmarks_motion_to_ - bookmarks_motion_from_) * eased;
}

void BrowserWindow::StartBookmarksMotion(bool open) {
  // Match Gecko's shared timeline. The lead time lets the OSR surface resize
  // and the renderer start the same width animation before the page moves.
  BOOL animate = TRUE;
  SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
  bookmarks_motion_duration_ = animate && !Fullscreen() ? kBookmarksDurationMs : 0;
  const int delay = bookmarks_motion_duration_ ? kBookmarksStartDelayMs : 0;
  bookmarks_motion_start_ = MonotonicMilliseconds() + delay;
  bookmarks_motion_epoch_ = UnixMilliseconds() + delay;
  RECT client{};
  GetClientRect(hwnd_, &client);
  const double scale = GetDpiForWindow(hwnd_) / 96.0;
  bookmarks_motion_to_ = open ? BookmarksDockWidth(std::ceil(client.right / scale)) : 0;
  bookmarks_motion_running_ = bookmarks_motion_duration_ > 0;
  const unsigned generation = ++bookmarks_motion_generation_;
  UpdateShellFrameRate();
  if (!bookmarks_motion_running_) return;
  CefRefPtr<BrowserWindow> self = this;
  CefPostDelayedTask(TID_UI, new FunctionTask([self, generation] {
    self->AdvanceBookmarksMotion(generation);
  }), delay);
}

void BrowserWindow::AdvanceBookmarksMotion(unsigned generation) {
  if (generation != bookmarks_motion_generation_ || closing_ || !hwnd_) return;
  bookmarks_motion_running_ = MonotonicMilliseconds() < bookmarks_motion_start_ + bookmarks_motion_duration_;
  Layout();
  if (!bookmarks_motion_running_) {
    UpdateShellFrameRate();
    return;
  }
  CefRefPtr<BrowserWindow> self = this;
  CefPostDelayedTask(TID_UI, new FunctionTask([self, generation] {
    self->AdvanceBookmarksMotion(generation);
  }), 16);
}

BrowserWindow::Geometry BrowserWindow::CurrentGeometry() const {
  RECT client = {}; GetClientRect(hwnd_, &client);
  const float scale = GetDpiForWindow(hwnd_) / 96.0f;
  const auto px = [scale](int value) { return static_cast<int>(std::round(value * scale)); };
  Geometry g = {};
  g.scale = scale;
  g.width = std::max(1L, client.right - client.left);
  g.height = std::max(1L, client.bottom - client.top);
  const std::string layout = EffectiveSettings()->GetString("layout");
  const double height = layout == "adaptive" ? adaptive_height_ :
      layout == "classic" ? geometry::classicToolbar : geometry::mainToolbar;
  const int bookmarks = BookmarksBarVisible() ? geometry::bookmarks : 0;
  g.toolbar = static_cast<int>(std::round((height + bookmarks) * scale));
  if (Fullscreen()) g.toolbar = 0;
  g.panel = px(std::max(0, right_panel_width_));
  if (Fullscreen()) g.panel = 0;
  const auto* active=const_cast<BrowserWindow*>(this)->ActiveTab();
  // Use a stable off-screen render surface during the motion. The toolbar's
  // visible edge still follows g.toolbar and the document's native position.
  const bool animating = layout == "adaptive" && adaptive_running_ && !Fullscreen();
  const int shell_toolbar = animating ? px(geometry::adaptiveExpandedToolbar + bookmarks) : g.toolbar;
  g.shell_height = (active&&active->reader_active) || !permission_requests_.empty() || popover_visible_ || overview_visible_ || sidebar_visible_ || sidebar_motion_ || bookmarks_motion_running_ || g.panel > 0 ? g.height :
      std::min(g.height, std::max(shell_toolbar, px(suggestions_height_)));
  const auto* page=const_cast<BrowserWindow*>(this)->ActiveTab();
  const int inset=EffectiveSettings()->GetBool("mattePanel") && page && !Fullscreen() ?
      g.toolbar-static_cast<int>(std::round(std::clamp(page->scroll_y*scale,0.0,double(g.toolbar)))) : g.toolbar;
  const int left = static_cast<int>(std::round(BookmarksWidth(std::ceil(g.width / scale)) * scale));
  g.content = CefRect(left, inset,
      std::max(1, g.width - left - g.panel), std::max(1, g.height - inset));
  return g;
}

void BrowserWindow::Layout() {
  CEF_REQUIRE_UI_THREAD();
  if (!hwnd_ || IsIconic(hwnd_)) return;
  SyncAdaptiveToolbar();
  if(auto* active=ActiveTab())SetTabFrozen(active->id,false);
  const auto g = CurrentGeometry();
  struct Position { HWND hwnd, after; int x, y, width, height; UINT flags; };
  std::vector<Position> positions;
  constexpr UINT flags = SWP_NOACTIVATE | SWP_NOCOPYBITS;
  const std::string profile = VisibleProfileId();
  auto* shown = ActiveTab();
  if (adaptive_initialized_ && shown && !shown->browser && !Fullscreen()) {
    // The new tab enters the row immediately. Keep the old native view
    // visible until the new view is attached so the root never flashes.
    auto* previous = FindTab(shown_content_tab_id_);
    if (previous && previous->browser && !previous->closing &&
        previous->incognito == shown->incognito && previous->profile_id == shown->profile_id)
      shown = previous;
  }
  shown_content_tab_id_ = shown && shown->browser ? shown->id : 0;
  if (shown && shown->chrome_host && shown_content_tab_id_)
    shown->chrome_host->SetVisible(true, false);
  for (auto& tab : tabs_) {
    if (!tab.browser) continue;
    HWND child = tab.browser->GetHost()->GetWindowHandle();
    const bool belongs = tab.incognito ? profile == "__incognito__" : tab.profile_id == profile;
    // The opaque shell overview covers the existing active view. Keeping that
    // view mapped lets an asynchronous compositor screenshot finish reliably.
    const bool visible = belongs && !tab.closing && tab.id == shown_content_tab_id_;
    if(tab.chrome_host && !visible)tab.chrome_host->SetVisible(false,false);
    if ((adaptive_running_ || bookmarks_motion_running_) && !visible &&
        !(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
    positions.push_back({child, HWND_BOTTOM, g.content.x, g.content.y, g.content.width, g.content.height,
        (adaptive_initialized_ ? SWP_NOACTIVATE : flags) | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW)});
  }
  const auto theme=EffectiveSettings()->GetString("theme").ToString();
  const bool dark=theme=="dark"||(theme=="system"&&IsWindowsDarkMode());
  HWND page_glass=UpdatePageGlass(hwnd_,g.width,g.toolbar+static_cast<int>(12*g.scale),g.scale,EffectiveSettings()->GetBool("mattePanel")&&!Fullscreen()&&shell_&&surface_&&ActiveTab()&&ActiveTab()->browser&&IsWindowVisible(hwnd_),dark);
  native_blur_=page_glass!=nullptr;
  if(page_glass) positions.push_back({page_glass,HWND_TOP,0,0,g.width,g.toolbar+static_cast<int>(12*g.scale),flags|SWP_SHOWWINDOW});
  if (surface_) {
    surface_->PrepareResize(g.width, g.shell_height, g.scale);
    const auto* active = ActiveTab();
    const bool shell_visible = !Fullscreen() || (active && active->reader_active) || !permission_requests_.empty();
    positions.push_back({surface_->hwnd(), resize_border_ ? resize_border_ : HWND_TOP,
        0, 0, g.width, g.shell_height, flags | (shell_visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW)});
  }
  if(resize_border_){
    if(!IsZoomed(hwnd_) && !Fullscreen()){
      const int edge=static_cast<int>(std::round(6 * g.scale));
      HRGN ring=CreateRectRgn(0,0,g.width,g.height),inside=CreateRectRgn(edge,edge,g.width-edge,g.height-edge);
      CombineRgn(ring,ring,inside,RGN_DIFF);DeleteObject(inside);
      SetWindowRgn(resize_border_,ring,FALSE);
    }
    positions.push_back({resize_border_, HWND_TOP, 0, 0, g.width, g.height,
        flags | (IsZoomed(hwnd_) || Fullscreen() ? SWP_HIDEWINDOW : SWP_SHOWWINDOW)});
  }
  // Bridge events (for example suggestion updates) can request layout without
  // changing geometry. Do not invalidate or reposition those surfaces again.
  positions.erase(std::remove_if(positions.begin(), positions.end(), [this](const Position& p) {
    RECT actual = {};
    if (!GetWindowRect(p.hwnd, &actual)) return false;
    MapWindowPoints(nullptr, hwnd_, reinterpret_cast<POINT*>(&actual), 2);
    const bool visible = (GetWindowLongPtrW(p.hwnd, GWL_STYLE) & WS_VISIBLE) != 0;
    return actual.left == p.x && actual.top == p.y &&
        actual.right - actual.left == p.width && actual.bottom - actual.top == p.height &&
        visible == ((p.flags & SWP_SHOWWINDOW) != 0);
  }), positions.end());
  if (!positions.empty()) {
    HDWP batch = BeginDeferWindowPos(static_cast<int>(positions.size()));
    for (const auto& p : positions) {
      if (!batch) break;
      batch = DeferWindowPos(batch, p.hwnd, p.after, p.x, p.y, p.width, p.height, p.flags);
    }
    if (!batch || !EndDeferWindowPos(batch)) {
      // A failed deferred batch must not leave the hosts at previous bounds.
      for (const auto& p : positions)
        SetWindowPos(p.hwnd, p.after, p.x, p.y, p.width, p.height, p.flags);
    }
  }
  if(page_glass&&surface_)SetWindowPos(page_glass,surface_->hwnd(),0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
  if(auto* page=ActiveTab();page&&page->browser){
    const double cover=Fullscreen()||!EffectiveSettings()->GetBool("mattePanel")?0:(g.toolbar-g.content.y)/g.scale;
    if(page->glass_inset!=cover){page->glass_inset=cover;
      auto frame=page->browser->GetMainFrame();
      if(frame)frame->ExecuteJavaScript("window.__sonectApplyGlassInset&&window.__sonectApplyGlassInset("+std::to_string(cover)+")",frame->GetURL(),0);
    }
  }
  ResizeFrostedBackdrop(hwnd_, g.width, std::min(g.height, g.toolbar));
  if (surface_) surface_->CommitResize();
  if (settings_overlay_) { settings_overlay_->Layout(); BlockSettingsBackground(true); }
}

void BrowserWindow::PageScroll(int tab_id,double y) {
  if(!std::isfinite(y))return;
  auto* tab=FindTab(tab_id);if(!tab)return;
  const double next=std::clamp(y,0.0,10000000.0);
  if(std::abs(tab->scroll_y-next)<.5)return;
  tab->scroll_y=next;
  if(tab_id==active_tab_id_&&EffectiveSettings()->GetBool("mattePanel"))Layout();
}

void BrowserWindow::ApplyContentTheme() {
  const auto theme=EffectiveSettings()->GetString("theme").ToString();
  const auto variant=theme=="dark"?CEF_COLOR_VARIANT_DARK:theme=="light"?CEF_COLOR_VARIANT_LIGHT:CEF_COLOR_VARIANT_SYSTEM;
  for(const auto& profile:profiles_)if(profile.context)profile.context->SetChromeColorScheme(variant,0);
  if(incognito_context_)incognito_context_->SetChromeColorScheme(variant,0);
  const bool dark = EffectiveSettings()->GetString("theme") == "dark" ||
      (EffectiveSettings()->GetString("theme") == "system" && IsWindowsDarkMode());
  for (auto& tab : tabs_) {
    if (!tab.browser || (tab.url != "about:blank" && tab.url != "soulu://home")) continue;
    auto frame = tab.browser->GetMainFrame();
    if (frame && frame->GetURL().ToString().find("/ui/start.html") != std::string::npos)
      frame->ExecuteJavaScript(std::string("document.body.dataset.theme='") + (dark ? "dark" : "light") + "';document.documentElement.style.background='" + (dark ? "#08090b" : "#fafafa") + "';", frame->GetURL(), 0);
  }
  RefreshHomePages();
}

CefRefPtr<CefDictionaryValue> BrowserWindow::State() const {
  auto state = CefDictionaryValue::Create();
  if(!permission_requests_.empty()&&!settings_overlay_){
    const auto& request=permission_requests_.front();
    if(request.tab_id==active_tab_id_){auto prompt=CefDictionaryValue::Create();
      prompt->SetInt("id",request.id);prompt->SetInt("tabId",request.tab_id);
      prompt->SetInt("generation",request.generation);prompt->SetString("origin",request.origin);
      prompt->SetString("domain",SiteDomain(request.origin));auto names=CefListValue::Create();
      for(size_t i=0;i<request.permissions.size();++i)names->SetString(i,request.permissions[i]);
      prompt->SetList("permissions",names);state->SetDictionary("permissionPrompt",prompt);
    }
  }
  const auto client = CurrentGeometry();
  state->SetBool("pageGlassReady",native_blur_);
  state->SetInt("pageGlassError",PageGlassError(hwnd_));
  state->SetDictionary("adaptiveToolbar", AdaptiveToolbarState());
  state->SetInt("clientHeight", static_cast<int>(std::ceil(client.height / client.scale)));
  state->SetBool("settingsOverlayOpen", settings_overlay_ != nullptr);
  state->SetBool("settingsOverlayReady", settings_overlay_ && settings_overlay_->ready());
  state->SetDouble("settingsOverlayProgress", settings_overlay_ ? settings_overlay_->progress() : 0);
  state->SetInt("settingsOverlayDuration", settings_overlay_ ? settings_overlay_->duration() : 260);
  state->SetInt("settingsOverlayTicks", settings_overlay_ ? settings_overlay_->ticks() : 0);
  auto list = CefListValue::Create();
  size_t output_index = 0;
  const std::string visible_profile = VisibleProfileId();
  for (size_t i = 0; i < tabs_.size(); ++i) {
    const auto& tab = tabs_[i];
    if (tab.closing) continue;
    if (tab.incognito ? visible_profile != "__incognito__"
                      : tab.profile_id != visible_profile) continue;
    auto row = CefDictionaryValue::Create();
    row->SetInt("id", tab.id);
    row->SetInt("generation",tab.document_generation);
    row->SetBool("translationResetting",tab.translation_resetting);
    const bool is_settings = tab.url.find("/ui/settings.html") != std::string::npos;
    row->SetString("title", is_settings
        ? (EffectiveSettings()->GetString("language") == "en" ? "Settings" : "Настройки")
        : tab.title);
    row->SetString("url", tab.url == "about:blank" ? "" :
        (is_settings ? "sonect://settings" : tab.url));
    row->SetString("label", tab.url == "about:blank" ? "" :
        (is_settings ? "Настройки Sonect" : tab.url));
    row->SetString("favicon", tab.favicon);
    if (overview_visible_) row->SetString("thumbnail", tab.thumbnail);
    row->SetBool("loading", tab.loading&&tab.url!="soulu://home");
    row->SetBool("suspended",tab.frozen);
    row->SetBool("suspensionPending",tab.lifecycle_pending);
    row->SetBool("suspensionEligible",tab.suspension_eligible);
    row->SetString("suspensionError",tab.suspension_error);
    row->SetBool("mainLoading",tab.main_loading);
    row->SetBool("audible", !tab.playing_frames.empty());
    row->SetBool("muted", tab.browser&&tab.browser->GetHost()->IsAudioMuted());
    row->SetBool("microphoneActive",tab.microphone_active);
    row->SetBool("cameraActive",tab.camera_active);
    row->SetBool("active", tab.id == active_tab_id_);
    row->SetBool("pinned", tab.pinned);
    row->SetBool("incognito", tab.incognito);
    list->SetDictionary(output_index++, row);
  }
  state->SetList("tabs", list);
  state->SetInt("activeTabId", active_tab_id_);
  state->SetBool("sidebarVisible", sidebar_visible_);
  state->SetBool("bookmarksSidebarVisible", sidebar_visible_ && bookmarks_sidebar_);
  if (bookmarks_motion_epoch_ > 0) {
    auto animation = CefDictionaryValue::Create();
    animation->SetBool("open", sidebar_visible_ && bookmarks_sidebar_);
    animation->SetString("from", std::to_string(bookmarks_motion_from_) + "px");
    animation->SetDouble("startAt", bookmarks_motion_epoch_);
    animation->SetInt("duration", bookmarks_motion_duration_);
    state->SetDictionary("bookmarksSidebarMotion", animation);
  }
  state->SetBool("overviewVisible", overview_visible_);
  auto* active=const_cast<BrowserWindow*>(this)->ActiveTab();
  state->SetBool("readerActive",active&&active->reader_active);
  state->SetBool("bookmarksBarVisible", BookmarksBarVisible());
  state->SetList("bookmarks", ProfileBookmarks());
  auto favorite_ids=active?PageSettings(*active)->GetList("homeFavoriteIds"):nullptr;
  state->SetList("homeFavoriteIds",favorite_ids?favorite_ids->Copy():CefListValue::Create());
  state->SetBool("maximized", IsZoomed(hwnd_) != FALSE);
  state->SetBool("fullscreen", Fullscreen());
  state->SetString("activeProfileId", active_profile_id_);
  state->SetBool("incognito", visible_profile == "__incognito__");
  auto profiles = CefListValue::Create();
  for (size_t i = 0; i < profiles_.size(); ++i) {
    auto profile = CefDictionaryValue::Create();
    profile->SetString("id", profiles_[i].id);
    profile->SetString("name", profiles_[i].name);
    profile->SetBool("active", profiles_[i].id == active_profile_id_);
    profiles->SetDictionary(i, profile);
  }
  state->SetList("profiles", profiles);
  auto update = CefDictionaryValue::Create();
  update->SetString("sonect", SONECT_VERSION_STRING);
  update->SetString("recommended", SONECT_VERSION_STRING);
  update->SetString("cef", EngineVersion(0, 3));
  update->SetString("chromium", EngineVersion(4, 4));
  update->SetBool("available", false);
  update->SetBool("security", false);
  state->SetDictionary("update", update);
  state->SetDictionary("settings", EffectiveSettings()->Copy(false));
  if (auto* tab = const_cast<BrowserWindow*>(this)->ActiveTab()) {
    auto page = CefDictionaryValue::Create();
    const bool is_settings =
        tab->url.find("/ui/settings.html") != std::string::npos;
    page->SetString("title", is_settings
        ? (EffectiveSettings()->GetString("language") == "en" ? "Settings" : "Настройки")
        : tab->title);
    page->SetString("url", tab->url == "about:blank" ? "" :
        (is_settings ? "sonect://settings" : tab->url));
    page->SetString("label", tab->url == "about:blank" ? "" :
        (is_settings ? "Настройки Sonect" : tab->url));
    page->SetString("favicon", tab->favicon);
    page->SetBool("loading", tab->loading&&tab->url!="soulu://home");
    page->SetBool("canGoBack", tab->can_go_back);
    page->SetInt("generation",tab->document_generation);
    state->SetDictionary("page", page);
  }
  return state;
}

std::string BrowserWindow::Json(CefRefPtr<CefValue> value) const {
  return CefWriteJSON(value, JSON_WRITER_DEFAULT);
}
std::string BrowserWindow::Json(CefRefPtr<CefDictionaryValue> dictionary) const {
  return Json(Wrap(dictionary));
}
void BrowserWindow::Reply(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback,
                          CefRefPtr<CefValue> value) { callback->Success(Json(value)); }
void BrowserWindow::Reply(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback,
                          CefRefPtr<CefDictionaryValue> value) { callback->Success(Json(value)); }
void BrowserWindow::ReplyEmpty(CefRefPtr<CefMessageRouterBrowserSide::Callback> callback) {
  Reply(callback, EmptyValue());
}
void BrowserWindow::Emit(const std::string& event, CefRefPtr<CefValue> value) {
  const std::string script =
      "window.__sonectEmit&&window.__sonectEmit(\"" + event + "\"," +
      Json(value) + ");";
  if (shell_ && shell_->GetMainFrame())
    shell_->GetMainFrame()->ExecuteJavaScript(
        script, shell_->GetMainFrame()->GetURL(), 0);
  if (settings_browser_ && settings_browser_->GetMainFrame())
    settings_browser_->GetMainFrame()->ExecuteJavaScript(script, settings_browser_->GetMainFrame()->GetURL(), 0);
}
void BrowserWindow::EmitState() { SyncAdaptiveToolbar(); Emit("state", Wrap(State())); }

void BrowserWindow::RequestFind() { if (settings_overlay_) { FocusSettings(); return; } if(surface_)surface_->Focus();Emit("requestFind",EmptyValue()); }

void BrowserWindow::ReaderDocumentNavigation(int id) {
  DismissSonectMenus(hwnd_);
  CancelSitePermissions(id);
  if(auto* tab=FindTab(id)){tab->scroll_y=0;tab->glass_inset=-1;}
  if(auto* tab=FindTab(id)){tab->home_controls_ready=false;HomeCancelVoice(tab->browser?tab->browser->GetIdentifier():0);++tab->home_voice_generation;++tab->document_generation;++tab->translation_generation;tab->translation_active=false;tab->translation_resetting=false;tab->main_loading=true;tab->reader_active=false;tab->reader_article=nullptr;}
  Layout();EmitState();
}
void BrowserWindow::ReaderDocumentLoaded(int id) {
  if(auto* tab=FindTab(id))tab->main_loading=false;
  EmitState();
}

CefRefPtr<CefDictionaryValue> BrowserWindow::ReaderPreferences(const Tab& tab) {
  const auto key=tab.incognito?"__incognito__":tab.profile_id;
  auto& prefs=reader_preferences_[key];if(prefs)return prefs->Copy(false);
  prefs=CefDictionaryValue::Create();prefs->SetString("theme","light");prefs->SetString("font","serif");
  prefs->SetInt("size",20);prefs->SetInt("width",1);prefs->SetInt("spacing",1);prefs->SetBool("images",true);
  // Validate persisted input through the same bounded schema as user edits.
  auto saved=tab.incognito?nullptr:ReadJson(ProfileRoot(key)/L"soulu-reader.json");
  if(saved&&saved->GetType()==VTYPE_DICTIONARY){auto d=saved->GetDictionary();
    const auto theme=d->GetString("theme").ToString(),font=d->GetString("font").ToString();
    if(IsReaderThemeSupported(theme))prefs->SetString("theme",theme);
    if(IsReaderFontSupported(font))prefs->SetString("font",font);
    if(d->HasKey("size"))prefs->SetInt("size",std::clamp(d->GetInt("size"),14,32));
    if(d->HasKey("width"))prefs->SetInt("width",std::clamp(d->GetInt("width"),0,2));
    if(d->HasKey("spacing"))prefs->SetInt("spacing",std::clamp(d->GetInt("spacing"),0,2));
    if(d->GetType("images")==VTYPE_BOOL)prefs->SetBool("images",d->GetBool("images"));
  }
  return prefs->Copy(false);
}

CefRefPtr<CefDictionaryValue> BrowserWindow::SiteSnapshot(int id) {
  auto result=CefDictionaryValue::Create();auto* tab=id?FindTab(id):ActiveTab();if(!tab)return result;
  result->SetInt("tabId",tab->id);result->SetString("url",tab->url);result->SetInt("generation",tab->document_generation);
  result->SetString("origin",WebOrigin(tab->url));result->SetString("domain",SiteDomain(tab->url));
  result->SetString("favicon",tab->favicon);result->SetBool("readerActive",tab->reader_active);
  auto entry=tab->browser?tab->browser->GetHost()->GetVisibleNavigationEntry():nullptr;
  auto ssl=entry?entry->GetSSLStatus():nullptr;
  result->SetBool("secureConnection",ssl&&ssl->IsSecureConnection()&&!CefIsCertStatusError(ssl->GetCertStatus()));
  result->SetBool("mainLoading",tab->main_loading);
  result->SetBool("readerAvailable",tab->reader_article!=nullptr&&!tab->main_loading);
  if(tab->reader_active&&tab->reader_article)result->SetDictionary("article",tab->reader_article->Copy(false));
  result->SetDictionary("preferences",ReaderPreferences(*tab));
  result->SetList("readerFonts",ReaderFontChoices());
  if(tab->browser)result->SetInt("zoom",static_cast<int>(std::round(100*std::pow(1.2,tab->browser->GetHost()->GetZoomLevel()))));
  auto policy=PolicyForTab(tab->id);if(policy)result->SetDictionary("rules",policy->Snapshot());
  if(tab->browser){auto client=static_cast<BrowserClient*>(tab->browser->GetHost()->GetClient().get());
    if(client)result->SetDictionary("adblock",client->AdBlockSnapshot());}
  return result;
}

void BrowserWindow::FinishReader(int id,const std::string& url,int generation,bool enter,
    CefRefPtr<CefDictionaryValue> article,CefRefPtr<CefMessageRouterBrowserSide::Callback> callback) {
  auto* tab=FindTab(id);
  if(!tab||tab->id!=active_tab_id_||tab->url!=url||tab->document_generation!=generation||tab->main_loading){
    callback->Failure(409,"Страница изменилась. Откройте меню заново.");return;}
  if(article&&(article->GetString("url")!=url||article->GetString("content").length()>1000000||
      article->GetString("content").empty()))article=nullptr;
  tab->reader_article=article?article->Copy(false):nullptr;
  if(enter&&!article){callback->Failure(422,"На этой странице не удалось выделить статью");return;}
  if(enter){tab->reader_active=true;overview_visible_=false;Layout();EmitState();if(surface_)surface_->Focus();}
  Reply(callback,SiteSnapshot());
}

bool BrowserWindow::HandleSiteAction(const std::string& action,CefRefPtr<CefValue> payload,
    CefRefPtr<CefMessageRouterBrowserSide::Callback> callback) {
  if(action.rfind("browser.site.",0)!=0)return false;
  auto* tab=ActiveTab();auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
  if(!tab||!tab->browser){callback->Failure(400,"Нет активной страницы");return true;}
  if(action=="browser.site.get"){Reply(callback,SiteSnapshot());return true;}
  // Every mutation and asynchronous result is bound to a particular document,
  // not whichever tab happens to be active when a bridge request arrives.
  if(!data||data->GetInt("tabId")!=tab->id||data->GetString("url")!=tab->url||
     data->GetInt("generation")!=tab->document_generation){callback->Failure(409,"Страница изменилась");return true;}
  if(action=="browser.site.reader.exit"){
    tab->reader_active=false;Layout();EmitState();Reply(callback,SiteSnapshot());return true;}
  if(action=="browser.site.reader.link"){
    const std::string url=data->GetString("target");
    if(!tab->reader_active||WebOrigin(url).empty()){callback->Failure(400,"Некорректная ссылка");return true;}
    const auto mode=data->GetString("mode").ToString();
    if(mode=="incognito")OpenIncognitoLink(tab->id,tab->browser,url);
    else if(mode=="background"||mode=="new")OpenTabFrom(tab->id,tab->browser,url,mode=="background");
    else if(mode=="current"){tab->reader_active=false;Layout();tab->browser->GetMainFrame()->LoadURL(url);EmitState();}
    else {callback->Failure(400,"Некорректное действие ссылки");return true;}
    ReplyEmpty(callback);return true;
  }
  if(action=="browser.site.reader.image"){
    const std::string target=data->GetString("target");auto policy=PolicyForTab(tab->id);
    if(!tab->reader_active||WebOrigin(target).empty()||
       BlockResource(tab->url,target,RT_IMAGE,policy&&policy->Blocking(tab->url))){callback->Failure(403,"Изображение недоступно");return true;}
    auto request=CefRequest::Create();request->SetURL(target);request->SetMethod("GET");
    request->SetFlags(UR_FLAG_DISABLE_CACHE|UR_FLAG_ALLOW_STORED_CREDENTIALS);
    CefRefPtr<ReaderImageClient> client=new ReaderImageClient(callback);
    auto pending=CefURLRequest::Create(request,client,tab->browser->GetHost()->GetRequestContext());
    if(!pending){callback->Failure(500,"Не удалось загрузить изображение");return true;}
    CefPostDelayedTask(TID_UI,new FunctionTask([client,pending]{client->Timeout(pending);}),15000);return true;
  }
  if(action=="browser.site.reader.preferences"){
    auto prefs=ReaderPreferences(*tab);auto changes=data->GetDictionary("preferences");
    if(!changes){callback->Failure(400,"Некорректные настройки чтения");return true;}
    CefDictionaryValue::KeyList keys;changes->GetKeys(keys);
    for(const auto& key:keys){auto value=changes->GetValue(key);const auto name=key.ToString();bool ok=false;
      if(name=="theme"||name=="font"){auto str=value->GetString().ToString();ok=value->GetType()==VTYPE_STRING&&
        (name=="theme"?IsReaderThemeSupported(str):IsReaderFontSupported(str));}
      else if(name=="images")ok=value->GetType()==VTYPE_BOOL;
      else if(name=="size"||name=="width"||name=="spacing")ok=value->GetType()==VTYPE_INT&&
        (name=="size"?(value->GetInt()>=14&&value->GetInt()<=32):(value->GetInt()>=0&&value->GetInt()<=2));
      if(!ok){callback->Failure(400,"Некорректные настройки чтения");return true;}
      prefs->SetValue(key,value->Copy());
    }
    const auto key=tab->incognito?"__incognito__":tab->profile_id;
    if(!tab->incognito&&!WriteJson(ProfileRoot(key)/L"soulu-reader.json",Wrap(prefs))){callback->Failure(500,"Настройки чтения не сохранены");return true;}
    reader_preferences_[key]=prefs;EmitState();Reply(callback,SiteSnapshot());return true;
  }
  const auto origin=WebOrigin(tab->url);
  if(origin.empty()){callback->Failure(400,"Доступно только для HTTP/HTTPS-сайтов");return true;}
  if(action=="browser.site.reader.probe"||action=="browser.site.reader.enter"){
    if(tab->main_loading){callback->Failure(409,"Дождитесь загрузки страницы");return true;}
    const auto ui=std::filesystem::u8path(ExecutableDirectory())/"ui";
    std::string script="(()=>{";
    for(const auto& path:{ui/"third_party"/"Readability.js",ui/"reader-extract.js"}){
      std::ifstream file(path,std::ios::binary);if(!file){callback->Failure(500,"Parser режима чтения недоступен");return true;}
      script+=std::string(std::istreambuf_iterator<char>(file),{});script+='\n';
    }
    // reader-extract's IIFE is the final expression, explicitly return it.
    const auto marker=script.rfind("(() => {");if(marker==std::string::npos){callback->Failure(500,"Parser недоступен");return true;}
    script.insert(marker,"return ");script+="})()";
    CefRefPtr<ReaderJob> job=new ReaderJob(this,tab->id,tab->url,tab->document_generation,
      action=="browser.site.reader.enter",script,callback);job->Start(tab->browser);return true;
  }
  if(action=="browser.site.zoom"){
    const auto command=data->GetString("command").ToString();auto host=tab->browser->GetHost();
    double level=host->GetZoomLevel();
    if(command=="reset")level=0;else if(command=="in")level+=1;else if(command=="out")level-=1;
    else {callback->Failure(400,"Некорректный масштаб");return true;}
    host->SetZoomLevel(std::clamp(level,-5.0,8.0));Reply(callback,SiteSnapshot());return true;
  }
  if(action=="browser.site.find"){RequestFind();ReplyEmpty(callback);return true;}
  if(action=="browser.site.clear"){
    if(data->GetType("confirmed")!=VTYPE_BOOL||!data->GetBool("confirmed")){
      callback->Failure(400,"Подтвердите очистку данных сайта");return true;}
    CefRefPtr<SiteStorageJob> job=new SiteStorageJob(callback);job->Start(tab->browser,origin);return true;
  }
  auto policy=PolicyForTab(tab->id);bool ok=false;
  const bool previous_blocking=policy&&policy->Blocking(tab->url);
  if(action=="browser.site.permission")ok=policy&&policy->Set(tab->url,data->GetString("permission"),data->GetInt("value"));
  else if(action=="browser.site.blocking")ok=policy&&policy->SetBlocking(tab->url,data->GetInt("value"));
  else if(action=="browser.site.reset")ok=policy&&policy->ResetSite(tab->url);
  else {callback->Failure(400,"Неизвестное действие сайта");return true;}
  if(!ok){callback->Failure(500,"Правило сайта не сохранено");return true;}
  ApplySiteSound();SyncSitePolicy(tab->id,tab->url);
  if(action=="browser.site.blocking"||(action=="browser.site.reset"&&policy->Blocking(tab->url)!=previous_blocking))
    tab->browser->ReloadIgnoreCache();
  EmitState();
  Reply(callback,SiteSnapshot());return true;
}

void BrowserWindow::SetSetting(const std::string& key, CefRefPtr<CefValue> value) {
  if (key == "startPageMode" || key == "startPageUrl") {
    settings_->SetValue(key == "startPageMode" ? "startupMode" : "startupUrl", value->Copy());
  }
  if (key == "mattePanel") return;
  settings_->SetValue(key, value->Copy());
  SaveSettings();
  if (key == "layout" || key.find("bookmarks") == 0) Layout();
  if (key == "theme" || key == "mattePanel") { ApplyWindowAppearance(); ApplyContentTheme(); }
}

void BrowserWindow::HandleBridge(const std::string& request,
                                 CefRefPtr<CefMessageRouterBrowserSide::Callback> callback, bool settings_source) {
  CEF_REQUIRE_UI_THREAD();
  auto parsed = CefParseJSON(request, JSON_PARSER_RFC);
  if (!parsed || parsed->GetType() != VTYPE_DICTIONARY) {
    callback->Failure(400, "Invalid bridge request"); return;
  }
  auto root = parsed->GetDictionary();
  const std::string action = root->GetString("action");
  auto payload = root->GetValue("payload");
  const bool any_import=std::any_of(windows_.begin(),windows_.end(),[](BrowserWindow* w){return w->importing_;});
  const bool bookmark_write=action=="browser.bookmarks.replace"||action=="browser.bookmarks.add"||action=="browser.bookmarks.remove"||action=="browser.bookmarks.homeFavorite";
  const bool password_write=action.rfind("browser.passwords.",0)==0&&action!="browser.passwords.get"&&action!="browser.passwords.reveal"&&action!="browser.passwords.copy";
  if(any_import&&(bookmark_write||password_write||action=="browser.profile.delete"||action=="browser.profile.switch"||action=="browser.profile.create"||action=="browser.import.createProfile"||action=="browser.import.run"||action=="browser.import.passwords")){
    callback->Failure(409,"Wait for the current import to finish");return;
  }
  if(action=="browser.components.manage"){auto component_request=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary()->Copy(false):nullptr;if(component_request)component_request->SetBool("proxy",vpn_enabled_);VpnComponentRequest(component_request,callback);return;}
  if(action=="browser.video.settings"){HandleVideoSettings(payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr,callback);return;}
  if(action=="browser.menu.show"){
    if(settings_source||!payload||payload->GetType()!=VTYPE_DICTIONARY){callback->Failure(403,"Menu host unavailable");return;}
    auto data=payload->GetDictionary();auto items=data->GetList("items");
    if(!items||items->GetSize()>100){callback->Failure(400,"Invalid menu model");return;}
    MenuModel model;size_t count=0;
    auto parse=[&](auto&& recurse,CefRefPtr<CefListValue> source,MenuModel& target,int depth)->bool {
      if(!source||depth>4)return false;
      for(size_t i=0;i<source->GetSize();++i){
        if(++count>100)return false;auto item=source->GetDictionary(i);if(!item)return false;
        const auto type=item->GetString("type").ToString();
        if(type=="separator"){target.push_back(MenuItem::Separator());continue;}
        if(item->GetString("label").empty()||item->GetString("label").length()>512||item->GetString("accelerator").length()>100)return false;
        MenuItem row;row.command=item->GetInt("command");row.label=item->GetString("label").ToWString();
        row.accelerator=item->GetString("accelerator").ToWString();row.enabled=!item->HasKey("enabled")||item->GetBool("enabled");row.checked=item->GetBool("checked");
        if(type=="radio")row.type=MenuItemType::Radio;
        else if(type=="check"||row.checked)row.type=MenuItemType::Check;
        else if(!type.empty()&&type!="action"&&type!="submenu")return false;
        if(item->HasKey("children")){row.type=MenuItemType::Submenu;if(!recurse(recurse,item->GetList("children"),row.children,depth+1)||row.children.empty())return false;}
        else if(row.command<=0||type=="submenu")return false;
        target.push_back(std::move(row));
      }return true;
    };
    if(!parse(parse,items,model,0)){callback->Failure(400,"Invalid menu model");return;}
    const auto scale=CurrentGeometry().scale;
    POINT anchor={static_cast<LONG>(data->GetInt("x")*scale),static_cast<LONG>(data->GetInt("y")*scale)};ClientToScreen(hwnd_,&anchor);
    auto result=CefValue::Create();result->SetInt(ShowSonectMenu(hwnd_,anchor,std::move(model),{MenuDark()}));Reply(callback,result);return;
  }
  if(action.rfind("browser.extensions.",0)==0){if(HandleExtensionBridge(action,payload,callback,settings_source))return;}
  if(action.rfind("browser.translate.",0)==0){if(settings_source){callback->Failure(403,"Unavailable from settings");return;}if(HandleTranslationBridge(action,payload,callback))return;}
  if (action == "browser.settings.siteSnapshot" || action == "browser.settings.clearSite") {
    auto data = payload && payload->GetType() == VTYPE_DICTIONARY ? payload->GetDictionary() : nullptr;
    auto* tab = data ? FindTab(data->GetInt("tabId")) : nullptr;
    if (!settings_source || !settings_overlay_ || !tab || tab->incognito ||
        tab->profile_id != active_profile_id_ || !tab->browser || WebOrigin(tab->url).empty()) {
      callback->Failure(403,"Сайт недоступен в текущем профиле.");return;
    }
    if (action == "browser.settings.siteSnapshot") return Reply(callback,SiteSnapshot(tab->id));
    const int id = tab->id, generation = tab->document_generation;
    const auto url = tab->url, origin = WebOrigin(url);
    if (data->GetString("url") != url || data->GetInt("generation") != generation) {
      callback->Failure(409,"Страница изменилась.");return;
    }
    if(data->GetType("confirmed")!=VTYPE_BOOL||!data->GetBool("confirmed")){
      callback->Failure(400,"Подтвердите очистку данных сайта.");return;}
    tab = FindTab(id);
    if (!tab || tab->profile_id != active_profile_id_ || tab->url != url || tab->document_generation != generation) {
      callback->Failure(409,"Страница изменилась.");return;
    }
    CefRefPtr<SiteStorageJob> job = new SiteStorageJob(callback);job->Start(tab->browser,origin);return;
  }
  if(action=="browser.permission.respond"){
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(!data||permission_requests_.empty()||data->GetInt("id")!=permission_requests_.front().id){
      callback->Failure(409,"Запрос разрешения устарел");return;}
    auto pending=std::move(permission_requests_.front());permission_requests_.erase(permission_requests_.begin());
    auto* tab=FindTab(pending.tab_id);bool valid=tab&&tab->id==active_tab_id_&&
      tab->url==pending.url&&tab->document_generation==pending.generation;
    const auto decision=data->GetString("decision").ToString();
    bool allowed=valid&&decision=="allow";auto policy=PolicyForTab(pending.tab_id);
    if(valid&&(decision=="allow"||decision=="block")&&policy){
      // A combined media request is saved atomically in the existing policy model.
      auto next=policy->Snapshot();auto sites=next->GetDictionary("sites");
      const auto domain=SiteDomain(pending.origin);auto rules=sites->GetDictionary(domain);
      if(!rules){sites->SetDictionary(domain,CefDictionaryValue::Create());rules=sites->GetDictionary(domain);}
      for(const auto& name:pending.permissions)if(policy->Rule(pending.origin,name)==1)
        rules->SetInt(name,allowed?0:2);
      if(!policy->Replace(next)){allowed=false;pending.done(false);Layout();EmitState();
        callback->Failure(500,"Решение не сохранено");return;}
      SyncSitePolicy(pending.tab_id,pending.origin);
    }
    pending.done(allowed);RefreshSitePermissions();Layout();EmitState();
    if(permission_requests_.empty())if(auto* current=ActiveTab();current&&current->browser)
      FocusContent(current);
    ReplyEmpty(callback);return;
  }
  if(HandleSiteAction(action,payload,callback))return;

  if (action == "browser.state.get") return Reply(callback, State());
  if(action=="browser.test.pageShortcut"){
    wchar_t enabled[12]={};if(!GetEnvironmentVariableW(L"SONECT_UI_TEST_PORT",enabled,12)){callback->Failure(403,"Test mode required");return;}
    const int key=payload&&payload->GetType()==VTYPE_INT?payload->GetInt():0;
    if(key!='T'&&key!='L'&&key!=VK_HOME){callback->Failure(400,"Unsupported shortcut");return;}
    if(auto* tab=ActiveTab();tab&&tab->browser){
      CefKeyEvent event;event.type=KEYEVENT_RAWKEYDOWN;event.windows_key_code=key;
      event.modifiers=key==VK_HOME?EVENTFLAG_ALT_DOWN:EVENTFLAG_CONTROL_DOWN;
      tab->browser->GetHost()->SendKeyEvent(event);
    }
    ReplyEmpty(callback);return;
  }
  if(action=="browser.test.findShortcut"){
    wchar_t enabled[12]={};if(!GetEnvironmentVariableW(L"SONECT_UI_TEST_PORT",enabled,12)){callback->Failure(403,"Test mode required");return;}
    if(auto* tab=ActiveTab();tab&&tab->browser){
      CefKeyEvent event;event.type=KEYEVENT_RAWKEYDOWN;event.windows_key_code='F';event.modifiers=EVENTFLAG_CONTROL_DOWN;
      auto browser=tab->reader_active?shell_:tab->browser;browser->GetHost()->SendKeyEvent(event);
    }
    ReplyEmpty(callback);return;
  }
  if (action == "browser.surfaceDiagnostics") {
    wchar_t port[12] = {};
    if (!GetEnvironmentVariableW(L"SONECT_UI_TEST_PORT", port, 12)) { callback->Failure(403, "Test mode required"); return; }
    if(payload && payload->GetType()==VTYPE_INT && payload->GetInt()>0){
      const int mode=payload->GetInt();
      ConfigureFrostedBackdrop(hwnd_,mode>=4);
      DWORD backdrop=mode==3?3:1;
      DwmSetWindowAttribute(hwnd_,38,&backdrop,sizeof(backdrop));
      const auto compose=reinterpret_cast<SetComposition>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"SetWindowCompositionAttribute"));
      AccentPolicy policy={mode==1||mode==4?3:mode==2||mode==5?4:0,2,0x20000000,0};
      CompositionData data={19,&policy,sizeof(policy)};
      if(compose)compose(hwnd_,&data);
      RedrawWindow(hwnd_,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_FRAME|RDW_ALLCHILDREN);
    }
    auto result = CefDictionaryValue::Create();
    result->SetInt("backdropCapabilities",BackdropCapabilities());
    result->SetBool("nativeBlur",native_blur_);
    result->SetBool("windowless", shell_ && shell_->GetHost()->IsWindowRenderingDisabled());
    result->SetInt("paintError", surface_ ? surface_->paint_error() : -1);
    result->SetInt("paintCount", surface_ ? surface_->paint_count() : 0);
    result->SetInt("shellFrameRate", shell_ ? shell_->GetHost()->GetWindowlessFrameRate() : 0);
    result->SetInt("toolbarAlpha", surface_ ? surface_->toolbar_alpha() : 255);
    result->SetBool("popupVisible", surface_ && surface_->popup_visible());
    result->SetInt("popupPaintCount", surface_ ? surface_->popup_paint_count() : 0);
    const auto popup = surface_ ? surface_->popup_bounds() : CefRect();
    result->SetInt("popupX", popup.x); result->SetInt("popupY", popup.y);
    result->SetInt("popupWidth", popup.width); result->SetInt("popupHeight", popup.height);
    return Reply(callback, result);
  }
  if (action == "browser.navigate") Navigate(payload->GetString());
  else if (action == "browser.back") { if (auto* t = ActiveTab(); t && t->browser) t->browser->GoBack(); }
  else if (action == "browser.reload") {
    if (auto* t = ActiveTab(); t && t->browser) t->loading ? t->browser->StopLoad() : t->browser->Reload();
  }
  else if (action == "browser.newTab") NewTab("", VisibleProfileId()=="__incognito__");
  else if (action == "browser.home") {
    if (auto* tab=ActiveTab(); tab && tab->browser){
      NavigateHome(*tab);
    }
  }
  else if(action=="browser.performance.optimize"){ApplyPerformancePolicy(true);return Reply(callback,State());}
  else if (action == "browser.newIncognito") NewTab("", true);
  else if (action == "browser.profile.create") {
    std::string name = payload && payload->GetType() == VTYPE_STRING
        ? payload->GetString() : "Профиль";
    CreateProfile(name);
    settings_loaded_=nullptr;
    active_profile_id_ = profiles_.back().id;
    LoadProfileSettings();
    RefreshSettingsProfile();
    NewTab();
    return Reply(callback, State());
  }
  else if (action == "browser.profile.switch") {
    SwitchProfile(payload->GetString());
    return Reply(callback, State());
  }
  else if(action=="browser.profile.delete") {
    if(importing_){callback->Failure(409,"Wait for password import to finish");return;}
    const std::string id=payload&&payload->GetType()==VTYPE_STRING?payload->GetString():"";
    auto found=std::find_if(profiles_.begin(),profiles_.end(),[&](const Profile& p){return p.id==id;});
    if(found==profiles_.end()||profiles_.size()<2){callback->Failure(400,"Keep at least one profile");return;}
    const auto text=L"Удалить профиль «"+CefString(found->name).ToWString()+
      L"» и только его данные? Вкладки будут закрыты. Файлы удалятся после завершения Sonect.";
    if(TypographyMessageBox(hwnd_,text.c_str(),L"Удаление профиля",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES)return Reply(callback,State());
    auto pending=ReadJson(DataRoot()/L"soulu-delete-profiles.json");
    auto list=pending&&pending->GetType()==VTYPE_LIST?pending->GetList()->Copy():CefListValue::Create();
    list->SetString(list->GetSize(),id);
    if(!WriteJson(DataRoot()/L"soulu-delete-profiles.json",Wrap(list))){callback->Failure(500,"Unable to schedule deletion");return;}
    std::vector<int> close;for(const auto& tab:tabs_)if(tab.profile_id==id&&!tab.incognito)close.push_back(tab.id);
    profiles_.erase(found);policies_.erase(id);SaveProfiles();
    SwitchProfile(profiles_.front().id);
    for(int tab_id:close)CloseTab(tab_id);
    auto marks=CefListValue::Create();for(size_t i=0;i<bookmarks_->GetSize();++i){auto row=bookmarks_->GetDictionary(i);
      if(row&&row->GetString("profileId")!=id)marks->SetDictionary(marks->GetSize(),row->Copy(false));}
    bookmarks_=marks;SaveBookmarks(marks);return Reply(callback,State());
  }
  else if(action=="browser.import.createProfile"){
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(!settings_source||!data||data->GetType("name")!=VTYPE_STRING){callback->Failure(400,"Profile name required");return;}
    const std::string name=data->GetString("name");
    if(name.empty()||name.size()>240||std::all_of(name.begin(),name.end(),[](unsigned char c){return c<=32;})||
       std::any_of(name.begin(),name.end(),[](unsigned char c){return c<32;})){callback->Failure(400,"Invalid profile name");return;}
    const auto previous_size=profiles_.size();const std::string id="profile-"+RandomId();
    try{
      if(!LocalImportPath(UserDataDirectory()))throw std::runtime_error("Profile requires local storage");
      auto persisted=ReadJson(UserDataDirectory()/L"profiles.json");
      if(!persisted||persisted->GetType()!=VTYPE_LIST||persisted->GetList()->GetSize()!=previous_size)throw std::runtime_error("Profile catalog changed or is unavailable");
      for(size_t i=0;i<previous_size;++i){auto row=persisted->GetList()->GetDictionary(i);
        if(!row||row->GetString("id")!=profiles_[i].id||row->GetString("name")!=profiles_[i].name)throw std::runtime_error("Profile catalog changed");}
      // Keep the current browsing/settings context. Persist the new catalog
      // atomically before reporting the new target to the import form.
      CreateProfile(name,id,false,false);
      if(profiles_.size()!=previous_size+1||profiles_.back().id!=id)throw std::runtime_error("Could not create profile");
      auto config=ReadJson(ProfileRoot(id)/L"soulu-settings.json");
      if(!config||config->GetType()!=VTYPE_DICTIONARY||!profiles_.back().context)throw std::runtime_error("Could not initialize profile storage");
      auto rows=CefListValue::Create();for(const auto& profile:profiles_){auto row=CefDictionaryValue::Create();row->SetString("id",profile.id);row->SetString("name",profile.name);rows->SetDictionary(rows->GetSize(),row);}
      if(!WriteJson(UserDataDirectory()/L"profiles.json",Wrap(rows)))throw std::runtime_error("Could not save profile catalog");
      const auto profile=profiles_.back();
      for(auto* window:windows_){if(window!=this){window->profiles_.push_back(profile);window->policies_[id]=policies_[id];}window->EmitState();}
      auto result=CefDictionaryValue::Create();result->SetString("id",profile.id);result->SetString("name",profile.name);return Reply(callback,result);
    }catch(const std::exception&){if(profiles_.size()>previous_size)profiles_.resize(previous_size);policies_.erase(id);callback->Failure(500,"Could not create the import target; existing profiles were preserved");return;}
  }
  else if(action=="browser.adblock.status"||action=="browser.adblock.update") {
    if(!settings_source){callback->Failure(403,"Filter updates require settings");return;}
    if(action=="browser.adblock.status")return Reply(callback,AdBlockStatus());
    CefPostTask(TID_FILE_BACKGROUND,new FunctionTask([self=CefRefPtr<BrowserWindow>(this),callback](){
      const bool enabled=RefreshAdBlock();
      auto status=AdBlockStatus();
      CefPostTask(TID_UI,new FunctionTask([self,callback,enabled,status](){
        if(!enabled){callback->Failure(503,"Filter updates are unavailable");return;}
        self->Reply(callback,status);
      }));
    }));return;
  }
  else if(action=="browser.import.catalog"){
    CefPostTask(TID_FILE_BACKGROUND,new FunctionTask([self=CefRefPtr<BrowserWindow>(this),callback](){
      try{auto rows=BrowserImportCatalog();CefPostTask(TID_UI,new FunctionTask([self,callback,rows](){self->Reply(callback,Wrap(rows));}));}
      catch(...){CefPostTask(TID_UI,new FunctionTask([callback](){callback->Failure(500,"Browser discovery failed; retry or choose a profile folder");}));}
    }));return;
  }
  else if(action=="browser.import.cancel"||action=="browser.import.progress"){
    if(!settings_source){callback->Failure(403,"Import requires settings");return;}
    if(action=="browser.import.cancel"&&import_control_)import_control_->cancelled=true;
    auto report=CefDictionaryValue::Create();report->SetBool("running",importing_);report->SetInt("processed",import_control_?import_control_->processed.load():0);
    return Reply(callback,report);
  }
  else if(action=="browser.import.file"||action=="browser.import.portable"){
    if(!settings_source||importing_){callback->Failure(409,"Import is unavailable");return;}
    struct PickerApartment { HRESULT result=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);~PickerApartment(){if(SUCCEEDED(result))CoUninitialize();} } apartment;
    IFileOpenDialog* picker=nullptr;
    if(FAILED(CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&picker)))){callback->Failure(500,"File picker unavailable");return;}
    const bool folder=action=="browser.import.portable";
    auto selection=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    const std::string requested_kind=selection?selection->GetString("kind").ToString():"";
    if(!folder&&!requested_kind.empty()&&requested_kind!="bookmarks"&&requested_kind!="passwords"&&requested_kind!="tabs"){picker->Release();callback->Failure(400,"Unsupported import file category");return;}
    DWORD options=0;picker->GetOptions(&options);picker->SetOptions(options|FOS_FORCEFILESYSTEM|FOS_PATHMUSTEXIST|(folder?FOS_PICKFOLDERS:FOS_FILEMUSTEXIST));
    const COMDLG_FILTERSPEC filters[]={{(requested_kind=="bookmarks"||requested_kind=="tabs")?L"Bookmarks HTML / Chromium JSON":requested_kind=="passwords"?L"Password CSV":L"Bookmarks HTML / password CSV",(requested_kind=="bookmarks"||requested_kind=="tabs")?L"*.html;*.htm;*.json;Bookmarks":requested_kind=="passwords"?L"*.csv":L"*.html;*.htm;*.csv"}};
    if(!folder)picker->SetFileTypes(1,filters);
    if(FAILED(picker->Show(settings_overlay_?settings_overlay_->hwnd():hwnd_))){picker->Release();return Reply(callback,CefDictionaryValue::Create());}
    IShellItem* item=nullptr;PWSTR selected=nullptr;std::filesystem::path path;
    if(SUCCEEDED(picker->GetResult(&item))){if(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&selected))){path=selected;CoTaskMemFree(selected);}item->Release();}picker->Release();
    if(!LocalImportPath(path)){callback->Failure(400,"Choose a local file or profile without symbolic links");return;}
    CefRefPtr<BrowserWindow> self=this;
    CefPostTask(TID_FILE_BACKGROUND,new FunctionTask([self,callback,path,folder,requested_kind](){
      try{auto result=CefDictionaryValue::Create();std::string id="file:"+RandomId();std::vector<ImportSource> portable;
        if(folder){portable=BrowserImportFolderSources(path);id=portable.front().id;result->SetString("name",portable.front().name);result->SetString("family",portable.front().family);
          auto list=CefListValue::Create();for(const auto& source:portable){auto row=CefDictionaryValue::Create();row->SetString("id",source.id);row->SetString("name",source.name);row->SetString("family",source.family);list->SetDictionary(list->GetSize(),row);}result->SetList("profiles",list);}
        else{auto ext=path.extension().wstring();std::transform(ext.begin(),ext.end(),ext.begin(),[](wchar_t c){return std::towlower(c);});
          if(ext!=L".csv"&&ext!=L".html"&&ext!=L".htm"&&ext!=L".json"&&path.filename()!=L"Bookmarks")throw std::runtime_error("Choose an HTML bookmarks export or UTF-8 password CSV");
          if(((requested_kind=="bookmarks"||requested_kind=="tabs")&&ext==L".csv")||(requested_kind=="passwords"&&ext!=L".csv"))throw std::runtime_error("File does not match the selected import category");
          result->SetString("kind",ext==L".csv"?"passwords":requested_kind=="tabs"?"tabs":"bookmarks");result->SetString("name",CefString(path.filename().wstring()).ToString());
        }result->SetString("id",id);
        CefPostTask(TID_UI,new FunctionTask([self,callback,path,folder,portable,id,result](){if(folder){for(const auto& source:portable)self->import_portable_[source.id]=source;}else self->import_files_[id]=path;self->Reply(callback,result);}));
      }catch(const std::exception& e){std::string message=e.what();CefPostTask(TID_UI,new FunctionTask([callback,message](){callback->Failure(400,message);}));}
    }));return;
  }
  else if(action=="browser.import.capabilities"||action=="browser.import.run"){
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(!settings_source||!data||importing_){callback->Failure(409,"Import is unavailable");return;}
    std::string source_id=data->GetString("source"),target=data->GetString("target");
    bool run=action=="browser.import.run",from_file=import_files_.count(source_id)>0;
    ImportSource source;if(import_portable_.count(source_id))source=import_portable_[source_id];
    // Resolve catalog IDs in the worker, never accept arbitrary renderer paths.
    if(run&&std::none_of(profiles_.begin(),profiles_.end(),[&](const Profile& p){return p.id==target;})){callback->Failure(400,"Unknown target profile");return;}
    bool bookmarks=run&&data->GetBool("bookmarks"),history=run&&data->GetBool("history"),passwords=run&&data->GetBool("passwords"),autofill=run&&data->GetBool("autofill"),tabs=run&&data->GetBool("tabs");
    if(run&&(!bookmarks&&!history&&!passwords&&!autofill&&!tabs)){callback->Failure(400,"Choose supported data");return;}
    auto file=from_file?import_files_[source_id]:std::filesystem::path();
    auto extension=file.extension().wstring();std::transform(extension.begin(),extension.end(),extension.begin(),[](wchar_t c){return std::towlower(c);});
    if(passwords&&(!data->GetBool("consent")||(from_file&&extension!=L".csv"))){callback->Failure(400,"Explicit password import consent required");return;}
    if(from_file&&((history||autofill)||(passwords&&(bookmarks||tabs)))){callback->Failure(400,"Invalid file import selection");return;}
    if(from_file&&(((bookmarks||tabs)&&extension==L".csv")||(passwords&&extension!=L".csv"))){callback->Failure(400,"File category does not match the selected export");return;}
    if(run){importing_=true;import_control_=std::make_shared<ImportControl>();}
    auto control=run?import_control_:std::make_shared<ImportControl>();CefRefPtr<BrowserWindow> self=this;
    auto existing_bookmarks=bookmarks_->Copy();auto bookmark_path=UserDataDirectory()/L"bookmarks.json";
    CefPostTask(TID_FILE_BACKGROUND,new FunctionTask([self,callback,source,source_id,target,run,from_file,file,bookmarks,history,passwords,autofill,tabs,control,existing_bookmarks,bookmark_path]()mutable{
      auto result=CefDictionaryValue::Create();result->SetString("status","ok");auto reports=CefDictionaryValue::Create();result->SetDictionary("categories",reports);reports=result->GetDictionary("categories");
      CefRefPtr<CefListValue> imported_nodes;
      CefRefPtr<CefListValue> merged_bookmarks,imported_tabs;
      try{
        if(!from_file&&source.id.empty()){auto sources=BrowserImportSources();auto found=std::find_if(sources.begin(),sources.end(),[&](const ImportSource& s){return s.id==source_id;});if(found==sources.end())throw std::runtime_error("Source profile is no longer available");source=*found;}
        if(!run){result=BrowserImportCapabilities(source);}
        else{
          if(bookmarks){try{imported_nodes=from_file?ReadImportBookmarkFile(file,control):ReadImportBookmarks(source,control);}catch(const std::exception& e){auto r=CefDictionaryValue::Create();r->SetString("status","error");r->SetString("message",e.what());reports->SetDictionary("bookmarks",r);}}
          if(bookmarks&&imported_nodes&&!control->cancelled){auto r=CefDictionaryValue::Create();r->SetInt("imported",0);r->SetInt("skipped",0);r->SetInt("failed",0);r->SetString("status","ok");
            try{std::error_code error;bool exists=std::filesystem::exists(bookmark_path,error);if(error)throw std::runtime_error("Target bookmarks unavailable");
              auto saved=exists?ReadJson(bookmark_path):nullptr;
              if(exists&&(!saved||saved->GetType()!=VTYPE_LIST))throw std::runtime_error("Target bookmarks file is unreadable; existing data preserved");
              auto merged=MergeImportBookmarks(saved?saved->GetList():existing_bookmarks,imported_nodes,target,r,control);
              if(control->cancelled){r->SetInt("imported",0);r->SetInt("bookmarksImported",0);r->SetInt("foldersImported",0);r->SetString("status","cancelled");}
              else{if(!self->SaveBookmarks(merged))throw std::runtime_error("Bookmark write failed; existing bookmarks preserved");merged_bookmarks=merged;}
            }catch(const std::exception& e){r->SetInt("imported",0);r->SetInt("bookmarksImported",0);r->SetInt("foldersImported",0);r->SetString("status","error");r->SetString("message",e.what());}reports->SetDictionary("bookmarks",r);
          }
          if(history&&!control->cancelled)reports->SetDictionary("history",ImportBrowserHistory(source,target,control));
          if(passwords&&!control->cancelled)reports->SetDictionary("passwords",from_file?ImportPasswordCsv(file,target,control):ImportBrowserPasswords(source,target,control));
          if(autofill&&!control->cancelled)reports->SetDictionary("autofill",ImportBrowserAutofill(source,target,control));
          if(tabs&&!control->cancelled){auto r=CefDictionaryValue::Create();r->SetInt("imported",0);r->SetInt("skipped",0);r->SetInt("failed",0);r->SetString("status","ok");
            try{if(!from_file)imported_tabs=ReadImportTabs(source,control,r);
              else{imported_tabs=CefListValue::Create();size_t scanned=0;std::set<std::string> seen;
                std::function<void(CefRefPtr<CefListValue>,int)> walk=[&](CefRefPtr<CefListValue> list,int depth){if(!list||depth>64)throw std::runtime_error("Invalid HTML tab tree");
                  for(size_t i=0;i<list->GetSize();++i){if(control->cancelled)return;if(++scanned>20000)throw std::runtime_error("HTML tab list too large");auto node=list->GetDictionary(i);if(!node)throw std::runtime_error("Invalid HTML tab");
                    if(node->GetString("type")=="folder")walk(node->GetList("children"),depth+1);else{std::string url=node->GetString("url");if(!WebOrigin(url).empty()&&url.size()<=65536&&seen.insert(url).second){if(imported_tabs->GetSize()>=500)throw std::runtime_error("Import exceeds 500 tabs");imported_tabs->SetString(imported_tabs->GetSize(),url);}}}};walk(imported_nodes?imported_nodes:ReadImportBookmarkFile(file,control),0);}
            }catch(const std::exception& e){imported_tabs=nullptr;r->SetInt("failed",1);r->SetString("status","error");r->SetString("message",e.what());}reports->SetDictionary("tabs",r);}

        }
      }catch(const std::exception& e){result->SetString("status","error");result->SetString("message",e.what());}
      CefPostTask(TID_UI,new FunctionTask([self,callback,result,reports,run,bookmarks,merged_bookmarks,imported_tabs,target,control](){
        if(run){
          if (imported_tabs && imported_tabs->GetSize() && !control->cancelled) {
            auto report = reports->GetDictionary("tabs");
            const auto profile = std::find_if(self->profiles_.begin(), self->profiles_.end(),
                [&](const Profile& candidate) { return candidate.id == target; });
            if (profile == self->profiles_.end() || !profile->context) {
              report->SetInt("failed", 1);
              report->SetString("status", "error");
              report->SetString("message", "Target profile is unavailable");
            } else {
              const auto context = profile->context;
              std::set<std::string> open_urls;
              for (auto* window : windows_)
                for (const auto& tab : window->tabs_)
                  if (!tab.incognito && tab.profile_id == target) open_urls.insert(tab.url);
              if (open_urls.empty() && target != self->active_profile_id_) {
                // Materialize the dormant session before adding imported tabs.
                self->RestoreProfileTabs(target, true, context, false);
                for (const auto& tab : self->tabs_)
                  if (!tab.incognito && tab.profile_id == target) open_urls.insert(tab.url);
              }
              for (size_t i = 0; i < imported_tabs->GetSize(); ++i) {
                const std::string url = imported_tabs->GetString(i);
                if (open_urls.contains(url)) {
                  report->SetInt("skipped", report->GetInt("skipped") + 1);
                } else if (self->NewTab(url, false, false, context, target)) {
                  open_urls.insert(url);
                  report->SetInt("imported", report->GetInt("imported") + 1);
                } else {
                  report->SetInt("failed", report->GetInt("failed") + 1);
                  report->SetString("status", "partial");
                  report->SetString("message", "Some imported tabs could not be opened");
                }
              }
            }
          }
          if(merged_bookmarks)for(auto* window:windows_){window->bookmarks_=merged_bookmarks->Copy();window->EmitState();}
          if(control->cancelled&&bookmarks&&!reports->HasKey("bookmarks")){auto r=CefDictionaryValue::Create();r->SetInt("imported",0);r->SetString("status","cancelled");reports->SetDictionary("bookmarks",r);}
          if(control->cancelled)result->SetString("status","cancelled");
          else{CefDictionaryValue::KeyList keys;reports->GetKeys(keys);for(const auto& key:keys)if(reports->GetDictionary(key)->GetString("status")!="ok")result->SetString("status","partial");}
          self->importing_=false;
        }self->Reply(callback,result);if(run&&self->close_after_import_)self->CloseAll();
      }));
    }));return;
  }
  else if(action=="browser.import.sources")return Reply(callback,Wrap(DiscoverPasswordSources()));
  else if(action=="browser.import.browsers")return Reply(callback,Wrap(DiscoverImportBrowsers()));
  else if(action=="browser.import.passwords") {
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(!data||importing_||(!settings_source&&VisibleProfileId()=="__incognito__")) {callback->Failure(409,"Import is unavailable");return;}
    const std::string target=data->GetString("target"),source=data->GetString("source");
    if(std::none_of(profiles_.begin(),profiles_.end(),[&](const Profile& p){return p.id==target;})) {callback->Failure(400,"Unknown target profile");return;}
    importing_=true;CefRefPtr<BrowserWindow> self=this;
    CefPostTask(TID_FILE_BACKGROUND,new FunctionTask([self,callback,target,source](){
      auto report=ImportPasswords(source,target);
      CefPostTask(TID_UI,new FunctionTask([self,callback,report](){
        self->importing_=false;self->Reply(callback,report);
        if(self->close_after_import_)self->CloseAll();
      }));
    }));return;
  }
  else if(action.rfind("browser.sites.",0)==0){
    auto* tab=ActiveTab();auto policy=tab?PolicyForTab(tab->id):policies_[active_profile_id_];
    if(!policy){callback->Failure(400,"No profile policy");return;}
    if(action=="browser.sites.get")return Reply(callback,policy->Snapshot());
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(!data){callback->Failure(400,"Invalid site rule");return;}
    const std::string domain=data->GetString("domain");bool ok=false;
    if(action=="browser.sites.set")ok=policy->Set(domain,data->GetString("permission"),data->GetInt("value"));
    else if(action=="browser.sites.blocking")ok=policy->SetBlocking(domain,data->GetInt("value"));
    else if(action=="browser.sites.reset"){
      if(domain.empty()&&TypographyMessageBox(hwnd_,L"Сбросить все исключения разрешений сайтов этого профиля?",L"Sonect",MB_YESNO|MB_DEFBUTTON2)!=IDYES)return Reply(callback,policy->Snapshot());
      ok=policy->Reset(domain);
    }
    if(!ok){callback->Failure(400,"Rule could not be saved");return;}
    ApplySiteSound();return Reply(callback,policy->Snapshot());
  }
  else if (action == "browser.update.check") {
    auto update = CefDictionaryValue::Create();
    update->SetString("sonect", SONECT_VERSION_STRING);
    update->SetString("recommended", SONECT_VERSION_STRING);
    update->SetString("cef", EngineVersion(0, 3));
    update->SetString("chromium", EngineVersion(4, 4));
    update->SetBool("available", false);
    update->SetBool("security", false);
    return Reply(callback, update);
  }
  else if (action == "browser.switchTab") SwitchTab(payload->GetInt());
  else if (action == "browser.closeTab") CloseTab(payload->GetInt());
  else if (action == "browser.reorderTab") {
    auto move=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(!move){callback->Failure(400,"Missing tab position");return;}
    auto dragged=FindTab(move->GetInt("id")),target=FindTab(move->GetInt("target"));
    const auto profile=VisibleProfileId();
    if(!dragged||!target||dragged->profile_id!=profile||target->profile_id!=profile||
       dragged->incognito!=target->incognito||dragged->pinned!=target->pinned){
      callback->Failure(404,"Tab position is no longer available");return;
    }
    ReorderTab(dragged->id,target->id);
  }
  else if(action=="browser.tabDrag.layout"||action=="browser.tabDrag.begin"){
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(action=="browser.tabDrag.layout")SetTabDropLayout(data);
    else StartWindowTabDrag(data);
  }
  else if (action == "browser.pinTab") {
    auto* tab = payload && payload->GetType()==VTYPE_INT ? FindTab(payload->GetInt()) : nullptr;
    const auto visible_profile = VisibleProfileId();
    if (!tab || (tab->incognito ? visible_profile != "__incognito__" : tab->profile_id != visible_profile)) {
      callback->Failure(404,"Tab is not available in the current profile"); return;
    }
    tab->pinned = !tab->pinned;
    EmitState();
  }
  else if (action == "browser.bookmarks.sidebar" || action == "browser.toggleSidebar") {
    const bool tab_toggle = action == "browser.toggleSidebar";
    const bool show_bookmarks = !tab_toggle && payload && payload->GetType()==VTYPE_BOOL && payload->GetBool();
    const bool was_tabs = sidebar_visible_ && !bookmarks_sidebar_;
    const bool was_bookmarks = sidebar_visible_ && bookmarks_sidebar_;
    const bool closing_tabs = !tab_toggle && !show_bookmarks && was_tabs;
    const auto g = CurrentGeometry();
    const double from = BookmarksWidth(std::ceil(g.width / g.scale));
    if (tab_toggle) {
      sidebar_visible_ = bookmarks_sidebar_ || !sidebar_visible_; bookmarks_sidebar_ = false;
    } else {
      sidebar_visible_ = show_bookmarks;
      if (!closing_tabs) bookmarks_sidebar_ = true;
    }
    const bool open_bookmarks = sidebar_visible_ && bookmarks_sidebar_;
    if (open_bookmarks != was_bookmarks) {
      bookmarks_motion_from_ = from;
      StartBookmarksMotion(open_bookmarks);
    }
    if (was_tabs != (sidebar_visible_ && !bookmarks_sidebar_)) {
      sidebar_motion_ = true; const auto generation = ++sidebar_motion_generation_;
      UpdateShellFrameRate();
      CefRefPtr<BrowserWindow> self = this;
      // Keep the OSR host mapped throughout exit, including Escape/overview.
      // A bounded deadline handles frontend interruption or failure.
      CefPostDelayedTask(TID_UI, new FunctionTask([self,generation] {
        if (self->sidebar_motion_generation_ != generation) return;
        self->sidebar_motion_ = false;
        self->UpdateShellFrameRate();
        self->Layout();
      }), motion::kStructuralMs);
    }
    Layout(); EmitState();
  }
  else if (action == "browser.popover") { popover_visible_ = payload->GetBool(); Layout(); }
  else if (action == "browser.shell.motion") {
    if(payload&&payload->GetType()==VTYPE_INT)KeepShellMotionFor(payload->GetInt());
  }
  else if (action == "browser.setRightPanel") {
    const int width=std::clamp(payload->GetInt(),0,600);
    const auto generation=++right_panel_generation_;
    KeepShellMotionFor(motion::kSurfaceMs+32);
    if(width>0){right_panel_width_=width;Layout();}
    else if(right_panel_width_>0){
      CefRefPtr<BrowserWindow> self=this;
      CefPostDelayedTask(TID_UI,new FunctionTask([self,generation](){
        if(generation!=self->right_panel_generation_||self->closing_)return;
        self->right_panel_width_=0;
        self->Layout();
      }),motion::kSurfaceMs+16);
    }
  }
  else if (action == "browser.setSuggestionsHeight") { suggestions_height_ = std::clamp(static_cast<int>(std::ceil(payload->GetType()==VTYPE_DOUBLE?payload->GetDouble():payload->GetInt())),0,4096); Layout(); }
  else if (action == "browser.find") {
    if (auto* t = ActiveTab(); t && t->browser) {
      auto browser=t->reader_active?shell_:t->browser;
      const auto options=payload->GetDictionary();
      const std::string text=options ? options->GetString("text").ToString() : payload->GetString().ToString();
      const bool forward=!options || options->GetBool("forward");
      if(text.empty()){browser->GetHost()->StopFinding(true);if(shell_)shell_->GetHost()->StopFinding(true);find_text_.clear();find_browser_id_=0;}
      else {const bool next=find_text_==text&&find_browser_id_==browser->GetIdentifier();
        browser->GetHost()->Find(text,forward,false,next);find_text_=text;find_browser_id_=browser->GetIdentifier();}
    }
  }
  else if(action=="browser.home") {
    if(auto* tab=ActiveTab();tab&&tab->browser)tab->browser->GetMainFrame()->LoadURL(InternalUrl(PageUrl("home",PageSettings(*tab))));
  }
  else if(action=="browser.tab.audio") {
    auto* tab=payload&&payload->GetType()==VTYPE_INT?FindTab(payload->GetInt()):nullptr;
    if(!tab||!tab->browser||(!tab->incognito&&tab->profile_id!=active_profile_id_)){callback->Failure(400,"Tab unavailable");return;}
    tab->muted=!tab->browser->GetHost()->IsAudioMuted();
    auto policy=PolicyForTab(tab->id);
    // Unmuting from the tab also removes an explicit per-site sound block.
    if(!tab->muted&&policy&&policy->Rule(tab->url,"sound")==2)policy->Set(tab->url,"sound",0);
    ApplySiteSound();EmitState();
  }
  else if (action == "browser.downloads.get") return Reply(callback, Wrap(ProfileDownloads()));
  else if (action == "browser.bookmarks.get") return Reply(callback, Wrap(ProfileBookmarks()));
  else if (action == "browser.overview") {
    const bool show = payload->GetBool();
    if (show && !overview_visible_) CaptureThumbnail();
    overview_visible_ = show;
    KeepShellMotionFor(360);
    Layout(); EmitState();
  }
  else if (action == "browser.bookmarks.auto") {
    bookmarks_auto_visible_ = payload->GetBool(); Layout(); EmitState();
  }
  else if (action == "browser.openTab") {
    auto args = payload->GetDictionary();
    if (auto* tab = ActiveTab()) OpenTabFrom(tab->id, tab->browser, args->GetString("url"), args->GetBool("background"));
  }
  else if (action == "browser.bookmarks.export") {
    if(VisibleProfileId()=="__incognito__"){callback->Failure(403,"Bookmark export requires a regular window");return;}
    auto rows=ProfileBookmarks();
    std::map<int,std::vector<CefRefPtr<CefDictionaryValue>>> children;
    for(size_t i=0;i<rows->GetSize();++i){
      auto row=rows->GetDictionary(i);
      if(row)children[row->GetInt("parentId")].push_back(row);
    }
    const auto html=[](const std::string& value){
      std::string escaped;
      for(char c:value)switch(c){
        case '&':escaped+="&amp;";break;
        case '<':escaped+="&lt;";break;
        case '>':escaped+="&gt;";break;
        case '"':escaped+="&quot;";break;
        default:escaped+=c;break;
      }
      return escaped;
    };
    std::string document="<!DOCTYPE NETSCAPE-Bookmark-file-1>\n<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=UTF-8\">\n<TITLE>Bookmarks</TITLE>\n<H1>Bookmarks</H1>\n";
    const auto write=[&](auto&& self,int parent,int depth)->void{
      if(depth>64)return;
      document+="<DL><p>\n";
      auto found=children.find(parent);
      if(found!=children.end()){
        auto& siblings=found->second;
        std::stable_sort(siblings.begin(),siblings.end(),[](const auto& left,const auto& right){return left->GetInt("order")<right->GetInt("order");});
        for(const auto& row:siblings){
          const auto title=html(row->GetString("title").ToString());
          if(row->GetString("type")=="folder"){
            document+="<DT><H3>"+title+"</H3>\n";
            self(self,row->GetInt("id"),depth+1);
          }else{
            const auto url=row->GetString("url").ToString();
            if(!WebOrigin(url).empty())document+="<DT><A HREF=\""+html(url)+"\">"+title+"</A>\n";
          }
        }
      }
      document+="</DL><p>\n";
    };
    write(write,0,0);
    IFileSaveDialog* picker=nullptr;
    if(FAILED(CoCreateInstance(CLSID_FileSaveDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&picker)))){
      callback->Failure(500,"File picker unavailable");return;
    }
    const COMDLG_FILTERSPEC filters[]={{L"Bookmarks HTML",L"*.html"}};
    picker->SetFileTypes(1,filters);
    picker->SetDefaultExtension(L"html");
    picker->SetFileName(L"bookmarks.html");
    if(FAILED(picker->Show(settings_overlay_?settings_overlay_->hwnd():hwnd_))){picker->Release();return ReplyEmpty(callback);}
    IShellItem* item=nullptr;
    PWSTR selected=nullptr;
    std::filesystem::path path;
    if(SUCCEEDED(picker->GetResult(&item))){
      if(SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH,&selected))){path=selected;CoTaskMemFree(selected);}
      item->Release();
    }
    picker->Release();
    if(path.empty()){callback->Failure(400,"Choose a file");return;}
    std::ofstream out(path,std::ios::binary|std::ios::trunc);
    out<<document;
    out.flush();
    if(!out){callback->Failure(500,"Could not export bookmarks");return;}
    return ReplyEmpty(callback);
  }
  else if (action == "browser.readingList") {
    auto reading_request=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    if(settings_source||!reading_request){callback->Failure(400,"Reading list request required");return;}
    const std::string kind=reading_request->GetString("kind");
    const auto profile=VisibleProfileId();
    auto rows=CefListValue::Create();
    if(profile=="__incognito__"){
      if(kind=="get")return Reply(callback,Wrap(rows));
      callback->Failure(403,"Reading list requires a regular window");return;
    }
    const auto file=ProfileRoot(profile)/L"sona-reading-list.json";
    if(auto saved=ReadJson(file);saved&&saved->GetType()==VTYPE_LIST)rows=saved->GetList()->Copy();
    else if(std::filesystem::exists(file)){callback->Failure(500,"Could not read reading list");return;}
    if(kind=="get")return Reply(callback,Wrap(rows));
    auto* tab=ActiveTab();
    const std::string url=kind=="add"&&tab?tab->url:reading_request->GetString("url").ToString();
    if(WebOrigin(url).empty()||url.size()>65536){callback->Failure(400,"HTTP or HTTPS page required");return;}
    size_t found=rows->GetSize();
    for(size_t i=0;i<rows->GetSize();++i){
      auto row=rows->GetDictionary(i);
      if(row&&row->GetString("url")==url){found=i;break;}
    }
    if(kind=="add"){
      if(found<rows->GetSize())return Reply(callback,Wrap(rows));
      auto next=CefListValue::Create();
      auto row=CefDictionaryValue::Create();
      row->SetString("url",url);
      row->SetString("title",tab&&!tab->title.empty()?tab->title:url);
      row->SetBool("read",false);
      next->SetDictionary(0,row);
      for(size_t i=0;i<rows->GetSize();++i)next->SetValue(i+1,rows->GetValue(i)->Copy());
      rows=next;
    }else if(kind=="mark"||kind=="remove"){
      if(found==rows->GetSize())return Reply(callback,Wrap(rows));
      if(kind=="mark")rows->GetDictionary(found)->SetBool("read",reading_request->GetBool("read"));
      else rows->Remove(found);
    }else{callback->Failure(400,"Unknown reading list action");return;}
    if(!WriteJson(file,Wrap(rows->Copy()))){callback->Failure(500,"Could not save reading list");return;}
    for(auto* window:windows_)if(window->VisibleProfileId()==profile)window->Emit("readingListChanged",EmptyValue());
    return Reply(callback,Wrap(rows));
  }
  else if (action == "browser.bookmarks.homeFavorite") {
    if(settings_source||!payload||payload->GetType()!=VTYPE_DICTIONARY){callback->Failure(400,"Bookmark favorite required");return;}
    auto data=payload->GetDictionary();auto* tab=ActiveTab();const auto profile=VisibleProfileId();
    if(data->GetType("id")!=VTYPE_INT||data->GetType("selected")!=VTYPE_BOOL||data->GetType("profile")!=VTYPE_STRING){callback->Failure(400,"Invalid bookmark favorite");return;}
    if(!tab||data->GetString("profile")!=profile||(!tab->incognito&&tab->profile_id!=profile)){callback->Failure(409,"Bookmark profile changed");return;}
    auto marks=ProfileBookmarks();std::unordered_map<int,bool> valid;
    for(size_t i=0;i<marks->GetSize();++i){auto mark=marks->GetDictionary(i);if(mark&&mark->GetString("type")!="folder"&&!WebOrigin(mark->GetString("url")).empty())valid.emplace(mark->GetInt("id"),true);}
    const int id=data->GetInt("id");if(valid.find(id)==valid.end()){callback->Failure(404,"Bookmark not found");return;}
    auto config=PageSettings(*tab)->Copy(false),patch=CefDictionaryValue::Create();
    auto ids=CefListValue::Create(),previous=config->GetList("homeFavoriteIds");std::vector<int> chosen;
    if(previous)for(size_t i=0;i<previous->GetSize();++i){const int value=previous->GetInt(i);if(valid.find(value)!=valid.end()&&(value!=id||data->GetBool("selected"))&&std::find(chosen.begin(),chosen.end(),value)==chosen.end())chosen.push_back(value);}
    if(data->GetBool("selected")&&std::find(chosen.begin(),chosen.end(),id)==chosen.end())chosen.push_back(id);
    for(const int value:chosen)ids->SetInt(ids->GetSize(),value);patch->SetList("homeFavoriteIds",ids);
    std::string error;if(!ValidateHomePatch(patch,config,error)){callback->Failure(400,error);return;}
    if(tab->incognito)private_page_settings_=config;
    else{
      if(!WriteJson(ProfileRoot(tab->profile_id)/L"soulu-settings.json",Wrap(config))){callback->Failure(500,"Could not save Home favorite");return;}
      if(tab->profile_id==active_profile_id_)settings_=config;
    }
    RefreshHomePages();EmitState();return Reply(callback,Wrap(ids));
  }
  else if (action == "browser.bookmarks.replace") {
    CefRefPtr<CefListValue> incoming;
    if(payload&&payload->GetType()==VTYPE_DICTIONARY){
      auto data=payload->GetDictionary();
      if(data->GetType("profile")!=VTYPE_STRING||data->GetString("profile")!=VisibleProfileId()){callback->Failure(409,"Bookmark profile changed");return;}
      if(data->GetType("rows")==VTYPE_LIST)incoming=data->GetList("rows");
    }else if(payload&&payload->GetType()==VTYPE_LIST)incoming=payload->GetList();
    if (!incoming || incoming->GetSize() > 20000) {
      callback->Failure(400, "Invalid bookmarks"); return;
    }
    auto merged = CefListValue::Create();
    const auto profile = VisibleProfileId();
    for (size_t i=0; i<bookmarks_->GetSize(); ++i) {
      auto row=bookmarks_->GetDictionary(i);
      if (row && row->GetString("profileId") != profile) merged->SetDictionary(merged->GetSize(), row->Copy(false));
    }
    std::unordered_map<int,CefRefPtr<CefDictionaryValue>> index;
    for (size_t i=0; i<incoming->GetSize(); ++i) {
      auto row=incoming->GetDictionary(i);
      if (!row || row->GetInt("id") <= 0 || index.find(row->GetInt("id")) != index.end()) {
        callback->Failure(400, "Invalid bookmark id"); return;
      }
      index.emplace(row->GetInt("id"),row);
      auto copy=row->Copy(false); copy->SetString("profileId",profile);
      merged->SetDictionary(merged->GetSize(),copy);
    }
    for (size_t i=0; i<incoming->GetSize(); ++i) {
      auto row=incoming->GetDictionary(i); int parent=row->GetInt("parentId");
      std::vector<int> ancestors={row->GetInt("id")};
      while(parent) {
        if(std::find(ancestors.begin(),ancestors.end(),parent)!=ancestors.end()) {callback->Failure(400,"Folder cycle"); return;}
        if(ancestors.size()>64) {callback->Failure(400,"Folder hierarchy too deep");return;}
        ancestors.push_back(parent); CefRefPtr<CefDictionaryValue> folder;
        auto found=index.find(parent); if(found!=index.end()) folder=found->second;
        if(!folder || folder->GetString("type")!="folder") {callback->Failure(400,"Invalid folder");return;}
        parent=folder->GetInt("parentId");
      }
    }
    if(!SaveBookmarks(merged)) {callback->Failure(500,"Could not save bookmarks");return;}
    bookmarks_=merged; EmitState(); return Reply(callback,Wrap(ProfileBookmarks()));
  }
  else if (action == "browser.bookmarks.add") {
    if (auto* t = ActiveTab(); t && t->url != "about:blank") {
      auto next=bookmarks_->Copy(); int id=1; bool exists=false;
      for(size_t i=0;i<next->GetSize();++i) {auto row=next->GetDictionary(i); id=std::max(id,row->GetInt("id")+1); if(row->GetString("profileId")==VisibleProfileId() && row->GetString("url")==t->url) exists=true;}
      if(!exists) {
        auto mark=CefDictionaryValue::Create(); mark->SetInt("id",id); mark->SetString("type","url");
        mark->SetString("title",t->title);mark->SetString("url",t->url);mark->SetString("favicon",t->favicon);
        mark->SetString("profileId",VisibleProfileId());mark->SetInt("parentId",0);mark->SetInt("order",static_cast<int>(next->GetSize()));
        mark->SetDouble("createdAt",static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count()));next->SetDictionary(next->GetSize(),mark);
        if(!SaveBookmarks(next)) {callback->Failure(500,"Could not save bookmarks");return;} bookmarks_=next; EmitState();
      }
    }
    return Reply(callback,Wrap(ProfileBookmarks()));
  }
  else if (action == "browser.bookmarks.remove") {
    auto next=bookmarks_->Copy();
    for(size_t i=0;i<next->GetSize();++i) if(next->GetDictionary(i)->GetString("profileId")==VisibleProfileId() && next->GetDictionary(i)->GetInt("id")==payload->GetInt()) {next->Remove(i);break;}
    if(!SaveBookmarks(next)) {callback->Failure(500,"Could not save bookmarks");return;} bookmarks_=next; EmitState();
    return Reply(callback,Wrap(ProfileBookmarks()));
  }
  else if (action == "browser.bookmarks.open") Navigate(payload->GetString());
  else if (action == "browser.settings.openWindow") {
    if(payload&&payload->GetType()==VTYPE_STRING){
      const std::string section=payload->GetString();
      if(section=="vpn"||section=="bookmarks"||section=="profiles")settings_requested_section_=section;
    }
    OpenSettingsOverlay();
    if(settings_browser_&&settings_overlay_&&settings_overlay_->ready()&&!settings_requested_section_.empty()){settings_browser_->GetMainFrame()->ExecuteJavaScript("window.sonectSettings&&window.sonectSettings.openSection('" + settings_requested_section_ + "')",settings_browser_->GetMainFrame()->GetURL(),0);settings_requested_section_.clear();}
  }
  else if (action == "browser.settings.get") return Reply(callback, EffectiveSettings()->Copy(false));
  else if (action == "browser.settings.set") {
    if (payload && payload->GetType() == VTYPE_DICTIONARY) {
      auto patch = payload->GetDictionary();
      if(!ValidatePagePatch(patch)){callback->Failure(400,"Invalid page mode or HTTP(S) URL");return;}
      CefDictionaryValue::KeyList keys; patch->GetKeys(keys);
      for (const auto& key : keys) SetSetting(key, patch->GetValue(key));
      RefreshHomePages();
      Emit("settings", Wrap(settings_->Copy(false)));
      EmitState();
    }
    return Reply(callback, settings_->Copy(false));
  }
  else if (action == "browser.history.open") { OpenHistory(payload && payload->GetType()==VTYPE_BOOL && payload->GetBool()); }
  else if (action == "browser.suggestions") {
    auto result = CefListValue::Create();
    std::string query = payload->GetString();
    std::string lower = query; std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    size_t out = 0;
    const std::string visible_profile = VisibleProfileId();
    for (const auto& tab : tabs_) {
      if (tab.incognito ? visible_profile != "__incognito__"
                        : tab.profile_id != visible_profile) continue;
      std::string hay = tab.title + " " + tab.url;
      std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
      if (!query.empty() && hay.find(lower) != std::string::npos && tab.url != "about:blank") {
        auto row = CefDictionaryValue::Create(); row->SetString("source", "tab");
        row->SetString("title", tab.title); row->SetString("url", tab.url); row->SetString("favicon", tab.favicon);
    if (overview_visible_) row->SetString("thumbnail", tab.thumbnail);
        result->SetDictionary(out++, row);
      }
    }
    for (size_t i = 0; i < bookmarks_->GetSize() && out < 8; ++i) {
      auto mark = bookmarks_->GetDictionary(i);
      if (!mark || mark->GetString("type") == "folder") continue;
      if (!mark || mark->GetString("profileId") != visible_profile) continue;
      std::string hay = mark->GetString("title").ToString() + " " + mark->GetString("url").ToString();
      std::transform(hay.begin(), hay.end(), hay.begin(), ::tolower);
      if (hay.find(lower) != std::string::npos) { auto row = mark->Copy(false); row->SetString("source", "bookmark"); result->SetDictionary(out++, row); }
    }
    if(visible_profile!="__incognito__"&&!query.empty()){
      auto visits=HistoryFor(visible_profile)->Query(query,0,HistoryNow()+1,0,8);
      if(visits)for(size_t i=0;i<visits->GetSize()&&out<8;++i){auto row=visits->GetDictionary(i);row->SetString("source","history");result->SetDictionary(out++,row);}
    }
    if (!query.empty() && query.find(' ') == std::string::npos && query.find('.') != std::string::npos) {
      auto row = CefDictionaryValue::Create(); row->SetString("source", "website");
      row->SetString("title", query); row->SetString("url", NormalizeAddress(query));
      result->SetDictionary(result->GetSize(), row);
    }
    if (query.size() >= 2 && query.size() <= 200) {
      auto suggestion_request = CefRequest::Create();
      suggestion_request->SetURL("https://suggestqueries.google.com/complete/search?client=firefox&hl=ru&q=" + CefURIEncode(query, true).ToString());
      suggestion_request->SetMethod("GET"); suggestion_request->SetFlags(UR_FLAG_SKIP_CACHE);
      CefRefPtr<CefRequestContext> context;
      if (auto* tab = ActiveTab(); tab && tab->browser) context = tab->browser->GetHost()->GetRequestContext();
      CefRefPtr<SuggestClient> client = new SuggestClient(result, callback);
      auto pending = CefURLRequest::Create(suggestion_request, client, context);
      if (pending) {
        // Offline/slow search must never suppress local site and tab suggestions.
        CefPostDelayedTask(TID_UI, new SuggestTimeout(client), 1200);
        return;
      }
    }
    return Reply(callback, Wrap(result));
  }
  else if (action.rfind("browser.passwords.",0)==0) {
    if(importing_&&action!="browser.passwords.get"){callback->Failure(409,"Wait for import to finish");return;}
    if(!settings_source&&VisibleProfileId()=="__incognito__") {callback->Failure(403,"Passwords are unavailable in incognito");return;}
    PasswordVault vault(active_profile_id_);
    if(action=="browser.passwords.get")return Reply(callback,Wrap(vault.List()));
    auto data=payload&&payload->GetType()==VTYPE_DICTIONARY?payload->GetDictionary():nullptr;
    bool ok=false;
    if(action=="browser.passwords.add"&&data){
      std::string secret=data->GetString("password");
      ok=vault.Put(data->GetString("origin"),data->GetString("username"),secret,true);
      if(!secret.empty())SecureZeroMemory(secret.data(),secret.size());
    }else if(action=="browser.passwords.remove"&&payload&&payload->GetType()==VTYPE_STRING)ok=vault.Remove(payload->GetString());
    else if(action=="browser.passwords.reveal"&&payload&&payload->GetType()==VTYPE_STRING){
      std::string secret;if(!vault.Reveal(payload->GetString(),secret)){callback->Failure(500,"Unable to decrypt credential");return;}
      auto v=CefValue::Create();v->SetString(secret);Reply(callback,v);
      if(!secret.empty())SecureZeroMemory(secret.data(),secret.size());return;
    }
    else if(action=="browser.passwords.copy"&&data){
      std::string secret;
      if(data->GetString("field")=="username"){
        auto rows=vault.List();for(size_t i=0;i<rows->GetSize();++i){auto row=rows->GetDictionary(i);
          if(row&&row->GetString("id")==data->GetString("id")){secret=row->GetString("username");ok=true;break;}}
        if(!ok){callback->Failure(400,"Credential not found");return;}ok=false;
      }else if(data->GetString("field")!="password"||!vault.Reveal(data->GetString("id"),secret)){
        callback->Failure(500,"Unable to decrypt credential");return;}
      std::wstring wide=CefString(secret).ToWString();
      if(!secret.empty())SecureZeroMemory(secret.data(),secret.size());
      HGLOBAL memory=GlobalAlloc(GMEM_MOVEABLE,(wide.size()+1)*sizeof(wchar_t));
      if(memory){void* buffer=GlobalLock(memory);
        if(buffer){memcpy(buffer,wide.c_str(),(wide.size()+1)*sizeof(wchar_t));GlobalUnlock(memory);
          if(OpenClipboard(hwnd_)){EmptyClipboard();if(SetClipboardData(CF_UNICODETEXT,memory)){memory=nullptr;ok=true;}CloseClipboard();}}
        if(memory)GlobalFree(memory);}
      if(!wide.empty())SecureZeroMemory(wide.data(),wide.size()*sizeof(wchar_t));
      if(ok){DWORD sequence=GetClipboardSequenceNumber();HWND hwnd=hwnd_;
        CefPostDelayedTask(TID_UI,new FunctionTask([sequence,hwnd](){
          if(GetClipboardSequenceNumber()==sequence&&OpenClipboard(hwnd)){
            if(GetClipboardSequenceNumber()==sequence)EmptyClipboard();CloseClipboard();}
        }),30000);}
    }
    if(!ok){callback->Failure(400,"Credential could not be saved or removed");return;}
    return Reply(callback,Wrap(vault.List()));
  }
  else if (action == "vpn.resolve") {
    auto result = CefDictionaryValue::Create();
    const std::wstring host = CefString(payload->GetString()).ToWString();
    ADDRINFOW hints = {}; hints.ai_family = AF_UNSPEC; hints.ai_socktype = SOCK_STREAM;
    ADDRINFOW* addresses = nullptr;
    if (GetAddrInfoW(host.c_str(), nullptr, &hints, &addresses) == 0 && addresses) {
      wchar_t text[INET6_ADDRSTRLEN] = {};
      void* source = addresses->ai_family == AF_INET
          ? static_cast<void*>(&reinterpret_cast<sockaddr_in*>(addresses->ai_addr)->sin_addr)
          : static_cast<void*>(&reinterpret_cast<sockaddr_in6*>(addresses->ai_addr)->sin6_addr);
      if (InetNtopW(addresses->ai_family, source, text, INET6_ADDRSTRLEN))
        result->SetString("ip", CefString(text));
      FreeAddrInfoW(addresses);
    }
    return Reply(callback, result);
  }
  else if (action == "vpn.settings.get") {
    return Reply(callback, vpn_settings_->Copy(false));
  }
  else if (action == "vpn.settings.set") {
    if(payload&&payload->GetType()==VTYPE_DICTIONARY){auto next=vpn_settings_->Copy(false),patch=payload->GetDictionary();CefDictionaryValue::KeyList keys;patch->GetKeys(keys);for(const auto& key:keys)next->SetValue(key,patch->GetValue(key)->Copy());std::string error;if(!CommitVpnSettings(next,error)){callback->Failure(400,error);return;}}
    return Reply(callback,vpn_settings_->Copy(false));
  }
  else if (action == "vpn.send") {
    std::string command;
    auto arguments = CefDictionaryValue::Create();
    if (payload && payload->GetType() == VTYPE_DICTIONARY)
      command = payload->GetDictionary()->GetString("action");
    if(command!="status"&&command!="connect"&&command!="disconnect"){callback->Failure(400,"Unsupported VPN operation");return;}
    arguments->SetString("action", command == "status" ? "status" : command);
    if (command == "connect") {
      std::string id = vpn_settings_->GetString("lastProfileId");
      if (payload && payload->GetType() == VTYPE_DICTIONARY) {
        auto options = payload->GetDictionary()->GetDictionary("payload");
        if (options && !options->GetString("profileId").empty())
          id = options->GetString("profileId");
      }
      auto profile=VpnProfileById(vpn_settings_,id);
      if(!profile){callback->Failure(400,"Выберите подключение в настройках VPN.");return;}
      arguments->SetString("profileId", id);
      arguments->SetString("url",profile->GetString("link"));
    }
    CefRefPtr<BrowserWindow> self=this;
    CefPostTask(TID_FILE_USER_BLOCKING,new FunctionTask([self,arguments,command,callback]{
      auto result=VpnHelperRequest(arguments);
      CefPostTask(TID_UI,new FunctionTask([self,result,command,callback]{
        if(self->closing_){callback->Failure(499,"Browser is closing");return;}
        if(!result->GetBool("ok")){self->Reply(callback,result);return;}
        const bool connected=result->GetBool("connected");
        result->SetString("state",connected?"connected":"disconnected");result->SetString("scope","sonect-only");
        for(auto* window:windows_){window->vpn_enabled_=connected;window->vpn_active_profile_id_=connected?result->GetString("activeProfileId").ToString():"";for(auto& profile:window->profiles_)window->ApplyProxy(profile.context);window->ApplyProxy(window->incognito_context_);window->Emit("vpnState",Wrap(result->Copy(false)));}
        self->Reply(callback,result);
      }));
    }));
    return;
  }
  else if (action == "window.minimize") ShowWindow(hwnd_, SW_MINIMIZE);
  else if (action == "window.captionBounds") {
    auto data = payload->GetDictionary();
    if (surface_ && data) surface_->SetMaximizeRect(CefRect(
        data->GetInt("x"), data->GetInt("y"), std::max(0, data->GetInt("width")),
        std::max(0, data->GetInt("height"))));
  }
  else if (action == "window.maximize") ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
  else if (action == "window.close") PostMessage(hwnd_, WM_CLOSE, 0, 0);
  else if (action == "window.beginDrag") {
    POINT cursor = {}; GetCursorPos(&cursor); ReleaseCapture();
    SendMessage(hwnd_, payload->GetInt() == 2 ? WM_NCLBUTTONDBLCLK : WM_NCLBUTTONDOWN,
                HTCAPTION, MAKELPARAM(cursor.x, cursor.y));
  }
  else if (action == "window.toolbarMenu") {
    POINT point = {}; GetCursorPos(&point);
    const bool en=MenuEnglish();
    MenuModel model={{1,en?L"Settings":L"Настройки"},{2,en?L"Downloads":L"Загрузки"},
      {5,en?L"History":L"История",L"Ctrl+H"},
      {6,en?L"Clear browsing data…":L"Очистить данные браузера…",L"Ctrl+Shift+Delete"},
      MenuItem::Separator(),{3,en?L"New tab":L"Новая вкладка"},
      {4,en?L"New incognito tab":L"Новая вкладка инкогнито"}};
    const int command=ShowSonectMenu(hwnd_,point,std::move(model),{MenuDark()});
    if (command == 5) OpenHistory();
    else if (command == 6) OpenHistory(true);
    else if (command == 1) OpenSettingsOverlay();
    else if (command == 2) Emit("openDownloads", EmptyValue());
    else if (command == 3) NewTab();
    else if (command == 4) NewTab("", true);
  }
  else if (action == "browser.pageMenu") {
    POINT point = {}; GetCursorPos(&point);
    const bool en=MenuEnglish();
    MenuModel model={{1,en?L"Copy address":L"Копировать адрес"},
      {3,en?L"Find in page":L"Найти на странице",L"Ctrl+F"}};
    auto* current=ActiveTab();auto policy=current?PolicyForTab(current->id):nullptr;
    if(current&&policy&&!WebOrigin(current->url).empty())model.push_back({4,
      policy->Blocking(current->url)?(en?L"Disable ad blocking on this site":L"Отключить блокировку рекламы на этом сайте"):
      (en?L"Enable ad blocking on this site":L"Включить блокировку рекламы на этом сайте")});
    const int command=ShowSonectMenu(hwnd_,point,std::move(model),{MenuDark()});
    if (command == 1) {
      if (auto* t = ActiveTab(); t && OpenClipboard(hwnd_)) {
        EmptyClipboard(); const std::wstring wide = CefString(t->url).ToWString();
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t));
        if (memory) { memcpy(GlobalLock(memory), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t)); GlobalUnlock(memory); SetClipboardData(CF_UNICODETEXT, memory); }
        CloseClipboard();
      }
    } else if (command == 3) Emit("requestFind", EmptyValue());
    else if(command==4){
      if(auto* tab=ActiveTab();tab&&tab->browser){auto rules=PolicyForTab(tab->id);
        if(rules&&rules->SetBlocking(tab->url,rules->Blocking(tab->url)?0:1))tab->browser->Reload();}
    }
  }
  else if (action == "browser.shareMenu") {
    if (auto* t = ActiveTab()) {
      if (OpenClipboard(hwnd_)) { EmptyClipboard();
        const std::wstring wide = CefString(t->url).ToWString();
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, (wide.size() + 1) * sizeof(wchar_t));
        if (memory) { memcpy(GlobalLock(memory), wide.c_str(), (wide.size() + 1) * sizeof(wchar_t)); GlobalUnlock(memory); SetClipboardData(CF_UNICODETEXT, memory); }
        CloseClipboard();
      }
    }
  }
  ReplyEmpty(callback);
}

void BrowserWindow::SaveWindowPlacement() {
  if(!hwnd_||closing_||!IsWindowVisible(hwnd_))return;
  WINDOWPLACEMENT placement={sizeof(placement)};
  if(Fullscreen())placement=fullscreen_placement_;
  else if(!GetWindowPlacement(hwnd_,&placement))return;
  auto rect=placement.rcNormalPosition;
  // WINDOWPLACEMENT uses workspace coordinates for ordinary top-level windows.
  MONITORINFO monitor={sizeof(monitor)};
  if(GetMonitorInfoW(MonitorFromWindow(hwnd_,MONITOR_DEFAULTTONEAREST),&monitor)){
    OffsetRect(&rect,monitor.rcWork.left-monitor.rcMonitor.left,monitor.rcWork.top-monitor.rcMonitor.top);
  }
  auto data=CefDictionaryValue::Create();data->SetInt("left",rect.left);data->SetInt("top",rect.top);
  data->SetInt("right",rect.right);data->SetInt("bottom",rect.bottom);
  data->SetBool("maximized",placement.showCmd==SW_SHOWMAXIMIZED||(placement.flags&WPF_RESTORETOMAXIMIZED));
  WriteJson(UserDataDirectory()/L"window-placement.json",Wrap(data));
}
void BrowserWindow::CloseAll() {
  DismissSonectMenus(hwnd_);
  if(clearing_data_){close_after_clear_=true;return;}
  if (settings_overlay_) { settings_close_all_ = true; GuardSettingsClose(kSettingsSession, true); return; }
  if(importing_){close_after_import_=true;return;}
  if (closing_) return;
  if(!extension_services_closed_&&!extension_services_.empty()){
    if(extension_services_closing_)return;
    extension_services_closing_=true;CefRefPtr<BrowserWindow> self=this;
    auto remaining=std::make_shared<size_t>(extension_services_.size());
    auto snapshot=extension_services_;
    for(const auto& [profile,service]:snapshot)service->Close([self,remaining]{if(--*remaining==0){self->extension_services_.clear();self->extension_services_closed_=true;self->CloseAll();}});
    return;
  }
  if(!close_empty_after_drag_){SaveSession();SaveWindowPlacement();}
  FinishWindowTabDrag();
  closing_ = true;
  // Hide the composed window before child hosts are torn down; no DWM frame flash.
  ShowWindow(hwnd_,SW_HIDE);
  CancelSitePermissions(0);
  // Destroying an Alloy child can synchronously call BrowserClosed and erase
  // tabs_. Close a snapshot so no browser is skipped by iterator invalidation.
  std::vector<CefRefPtr<CefBrowser>> browsers;
  for (const auto& tab : tabs_) {if (tab.browser) browsers.push_back(tab.browser);else if(tab.chrome_host)tab.chrome_host->Close();}
  tabs_.erase(std::remove_if(tabs_.begin(),tabs_.end(),[](const Tab& tab){return !tab.browser&&tab.chrome_host;}),tabs_.end());
  if (shell_) browsers.push_back(shell_);
  for (const auto& browser : browsers) browser->GetHost()->CloseBrowser(true);
  if (!shell_ && tabs_.empty()) FinishClose();
}

void BrowserWindow::CookieStoreFlushed() {
  CEF_REQUIRE_UI_THREAD();
  if (pending_cookie_flushes_ > 0) --pending_cookie_flushes_;
  if (flushing_cookies_ && pending_cookie_flushes_ == 0 && hwnd_) {
    if(windows_.size()==1){
      CefRefPtr<BrowserWindow> self=this;
      CloseExtensionWindows([self]{if(self->hwnd_)DestroyWindow(self->hwnd_);});
    }else DestroyWindow(hwnd_);
  }
}

void BrowserWindow::FinishClose() {
  CEF_REQUIRE_UI_THREAD();
  if (flushing_cookies_) return;
  flushing_cookies_ = true;
  std::vector<CefRefPtr<CefCookieManager>> managers;
  managers.push_back(CefCookieManager::GetGlobalManager(nullptr));
  for (const auto& profile : profiles_)
    managers.push_back(profile.context->GetCookieManager(nullptr));
  pending_cookie_flushes_ = static_cast<int>(managers.size());
  // Keep CEF's message loop and contexts alive until their writes complete.
  for (const auto& manager : managers) {
    if (!manager || !manager->FlushStore(new CookieFlushCompletion(this)))
      CookieStoreFlushed();
  }
}

LRESULT CALLBACK BrowserWindow::WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if(TypographyMenuMessage(message,lparam))return TRUE;
  BrowserWindow* self = reinterpret_cast<BrowserWindow*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    auto create = reinterpret_cast<CREATESTRUCT*>(lparam);
    self = static_cast<BrowserWindow*>(create->lpCreateParams);
    self->AddRef(); self->hwnd_ = hwnd;
    SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
  }
  if (!self) return DefWindowProc(hwnd, message, wparam, lparam);
  switch (message) {
    case WM_NCCALCSIZE:
      if (wparam) {
        // A borderless maximized client must not extend into the invisible
        // thick-frame margin outside the monitor work area.
        if (IsZoomed(hwnd) && !self->Fullscreen()) {
          auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lparam);
          MONITORINFO monitor = {sizeof(monitor)};
          if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
            IntersectRect(&params->rgrc[0], &params->rgrc[0], &monitor.rcWork);
        }
        return 0;
      }
      break;
    case WM_GETMINMAXINFO: {
      auto* sizes = reinterpret_cast<MINMAXINFO*>(lparam);
      const UINT dpi = GetDpiForWindow(hwnd);
      sizes->ptMinTrackSize = {MulDiv(620, dpi, 96), MulDiv(420, dpi, 96)};
      // Constrain the root/input HWND itself, not only its transparent client.
      // Relative coordinates support taskbars on every edge and negative origins.
      MONITORINFO monitor = {sizeof(monitor)};
      if (!self->Fullscreen() && GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto work = MaximizedWorkArea(monitor);
        sizes->ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
        sizes->ptMaxSize = {work.right - work.left, work.bottom - work.top};
      }
      return 0;
    }
    case WM_NCHITTEST: {
      POINT point = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      ScreenToClient(hwnd, &point);
      const bool maximize_hover = !self->Fullscreen() && !self->settings_overlay_ &&
          self->surface_ && self->surface_->MaximizeHit(point);
      self->SetCaptionHover(maximize_hover);
      if (maximize_hover) return HTMAXBUTTON;
      if (IsZoomed(hwnd) || self->Fullscreen()) return HTCLIENT;
      const LRESULT hit = DefWindowProc(hwnd, message, wparam, lparam);
      if (hit != HTCLIENT) return hit;
      RECT r = {}; GetWindowRect(hwnd, &r);
      const int x = GET_X_LPARAM(lparam), y = GET_Y_LPARAM(lparam), edge = MulDiv(7, GetDpiForWindow(hwnd), 96);
      const bool left = x < r.left + edge, right = x >= r.right - edge;
      const bool top = y < r.top + edge, bottom = y >= r.bottom - edge;
      if (top && left) return HTTOPLEFT; if (top && right) return HTTOPRIGHT;
      if (bottom && left) return HTBOTTOMLEFT; if (bottom && right) return HTBOTTOMRIGHT;
      if (left) return HTLEFT; if (right) return HTRIGHT;
      if (top) return HTTOP; if (bottom) return HTBOTTOM;
      return HTCLIENT;
    }
    case WM_GETTITLEBARINFOEX: {
      auto* info = reinterpret_cast<TITLEBARINFOEX*>(lparam);
      if (!info || info->cbSize != sizeof(TITLEBARINFOEX)) return 0;
      *info = {sizeof(TITLEBARINFOEX)};
      info->rgstate[1] = info->rgstate[4] = STATE_SYSTEM_INVISIBLE;
      if (self->Fullscreen() || !self->surface_ || self->settings_overlay_) {
        for (auto& state : info->rgstate) state = STATE_SYSTEM_INVISIBLE;
        return 0;
      }
      // Expose the same physical caption rectangle used by hit testing. The
      // default popup-frame metrics describe a shorter, system-drawn caption.
      RECT maximize = self->surface_->MaximizeBounds();
      POINT origin = {}; ClientToScreen(hwnd, &origin);
      OffsetRect(&maximize, origin.x, origin.y);
      RECT client = {}; GetClientRect(hwnd, &client);
      info->rcTitleBar = {origin.x, origin.y, origin.x + client.right, maximize.bottom};
      info->rgrect[0] = info->rcTitleBar;
      info->rgrect[3] = maximize;
      info->rgrect[2] = maximize;
      info->rgrect[5] = maximize;
      const LONG width = maximize.right - maximize.left;
      OffsetRect(&info->rgrect[2], -width, 0);
      OffsetRect(&info->rgrect[5], width, 0);
      if (self->caption_pressed_) info->rgstate[3] = STATE_SYSTEM_PRESSED;
      return 0;
    }
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK:
      if (wparam == HTMAXBUTTON && !self->Fullscreen()) {
        // The custom popup frame exposes a real Snap hit target, but does not
        // have a system-painted caption button for DefWindowProc to track.
        self->SetCaptionPressed(true);
        SetCapture(hwnd);
        return 0;
      }
      break;
    case WM_LBUTTONUP: case WM_NCLBUTTONUP:
      if (self->caption_pressed_) {
        POINT point = {}; GetCursorPos(&point); ScreenToClient(hwnd, &point);
        const bool activate = !self->Fullscreen() && self->surface_ &&
            self->surface_->MaximizeHit(point);
        self->SetCaptionPressed(false);
        ReleaseCapture();
        if (activate) SendMessageW(hwnd, WM_SYSCOMMAND,
            IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE, 0);
        return 0;
      }
      break;
    case WM_CAPTURECHANGED:
      self->SetCaptionPressed(false);
      break;
    case WM_NCMOUSELEAVE:
      self->SetCaptionHover(false);break;
    case WM_NCMOUSEMOVE:
      self->SetCaptionHover(wparam==HTMAXBUTTON);
      if(wparam==HTMAXBUTTON){TRACKMOUSEEVENT track={sizeof(track),TME_LEAVE|TME_NONCLIENT,hwnd,0};TrackMouseEvent(&track);}
      if (wparam == HTMAXBUTTON && self->surface_) {
        POINT point = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
        ScreenToClient(self->surface_->hwnd(), &point);
        SendMessageW(self->surface_->hwnd(), WM_MOUSEMOVE, 0, MAKELPARAM(point.x, point.y));
      }
      break;
    case WM_ERASEBKGND: {
      const std::string theme = self->EffectiveSettings()->GetString("theme");
      const bool dark = theme == "dark" ||
          (theme == "system" && IsWindowsDarkMode());
      RECT client = {};
      GetClientRect(hwnd, &client);
      HBRUSH background = CreateSolidBrush(dark ? RGB(8, 9, 11) : RGB(255, 255, 255));
      FillRect(reinterpret_cast<HDC>(wparam), &client,
          background);
      DeleteObject(background);
      return 1;
    }
    case WM_SIZE: {
      self->Layout();
      if (self->settings_overlay_ && IsIconic(hwnd)) self->settings_overlay_->Layout();
      const bool maximized = IsZoomed(hwnd) != FALSE;
      if (self->reported_maximized_ != maximized) {
        self->reported_maximized_ = maximized;
        if (self->shell_) self->EmitState();
      }
      return 0;
    }
    case WM_SYSCOMMAND:
      if (self->Fullscreen() && ((wparam & 0xFFF0) == SC_MAXIMIZE ||
          (wparam & 0xFFF0) == SC_MOVE || (wparam & 0xFFF0) == SC_SIZE)) return 0;
      if ((wparam & 0xFFF0) == SC_MOVE || (wparam & 0xFFF0) == SC_SIZE) {
        // CEF 154 disables nestable Chromium work by default. Win32's move/
        // resize modal loop must continue processing renderer resize/paint.
        // Keep the owner alive if a close task runs in that loop.
        CefRefPtr<BrowserWindow> keep_alive(self);
        NestableTasksScope allow_tasks;
        return DefWindowProc(hwnd, message, wparam, lparam);
      }
      break;
    case WM_ENTERSIZEMOVE:
      if (self->shell_) self->shell_->GetHost()->NotifyMoveOrResizeStarted();
      for (auto& tab : self->tabs_)
        if (tab.browser) tab.browser->GetHost()->NotifyMoveOrResizeStarted();
      return 0;
    case WM_EXITSIZEMOVE: self->Layout(); self->SaveWindowPlacement(); return 0;
    case WM_DPICHANGED: {
      if (self->Fullscreen()) { self->FitFullscreenMonitor(); self->Layout(); return 0; }
      MONITORINFO monitor = {sizeof(monitor)};
      if (IsZoomed(hwnd) && GetMonitorInfoW(MonitorFromRect(reinterpret_cast<const RECT*>(lparam), MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto work = MaximizedWorkArea(monitor);
        SetWindowPos(hwnd, nullptr, work.left, work.top, work.right-work.left, work.bottom-work.top,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
        self->Layout();
        return 0;
      }
      const auto* rect = reinterpret_cast<const RECT*>(lparam);
      SetWindowPos(hwnd, nullptr, rect->left, rect->top,
                   rect->right - rect->left, rect->bottom - rect->top,
                   SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
      self->Layout();
      return 0;
    }
    case WM_DISPLAYCHANGE:
      if (self->Fullscreen()) self->FitFullscreenMonitor();
      self->Layout();
      return 0;
    case ShellSurface::kFirstFrame:
      self->shell_frame_ready_ = true;
      self->ShowWhenReady();
      return 0;
    case WM_MOVE: if (self->shell_) self->shell_->GetHost()->NotifyMoveOrResizeStarted();
      if (self->settings_overlay_) self->settings_overlay_->Layout(); break;
    case WM_KEYDOWN:
      // Windows caption/Snap interactions can leave keyboard focus on the root
      // HWND rather than a CEF child. Keep fullscreen keys available there too.
      if (wparam == VK_F11 && (lparam & (1LL << 30))) return 0;
      if (self->HandleFullscreenKey(static_cast<int>(wparam))) return 0;
      break;
    case WM_TIMER:
      if(wparam==kTabDragTimer){self->TickWindowTabDrag();return 0;}
      if(wparam==7301){self->ApplyPerformancePolicy();return 0;}
      break;
    case ShellSurface::kPointerDown: self->CancelHomeFocus();return 0;
    case WM_ACTIVATE:
      if(LOWORD(wparam)==WA_INACTIVE)self->DismissAddressSuggestions();
      break;
    case WM_SETFOCUS:
      if (self->settings_overlay_) self->FocusSettings();
      else if (auto* tab = self->ActiveTab(); tab && tab->browser)
        self->FocusContent(tab);
      return 0;
    case WM_MOUSEACTIVATE: {
      // Chromium Views is hosted in a reparented child widget. Windows can
      // activate the owner while leaving keyboard focus on the OSR toolbar.
      // Restore the live renderer only when the pointer is inside the content
      // rectangle, so address and caption clicks retain their own focus.
      POINT point={};GetCursorPos(&point);ScreenToClient(hwnd,&point);
      const auto geometry=self->CurrentGeometry();
      RECT content={geometry.content.x,geometry.content.y,
          geometry.content.x+geometry.content.width,
          geometry.content.y+geometry.content.height};
      if(!self->settings_overlay_&&PtInRect(&content,point))
        if(auto* tab=self->ActiveTab();tab&&tab->browser)self->FocusContent(tab);
      break;
    }
    case WM_DWMCOMPOSITIONCHANGED: self->ApplyWindowAppearance(); return 0;
    case WM_SETTINGCHANGE: self->ApplyWindowAppearance(); self->ApplyContentTheme(); break;
    case WM_CLOSE: TypographyCancelOwnedDialogs(hwnd);self->CloseAll();return 0;
    case WM_DESTROY:
      self->FinishWindowTabDrag();
      ReleasePageGlass(hwnd);ReleaseFrostedBackdrop(hwnd);windows_.erase(std::remove(windows_.begin(),windows_.end(),self),windows_.end());
      if(current_==self)current_=windows_.empty()?nullptr:windows_.back();
      if(windows_.empty())CefQuitMessageLoop();return 0;
    case WM_NCDESTROY:
      SetWindowLongPtr(hwnd, GWLP_USERDATA, 0); self->hwnd_ = nullptr; self->Release(); break;
  }
  return DefWindowProc(hwnd, message, wparam, lparam);
}
}

