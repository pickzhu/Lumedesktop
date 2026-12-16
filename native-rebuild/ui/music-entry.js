import {mountMusicView} from './music-view.js';
import {createMusicPreferences} from './music-preferences.js';
import {createMusicBackground,createMusicBackgroundCatalogQuery} from './music-background.js';
import {createMusicProviderAccount,MUSIC_PROVIDERS} from './music-provider-account.js';
import {createMusicOnline,musicOnlineError} from './music-online.js';
import {createMusicLibrary} from './music-library.js';
import {createMusicNas,musicNasError} from './music-nas.js';
import {createMusicDesktop} from './music-desktop.js';
import {createMusicFontQuery} from './music-font-query.js';
import {createMusicFontAssetQuery} from './music-font-asset-query.js';
import {createMusicFontAssets} from './music-font-assets.js';
import {musicCommand} from './music-runtime-state.js';

export function createMusicRuntime({
  bridge, content, showNotice, translate, getDefaultBackground, getDesktopWallpaper, getDesktopWallpaperId, syncDesktopControls, onDesktopRender,
  initialDesktopState,initialViewState, onExitFullscreen, onImmersiveChange,
} = {}) {
  let musicViewState=initialViewState?{...initialViewState}:null, musicViewOpen=false, musicView=null, musicNativeVisible=null;
  // The view validates commands against the newest host snapshot. Each new
  // queue bumps the session, so a mount-time snapshot would reject every
  // later toggle/seek/next as "unavailable" while playback continues.
  let latestMusicState=null;
  let musicLyricsRequestKey='';
  const queryMusicFonts=createMusicFontQuery(bridge);
  const queryMusicBackgrounds=createMusicBackgroundCatalogQuery(bridge);
  const musicFontAssets=createMusicFontAssets();
  const musicFontAssetQuery=createMusicFontAssetQuery(bridge,{onAssets:assets=>{
    musicFontAssets.setAssets(assets);
    musicView?.refreshFontLabels();
  }});
  const queryAvailableMusicFonts=async options=>{
    const [system,imported]=await Promise.allSettled([queryMusicFonts(options),musicFontAssetQuery.load()]);
    if(options?.signal?.aborted)throw new DOMException('Font query cancelled','AbortError');
    const fonts=[...musicFontAssets.listAssets(),...(system.status==='fulfilled'?system.value:[])];
    if(!fonts.length && (system.status==='rejected'||imported.status==='rejected'))
      throw system.status==='rejected'?system.reason:imported.reason;
    return fonts;
  };
  const ensureMusicFont=(document,family,options)=>musicFontAssetQuery.loaded?
    musicFontAssets.ensureFont(document,family,options):
    musicFontAssetQuery.load().then(()=>musicFontAssets.ensureFont(document,family,options));
  const uploadMusicFont=async({signal}={})=>{
    const candidate=await musicFontAssetQuery.choose({signal});
    if(!candidate)return null;
    try {
      await musicFontAssets.ensureFont(content?.ownerDocument || globalThis.document,candidate.family,{signal});
      return candidate.family;
    } catch(error) {
      void musicFontAssetQuery.drop(candidate.id).catch(()=>{});
      throw error;
    }
  };
  const musicProviderAccount=createMusicProviderAccount({
    send:(action,fields)=>bridge.musicProviderAccount(action,fields),
  });
  // Which platform's list was open last is a page preference: keep it beside the
  // page's other small settings so a restart lands on the same account.
  const providerSelectionKey='lume.music.provider';
  const savedProvider=()=>{
    try {const value=globalThis.localStorage?.getItem(providerSelectionKey);
      return MUSIC_PROVIDERS.includes(value)?value:'';}
    catch {return '';}
  };
  const rememberProvider=provider=>{
    try {if(provider)globalThis.localStorage?.setItem(providerSelectionKey,provider);} catch { /* optional */ }
  };
  const storedProvider=savedProvider();
  if(storedProvider)musicProviderAccount.select(storedProvider);
  const musicOnline=createMusicOnline({
    send:(action,fields)=>bridge.musicOnline(action,fields),
    cache:true,
    onChange:()=>refreshMusicLibrary(),
    onError:error=>showNotice?.(musicOnlineError(error)),
  });
  const importReasonText=reason=>({
    'invalid-path':'路径不可用，请确认文件所在磁盘或网络位置仍可访问',
    'unsupported-type':'不是支持的音频格式','missing':'文件不存在',
    'access-denied':'没有读取权限','library-full':'本地曲库已满',
    'scan-limit':'文件夹内文件过多，请分次导入','scan-depth':'文件夹层级过深',
    'artwork-save-failed':'封面保存失败','metadata-unavailable':'无法读取歌曲信息',
    'artwork-invalid-or-too-large':'封面过大或已损坏'}[reason]||reason||'未知原因');
  const musicLibrary=createMusicLibrary({
    send:(action,fields)=>bridge.musicLibrary(action,fields),
    onChange:()=>{absorbLibraryPage(musicLibrary.state);refreshMusicLibrary();},
    onError:()=>showNotice?.('本地曲库操作失败，请检查文件是否可用后重试'),
    onImport:message=>{
      const total=message.added+message.updated;
      if(message.error){showNotice?.(`导入失败：${importReasonText(message.error)}`);return;}
      if(!total&&message.skipped){
        showNotice?.(`没有导入任何歌曲：${message.skipped} 个文件无法导入（${importReasonText(message.reason)}）`);
        return;
      }
      if(!total){showNotice?.('这些歌曲已经在本地音乐里了');return;}
      showNotice?.(`已添加 ${total} 首本地音乐${message.skipped?`，跳过 ${message.skipped} 个文件（${importReasonText(message.reason)}）`:''}`);
    },
  });
  const musicNas=createMusicNas({
    send:(action,fields)=>bridge.musicNas(action,fields),
    onChange:()=>refreshMusicLibrary(),
    onError:error=>showNotice?.(musicNasError(error)),
    onSync:()=>{if(musicSourceIsNas())requestLibraryPage('nas',{front:true});refreshMusicLibrary();},
  });
  const musicDesktop=createMusicDesktop({
    send:(action,fields)=>bridge.musicDesktop(action,fields),
    onChange:value=>{syncDesktopControls?.(value);musicView?.updateDesktopControls?.();},
    onError:error=>showNotice?.(error==='smtc'
      ? '系统媒体控制暂不可用，应用内播放不受影响' : '桌面音乐组件操作失败，请重试'),
  });
  if(initialDesktopState?.type==='music-desktop-state')musicDesktop.receive(initialDesktopState);
  const musicPreferences=createMusicPreferences({
    send:(action,fields)=>bridge.musicPreferences(action,fields),
    onChange:value=>musicView?.updatePreferences(value),
    onError:error=>showNotice?.(error==='load'
      ? translate?.('音乐设置读取失败','Could not load music settings')
      : translate?.('音乐设置保存失败，已恢复此前设置','Could not save music settings. Previous settings restored.')),
  });
  const musicBackground=createMusicBackground({
    send:(action,fields)=>bridge.musicBackground(action,fields),
    onChange:value=>musicView?.updateBackground(value),
    onError:error=>showNotice?.(error==='unsupported'
      ? translate?.('不支持此背景文件','Unsupported background file')
      : error==='too-large' ? translate?.('背景文件过大','Background file is too large')
      : error==='load' ? translate?.('音乐背景读取失败','Could not load music background')
      : error==='conflict' ? translate?.('音乐背景已更改，请重试','Music background changed. Please try again.')
      : translate?.('音乐背景保存失败，已保留此前背景','Could not save music background. Previous background retained.')),
  });
  musicProviderAccount.subscribe(value=>{
    musicOnline.accounts(value);
    musicOnline.select(value.selected);
    rememberProvider(value.selected);
  });

  // One library channel serves two accounts. Each reply says which account it
  // belongs to, so the local page and the NAS page keep their own slice.
  const libraryPages={
    local:{tracks:[],total:0,offset:0,limit:100,error:'',pending:false},
    nas:{tracks:[],total:0,offset:0,limit:100,error:'',pending:false},
  };
  function absorbLibraryPage(state) {
    const key=state.account==='nas'?'nas':'local';
    // An unscoped page lists every account, so it never stands in for the local
    // slice; its later scoped reply fills that in.
    if(!(state.account===''&&state.tracks.length&&key==='local'))
      libraryPages[key]={tracks:state.tracks,total:state.total,offset:state.offset,limit:state.limit,
        error:state.error,pending:state.pending};
    // Anything that is not a "sending" state means the host's one page slot is
    // free again, whichever account it describes.
    if(state.pending!==true)settleLibraryPage();
  }
  // The host answers one library page at a time: a second request arriving while
  // one is in flight is rejected as busy and never answered, which used to leave
  // that account's rows permanently disabled. Queue them and send the next after
  // the previous reply lands.
  let pageFlight='',pageTimer=0;
  const pageQueue=[];
  function settleLibraryPage() {
    if(pageTimer){clearTimeout(pageTimer);pageTimer=0;}
    pageFlight='';
    pumpLibraryPages();
  }
  function pumpLibraryPages() {
    if(pageFlight||!pageQueue.length)return;
    const next=pageQueue.shift();
    pageFlight=next.account;
    // Never let a lost reply disable the list: give up after a while and let the
    // next request through.
    pageTimer=setTimeout(()=>{pageTimer=0;pageFlight='';refreshMusicLibrary();pumpLibraryPages();},8000);
    musicLibrary.page(next.offset,next.account);
  }
  function requestLibraryPage(account,{offset=0,front=false}={}) {
    const queued=pageQueue.find(item=>item.account===account);
    if(queued)queued.offset=offset;
    else if(front)pageQueue.unshift({account,offset});
    else pageQueue.push({account,offset});
    pumpLibraryPages();
  }
  // A reply for a page that closed mid-flight never comes, so the queue has to be
  // dropped with it — otherwise the next open waits out the whole watchdog and
  // the list (and its covers) stay empty in the meantime.
  function resetLibraryPages() {
    if(pageTimer){clearTimeout(pageTimer);pageTimer=0;}
    pageFlight='';
    pageQueue.length=0;
  }
  // Which music account the page plays from: an online platform or the NAS.
  const sourceKey='lume.music.source';
  let sourceNas=false;
  try {sourceNas=(globalThis.localStorage?.getItem(sourceKey)==='nas');} catch {sourceNas=false;}
  const musicSourceIsNas=()=>sourceNas===true;
  // Switching the music account only changes what the page lists: playback keeps
  // running untouched, so a song from the other account is never cut off.
  function setMusicSource(isNas) {
    const next=isNas===true;
    if(next===sourceNas)return;
    sourceNas=next;
    try {globalThis.localStorage?.setItem(sourceKey,next?'nas':'online');} catch { /* optional */ }
    requestLibraryPage(next?'nas':'local',{front:true});
    refreshMusicLibrary();
  }

  function musicLibraryView() {
    const online=musicOnline.snapshot(), local=libraryPages.local, nas=libraryPages.nas;
    return {...online,
      localTracks:local.tracks,localTotal:local.total,localOffset:local.offset,localLimit:local.limit,
      localMore:local.offset+local.tracks.length<local.total,localError:local.error,localLoading:pageFlight==='local',
      nasTracks:nas.tracks,nasTotal:nas.total,nasOffset:nas.offset,nasLimit:nas.limit,
      nasMore:nas.offset+nas.tracks.length<nas.total,nasError:nas.error,nasLoading:pageFlight==='nas',
      nasActive:musicSourceIsNas(),
      nas:musicNas.state};
  }
  function refreshMusicLibrary(){musicView?.updateLibrary(musicLibraryView());scheduleRecheck();}
  // A volume mounted after Lume started (Z: today, a share tomorrow) leaves imported
  // rows unplayable until the host rechecks their files, so the page asks again while
  // any local row is unavailable, backing off to half a minute. Idle otherwise.
  let recheckTimer=0, recheckAttempts=0;
  function localUnavailable() {
    return musicViewOpen && libraryPages.local.tracks.some(track=>track.available===false);
  }
  function stopRecheck() {
    if(recheckTimer){clearTimeout(recheckTimer);recheckTimer=0;}
  }
  function scheduleRecheck() {
    stopRecheck();
    if(!localUnavailable()){recheckAttempts=0;return;}
    const delay=Math.min(30000,3000*2**Math.min(recheckAttempts,4));
    recheckTimer=setTimeout(()=>{
      recheckTimer=0;
      if(!localUnavailable()){recheckAttempts=0;return;}
      recheckAttempts+=1;
      musicLibrary.revalidate();
    },delay);
  }
  function sendMusic(action,fields={},musicState) {
    const command=musicCommand(action,fields,musicState);
    if(!command)return false;
    const {version:_version,scope:_scope,action:wireAction,...payload}=command;
    return bridge.music(wireAction,payload);
  }
  function open(musicState) {
    if(musicViewOpen)return;
    musicViewOpen=true;
    sendMusic('open',{},musicState);
    sendMusic('load-home',{},musicState);
    musicPreferences.load();
    musicBackground.load();
    musicProviderAccount.load();
    musicOnline.setVisible(true);
    musicLibrary.setVisible(true);
    // Refresh the account being shown and warm the other one only when it has no
    // cached slice, one request at a time so neither is rejected as busy.
    const current=musicSourceIsNas()?'nas':'local';
    requestLibraryPage(current,{front:true});
    const other=current==='nas'?'local':'nas';
    if(!libraryPages[other].tracks.length)requestLibraryPage(other);
    // The mapping may have come up while the page was closed: recheck once on open.
    if(libraryPages.local.tracks.some(track=>track.available===false))musicLibrary.revalidate();
    musicNas.load();
    if(!musicDesktop.state.pending)musicDesktop.load();
  }
  function close(musicState) {
    const captured=musicView?.captureView();
    if(captured)musicViewState=captured;
    stopRecheck();recheckAttempts=0;
    resetLibraryPages();
    musicView?.dispose();
    musicView=null;
    musicOnline.setVisible(false);
    musicLibrary.setVisible(false);
    musicLibrary.releasePageData();
    if(!musicViewOpen)return;
    sendMusic('close',{},musicState);
    musicViewOpen=false;
    musicLyricsRequestKey='';
    musicNativeVisible=null;
    return musicViewState;
  }
  function render(musicState) {
    latestMusicState=musicState;
    open(musicState);
    if(musicView)musicView.update(musicState,{syncClock:false});
    else musicView=mountMusicView(content,{
      snapshot:musicState,providerAccount:musicProviderAccount,library:musicLibraryView(),
      online:musicOnline,localLibrary:musicLibrary,nas:musicNas,desktopControls:musicDesktop,
      onDesktopRender,
      onNasSource:value=>setMusicSource(value),
      onDesktopBack:()=>closeAndNavigate?.(),onExitFullscreen,onImmersiveChange,
      queryFonts:queryAvailableMusicFonts,getFontLabel:family=>musicFontAssets.labelFor(family),
      ensureFont:ensureMusicFont,onFontUpload:uploadMusicFont,queryBackgrounds:queryMusicBackgrounds,
      onBackgroundSelect:id=>musicBackground.select(id),viewState:musicViewState,
      send:(action,fields)=>sendMusic(action,fields,latestMusicState||musicState),
      onImport:files=>bridge.musicDropFiles(files),
      onImportFolder:()=>bridge.send('window','music-import-folder'),
      onImportFiles:()=>bridge.send('window','music-import-files'),onNotice:text=>showNotice?.(text),
      preferences:musicPreferences.snapshot(),onPreferencePreview:patch=>musicPreferences.preview(patch),
      onPreferenceCommit:patch=>musicPreferences.commit(patch),background:musicBackground.snapshot(),
      defaultBackground:getDefaultBackground?.(),
      desktopWallpaper:getDesktopWallpaper?.()||null,
      getDesktopWallpaper:()=>getDesktopWallpaper?.()||null,
      getDesktopWallpaperId:()=>getDesktopWallpaperId?.()||'',
      onBackgroundAction:action=>action==='choose'?musicBackground.choose():
        action==='clear'&&musicBackground.clear(),
    });
  }
  let closeAndNavigate=null;
  return {
    setViewState(next){musicViewState={...next};musicView?.navigate(musicViewState);},
    setCloseAndNavigate(callback){closeAndNavigate=callback;},
    render,
    close,
    setVisible(visible,musicState) {
      musicView?.setVisible(visible);
      musicOnline.setVisible(musicViewOpen&&visible);
      musicLibrary.setVisible(musicViewOpen&&visible);
      if(musicViewOpen&&musicNativeVisible!==visible) {
        musicNativeVisible=visible;
        if(!visible)musicLyricsRequestKey='';
        sendMusic('visibility',{visible},musicState);
        // Covers survive the trip now, but the page still has to be reasserted so a
        // stale or dropped request never leaves the list without artwork.
        if(visible)requestLibraryPage(musicSourceIsNas()?'nas':'local',{front:true});
      }
    },
    receive(message) {
      if(message.type==='music-preferences-state')return musicPreferences.receive(message);
      if(message.type==='music-background-state')return musicBackground.receive(message);
      if(message.type==='music-provider-account-state')return musicProviderAccount.receive(message);
      if(message.type==='music-online-state')return musicOnline.receive(message);
      if(message.type==='music-library-state')return musicLibrary.receive(message);
      if(message.type==='music-nas-state')return musicNas.receive(message);
      if(message.type==='music-desktop-state')return musicDesktop.receive(message);
      if(['music-fonts-state','music-font-assets-state','music-background-catalog'].includes(message.type))return true;
      return false;
    },
    updateMusicState(next){latestMusicState=next;musicView?.update(next);},
    updateDefaultBackground(media){musicView?.updateDefaultBackground?.(media);},
    // Follow mode reads this instead of a saved file; null means Lume is not
    // driving the desktop, so the page keeps its own background.
    updateDesktopWallpaper(media){musicView?.updateDesktopWallpaper?.(media);},
    desktopWallpaper:()=>getDesktopWallpaper?.()||null,
    desktopState(){return musicDesktop.state;},
    setDesktopEnabled(value){return musicDesktop.setEnabled(value);},
    setDesktopMaterial(value){return musicDesktop.setMaterial(value);},
    dispose() {
      stopRecheck();
      close();
      musicProviderAccount.dispose();
      musicOnline.dispose();
      musicLibrary.dispose();
      musicNas.dispose();
      musicDesktop.dispose();
      musicBackground.dispose();
      musicFontAssetQuery.dispose();
      musicFontAssets.dispose();
    },
  };
}
