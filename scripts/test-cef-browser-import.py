"""Real CEF import bridge, synthetic Windows profiles and restart persistence."""
from contextlib import closing
import base64, ctypes, hashlib, http.server, importlib.util, json, os, sqlite3, struct, subprocess, sys, tempfile, threading, time
from pathlib import Path
spec=importlib.util.spec_from_file_location('storage',Path(__file__).with_name('test-cef-storage.py'))
s=importlib.util.module_from_spec(spec);spec.loader.exec_module(s)
os.environ['NO_PROXY']='localhost,127.0.0.1,::1';os.environ['SONECT_REGRESSION_SKIP_FIRST_RUN']='1'
checks=[]
def check(ok,name):
    if not ok:raise AssertionError(name)
    checks.append(name);print('PASS:',name,flush=True)
def wait(fn,timeout=35):
    until=time.monotonic()+timeout
    while time.monotonic()<until:
        result=fn()
        if result:return result
        time.sleep(.1)
    raise AssertionError('Import state timeout')
class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body=b'<title>Synthetic import page</title><form><input name=email autocomplete=email><input name=password type=password autocomplete=current-password></form>'
        self.send_response(200);self.send_header('Content-Length',str(len(body)));self.end_headers();self.wfile.write(body)
    def log_message(self,*args):pass
def db(path,sql):
    with closing(sqlite3.connect(path,isolation_level=None)) as c:c.executescript(sql)
