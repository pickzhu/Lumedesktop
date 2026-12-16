import {escapeHTML as h} from './dom.js';
import {settingsFrame,settingsSelect,syncSettingsSelect,settingsReset} from './settings-frame.js';
import {glassSettingsSection} from './glass-settings.js';
import {t} from './localization.js';
import {weatherPlaces} from './weather-places.js';

export const weatherStyles=()=>[['1',t('样式一','Style 1')],['2',t('样式二','Style 2')],['3',t('样式三','Style 3')],['4',t('样式四','Style 4')]];
const materials=()=>[['liquid-glass',t('液态玻璃','Liquid glass')],['frosted-glass',t('磨砂玻璃','Frosted glass')],['none',t('无材质','No material')]];
export const weatherCities=[['auto','自动定位'],['beijing','北京'],['shanghai','上海'],['guangzhou','广州'],
  ['shenzhen','深圳'],['hangzhou','杭州'],['chengdu','成都'],['wuhan','武汉'],['nanjing','南京'],['custom','自定义地址']];
const cityLabels={auto:['自动定位','Automatic location'],beijing:['北京','Beijing'],shanghai:['上海','Shanghai'],
  guangzhou:['广州','Guangzhou'],shenzhen:['深圳','Shenzhen'],hangzhou:['杭州','Hangzhou'],chengdu:['成都','Chengdu'],
  wuhan:['武汉','Wuhan'],nanjing:['南京','Nanjing'],custom:['自定义地址','Custom address']};
const cityOptions=()=>weatherCities.map(([key])=>[key,t(...(cityLabels[key]||[key,key]))]);
const locationFailed=state=>state.weather.enabled&&state.weather.city==='auto'&&state.weatherData.error==='location';
const locationButton=(action,label,hidden=false,disabled=false)=>
  `<button type="button" class="settings-reset-button clock-position-button" data-action="${action}" ${hidden?'hidden':''} ${disabled?'disabled':''}>${h(label)}</button>`;
