"""Motion assertions against the actual Windows executable, without a DOM mock."""
import base64
import importlib.util
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile
import time

spec=importlib.util.spec_from_file_location('overlay',Path(__file__).with_name('test-cef-settings-overlay.py'))
o=importlib.util.module_from_spec(spec);spec.loader.exec_module(o)
s=o.s
os.environ['SONECT_REGRESSION_SKIP_FIRST_RUN']='1'
os.environ['NO_PROXY']='localhost,127.0.0.1,::1'

def main():
    exe=str(Path(sys.argv[1]).resolve());output=Path(sys.argv[2])
    visuals=output.parent/'motion-visuals';visuals.mkdir(parents=True,exist_ok=True)
    report={'passed':False,'checks':[],'deviceScales':[], 'limitations':[
        'Device scale emulation is not physical Windows DPI switching.',
        'CDP screenshots do not prove absence of every composed HWND artifact.',
        'CPU/GPU and frame pacing on a shared CI runner are diagnostic, not a hardware benchmark.']}
    def check(value,name):
        assert value,name
        report['checks'].append(name);print('PASS:',name,flush=True)
    with tempfile.TemporaryDirectory(prefix='sonect-motion-',ignore_cleanup_errors=True) as temp:
        env=dict(os.environ,LOCALAPPDATA=temp,SONECT_UI_TEST_PORT=str(s.DEBUG_PORT))
        process=subprocess.Popen([exe,'--no-proxy-server'],env=env);sockets=[]
        def connect(fragment):
            target=o.wait(lambda:next((t for t in s.targets() if fragment in t.get('url','')),None))
            ws=s.websocket.create_connection(target['webSocketDebuggerUrl'],timeout=30,origin=s.BASE);sockets.append(ws);return ws
        def evaluate(expression):return s.evaluate(settings,expression)
        def settled():o.wait(lambda:evaluate('!document.getAnimations().some(a=>a.playState==="running") && !document.querySelector(".motion-shared,.motion-source-hidden")'))
        def click(selector):evaluate('document.querySelector('+json.dumps(selector)+').click()')
        def capture(name):
            shot=s.command(settings,'Page.captureScreenshot',{'format':'png'})
            (visuals/(name+'.png')).write_bytes(base64.b64decode(shot['data']))
        def card(key):return '#homeCards [data-section="'+key+'"]'
        try:
            shell=connect('/ui/index.html')
            o.wait(lambda:s.evaluate(shell,'typeof window.browserShell?.getState==="function"'))
            window=o.wait(lambda:next(iter(o.windows(process.pid,'SonectBrowserWindow')),None))
            s.evaluate(shell,'browserShell.openSettingsWindow()');settings=connect('/ui/settings.html')
            o.wait(lambda:evaluate('document.body?.classList.contains("ready")'))
            host=o.wait(lambda:next(iter(o.windows(process.pid,'SonectSettingsOverlay')),None))
            report['systemReducedAtLaunch']=evaluate('sonectMotion.reduced')
            s.command(settings,'Emulation.setEmulatedMedia',{'features':[{'name':'prefers-reduced-motion','value':'no-preference'}]})
            keys=evaluate('[...document.querySelectorAll("#homeCards [data-section]")].map(n=>n.dataset.section)')
            check(len(keys)==12,'Twelve Settings categories available')
            for key in keys:
                evaluate('document.querySelector('+json.dumps(card(key))+').scrollIntoView({block:"center"})')
                # Observe the ephemeral layer in the same renderer turn as activation.
                # CI transport latency can exceed the entire 260 ms transition.
                shared=evaluate('(async()=>{document.querySelector('+json.dumps(card(key))+').click();await Promise.resolve();const layer=document.querySelector(".motion-shared");return !!layer&&layer.inert&&layer.getAttribute("aria-hidden")==="true"})()')
                check(not shared,key+': section fade does not clone controls')
                if key=='interface':
                    capture('interface-transition')
                    if o.u.GetForegroundWindow()==host:
                        o.ImageGrab.grab(bbox=o.rect(host)).save(visuals/'interface-transition-composed.png')
                    else:report['limitations'].append('Composed motion capture omitted because the native host was not foreground.')
                settled()
                check(evaluate('document.querySelector("main").dataset.view==="section" && document.querySelector(".nav-item.active").dataset.section==='+json.dumps(key)),key+': correct destination')
                check(evaluate('document.activeElement.id==="settingsContent"'),key+': section focus')
                if key=='interface':capture('interface-final')
                click('#sectionNav button:first-child');settled()
                check(evaluate('document.querySelector("main").dataset.view==="home" && document.activeElement.dataset.section==='+json.dumps(key)),key+': reverse and card focus')
            # No source exists when search or internal links directly choose a section.
            evaluate('sonectSettings.openSection("privacy","permissions-camera")')
            check(evaluate('!document.querySelector(".motion-shared")'),'Deep link has no fabricated card');settled()
            click('#sectionNav button:first-child');settled()
            evaluate('settingsSearch.value="camera";settingsSearch.dispatchEvent(new Event("input"))')
            click('#searchResults .result')
            check(evaluate('!document.querySelector(".motion-shared")'),'Search uses section reveal');settled()
            # Native keyboard events exercise semantic button activation and back.
            click('#sectionNav button:first-child');settled()
            evaluate('document.querySelector('+json.dumps(card('interface'))+').focus()')
            for params in [{'type':'rawKeyDown','key':'Enter','code':'Enter','windowsVirtualKeyCode':13},{'type':'char','text':'\r','key':'Enter','code':'Enter','windowsVirtualKeyCode':13},{'type':'keyUp','key':'Enter','code':'Enter','windowsVirtualKeyCode':13}]:s.command(settings,'Input.dispatchKeyEvent',params)
            o.wait(lambda:evaluate('document.querySelector("main").dataset.view==="section"'));settled()
            check(True,'Enter activates card')
            s.command(settings,'Input.dispatchKeyEvent',{'type':'keyDown','key':'ArrowLeft','code':'ArrowLeft','windowsVirtualKeyCode':37,'modifiers':1})
            o.wait(lambda:evaluate('document.querySelector("main").dataset.view==="home"'));settled()
            check(True,'Alt Left returns through same transition')
            evaluate('document.querySelector('+json.dumps(card('startup'))+').focus()')
            for params in [{'type':'rawKeyDown','key':' ','code':'Space','windowsVirtualKeyCode':32},{'type':'char','text':' ','key':' ','code':'Space','windowsVirtualKeyCode':32},{'type':'keyUp','key':' ','code':'Space','windowsVirtualKeyCode':32}]:s.command(settings,'Input.dispatchKeyEvent',params)
            o.wait(lambda:evaluate('document.querySelector("main").dataset.view==="section"'));settled()
            check(True,'Space activates card')
            for modifiers in [0,8]:
                s.command(settings,'Input.dispatchKeyEvent',{'type':'keyDown','key':'Tab','code':'Tab','windowsVirtualKeyCode':9,'modifiers':modifiers})
                check(evaluate('document.activeElement.getClientRects().length>0 && !document.activeElement.closest("[inert],[aria-hidden=true]")'),'Tab and Shift Tab focus visible semantic controls')
            click('#sectionNav button:first-child');settled()
            for theme in ['light','dark','system']:
                for scale in [1,1.25,1.5,1.75,2]:
                    s.command(settings,'Emulation.setDeviceMetricsOverride',{'width':900,'height':740,'deviceScaleFactor':scale,'mobile':False})
                    evaluate('sonectSettings.current.settings.theme='+json.dumps(theme)+';document.body.dataset.theme='+json.dumps(theme))
                    click(card('interface'));settled()
                    check(evaluate('document.querySelector(".nav-item.active").getBoundingClientRect().width>0 && !document.querySelector(".motion-shared")'),f'{theme} scale {scale}: geometry and cleanup')
                    click('#sectionNav button:first-child');settled()
                    report['deviceScales'].append({'theme':theme,'scale':scale})
            s.command(settings,'Emulation.clearDeviceMetricsOverride')
            for cycle in range(30):
                evaluate('sonectSettings.openSection("interface");sonectSettings.openSection("");sonectSettings.openSection("startup");sonectSettings.openSection("")')
                settled()
            check(evaluate('document.querySelector("main").dataset.view==="home"'),'Rapid repeated input settles to last intent')
            click(card('interface'))
            o.u.MoveWindow(window,70,60,980,680,True);settled()
            check(evaluate('!document.querySelector(".motion-shared")'),'Native resize interrupts cleanly')
            for show in [3,9]:
                o.u.ShowWindow(window,show);settled()
            click('#sectionNav button:first-child');settled()
            click(card('interface'))
            evaluate('document.body.dataset.theme="dark";document.querySelector("#control-settings-theme input")?.dispatchEvent(new Event("change"))')
            settled();check(evaluate('!document.querySelector(".motion-shared")'),'Theme interruption leaves no old layer')
            click('#sectionNav button:first-child');settled()
            s.command(settings,'Emulation.setEmulatedMedia',{'features':[{'name':'prefers-reduced-motion','value':'reduce'}]})
            click(card('interface'))
            check(evaluate('sonectMotion.reduced && !document.querySelector(".motion-shared")'),'Reduced motion removes spatial morph');settled()
            click('#sectionNav button:first-child');settled()
            s.command(settings,'Emulation.setEmulatedMedia',{'features':[{'name':'prefers-reduced-motion','value':'no-preference'}]})
            s.command(settings,'HeapProfiler.collectGarbage')
            heap_before=s.command(settings,'Runtime.getHeapUsage')['usedSize']
            s.command(settings,'Performance.enable')
            renderer_before={m['name']:m['value'] for m in s.command(settings,'Performance.getMetrics')['metrics']}
            class FT(o.c.Structure):_fields_=[('low',o.w.DWORD),('high',o.w.DWORD)]
            def cpu_ms():
                times=[FT() for _ in range(4)]
                assert o.c.windll.kernel32.GetProcessTimes(o.w.HANDLE(int(process._handle)),*[o.c.byref(t) for t in times])
                return sum((t.high<<32)+t.low for t in times[2:])/10000
            host_before=cpu_ms();wall_before=time.monotonic()
            # Record monotonic rAF pacing and real transition duration over repeated cycles.
            samples=evaluate('''(async()=>{const cycles=[];for(let i=0;i<10;i++){const frames=[];let run=true,last=performance.now();function frame(now){frames.push(now-last);last=now;if(run)requestAnimationFrame(frame)}requestAnimationFrame(frame);const start=performance.now();sonectSettings.openSection("interface");while(document.getAnimations().some(a=>a.playState==="running"))await new Promise(r=>setTimeout(r,10));run=false;cycles.push({elapsed:performance.now()-start,frames});sonectSettings.openSection("");while(document.getAnimations().some(a=>a.playState==="running"))await new Promise(r=>setTimeout(r,10));}return cycles})()''')
            report['timing']=samples
            renderer_after={m['name']:m['value'] for m in s.command(settings,'Performance.getMetrics')['metrics']}
            report['cpu']={'hostMs':cpu_ms()-host_before,'rendererTaskMs':1000*(renderer_after['TaskDuration']-renderer_before['TaskDuration']),'wallMs':1000*(time.monotonic()-wall_before)}
            intervals=[n for cycle in samples for n in cycle['frames'] if n>0]
            report['frameIntervalsMs']={'median':statistics.median(intervals),'max':max(intervals)}
            check(all(cycle['elapsed']<1500 for cycle in samples),'Repeated motion remains responsive within runner allowance')
            s.command(settings,'HeapProfiler.collectGarbage')
            heap_after=s.command(settings,'Runtime.getHeapUsage')['usedSize']
            report['heapBytes']={'before':heap_before,'after':heap_after}
            check(heap_after-heap_before<4*1024*1024,'No accumulating transition layers or material retained JS heap growth')
            # Close during an in-flight internal transition, then reopen canonical Settings.
            evaluate('sonectSettings.flush()')
            click(card('interface'));evaluate('sonectSettingsRequestClose()')
            o.wait(lambda:not o.windows(process.pid,'SonectSettingsOverlay'))
            # Tab sidebar is an overlay: webpage geometry must stay unchanged.
            target=next(t for t in s.targets() if t.get('type')=='page' and '/ui/index.html' not in t.get('url','') and '/ui/settings.html' not in t.get('url','') and not t.get('url','').startswith('chrome://extensions/shortcuts'))
            page=s.websocket.create_connection(target['webSocketDebuggerUrl'],timeout=30,origin=s.BASE);sockets.append(page)
            def surface():return s.evaluate(shell,'new Promise((resolve,reject)=>cefQuery({request:JSON.stringify({action:"browser.surfaceDiagnostics"}),onSuccess:v=>resolve(JSON.parse(v)),onFailure:(_,m)=>reject(Error(m))}))')
            for layout in ['compact','classic']:
                s.evaluate(shell,'browserShell.setSettings({layout:'+json.dumps(layout)+'})')
                # Layout changes intentionally resize the web viewport once.
                # Measure only after that transition; the assertion below is
                # specifically about sidebar animation keeping it unchanged.
                time.sleep(.35)
                dimensions=s.evaluate(page,'[innerWidth,innerHeight]')
                for cycle in range(30):
                    s.evaluate(shell,'browserShell.toggleSidebar()');time.sleep(.025)
                    if cycle==0:check(surface()['shellFrameRate']==60,layout+': OSR uses the motion frame budget')
                    check(s.evaluate(page,'[innerWidth,innerHeight]')==dimensions,f'{layout} cycle {cycle}: webpage is not resized')
                    s.evaluate(shell,'browserShell.toggleSidebar()')
                time.sleep(.35)
                check(surface()['shellFrameRate']==30,layout+': OSR returns to idle frame budget')
                check(surface()['paintError']==0,layout+': OSR presentation has no native paint error')
                check(s.evaluate(shell,'browserShell.getState().then(s=>!s.sidebarVisible)'),'Sidebar repeated close: '+layout)
            s.evaluate(shell,'browserShell.toggleSidebar()');time.sleep(.3)
            check(s.evaluate(shell,'document.querySelector("#sidebar").classList.contains("visible") && !document.querySelector("#sidebar").inert'),'Tab sidebar visible and interactive')
            s.evaluate(shell,'browserShell.toggleSidebar()')
            check(s.evaluate(shell,'document.querySelector("#sidebar").inert'),'Closing sidebar immediately releases keyboard targets')
            time.sleep(.35)
            check(s.evaluate(shell,'getComputedStyle(document.querySelector("#sidebar")).visibility==="hidden"'),'Sidebar exits before OSR host shrinks')
            baseline=s.evaluate(page,'[innerWidth,innerHeight]')
            s.evaluate(page,'void (window.bookmarkMotionDocument=Symbol())')
            for bookmarks in [[],[{'id':i,'type':'url','title':f'Motion test {i}','url':f'https://example.com/{i}','parentId':0,'order':i} for i in range(1,100)]]:
                s.evaluate(shell,'browserShell.replaceBookmarks('+json.dumps(bookmarks)+')')
                geometry=s.evaluate(shell,'''(async()=>{
                    const menu=document.querySelector(".sonect-bookmarks-sidebar");
                    const toolbar=document.querySelector(".classic-toolbar");
                    const body=document.body;
                    const width=()=>menu.getBoundingClientRect().width;
                    const closeRight=()=>document.querySelector("#windowClose").getBoundingClientRect().right;
                    const before=closeRight();
                    await browserShell.setBookmarksSidebar(true);
                    await new Promise(resolve=>setTimeout(resolve,350));
                    const rect=menu.getBoundingClientRect(), bar=toolbar.getBoundingClientRect();
                    const frames=body.getAnimations().flatMap(a=>a.effect.getKeyframes());
                    return {width:width(),top:rect.top,bottom:rect.bottom,height:innerHeight,
                        toolbar:bar.left,captionShift:closeRight()-before,
                        expected:Math.min(276,Math.max(156,innerWidth-510),innerWidth*.35),
                        thumb:!menu.querySelector(".bookmark-scroll-thumb").hidden,
                        interactive:!menu.inert, settled:!frames.some(f=>Object.hasOwn(f,"--sonect-bookmarks-width"))};
                })()''')
                check(abs(geometry['width']-geometry['expected'])<1 and geometry['top']==0 and
                      geometry['bottom']==geometry['height'] and geometry['interactive'] and geometry['settled'],
                      f'Bookmarks use full-height Gecko geometry (bookmarks: {len(bookmarks)})')
                check(abs(geometry['toolbar']-geometry['width'])<1 and abs(geometry['captionShift'])<1,
                      'Toolbar follows the dock and caption controls stay at the right edge')
                viewport=s.evaluate(page,'[innerWidth,innerHeight]')
                check(abs((baseline[0]-viewport[0])-geometry['width'])<=2 and viewport[1]==baseline[1],
                      'Native viewport begins at the bookmarks edge')
                check(geometry['thumb']==bool(bookmarks),'Gecko scrollbar appears only when the list overflows')
                result=s.evaluate(shell,'''(async()=>{
                    const menu=document.querySelector(".sonect-bookmarks-sidebar");
                    for(let i=0;i<20;i++){
                        await browserShell.setBookmarksSidebar(false);
                        await browserShell.setBookmarksSidebar(true);
                    }
                    await browserShell.setBookmarksSidebar(false);
                    await new Promise(resolve=>setTimeout(resolve,350));
                    return menu.hidden&&menu.inert&&!document.body.hasAttribute("data-bookmarks-moving");
                })()''')
                check(result,f'Bookmarks sidebar cleans up after 20 reversals (bookmarks: {len(bookmarks)})')
                check(s.evaluate(page,'[innerWidth,innerHeight]')==baseline and
                      s.evaluate(page,'typeof window.bookmarkMotionDocument==="symbol"'),
                      'Closing restores the viewport without navigating or reloading')
            report['passed']=True
        finally:
            for ws in sockets:
                try:ws.close()
                except Exception:pass
            if process.poll() is None:s.close_normally(process)
            output.write_text(json.dumps(report,ensure_ascii=False,indent=2),encoding='utf-8')

if __name__=='__main__':main()