def digest(root):return {str(p.relative_to(root)):hashlib.sha256(p.read_bytes()).hexdigest() for p in root.rglob('*') if p.is_file()}
def main():
    exe=Path(sys.argv[1]).resolve();output=Path(sys.argv[2]).resolve();output.parent.mkdir(parents=True,exist_ok=True)
    s.DEBUG_PORT=s.free_port();s.BASE=f'http://127.0.0.1:{s.DEBUG_PORT}'
    server=http.server.ThreadingHTTPServer(('127.0.0.1',0),Handler);threading.Thread(target=server.serve_forever,daemon=True).start()
    with tempfile.TemporaryDirectory(prefix='sonect-import-integration-',ignore_cleanup_errors=True) as temp:
        root=Path(temp);local=root/'local';roaming=root/'roaming';roaming.mkdir();source=local/'Google/Chrome/User Data/Default';source.mkdir(parents=True)
        url=f'http://127.0.0.1:{server.server_port}/fixture'
        (source/'Preferences').write_text('{}');(source.parent/'Local State').write_text('{"profile":{"info_cache":{"Default":{"name":"Synthetic import"}}}}')
        (source/'Bookmarks').write_text(json.dumps({'roots':{'bookmark_bar':{'type':'folder','name':'Toolbar','children':[{'type':'folder','name':'Work','children':[{'type':'url','name':'Fixture','url':url}]}]}}}))
        db(source/'History',f"CREATE TABLE urls(id INTEGER,url TEXT,title TEXT); CREATE TABLE visits(url INTEGER,visit_time INTEGER); INSERT INTO urls VALUES(1,'{url}','Fixture'); INSERT INTO visits VALUES(1,13344473600123000);")
        db(source/'Web Data',"CREATE TABLE autofill(name TEXT,value TEXT); INSERT INTO autofill VALUES('email','fixture@example.test'),('card-number','4111111111111111'); CREATE TABLE address_type_tokens(guid TEXT,type INTEGER,value TEXT); INSERT INTO address_type_tokens VALUES('fixture',3,'Synthetic name');")
        db(source/'Login Data',"CREATE TABLE logins(origin_url TEXT,username_value TEXT,password_value BLOB,blacklisted_by_user INTEGER);")
        class Blob(ctypes.Structure):_fields_=[('size',ctypes.c_ulong),('data',ctypes.POINTER(ctypes.c_ubyte))]
        secret=ctypes.create_string_buffer(b'synthetic-import-only');input=Blob(len(secret.value),ctypes.cast(secret,ctypes.POINTER(ctypes.c_ubyte)));sealed=Blob()
        check(ctypes.windll.crypt32.CryptProtectData(ctypes.byref(input),None,None,None,None,1,ctypes.byref(sealed)),'fixture-password-encryption')
        with closing(sqlite3.connect(source/'Login Data',isolation_level=None)) as c:c.execute('INSERT INTO logins VALUES(?,?,?,0)',(url,'fixture',ctypes.string_at(sealed.data,sealed.size)))
        ctypes.windll.kernel32.LocalFree(sealed.data)
        nav=struct.pack('<iii',10,0,len(url))+url.encode();nav+=b'\0'*(-len(nav)%4);nav+=struct.pack('<iii',0,0,0)
        command=lambda id,p:struct.pack('<HB',len(p)+1,id)+p
        session=b'SNSS'+struct.pack('<i',3)+command(0,struct.pack('<ii',1,10))+command(9,struct.pack('<ii',1,0))+command(6,struct.pack('<i',len(nav))+nav)+command(7,struct.pack('<ii',10,0))+command(255,b'')
        (source/'Sessions').mkdir();(source/'Sessions/Session_1').write_bytes(session);before=digest(source)
        beta=local/'Google/Chrome Beta/User Data/Person 2';beta.mkdir(parents=True)
        (beta/'Preferences').write_text('{}');(beta.parent/'Local State').write_text(json.dumps({'profile':{'info_cache':{'Person 2':{'name':'Beta custom fixture'}}}}))
        (beta/'AccountBookmarks').write_text(json.dumps({'roots':{'bookmark_bar':{'type':'folder','name':'Beta','children':[{'type':'url','name':'Beta fixture','url':url+'?beta'}]}}}))
        (beta/'Bookmarks').write_text(json.dumps({'roots':{key:{'type':'folder','name':title,'children':[]} for key,title in [('bookmark_bar','Bookmarks bar'),('other','Other bookmarks'),('synced','Mobile bookmarks')]}}))
        db(beta/'History',f"CREATE TABLE urls(id INTEGER,url TEXT,title TEXT); CREATE TABLE visits(url INTEGER,visit_time INTEGER); INSERT INTO urls VALUES(1,'{url}?beta','Beta'); INSERT INTO visits VALUES(1,13344473600123000);")
        env=dict(os.environ,LOCALAPPDATA=str(local),APPDATA=str(roaming),SONECT_UI_TEST_PORT=str(s.DEBUG_PORT),SONECT_REGRESSION_SKIP_FIRST_RUN='1')
        connections=[];process=None;shell=None;settings=None
        def socket(fragment):
            def find():
                for target in s.targets():
                    if fragment in target.get('url',''):
                        ws=s.websocket.create_connection(target['webSocketDebuggerUrl'],timeout=35,origin=s.BASE);connections.append(ws);return ws
            return wait(find)
        def start():
            nonlocal process,shell,settings
            process=subprocess.Popen([str(exe),'--no-proxy-server'],env=env);shell=socket('/ui/index.html');wait(lambda:s.evaluate(shell,"typeof window.browserShell?.browserImport==='function'"))
            s.evaluate(shell,'browserShell.openSettingsWindow()');settings=socket('/ui/settings.html');wait(lambda:s.evaluate(settings,"document.body?.classList.contains('ready')"))
        def stop():
            nonlocal process
            for ws in connections:
                try:ws.close()
                except Exception:pass
            connections.clear()
            if process:
                if process.poll() is None:s.close_normally(process)
                process=None
        def call(action,value=None):return s.evaluate(settings,'browserShell.browserImport('+json.dumps(action)+(','+json.dumps(value) if value is not None else '')+')')
        payload={'source':'Chrome:Default','target':'personal','bookmarks':True,'history':True,'passwords':True,'consent':True,'autofill':True,'tabs':True}
        try:
            start();catalog=call('catalog');check(any(p['id']=='Chrome:Default' for b in catalog for p in b['profiles']),'native-discovery-and-profile-identity')
            check(any(p['id']=='Chrome Beta:Person 2' for b in catalog for p in b['profiles']),'native-discovers-channel-with-custom-profile-name')
            caps=call('capabilities',{'source':'Chrome:Default'});print('Synthetic source capabilities:',caps,flush=True);check(all(caps[k]['status']=='available' for k in ('bookmarks','history','passwords','autofill','tabs')),'native-five-category-capabilities')
            check(digest(source)==before,'capability-probes-do-not-modify-source')
            kernel=ctypes.windll.kernel32
            kernel.CreateFileW.argtypes=[ctypes.c_wchar_p,ctypes.c_ulong,ctypes.c_ulong,ctypes.c_void_p,ctypes.c_ulong,ctypes.c_ulong,ctypes.c_void_p];kernel.CreateFileW.restype=ctypes.c_void_p
            kernel.CloseHandle.argtypes=[ctypes.c_void_p]
            locked=kernel.CreateFileW(str(source/'History'),0x80000000,0,None,3,0,None)
            check(locked not in (None,ctypes.c_void_p(-1).value),'fixture-exclusive-source-lock')
            try:check(call('capabilities',{'source':'Chrome:Default'})['history']['status']=='blocked','locked-source-has-actionable-unavailable-category')
            finally:kernel.CloseHandle(locked)
            profile=call('createProfile',{'name':'Import target fixture'});other=profile['id'];check(s.evaluate(shell,'browserShell.getState()')['activeProfileId']=='personal','inline-profile-creation-does-not-switch-profile')
            result=call('run',payload);check(result['status']=='ok' and all(result['categories'][k]['imported']>0 for k in ('bookmarks','history','passwords','autofill','tabs')),'all-five-categories-import-through-native-settings-bridge')
            again=call('run',payload);print('Repeat synthetic import:',again,flush=True);check(all(r.get('imported',0)==0 for r in again['categories'].values()),'repeat-import-deduplicates-all-categories')
            data=local/'Sonect/User Data';personal=data/'Profiles/personal';destination=data/'Profiles'/other
            check(not (destination/'soulu-autofill.json').exists() and not (destination/'soulu-passwords.json').exists(),'existing-target-profile-isolation')
            check(b'fixture@example.test' not in (personal/'soulu-autofill.json').read_bytes() and b'synthetic-import-only' not in (personal/'soulu-passwords.json').read_bytes(),'native-target-stores-encrypted')
            marks=s.evaluate(settings,'browserShell.getBookmarks()');check(any(r.get('parentId',0)>0 for r in marks) and len(marks)==3,'nested-bookmarks-visible-in-existing-bookmark-backend')
            check(digest(source)==before,'native-import-does-not-change-source-or-create-sidecars')
            existing_tab = url + '?already-in-target'
            session_file = destination / 'sonect-session.json'
            session_file.write_text(json.dumps({'tabs': [existing_tab], 'pinned': [True], 'active': 0}),
                                    encoding='utf-8')
            target_result = call('run', dict(payload, target=other))
            check(target_result['status'] == 'ok' and all(
                target_result['categories'][key]['imported'] > 0
                for key in ('bookmarks', 'history', 'passwords', 'autofill', 'tabs')),
                'all-five-categories-import-into-inactive-profile')
            check(s.evaluate(shell, 'browserShell.getState()')['activeProfileId'] == 'personal',
                  'import-into-inactive-profile-preserves-current-profile')
            check(len(s.evaluate(settings, 'browserShell.getBookmarks()')) == 3,
                  'import-into-inactive-profile-keeps-source-view-isolated')
            with closing(sqlite3.connect((destination / 'soulu-history.sqlite').as_uri() + '?mode=ro', uri=True)) as target_history:
                check(target_history.execute('SELECT 1 FROM visits WHERE url=?', (url,)).fetchone(),
                      'history-is-written-to-selected-profile')
            check((destination / 'soulu-autofill.json').is_file() and (destination / 'soulu-passwords.json').is_file(),
                  'autofill-and-passwords-are-written-to-selected-profile')
            check(call('run', dict(payload, target=other))['categories']['tabs']['imported'] == 0,
                  'tabs-deduplicate-in-selected-inactive-profile')
            bookmark_file=data/'bookmarks.json';bookmark_bytes=bookmark_file.read_bytes()
            # Allow reads, but deny replacement of the destination file. This
            # fails the atomic save after nonzero account links were merged.
            destination_lock=kernel.CreateFileW(str(bookmark_file),0x80000000,3,None,3,0,None)
            check(destination_lock not in (None,ctypes.c_void_p(-1).value),'fixture-bookmark-destination-replacement-lock')
            try:
                failed_bookmarks=call('run',{'source':'Chrome Beta:Person 2','target':'personal','bookmarks':True})['categories']['bookmarks']
                check(failed_bookmarks['status']=='error' and 'Bookmark write failed' in failed_bookmarks.get('message','') and failed_bookmarks['imported']==0 and failed_bookmarks.get('bookmarksImported',0)==0 and failed_bookmarks.get('foldersImported',0)==0,'bookmark-destination-failure-never-reports-unsaved-links-or-folders')
                check(bookmark_file.read_bytes()==bookmark_bytes,'bookmark-destination-failure-preserves-existing-data')
            finally:kernel.CloseHandle(destination_lock)
            original_web=(source/'Web Data').read_bytes();form_file=personal/'soulu-autofill.json';form_backup=form_file.with_suffix('.backup');encrypted_before=form_file.read_bytes()
            with closing(sqlite3.connect(source/'Web Data',isolation_level=None)) as c:c.execute("INSERT INTO autofill VALUES('email','second@example.test')")
            form_file.rename(form_backup);form_file.mkdir()
            try:
                failure=call('run',dict(payload,bookmarks=False,history=False,passwords=False,tabs=False))
                check(failure['categories']['autofill']['status']=='error' and failure['categories']['autofill']['imported']==0,'target-write-failure-is-reported-without-success-count')
                check(form_backup.read_bytes()==encrypted_before,'target-write-failure-preserves-existing-autofill')
            finally:
                form_file.rmdir();form_backup.rename(form_file);(source/'Web Data').write_bytes(original_web)
            # Drive the renderer's context menu and the real native saved-value menu.
            menu_spec=importlib.util.spec_from_file_location('access',Path(__file__).with_name('native-menu-accessibility.py'))
            access=importlib.util.module_from_spec(menu_spec);menu_spec.loader.exec_module(access)
            user=ctypes.windll.user32
            def menu_window():
                found=[]
                @ctypes.WINFUNCTYPE(ctypes.c_bool,ctypes.c_void_p,ctypes.c_void_p)
                def collect(hwnd,_):
                    pid=ctypes.c_ulong();user.GetWindowThreadProcessId(hwnd,ctypes.byref(pid));name=ctypes.create_unicode_buffer(80);user.GetClassNameW(hwnd,name,80)
                    if pid.value==process.pid and name.value=='SonectMenuHost' and user.IsWindowVisible(hwnd):found.append(hwnd)
                    return True
                user.EnumWindows(collect,0);return found[0] if found else None
            tab=next(t for t in s.evaluate(shell,'browserShell.getState()')['tabs'] if t.get('url')==url);s.evaluate(shell,'browserShell.switchTab('+str(tab['id'])+')');content=socket('/fixture');s.command(content,'Page.bringToFront')
            def fill(selector,expected,label=None):
                box=s.evaluate(content,"(()=>{const e=document.querySelector("+json.dumps(selector)+");const r=e.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()")
                for event in ('mouseMoved','mousePressed','mouseReleased'):
                    params=dict(type=event,**box)
                    if event!='mouseMoved':params.update(button='right',clickCount=1)
                    s.sequence+=1;content.send(json.dumps({'id':s.sequence,'method':'Input.dispatchMouseEvent','params':params}))
                hwnd=wait(menu_window);rows=access.rows(hwnd);item=next(r for r in rows if 'Sonect' in r['label'])
                # Confirm the command is exposed by the real native menu.
                assert item['label']
                # Host coordinates are screen-relative in accessibility, use keyboard
                # End because the Fill from Sonect command is the final editable row.
                user.PostMessageW(hwnd,0x100,0x23,0);user.PostMessageW(hwnd,0x100,0x0D,0)
                def choices_ready():
                    hwnd=menu_window()
                    if not hwnd:return False
                    try:return any(r['label']==(label or expected) for r in access.rows(hwnd))
                    except AssertionError:return False # Menu replacement can invalidate MSAA briefly.
                wait(choices_ready)
                hwnd=menu_window();user.PostMessageW(hwnd,0x100,0x24,0);user.PostMessageW(hwnd,0x100,0x0D,0)
                wait(lambda:s.evaluate(content,'document.querySelector('+json.dumps(selector)+').value')==expected)
            fill('input[name=email]','fixture@example.test');check(True,'native-imported-autofill-fills-page-field')
            fill('input[type=password]','synthetic-import-only','fixture');check(True,'native-imported-password-fills-same-origin-page-field')
            s.evaluate(settings,'sonectBrowserImport.open()');wait(lambda:s.evaluate(settings,"!!document.querySelector('dialog[open] #importFrom')"));check(s.evaluate(settings,"document.querySelectorAll('dialog[open]').length")==1,'real-CEF-compact-import-dialog')
            s.evaluate(settings,"(()=>{const select=document.getElementById('importFrom');select.value='Chrome:Default';select.dispatchEvent(new Event('change'))})()")
            wait(lambda:s.evaluate(settings,"!!document.querySelector('.import-category input[data-category=history]:enabled')"))
            wait(lambda:s.evaluate(settings,"(()=>{const d=document.getElementById('actionDialog');return d.scrollHeight<=d.clientHeight+1&&innerHeight>=620})()"))
            check(True,'native-compact-dialog-fits-categories-and-actions-without-scroll')
            screenshot=s.command(settings,'Page.captureScreenshot',{'format':'png','captureBeyondViewport':False});(output.parent/'browser-import-native-window.png').write_bytes(base64.b64decode(screenshot['data']))
            s.evaluate(settings,"document.getElementById('actionDialog').close()");stop()
            saved_target_session = json.loads(session_file.read_text(encoding='utf-8'))
            check(saved_target_session['tabs'] == [existing_tab, url] and saved_target_session['pinned'][0],
                  'imported-and-existing-tabs-are-saved-in-selected-profile')
            start()
            check(len(s.evaluate(settings,'browserShell.getBookmarks()'))==3,'imported-bookmarks-persist-after-browser-restart')
            check(call('run',payload)['categories']['passwords']['imported']==0,'imported-passwords-persist-after-restart')
            with closing(sqlite3.connect(beta/'History',isolation_level=None)) as live:
                live.executescript("PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0; INSERT INTO visits VALUES(1,13344473600124000);")
                check(call('capabilities',{'source':'Chrome Beta:Person 2'})['history']['status']=='available','native-live-browser-profile-not-disabled-by-existing-writer')
                live_before=digest(beta)
                imported=call('run',{'source':'Chrome Beta:Person 2','target':'personal','bookmarks':True,'history':True})
                check(imported['status']=='ok' and imported['categories']['history']['imported']==2 and imported['categories']['bookmarks']['imported']==2,'native-live-channel-imports-bookmarks-and-uncheckpointed-history')
                check(imported['categories']['bookmarks']['bookmarksImported']==1 and imported['categories']['bookmarks']['foldersImported']==1,'account-store-reports-real-link-count-not-three-empty-local-roots')
                check(digest(beta)==live_before,'live-source-database-wal-and-shm-unchanged')
                live.execute('INSERT INTO visits VALUES(1,13344473600125000)')
                check(True,'live-source-remains-writable-after-import')
            # Verify the imported link in the visible bookmark tree, and open
            # it through the actual bookmark button (not only an API count).
            check(any(r.get('url')==url+'?beta' for r in s.evaluate(settings,'browserShell.getBookmarks()')),'account-bookmark-url-present-in-native-destination')
            s.evaluate(settings,'sonectSettingsRequestClose()');wait(lambda:not s.evaluate(shell,'browserShell.getState().then(s=>s.settingsOverlayOpen)'))
            s.evaluate(shell,'sonectNavigation.openBookmarks()')
            wait(lambda:s.evaluate(shell,"[...document.querySelectorAll('.bookmark-item')].some(b=>b.querySelector('.bookmark-label')?.textContent==='Beta')"))
            s.evaluate(shell,"[...document.querySelectorAll('.bookmark-item')].find(b=>b.querySelector('.bookmark-label')?.textContent==='Beta').click()")
            wait(lambda:s.evaluate(shell,"[...document.querySelectorAll('.bookmark-item')].some(b=>b.querySelector('.bookmark-label')?.textContent==='Beta fixture')"))
            shot=s.command(shell,'Page.captureScreenshot',{'format':'png','captureBeyondViewport':False});(output.parent/'account-bookmarks-visible.png').write_bytes(base64.b64decode(shot['data']))
            s.evaluate(shell,"[...document.querySelectorAll('.bookmark-item')].find(b=>b.querySelector('.bookmark-label')?.textContent==='Beta fixture').click()")
            wait(lambda:any(t.get('url')==url+'?beta' for t in s.evaluate(shell,'browserShell.getState()')['tabs']))
            check(True,'imported-account-bookmark-is-visible-and-opens-the-real-site-from-bookmark-menu')
            stop();start()
            check(any(r.get('url')==url+'?beta' for r in s.evaluate(settings,'browserShell.getBookmarks()')),'account-bookmark-persists-after-restart')
            with closing(sqlite3.connect(source/'History')) as c:
                with c:c.executemany('INSERT INTO visits VALUES(1,?)',[(13344473600123000+i*1000,) for i in range(1,6001)])
            cancellation=dict(payload,bookmarks=False,passwords=False,autofill=False,tabs=False)
            s.evaluate(settings,'window.__importResult=null;browserShell.browserImport("run",'+json.dumps(cancellation)+').then(r=>window.__importResult=r);true')
            call('cancel');cancelled=wait(lambda:s.evaluate(settings,'window.__importResult'));check(cancelled['status']=='cancelled','native-worker-cancellation-through-same-settings-window')
            rejected=s.evaluate(settings,'browserShell.browserImport("run",'+json.dumps(dict(payload,target='__incognito__'))+').then(()=>false,()=>true)');check(rejected,'native-rejects-incognito-import-target')
            output.write_text(json.dumps({'ok':True,'checks':checks,'personalDataUsed':False},indent=2),encoding='utf-8')
        finally:stop();server.shutdown()
if __name__=='__main__':main()