export function weatherStatus(state) {
  if(state.weatherStatus==='saving')return '';
  if(state.weatherStatus==='loading')return t('正在读取设置...','Loading settings...');
  if(state.weatherStatus==='unavailable')return t('桌面宿主未连接，天气设置未保存','Desktop host disconnected. Weather settings were not saved.');
  if(state.weatherStatus==='error')return {
    runtime:t('天气组件启动失败，请检查安装文件','Could not start the weather widget. Check the installation files.'),
    layer:t('无法把天气组件放到桌面层，可能有更高权限的覆盖窗口；请关闭后重试','Could not place the weather widget on the desktop layer. A higher-privilege overlay may block it; close it and try again.'),
    save:t('天气设置保存失败，已恢复此前设置，请重试','Could not save weather settings. Previous settings restored. Please try again.'),
    rollback:t('天气组件恢复失败，请重新启用组件','Could not restore the weather widget. Enable it again.'),
  }[state.weatherError] || t('天气配置读取失败，当前使用默认设置；尚未保存','Could not load weather settings. Using defaults; not yet saved.');
  if(state.weatherLoadStatus==='recovered')return t('已从备份恢复天气配置，尚未保存到主配置','Weather settings restored from backup; not yet saved to the main configuration.');
  if(!state.weather.enabled)return '';
  if(state.weatherData.loading)return t('正在获取天气...','Fetching weather...');
  if(locationFailed(state))return state.weatherData.systemLocation==='off'?
    t('自动定位失败。可开启 Windows 定位后重试。','Automatic location failed. Turn on Windows location and try again.'):
    t('暂时无法自动定位，请重试。','Automatic location is temporarily unavailable. Try again.');
  if(state.weatherData.error)return state.weatherData.hasWeather?t('天气更新失败，显示上次天气','Weather update failed. Showing the last available weather.'):t('天气暂不可用，请稍后刷新','Weather is temporarily unavailable. Refresh later.');
  if(state.weatherData.cacheWriteFailed)return t('天气已更新，本地缓存保存失败','Weather updated, but the local cache could not be saved.');
  if(state.weatherMaterialStatus==='transparent-fallback')return t('当前使用兼容材质','Using a compatible material.');
  return '';
}
export function weatherNotice(state,{previousStatus,hasInlineStatus=false}={}) {
  if(hasInlineStatus)return null;
  if(['error','unavailable','recovered'].includes(state.weatherStatus))return weatherStatus(state);
  if(state.weatherStatus==='saved'&&previousStatus==='saving')return t('天气设置已应用并保存','Weather settings applied and saved');
  return null;
}
export function weatherPage(state,tab='settings') {
  const description=t('在桌面显示当前天气。','Display current weather on your desktop.');
  const disabled=state.weatherStatus==='saving',p=state.weather;
  const failed=locationFailed(state);
  const city=p.city==='custom'?'custom':p.city;
  const place=p.city==='custom'?p.place:null;
  const body=tab==='settings'?
    `<div class="setting-row"><label for="weather-city">${t('位置','Location')}</label>${settingsSelect('weather-city',t('位置','Location'),city,cityOptions(),disabled)}</div>`+
    `<div class="setting-row weather-place-row" data-weather-place ${p.city==='custom'?'':'hidden'}>
      <label for="weather-place-query">${t('搜索地址','Search address')}</label>
      <div class="clock-position weather-place-search">
        <input type="search" id="weather-place-query" class="weather-place-input" data-weather-place-query autocomplete="off" spellcheck="false" placeholder="${h(t('城市或地区，如：天河区','City or area, e.g. Tianhe'))}" ${disabled?'disabled':''}>
        ${locationButton('weather-place-search',t('搜索','Search'),false,disabled)}
      </div>
    </div>`+
    `<p class="weather-place-status" data-weather-place-status>${h(place?t(`当前：${place.name}`,`Current: ${place.name}`):t('尚未选择地址，天气仍按自动定位显示','No address yet; weather still follows the automatic location'))}</p>`+
    `<div class="weather-place-results" data-weather-place-results role="listbox" aria-label="${h(t('搜索结果','Search results'))}" hidden></div>`+
    `<div class="setting-row" data-weather-location-recovery ${failed?'':'hidden'}><label>${t('自动定位','Automatic location')}</label><div class="clock-position">${locationButton('weather-location-settings',t('打开定位设置','Open location settings'),state.weatherData.systemLocation!=='off')}${locationButton('weather-location-retry',t('重试定位','Retry location'),false,disabled||state.weatherData.loading)}</div></div>`+
    `<div class="setting-row"><label for="weather-style">${t('样式','Style')}</label>${settingsSelect('weather-style',t('样式','Style'),p.style||'1',weatherStyles(),disabled)}</div>`+
    `<div class="setting-row"><label for="weather-material">${t('材质设置','Material')}</label>${settingsSelect('weather-material',t('材质设置','Material'),p.material,materials(),disabled)}</div>`+
    glassSettingsSection('weather')+
    `${settingsReset('weather-reset',disabled)}`:
    `<div class="settings-details"><h3>${t('功能说明','About this widget')}</h3><p>${h(description)}</p><p>${t('组件可拖动、调整大小或锁定，位置随拖动保存。右键菜单或 F5 可刷新天气。退出 Lume 时组件一同关闭。','Drag, resize or lock the widget. Its position is saved when dragged. Refresh weather with the context menu or F5. The widget closes when you exit Lume.')}</p>`+
    `</div>`;
  return settingsFrame({title:t('天气','Weather'),description,tab,body,status:weatherStatus(state),error:state.weatherStatus==='error',scope:'weather'});
}
export function syncWeatherControls(root,state) {
  const disabled=state.weatherStatus==='saving';
  root.querySelectorAll('[data-action="weather-toggle"]').forEach(button=>{
    button.classList.toggle('checked',state.weather.enabled);
    button.setAttribute('aria-checked',String(state.weather.enabled));button.disabled=disabled;
  });
  const city=state.weather.city==='custom'?'custom':state.weather.city;
  syncSettingsSelect(root,'weather-city',city,cityOptions(),disabled);
  const panel=root.querySelector('[data-settings-scope="weather"]');
  const placeRow=panel?.querySelector('[data-weather-place]');
  if(placeRow) {
    // The search area opens on demand; a weather-state refresh must not close it
    // while the user is still typing.
    placeRow.hidden=!(city==='custom'||panel?.dataset.weatherPlaceOpen==='1');
    const input=placeRow.querySelector('[data-weather-place-query]');
    if(input)input.disabled=disabled||placeRow.hidden;
  }
  const placeStatus=panel?.querySelector('[data-weather-place-status]');
  if(placeStatus) {
    const place=state.weather.city==='custom'?state.weather.place:null;
    placeStatus.textContent=place?t(`当前：${place.name}`,`Current: ${place.name}`):
      t('尚未选择地址，天气仍按自动定位显示','No address yet; weather still follows the automatic location');
  }
  syncSettingsSelect(root,'weather-style',state.weather.style||'1',weatherStyles(),disabled);
  syncSettingsSelect(root,'weather-material',state.weather.material,materials(),disabled);
  const recovery=root.querySelector('[data-weather-location-recovery]');
  if(recovery) {
    recovery.hidden=!locationFailed(state);
    const settings=recovery.querySelector('[data-action="weather-location-settings"]');
    if(settings)settings.hidden=state.weatherData.systemLocation!=='off';
    const retry=recovery.querySelector('[data-action="weather-location-retry"]');
    if(retry)retry.disabled=disabled||state.weatherData.loading;
  }
  const reset=root.querySelector('[data-action="weather-reset"]');if(reset)reset.disabled=disabled;
  const status=root.querySelector('[data-settings-scope="weather"] .status');
  if(status) {
    status.textContent=weatherStatus(state);status.hidden=!status.textContent;
    status.setAttribute('role',state.weatherStatus==='error'?'alert':'status');
    status.classList.toggle('error',state.weatherStatus==='error');
  }
}

