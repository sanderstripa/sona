#include "examples/sonect/browser_import.h"
#include "examples/sonect/history_store.h"
#include "examples/sonect/import_source_file.h"
#include "examples/sonect/third_party/sqlite3.h"
#include <windows.h>
#include <wincrypt.h>
#include <fstream>
#include <algorithm>
#include <stdexcept>

namespace sonect {
// Invoked only with all AppData variables redirected to an explicit fixture root.
int RunBrowserImportTests(const std::filesystem::path& output){
  int checks=0;
  auto checkpoint=[&](const char* name){std::ofstream out(output,std::ios::binary);out<<"{\"ok\":false,\"checks\":"<<checks<<",\"failedCheck\":\"native crash after "<<name<<"\"}";};
  auto check=[&](bool ok,const char* name){++checks;checkpoint(name);if(!ok)throw std::runtime_error(name);};
  auto write=[](const std::filesystem::path& path,const std::string& text){std::filesystem::create_directories(path.parent_path());std::ofstream f(path,std::ios::binary);f<<text;if(!f)throw std::runtime_error("fixture-write");};
  auto database=[&](const std::filesystem::path& path,const char* sql){sqlite3* db=nullptr;check(sqlite3_open(CefString(path.wstring()).ToString().c_str(),&db)==SQLITE_OK,"fixture-open");int code=sqlite3_exec(db,sql,nullptr,nullptr,nullptr);sqlite3_close(db);check(code==SQLITE_OK,"fixture-schema");};
  try{
    auto fixture=DataRoot().parent_path().parent_path();
    check(std::filesystem::is_empty(fixture),"fixture-root-must-be-empty-never-use-real-appdata");
    auto chrome=fixture/L"Google/Chrome/User Data/Default";
    const std::string bookmarks=R"({"roots":{"bookmark_bar":{"type":"folder","name":"Toolbar","children":[{"type":"folder","name":"Work","children":[{"type":"url","name":"One","url":"https://example.test/"}]},{"type":"url","name":"Other structure","url":"https://example.test/"}]}}})";
    write(chrome/L"Bookmarks",bookmarks);write(fixture/L"Google/Chrome/User Data/Profile 1/Preferences","{}");
    write(fixture/L"Google/Chrome/User Data/Local State",R"({"profile":{"info_cache":{"Default":{"name":"Fixture name"}}}})");
    for(const auto& relative:{L"Microsoft/Edge/User Data/Default",L"BraveSoftware/Brave-Browser/User Data/Default",L"Opera Software/Opera Stable",L"Opera Software/Opera GX Stable",L"Vivaldi/User Data/Default",L"Yandex/YandexBrowser/User Data/Default",L"Chromium/User Data/Default"})write(fixture/relative/L"Preferences","{}");
    auto firefox=fixture/L"Mozilla/Firefox/Profiles/fixture";write(firefox/L"prefs.js","");
    write(fixture/L"Mozilla/Firefox/profiles.ini","[Profile0]\nName=Firefox fixture\nIsRelative=1\nPath=Profiles/fixture\n");
    auto sources=BrowserImportSources();check(sources.size()==10,"all-nine-browser-profile-discovery-without-login-data");
    ImportSource source;for(const auto& s:sources)if(s.id=="Chrome:Default")source=s;
    check(source.name=="Fixture name","discovery-profile-display-name");
    auto control=std::make_shared<ImportControl>();auto nodes=ReadImportBookmarks(source,control);
    auto report=CefDictionaryValue::Create();auto merged=MergeImportBookmarks(CefListValue::Create(),nodes,"import-one",report,control);
    check(merged->GetSize()==4&&report->GetInt("imported")==4,"nested-bookmarks-and-same-url-different-structure");
    auto repeated=CefDictionaryValue::Create();check(MergeImportBookmarks(merged,nodes,"import-one",repeated,control)->GetSize()==4&&repeated->GetInt("skipped")==4,"bookmark-repeat-deduplication");
    auto isolated=CefDictionaryValue::Create();check(MergeImportBookmarks(merged,nodes,"import-two",isolated,control)->GetSize()==8,"bookmark-profile-isolation");
    auto cancelled=std::make_shared<ImportControl>();cancelled->cancelled=true;auto cancelReport=CefDictionaryValue::Create();check(MergeImportBookmarks(merged,nodes,"import-one",cancelReport,cancelled)->GetSize()==4,"bookmark-cancellation");
    std::filesystem::create_directories(DataRoot());
    database(chrome/L"History","CREATE TABLE urls(id INTEGER,url TEXT,title TEXT); CREATE TABLE visits(url INTEGER,visit_time INTEGER); INSERT INTO urls VALUES(1,'https://example.test/','Fixture'); INSERT INTO visits VALUES(1,13344473600123000);");
    auto history=ImportBrowserHistory(source,"import-one",control);check(history->GetString("status")=="ok"&&history->GetInt("imported")==1,"chromium-history-reader");
    auto visits=HistoryStore("import-one").Query("",0,HistoryNow(),0,10);check(visits&&visits->GetSize()==1&&visits->GetDictionary(0)->GetDouble("visited")==1700000000123.0,"chromium-timestamp-conversion");
    check(ImportBrowserHistory(source,"import-one",control)->GetInt("skipped")==1,"history-repeat-deduplication");
    check(HistoryStore("import-two").Query("",0,HistoryNow(),0,10)->GetSize()==0,"history-profile-isolation");
    database(firefox/L"places.sqlite","CREATE TABLE moz_places(id INTEGER,url TEXT,title TEXT); CREATE TABLE moz_historyvisits(place_id INTEGER,visit_date INTEGER); CREATE TABLE moz_bookmarks(id INTEGER,parent INTEGER,type INTEGER,title TEXT,fk INTEGER,guid TEXT,position INTEGER); INSERT INTO moz_places VALUES(1,'https://example.test/firefox','Firefox fixture'); INSERT INTO moz_historyvisits VALUES(1,1700000000123000); INSERT INTO moz_bookmarks VALUES(1,0,2,'',NULL,'root________',0),(2,1,2,'Toolbar',NULL,'toolbar_____',0),(3,2,1,'Fixture',1,'fixture_____',0);");
    ImportSource ff=PortableImportSource(firefox);check(ReadImportBookmarks(ff,control)->GetDictionary(0)->GetList("children")->GetSize()==1,"firefox-separate-bookmark-adapter");
    check(ImportBrowserHistory(ff,"import-two",control)->GetInt("imported")==1,"firefox-history-reader");
    check(HistoryStore("import-two").Query("",0,HistoryNow(),0,10)->GetDictionary(0)->GetDouble("visited")==1700000000123.0,"firefox-timestamp-conversion");
    auto csv=fixture/L"fixture.csv";write(csv,"name,url,username,password\r\nFixture,https://example.test/,fixture,\"synthetic,secret\"\r\n");
    auto passwords=ImportPasswordCsv(csv,"import-one",control);check(passwords->GetString("status")=="ok"&&passwords->GetInt("imported")==1,"password-csv-quoted-field");
    check(ImportPasswordCsv(csv,"import-one",control)->GetInt("skipped")==1,"password-repeat-preserves-existing");
    check(PasswordVault("import-two").List()->GetSize()==0,"password-profile-isolation");
    write(csv,"name,url,username,password,note\r\n"
              "App,android://hash@com.example/,fixture,app-secret,\r\n"
              "Web,https://other.test/,fixture,web-secret,\r\n"
              "Empty,https://empty.test/,fixture,,\r\n"
              "Edge,https://edge.test/,,edge-secret\r\n"
              "Short,https://short.test/,fixture\r\n");
    auto mixed=ImportPasswordCsv(csv,"import-three",control);
    check(mixed->GetString("status")=="partial"&&mixed->GetInt("imported")==2&&mixed->GetInt("skipped")==3&&
          PasswordVault("import-three").Contains("https://other.test","fixture")&&
          PasswordVault("import-three").Contains("https://edge.test",""),"csv-mixed-records-preserve-supported-credentials");
    write(csv,"url,username,password\nhttps://new.test/,fixture,valid\nhttps://bad.test/,fixture,\"unterminated");
    check(ImportPasswordCsv(csv,"import-one",control)->GetString("status")=="error"&&
          !PasswordVault("import-one").Contains("https://new.test","fixture"),"malformed-csv-is-rejected-before-writes");

    database(chrome/L"Web Data","CREATE TABLE autofill(name TEXT,value TEXT); INSERT INTO autofill VALUES('email','fixture@example.test'),('email','fixture@example.test'),('card-number','4111111111111111'),('unclassified','4111 1111 1111 1111'); CREATE TABLE address_type_tokens(guid TEXT,type INTEGER,value TEXT); INSERT INTO address_type_tokens VALUES('fixture',3,'Synthetic name'),('fixture',35,'00000'),('fixture',52,'4111111111111111');");
    auto forms=ImportBrowserAutofill(source,"import-one",control);check(forms->GetString("status")=="ok"&&forms->GetInt("imported")==3,"autofill-form-values-address-types-payment-exclusion");
    check(ReadAutofill("import-one")->GetSize()==3&&ReadAutofill("import-two")->GetSize()==0,"autofill-decryption-profile-isolation");
    check(ImportBrowserAutofill(source,"import-one",control)->GetInt("skipped")==3,"autofill-repeat-deduplication");
    std::ifstream encryptedForms(ProfileRoot("import-one")/L"soulu-autofill.json",std::ios::binary);std::string encryptedText((std::istreambuf_iterator<char>(encryptedForms)),{});
    check(encryptedText.find("fixture@example.test")==std::string::npos&&encryptedText.find("Synthetic name")==std::string::npos,"autofill-no-plaintext-on-disk");
    write(firefox/L"autofill-profiles.json",R"({"version":1,"addresses":[{"given-name":"Firefox name","email":"ff@example.test"}],"creditCards":[{"cc-number":"4111111111111111"}]})");
    check(ImportBrowserAutofill(ff,"import-two",control)->GetInt("imported")==2,"firefox-address-import-excludes-credit-cards");
    check(ImportBrowserAutofill(source,"import-two",cancelled)->GetString("status")=="cancelled"&&ReadAutofill("import-two")->GetSize()==2,"autofill-cancellation-before-write");
    auto u32=[](uint32_t value){std::string b;for(int i=0;i<4;++i)b.push_back(static_cast<char>((value>>(i*8))&255));return b;};
    auto command=[](unsigned char id,const std::string& payload){size_t n=payload.size()+1;std::string b;b.push_back(static_cast<char>(n&255));b.push_back(static_cast<char>(n>>8));b.push_back(static_cast<char>(id));return b+payload;};
    const std::string tabUrl="https://example.test/tab";std::string nav=u32(10)+u32(0)+u32(static_cast<uint32_t>(tabUrl.size()))+tabUrl;while(nav.size()%4)nav.push_back(0);
    nav+=u32(0)+u32(0)+u32(0); // Empty title and page state; transition LINK.
    std::string snss="SNSS"+u32(3)+command(0,u32(1)+u32(10))+command(9,u32(1)+u32(0))+command(6,u32(static_cast<uint32_t>(nav.size()))+nav)+command(7,u32(10)+u32(0))+command(255,"");
    write(chrome/L"Sessions/Session_1",snss);check(ReadImportTabs(source,control)->GetSize()==1&&ReadImportTabs(source,control)->GetString(0)==tabUrl,"chromium-current-navigation-session-reader");
    write(chrome/L"Sessions/Session_1",snss+command(16,u32(10)+u32(0)+u32(0)+u32(0)));check(ReadImportTabs(source,control)->GetSize()==0,"chromium-closed-tab-exclusion");
    write(chrome/L"Sessions/Session_1","SNSS"+u32(5));bool protectedSession=false;try{ReadImportTabs(source,control);}catch(...){protectedSession=true;}check(protectedSession,"encrypted-chromium-session-rejected-without-bypass");
    write(chrome/L"Sessions/Session_1",snss.substr(0,snss.size()-1));bool truncated=false;try{ReadImportTabs(source,control);}catch(...){truncated=true;}check(truncated,"truncated-session-rejected");write(chrome/L"Sessions/Session_1",snss);
    const std::string session=R"JSON({"windows":[{"tabs":[{"index":2,"entries":[{"url":"https://example.test/old"},{"url":"https://example.test/current"}]},{"index":1,"entries":[{"url":"javascript:alert(1)"}]}]},{"isPrivate":true,"tabs":[{"index":1,"entries":[{"url":"https://example.test/private"}]}]}]})JSON";
    std::string literals;literals.push_back(static_cast<char>(0xf0));size_t remaining=session.size()-15;while(remaining>=255){literals.push_back(static_cast<char>(255));remaining-=255;}literals.push_back(static_cast<char>(remaining));literals+=session;
    write(firefox/L"sessionstore.jsonlz4",std::string("mozLz40\0",8)+u32(static_cast<uint32_t>(session.size()))+literals);
    auto ffTabs=ReadImportTabs(ff,control);check(ffTabs->GetSize()==1&&ffTabs->GetString(0)=="https://example.test/current","firefox-jsonlz4-selected-url-private-and-executable-exclusion");
    check(ReadImportTabs(ff,cancelled)->GetSize()==0,"tab-reader-cancellation");
    auto caps=BrowserImportCapabilities(source);check(caps->GetDictionary("bookmarks")->GetString("status")=="available"&&caps->GetDictionary("passwords")->GetString("status")=="not_found","truthful-capability-matrix");

    const std::string syntheticSecret="synthetic-only-secret";DATA_BLOB input{static_cast<DWORD>(syntheticSecret.size()),reinterpret_cast<BYTE*>(const_cast<char*>(syntheticSecret.data()))},sealed{};
    check(CryptProtectData(&input,L"Synthetic import fixture",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&sealed)!=0,"fixture-password-dpapi");
    database(chrome/L"Login Data","CREATE TABLE logins(origin_url TEXT,username_value TEXT,password_value BLOB,blacklisted_by_user INTEGER)");sqlite3* loginDb=nullptr;
    check(sqlite3_open(CefString((chrome/L"Login Data").wstring()).ToString().c_str(),&loginDb)==SQLITE_OK,"fixture-logins-open");sqlite3_stmt* insert=nullptr;
    check(sqlite3_prepare_v2(loginDb,"INSERT INTO logins VALUES('https://native.example.test/','fixture',?,0)",-1,&insert,nullptr)==SQLITE_OK,"fixture-logins-prepare");sqlite3_bind_blob(insert,1,sealed.pbData,static_cast<int>(sealed.cbData),SQLITE_TRANSIENT);check(sqlite3_step(insert)==SQLITE_DONE,"fixture-logins-insert");sqlite3_finalize(insert);sqlite3_close(loginDb);SecureZeroMemory(sealed.pbData,sealed.cbData);LocalFree(sealed.pbData);
    auto direct=ImportBrowserPasswords(source,"import-two",control);check(direct->GetString("status")=="ok"&&direct->GetInt("imported")==1,"new-browser-adapter-direct-password-import");
    check(ImportBrowserPasswords(source,"import-two",control)->GetInt("skipped")==1,"direct-password-deduplication");
    check(ImportBrowserPasswords(source,"import-one",cancelled)->GetString("status")=="cancelled"&&PasswordVault("import-one").List()->GetSize()==1,"direct-password-cancellation-isolation");
    std::ifstream original(chrome/L"Bookmarks",std::ios::binary);std::string after((std::istreambuf_iterator<char>(original)),{});check(after==bookmarks,"source-bookmarks-unchanged");
    check(!std::filesystem::exists(chrome/L"History-shm")&&!std::filesystem::exists(firefox/L"places.sqlite-shm"),"no-source-sqlite-sidecars-created");

    // These layouts are present in real installations but were excluded by the
    // old Default/Profile N-only scanner and mandatory Firefox profiles.ini.
    write(fixture/L"Google/Chrome Beta/User Data/Person 2/Preferences","{}");
    write(fixture/L"Google/Chrome Beta/User Data/Local State",R"({"profile":{"info_cache":{"Person 2":{"name":"Beta user"},"../escape":{"name":"Ignore traversal"}}}})");
    write(fixture/L"Microsoft/Edge Dev/User Data/Default/Preferences","{}");
    write(fixture/L"Opera Software/Opera Air Stable/Default/Preferences","{}");
    write(fixture/L"Opera Software/Opera Stable/Default/Preferences","{}");
    write(fixture/L"Google/Chrome/User Data/Only Passwords/Login Data","fixture marker");
    write(fixture/L"Google/Chrome/User Data/System Profile/Preferences","{}");
    write(fixture/L"Google/Chrome/User Data/Guest Profile/Preferences","{}");
    write(fixture/L"Mozilla/Firefox/Profiles/unregistered/prefs.js","");
    write(fixture/L"librewolf/Profiles/isolated/prefs.js","");
    write(fixture/L"Mozilla/Firefox/Profiles/dev-edition-default/prefs.js","");
    write(fixture/L"Mozilla/Firefox/profiles.ini","\xef\xbb\xbf[Profile0]\r\n Name = Firefox fixture \r\n IsRelative = 1 \r\n Path = Profiles/fixture \r\n[Profile1]\nName=dev-edition-default\nIsRelative=1\nPath=Profiles/dev-edition-default\n");
    sources=BrowserImportSources();
    auto has=[&](const char* id){return std::any_of(sources.begin(),sources.end(),[&](const auto& item){return item.id==id;});};
    check(has("Chrome Beta:Person 2")&&has("Edge Dev:Default"),"nonstable-channels-and-custom-profile-directory");
    check(has("Opera:Default")&&has("Opera Air:Default"),"modern-opera-default-and-air-layouts");
    check(has("Chrome:Only Passwords"),"profile-with-only-a-supported-data-store");
    check(!has("Chrome:System Profile")&&!has("Chrome:Guest Profile"),"exclude-system-and-guest-profiles");
    check(has("Firefox:Profile0")&&has("Firefox:folder:unregistered")&&has("Firefox Developer Edition:Profile1")&&has("LibreWolf:folder:isolated"),"mozilla-bom-ini-unregistered-and-fork-discovery");
    auto folders=BrowserImportFolderSources(chrome.parent_path());check(folders.size()==3,"manual-user-data-root-finds-all-normal-profiles");
    check(BrowserImportFolderSources(firefox).size()==1,"manual-profile-folder-still-supported");


    auto accountRoot=fixture/L"Google/Chrome/User Data/AccountOnly";
    const std::string accountData=R"({"checksum":"fixture","roots":{"bookmark_bar":{"type":"folder","name":"Bookmarks bar","children":[{"type":"url","name":"Account link","url":"https://example.test/account"},{"type":"folder","name":"Work","children":[{"type":"url","name":"Nested account link","url":"https://example.test/nested-account"}]}]},"other":{"type":"folder","name":"Other bookmarks","children":[]},"synced":{"type":"folder","name":"Mobile bookmarks","children":[]}}})";
    write(accountRoot/L"AccountBookmarks",accountData);
    auto account=PortableImportSource(accountRoot);
    auto accountSources=BrowserImportSources();check(std::any_of(accountSources.begin(),accountSources.end(),[](const auto& row){return row.id=="Chrome:AccountOnly";}),"automatic-account-only-profile-discovery");
    check(account.family=="chromium"&&BrowserImportCapabilities(account)->GetDictionary("bookmarks")->GetString("status")=="available","account-only-chromium-profile-is-discoverable-and-importable");
    auto accountNodes=ReadImportBookmarks(account,control);auto accountReport=CefDictionaryValue::Create();
    auto accountMerged=MergeImportBookmarks(CefListValue::Create(),accountNodes,"account-import",accountReport,control);
    check(accountNodes->GetSize()==1&&accountMerged->GetSize()==4&&accountReport->GetInt("bookmarksImported")==2&&accountReport->GetInt("foldersImported")==2,"account-bookmark-links-and-nested-folders-imported-empty-roots-excluded");
    write(accountRoot/L"Bookmarks",R"({"roots":{"bookmark_bar":{"type":"folder","name":"Bookmarks bar","children":[]},"other":{"type":"folder","name":"Other bookmarks","children":[]},"synced":{"type":"folder","name":"Mobile bookmarks","children":[]}}})");
    auto emptyLocalReport=CefDictionaryValue::Create();
    check(MergeImportBookmarks(CefListValue::Create(),ReadImportBookmarks(account,control),"account-import",emptyLocalReport,control)->GetSize()==4&&emptyLocalReport->GetInt("bookmarksImported")==2,"reproduce-three-empty-local-roots-plus-real-account-bookmarks");
    write(accountRoot/L"Bookmarks",R"({"roots":{"bookmark_bar":{"type":"folder","name":"Bookmarks bar","children":[{"type":"url","name":"Account link","url":"https://example.test/account"}]}}})");
    auto unionReport=CefDictionaryValue::Create();
    check(MergeImportBookmarks(CefListValue::Create(),ReadImportBookmarks(account,control),"account-import",unionReport,control)->GetSize()==4&&unionReport->GetInt("bookmarksImported")==2&&unionReport->GetInt("bookmarksSkipped")==1,"local-and-account-union-deduplicates-identical-links-in-same-folder");
    auto emptyRoot=fixture/L"empty-bookmarks";write(emptyRoot/L"Bookmarks",R"({"roots":{"bookmark_bar":{"type":"folder","name":"Bookmarks bar","children":[]},"other":{"type":"folder","name":"Other bookmarks","children":[]},"synced":{"type":"folder","name":"Mobile bookmarks","children":[]}}})");
    check(ReadImportBookmarks(PortableImportSource(emptyRoot),control)->GetSize()==0,"three-empty-permanent-roots-never-report-three-imported-bookmarks");

    // Reproduce an open source browser, not merely an unlocked closed fixture.
    // Keep its live read/write SQLite connection and uncheckpointed WAL open.
    sqlite3* live=nullptr;
    check(sqlite3_open(CefString((chrome/L"History").wstring()).ToString().c_str(),&live)==SQLITE_OK,"live-source-open");
    struct LiveClose{sqlite3* db;~LiveClose(){sqlite3_close(db);}} liveClose{live};
    check(sqlite3_exec(live,"PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0; INSERT INTO visits VALUES(1,13344473600124000)",nullptr,nullptr,nullptr)==SQLITE_OK,"live-source-wal-write");
    check(BrowserImportCapabilities(source)->GetDictionary("history")->GetString("status")=="available","open-browser-readable-capability");
    sqlite3_busy_timeout(live,2000);int begin=SQLITE_BUSY;
    for(int attempt=0;attempt<4&&begin==SQLITE_BUSY;++attempt){begin=sqlite3_exec(live,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr);if(begin==SQLITE_BUSY)Sleep(50);}
    check(begin==SQLITE_OK,"fixture-active-source-writer");
    auto busyCaps=BrowserImportCapabilities(source);
    check(busyCaps->GetDictionary("history")->GetString("status")=="blocked"&&busyCaps->GetDictionary("bookmarks")->GetString("status")=="available","busy-database-is-disabled-before-import-while-bookmarks-stay-available");
    check(sqlite3_exec(live,"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK,"fixture-source-writer-release");
    auto liveHistory=ImportBrowserHistory(source,"import-live",control);
    check(liveHistory->GetString("status")=="ok"&&liveHistory->GetInt("imported")==2,"open-browser-import-includes-uncheckpointed-wal");
    {ImportWalGuard guard(chrome/L"History");
      check(sqlite3_exec(live,"INSERT INTO visits VALUES(1,13344473600125000)",nullptr,nullptr,nullptr)==SQLITE_BUSY,"live-writer-uses-normal-sqlite-busy-during-snapshot");}
    check(sqlite3_exec(live,"INSERT INTO visits VALUES(1,13344473600125000)",nullptr,nullptr,nullptr)==SQLITE_OK,"source-writer-resumes-after-snapshot");
    check(!std::filesystem::exists(chrome/L"History-journal"),"import-does-not-create-source-rollback-journal");
    auto held=OpenImportSourceFile(chrome/L"Bookmarks",true);
    auto writer=CreateFileW((chrome/L"Bookmarks").c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    check(writer!=INVALID_HANDLE_VALUE,"source-reader-shares-existing-write-handles");DWORD written=0;char byte='{';
    bool prevented=!WriteFile(writer,&byte,1,&written,nullptr);CloseHandle(writer);CloseHandle(held);
    check(prevented,"shared-snapshot-lock-prevents-concurrent-source-writes");

    std::ofstream out(output);out<<"{\"ok\":true,\"checks\":"<<checks<<"}";return out?0:2;
  }catch(const std::exception& e){std::ofstream out(output);out<<"{\"ok\":false,\"checks\":"<<checks<<",\"failedCheck\":\""<<e.what()<<"\"}";return 2;}
}
}
