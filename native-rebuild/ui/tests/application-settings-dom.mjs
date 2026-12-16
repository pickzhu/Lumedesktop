import assert from 'node:assert/strict';
import {createRequire} from 'node:module';
import {mountApplicationSettings} from '../application-settings.js';
import {mountTitlebar} from '../titlebar.js';
const {JSDOM}=createRequire(import.meta.url)(process.argv[2]);
const dom=new JSDOM('<header></header><main></main>',{url:'https://lume.local/',pretendToBeVisual:true});
const {document,Event}=dom.window,host=document.querySelector('main'),commands=[],languages=[];
let sent=true,backs=0;
const bridge={applicationSettings:(action,fields={})=>{commands.push([action,fields]);return sent;},
  account:(action,fields={})=>{commands.push(['account',action,fields]);return sent;},
  logPage:(fields={})=>{commands.push(['log-page',fields]);return sent;},
  diagnosticReport:(action,note='')=>{commands.push(['diagnostic-report',action,note]);return sent;},send:()=>true};
const titlebar=mountTitlebar(document.querySelector('header'),bridge,()=>{});
const controller=mountApplicationSettings(host,{bridge,onBack:()=>backs++,onLanguage:language=>{
  languages.push(language);titlebar.setLanguage(language);
}});
const find=selector=>{const e=host.querySelector(selector);assert.ok(e,selector);return e;};
const defaultPerformanceSettings={fullscreenBehavior:'pause',focusBehavior:'ignore',batteryBehavior:'ignore',
  powerSaverBehavior:'ignore',remoteDesktopBehavior:'pause',restartAfterLockScreen:false,
  displayPausePolicy:'per-display',algorithm:'grid'};
const performanceSettings=(fields={})=>({...defaultPerformanceSettings,...fields});
const snapshot=(revision,fields={})=>({version:1,type:'app-settings-state',revision,language:'zh-CN',uiTheme:'dark-violet',
  performanceSettings:performanceSettings(),autostart:false,busy:false,error:'',update:{status:'idle',version:'',progress:0},...fields});