// Choosing "自定义地址" only opens the search area; nothing is saved until a
// result is picked, so the page keeps showing the city that is in effect.
export function openWeatherPlaceSearch(root) {
  const panel=root.querySelector('[data-settings-scope="weather"]');
  if(!panel)return;
  panel.dataset.weatherPlaceOpen='1';
  const row=panel.querySelector('[data-weather-place]');
  if(row) {
    row.hidden=false;
    const input=row.querySelector('[data-weather-place-query]');
    if(input){input.disabled=false;input.focus();selectPlaceQuery(input);}
  }
}
function selectPlaceQuery(input) {
  try {input.select();} catch {}
}

// The address search runs fully offline against the bundled administrative
// dataset (province, city and district names with their centre coordinates).
// This keeps districts searchable in Chinese when the public geocoders are
// unreachable, which is the normal state behind a domestic-only network.
// The chosen place goes to the host, which validates and saves it.
export function mountWeatherPlaceSearch(root,{send,showNotice}={}) {
  const panel=()=>root.querySelector('[data-settings-scope="weather"]');
  const results=(panelEl,html)=>{
    const box=panelEl?.querySelector('[data-weather-place-results]');if(!box)return;
    box.innerHTML=html||'';box.hidden=!html;
  };
  const normalized=value=>String(value||'').replace(/[\s·,，]/g,'').toLowerCase();
  const searchPlaces=query=>{
    const key=normalized(query);
    if(!key)return [];
    const scored=[];
    for(const [name,city,province,latitude,longitude] of weatherPlaces){
      const flat=normalized(name),region=normalized(province+city+name);
      let score=-1;
      if(flat===key)score=0;
      else if(flat.startsWith(key))score=1;
      else if(flat.includes(key))score=2;
      else if(region.includes(key))score=3;
      else if(key.includes(flat)&&flat.length>1)score=4;
      if(score<0)continue;
      scored.push({name,city,province,latitude,longitude,score,length:flat.length});
    }
    // Shorter names win ties so "广州" surfaces 广州市 before 广州路街道.
    scored.sort((a,b)=>a.score-b.score||a.length-b.length||a.name.localeCompare(b.name,'zh'));
    return scored.slice(0,8);
  };
  const search=()=>{
    const panelEl=panel();if(!panelEl)return;
    const input=panelEl.querySelector('[data-weather-place-query]');
    const query=(input?.value||'').trim();
    if(!query){showNotice?.(t('请输入要搜索的城市或地区','Type a city or area to search'));input?.focus();return;}
    const list=searchPlaces(query);
    if(!list.length){results(panelEl,`<p class="weather-place-empty">${h(t('没有找到匹配的地点，换个说法试试','No matching place found. Try another spelling.'))}</p>`);return;}
    results(panelEl,list.map(item=>{
      const parts=[item.name];
      if(item.city&&item.city!==item.name)parts.push(item.city);
      if(item.province&&!parts.includes(item.province))parts.push(item.province);
      return `<button type="button" role="option" class="weather-place-result" data-weather-place-pick data-place-name="${h(item.name)}" data-place-latitude="${item.latitude}" data-place-longitude="${item.longitude}">${h(parts.join(' · '))}</button>`;
    }).join(''));
  };
  const click=event=>{
    if(event.target.closest?.('[data-action="weather-place-search"]')){event.preventDefault();search();return;}
    const pick=event.target.closest?.('[data-weather-place-pick]');
    if(!pick)return;
    const panelEl=panel();if(!panelEl)return;
    const latitude=Number(pick.dataset.placeLatitude),longitude=Number(pick.dataset.placeLongitude);
    const name=pick.dataset.placeName||'';
    // Every bundled place is in China, so the zone is known without a request.
    if(!send?.('weather','place',latitude,longitude,'Asia/Shanghai',name)) {
      showNotice?.(t('地址未能发送给天气组件，请重试','Could not send the address to the weather widget. Try again.'));
      return;
    }
    delete panelEl.dataset.weatherPlaceOpen;
    const row=panelEl.querySelector('[data-weather-place]');if(row)row.hidden=true;
    results(panelEl,'');
    showNotice?.(t(`已切换到 ${name}`,`Switched to ${name}`));
  };
  const key=event=>{
    if(!event.target.matches?.('[data-weather-place-query]'))return;
    if(event.key==='Enter'){event.preventDefault();search();}
  };
  root.addEventListener('click',click);
  root.addEventListener('keydown',key);
  return ()=>{
    root.removeEventListener('click',click);
    root.removeEventListener('keydown',key);
  };
}