const change=(selector,value)=>{
  const e=find(selector);
  if(e.type==='checkbox')e.checked=value;else e.value=value;
  e.dispatchEvent(new Event('change',{bubbles:true}));
  return e;
};
try {
  controller.show();
  assert.deepEqual([...host.querySelectorAll('button[data-settings-section] svg')].map(e=>e.dataset.icon),
    ['sliders','file-lines','message-exclamation','circle-info'],'开机启动并入通用页，日志与问题反馈入口保留');
  assert.deepEqual([...host.querySelectorAll('button[data-settings-section]')].map(e=>e.dataset.settingsSection),
    ['general','logs','support','about'],'开机启动不再占用独立导航项');
  assert.equal(host.firstElementChild.dataset.settingsSection,'general');
  assert.equal(find('[data-setting="autostart"]').checked,true,'新用户自启默认展示开启');
  assert.equal(find('[data-setting="autostart"]').disabled,true,'真实系统确认前不能操作自启');
  controller.show('performance');
  const root=host.firstElementChild,fullscreenBehavior=find('[data-performance-setting="fullscreenBehavior"]');
  assert.equal(fullscreenBehavior.value,'pause');
  assert.equal(fullscreenBehavior.disabled,true,'初次确认前不允许保存');
  controller.handleMessage(snapshot(5));
  assert.equal(fullscreenBehavior.disabled,false);
  assert.equal(find('[data-setting="autostart"]').checked,false,'已有关闭快照覆盖新用户默认展示');
  assert.equal(controller.handleMessage({type:'wallpaper-state',revision:99}),false);
  fullscreenBehavior.focus();
  change('[data-performance-setting="fullscreenBehavior"]','ignore');
  assert.deepEqual(commands.at(-1),['performanceSettings',{value:performanceSettings({fullscreenBehavior:'ignore'})}]);
  assert.equal(fullscreenBehavior.value,'ignore');
  controller.handleMessage(snapshot(5));
  assert.equal(fullscreenBehavior.value,'ignore','同 revision 不能结束 pending');
  controller.handleMessage(snapshot(6,{busy:true,performanceSettings:performanceSettings({fullscreenBehavior:'ignore'})}));
  assert.equal(fullscreenBehavior.value,'ignore');
  controller.handleMessage(snapshot(7,{error:'preferences-save',performanceSettings:performanceSettings()}));
  assert.equal(fullscreenBehavior.value,'pause','失败清除 pending，回到 native 快照中的已确认策略');
  assert.equal(document.activeElement,fullscreenBehavior);
  assert.equal(host.firstElementChild,root);
  assert.equal(find('[data-performance-setting="fullscreenBehavior"]'),fullscreenBehavior);
  assert.match(find('[data-settings-message]').textContent,/保存失败/);
  change('[data-performance-setting="fullscreenBehavior"]','ignore');
  controller.handleMessage(snapshot(8,{performanceSettings:performanceSettings({fullscreenBehavior:'ignore'})}));
  assert.equal(fullscreenBehavior.value,'ignore');
  controller.show('general');
  assert.equal(find('[data-setting="language"]').closest('.application-settings__field').nextElementSibling
    .querySelector('[data-setting="autostart"]')!==null,true,'开机启动紧接语言设置');
  assert.equal(host.querySelector('[data-setting="uiTheme"], [data-settings-text="uiTheme"]'),null);
  assert.equal(controller.handleMessage(snapshot(9,{uiTheme:'light-blue'})),true);
  assert.equal(host.querySelector('[data-support-note]'),null,'problem feedback keeps actions but removes the optional note field');
  const autostart=change('[data-setting="autostart"]',true);
  assert.deepEqual(commands.at(-1),['autostart',{value:true}]);
  controller.handleMessage(snapshot(10,{error:'startup-write',autostart:false,
    performanceSettings:performanceSettings({fullscreenBehavior:'ignore'})}));
  assert.equal(autostart.checked,false);
  controller.show('general');
  change('[data-setting="language"]','en');
  assert.deepEqual(commands.at(-1),['language',{value:'en'}]);
  assert.equal(find('[data-settings-heading]').textContent,'General');
  assert.equal(document.querySelector('[data-titlebar-settings]').title,'Settings');
  controller.handleMessage(snapshot(11,{language:'zh-CN',
    performanceSettings:performanceSettings({fullscreenBehavior:'ignore'}),error:'preferences-save'}));
  assert.equal(find('[data-settings-heading]').textContent,'通用');
  assert.equal(document.querySelector('[data-titlebar-settings]').title,'设置');
  change('[data-setting="language"]','en');
  controller.handleMessage(snapshot(12,{language:'en',
    performanceSettings:performanceSettings({fullscreenBehavior:'ignore'})}));
  assert.equal(find('[data-settings-heading]').textContent,'General');
  assert.deepEqual(languages.slice(-3),['en','zh-CN','en']);
  change('[data-setting="language"]','zh-TW');
  controller.handleMessage(snapshot(13,{language:'zh-TW'}));
  assert.equal(find('[data-settings-heading]').textContent,'通用');
  assert.equal(find('[data-settings-text="language"]').textContent,'語言');
  controller.handleMessage(snapshot(14,{language:'zh-CN',uiTheme:'light-blue'}));
  controller.handleMessage({version:1,type:'account-state',revision:1,status:'signed-in',busy:false,error:'',
    profile:{id:'1',displayName:'原昵称',avatarUrl:'',vip:false,vipExpiresAt:''}});
  controller.show('user');
  const input=find('[data-account-name-input]'),panel=find('[data-settings-panel="user"]');
  input.value='未保存草稿';input.dispatchEvent(new Event('input',{bubbles:true}));
  panel.scrollTop=117;panel.dispatchEvent(new Event('scroll'));
  find('[data-settings-back]').click();
  assert.equal(backs,1);
  host.replaceChildren(document.createElement('div'));
  controller.show('user');
  assert.equal(host.firstElementChild,root,'主线程替换页面后复用原节点');
  assert.equal(find('[data-account-name-input]'),input);
  assert.equal(input.value,'未保存草稿');
  assert.equal(panel.scrollTop,117);
  controller.render();
  assert.equal(input.value,'未保存草稿');
  controller.show('about');
  find('[data-settings-action="checkUpdate"]').click();
  assert.deepEqual(commands.at(-1),['checkUpdate',{}]);
  controller.handleMessage(snapshot(20,{language:'en',update:{status:'incompatible',version:'2.0',progress:0}}));
  assert.match(find('[data-update-status]').textContent,/compatible/i);
  assert.equal(find('[data-settings-action="downloadUpdate"]').hidden,true);
  assert.equal(find('[data-settings-action="installUpdate"]').hidden,true);
  for(const [revision,status,action] of [[21,'available','downloadUpdate'],[22,'ready','installUpdate']]) {
    controller.handleMessage(snapshot(revision,{update:{status,version:'2.0',progress:0}}));
    assert.equal(find(`[data-settings-action="${action}"]`).hidden,false);
    find(`[data-settings-action="${action}"]`).click();
    assert.deepEqual(commands.at(-1),[action,{}]);
  }
  controller.handleMessage(snapshot(23,{busy:true,update:{status:'downloading',version:'2.0',progress:54}}));
  assert.equal(find('[data-update-progress]').value,54);
  controller.handleMessage(snapshot(24,{error:'network',update:{status:'error',version:'2.0',progress:54}}));
  assert.equal(find('[data-settings-action="checkUpdate"]').disabled,false);
  assert.match(find('[data-settings-message]').textContent,/网络/);
  controller.show('diagnostics');
  assert.equal(find('[data-settings-heading]').textContent,'通用');
  assert.equal(host.querySelector('[data-settings-section="diagnostics"]'),null,'诊断入口本版隐藏');
  assert.equal(find('[data-settings-panel="diagnostics"]').hidden,true,'深链接不会打开已禁用诊断页');
  controller.handleMessage(snapshot(25,{language:'en'}));
  assert.equal(find('[data-settings-heading]').textContent,'General');
  controller.handleMessage(snapshot(26,{language:'zh-CN'}));
  controller.show('support');
  assert.equal(find('[data-settings-heading]').textContent,'问题反馈');
  assert.equal(find('[data-settings-panel="support"]').hidden,false,'正式反馈页面允许通过导航打开');
  assert.equal(find('[data-settings-text="supportHelp"]').textContent,'解决方式请查看');
  const supportDocument=find('a[data-support-action="open-help"]');
  assert.equal(supportDocument.textContent,'官方bug解决文档');
  assert.equal(supportDocument.href,'https://www.lumedesktop.com/bugs.html');
  supportDocument.click();
  assert.deepEqual(commands.at(-1),['diagnostic-report','open-help','']);
  controller.show('logs');
  assert.equal(find('[data-settings-heading]').textContent,'日志');
  assert.deepEqual(commands.at(-1),['log-page',{before:'',level:'info',module:'',limit:200}],'打开日志页读取最新一页');
  controller.handleMessage({version:1,type:'log-page',before:'lume.log|120',hasMore:true,records:[
    {time:'2026-12-16 21:03:11.203',level:'warn',module:'music',text:'demo event'},
  ]});
  assert.equal(host.querySelectorAll('[data-log-list] .application-settings__log-row').length,1);
  assert.equal(find('[data-log-action="older"]').disabled,false,'有更早记录时可翻页');
  find('[data-log-action="older"]').click();
  assert.deepEqual(commands.at(-1),['log-page',{before:'lume.log|120',level:'info',module:'',limit:200}],'翻页沿用宿主游标');
  assert.equal(find('[data-log-page-count]').textContent,'第 2 页');
  controller.handleMessage({version:1,type:'log-page',before:'lume.log|10',hasMore:false,records:[]});
  find('[data-log-action="newer"]').click();
  assert.deepEqual(commands.at(-1),['log-page',{before:'',level:'info',module:'',limit:200}]);
  controller.handleMessage({version:1,type:'log-page',before:'lume.log|120',hasMore:true,records:[]});
  find('[data-log-filter="error"]').click();
  assert.deepEqual(commands.at(-1),['log-page',{before:'',level:'error',module:'',limit:200}],'级别过滤同时下发宿主');
  controller.show('general');
  change('[data-setting="logLevel"]','debug');
  assert.deepEqual(commands.at(-1),['logLevel',{value:'debug'}],'通用页可选择输出日志级别');
  controller.handleMessage(snapshot(27,{logLevel:'debug'}));
  assert.equal(find('[data-setting="logLevel"]').value,'debug');
  sent=false;
  controller.show('performance');
  change('[data-performance-setting="fullscreenBehavior"]','pause');
  assert.equal(fullscreenBehavior.value,'ignore');
  assert.match(find('[data-settings-message]').textContent,/宿主未连接/);
  const count=commands.length;
  controller.dispose();titlebar.dispose();
  assert.equal(controller.handleMessage(snapshot(30)),false);
  controller.show('general');
  assert.equal(host.children.length,0);
  fullscreenBehavior.dispatchEvent(new Event('change',{bubbles:true}));
  assert.equal(commands.length,count);
  const recovered=mountApplicationSettings(host,{bridge});
  recovered.handleMessage(snapshot(40,{language:'en',performanceSettings:performanceSettings({fullscreenBehavior:'ignore'}),autostart:true,error:'performance-runtime'}));
  assert.equal(find('[data-settings-heading]').textContent,'General','初次带错误快照仍包含已确认的语言');
  recovered.show('performance');
  assert.equal(find('[data-performance-setting="fullscreenBehavior"]').value,'ignore');
  assert.equal(find('[data-setting="autostart"]').checked,true);
  assert.match(find('[data-settings-message]').textContent,/performance settings/i);
  for(const [index,[error,pattern]] of [
    ['preferences-save',/保存失败/],['preferences-read',/读取失败/],
    ['autostart-write',/开机启动.*失败/],['performance-runtime',/壁纸.*失败/],
    ['update-disabled',/不支持.*下载.*安装/],['update-incompatible',/不兼容/],
    ['update-tls',/验证/],['update-timeout',/超时/],
    ['preferences-load',/读取失败/],['startup-read',/开机启动.*失败/],['startup-write',/开机启动.*失败/],
    ['startup-rollback',/开机启动.*恢复失败/],['update-unavailable',/不支持.*下载.*安装/],
  ].entries()) {
    recovered.handleMessage(snapshot(41+index,{error}));
    assert.match(find('[data-settings-message]').textContent,pattern,error);
  }
  sent=true;
  recovered.show('autostart');
  assert.equal(find('[data-settings-heading]').textContent,'通用','retired startup deep link falls back to General');
  change('[data-setting="autostart"]',true);
  recovered.handleMessage(snapshot(60,{autostart:true,error:'startup-rollback'}));
  assert.equal(find('[data-setting="autostart"]').checked,true,'回滚失败时以 native 实际确认状态为准，不捏造回滚成功');
  recovered.handleMessage(snapshot(61,{autostart:true,error:'autostart-conflict'}));
  assert.equal(find('[data-setting="autostart"]').checked,true,'其他目录旧版命令仍在自启时不能假关闭');
  assert.match(find('[data-settings-message]').textContent,/启动项.*未.*更改|未.*更改.*启动项/);
  recovered.dispose();
  console.log('设置 DOM：自启归入通用、旧主题兼容、繁体切换、pending/错误回退、账号草稿、更新与反馈回归通过。');
} finally {
  controller.dispose();titlebar.dispose();dom.window.close();
}
