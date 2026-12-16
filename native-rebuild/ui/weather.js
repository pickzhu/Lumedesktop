import {escapeHTML as h} from './dom.js';
import {settingsFrame,settingsGroup,settingsSelect,syncSettingsSelect,settingsReset,syncSettingsControlBusy} from './settings-frame.js';
import {settingsWidgetSize,syncWidgetSize} from './settings-range.js';
import {glassSettingsSection} from './glass-settings.js';
import {t} from './localization.js';
import {findWeatherLocations,isGeoWeatherCity,loadWeatherLocations,weatherLocationCatalog} from './weather-location.js';

export const weatherStyles=()=>[['1',t('样式一','Style 1')],['2',t('样式二','Style 2')],['3',t('样式三','Style 3')],['4',t('样式四','Style 4')]];
const materials=()=>[['liquid-glass',t('液态玻璃','Liquid glass')],['frosted-glass',t('磨砂玻璃','Frosted glass')],['acrylic',t('亚克力材质','Acrylic')],['none',t('无材质','No material')]];
const cityOptions=[['auto','自动定位','Automatic location'],['beijing','北京','Beijing'],['shanghai','上海','Shanghai'],
  ['guangzhou','广州','Guangzhou'],['shenzhen','深圳','Shenzhen'],['hangzhou','杭州','Hangzhou'],
  ['chengdu','成都','Chengdu'],['wuhan','武汉','Wuhan'],['nanjing','南京','Nanjing'],['zhengzhou','郑州','Zhengzhou']];
export const weatherCities=cityOptions.map(([id,zh])=>[id,zh]);
const cityLabels = new Map();
const locationLabel = ([, name, region]) => region ? name + ' · ' + region : name;
const localizedCities = city => {
  const choices = cityOptions.map(([id,zh,en])=>[id,t(zh,en)]);
  if (isGeoWeatherCity(city)) choices.push([city,cityLabels.get(city) || t('已选城市','Selected city')]);
  // A hand-picked address saved by an older build keeps its label until replaced.
  if (city==='custom') choices.push([city,t('自定义地址','Custom address')]);
  return choices;
};
const locationOptions = new WeakMap();
const locationDrafts = new WeakMap();
const citySearch = disabled => '<div class="setting-row weather-city-search" data-weather-city-panel>'+
  '<label for="weather-city-search">'+t('搜索城市','Search cities')+'</label>'+
  '<div class="weather-city-search__controls">'+
    '<input type="search" class="setting-select-trigger" id="weather-city-search" data-weather-city-search maxlength="80" autocomplete="off" '+
      'aria-controls="weather-city-results" placeholder="'+h(t('城市或区县','City or district'))+'" '+(disabled?'disabled':'')+'>'+
    '<p class="weather-city-search__hint" data-weather-city-feedback role="status" hidden></p>'+
    '<ul id="weather-city-results" class="weather-city-search__results" data-weather-city-results hidden></ul>'+
  '</div></div>';

function locationGroup(city,disabled) {
  return `<section class="settings-group" data-weather-location-group><div class="settings-group__body">
    <div class="setting-row"><label for="weather-location-mode">${t('定位方式','Location mode')}</label>
      <select id="weather-location-mode" class="setting-select-trigger" data-weather-location="mode" ${disabled?'disabled':''}>
        <option value="auto" ${city==='auto'?'selected':''}>${t('自动定位','Automatic location')}</option>
        <option value="manual" ${city!=='auto'?'selected':''}>${t('手动选择','Choose manually')}</option>
      </select>
    </div>
    <div data-weather-location-manual ${city==='auto'?'hidden':''}>
    <div class="setting-row"><label for="weather-province">${t('省份/地区','Province / region')}</label>
        <select id="weather-province" class="setting-select-trigger" data-weather-location="province" disabled></select></div>
      <div class="setting-row"><label for="weather-prefecture">${t('城市','City')}</label>
        <select id="weather-prefecture" class="setting-select-trigger" data-weather-location="city" disabled></select></div>
      <div class="setting-row"><label for="weather-district">${t('区县','District or county')}</label>
        <select id="weather-district" class="setting-select-trigger" data-weather-location="district" disabled></select></div>
      <p class="weather-city-search__hint" data-weather-location-feedback role="status" hidden></p>
      ${citySearch(disabled)}
    </div>
  </div></section>`;
}

function syncLocationSelect(control, options, value, disabled) {
  const signature = JSON.stringify(options);
  if (control.dataset.options !== signature) {
    const fragment = control.ownerDocument.createDocumentFragment();
    for (const [key, label] of options) {
      const option = control.ownerDocument.createElement('option');
      option.value = key;
      option.textContent = label;
      fragment.append(option);
    }
    control.replaceChildren(fragment);
    control.dataset.options = signature;
  }
  control.value = value;
  syncSettingsControlBusy(control,disabled);
}

function updateLocationGroup(group,draft) {
  const {catalog,mode,province,city,district,busy} = draft;
  const picker = key => group.querySelector('[data-weather-location="'+key+'"]');
  picker('mode').value = mode;
  syncSettingsControlBusy(picker('mode'),busy);
  picker('mode').disabled=busy;
  group.querySelector('[data-weather-location-manual]').hidden = mode==='auto';
  if (mode==='auto') return;
  const groupProvince = catalog?.provinces.get(province);
  const groupCity = groupProvince?.cities.get(city);
  const provinceOptions = [...(catalog?.provinces.keys()||[])].map(name=>[name,name]);
  const cityOptions = [...(groupProvince?.cities.keys()||[])].map(name=>[name,name]);
  const districtOptions = (groupCity?.districts||[]).map(row=>[row[0],row[1]]);
  if (groupCity?.row) districtOptions.unshift([groupCity.row[0],t('全市','Whole city')]);
  else if (!city && groupProvince?.row) districtOptions.unshift([groupProvince.row[0],t('全省','Whole province')]);
  syncLocationSelect(picker('province'),[['',t('选择省份','Choose a province')],...provinceOptions],
    province,busy||!provinceOptions.length);
  syncLocationSelect(picker('city'),[['',t('选择城市','Choose a city')],...cityOptions],
    city,busy||!cityOptions.length);
  syncLocationSelect(picker('district'),[['',t('选择区县或全市','Choose a district or the whole city')],...districtOptions],
    district,busy||!districtOptions.length);
}

function restoreLocationDraft(draft) {
  const row = draft.catalog?.locate(draft.confirmed);
  draft.province = row?.[4] || '';
  draft.city = row?.[5] || '';
  draft.district = row?.[0] || '';
}

function loadLocationGroup(group,draft) {
  if (draft.catalog || draft.loading) return;
  const feedback = group.querySelector('[data-weather-location-feedback]');
  feedback.textContent = t('正在读取城市目录…','Loading city directory…');
  feedback.hidden = false;
  draft.loading = true;
  loadWeatherLocations().then(rows=>{
    draft.catalog = weatherLocationCatalog(rows);
    restoreLocationDraft(draft);
    if (group.isConnected) {
      feedback.hidden = true;
      updateLocationGroup(group,draft);
    }
  }).catch(()=>{
    if (group.isConnected) feedback.textContent = t('暂时无法读取城市目录，请重新选择手动定位','Could not load the city directory. Select manual location again to retry.');
  }).finally(()=>{draft.loading=false;});
}

function syncLocationGroup(group,city,busy,status) {
  let draft = locationDrafts.get(group);
  if (!draft) {
    draft = {confirmed:city,mode:city==='auto'?'auto':'manual',province:'',city:'',district:'',busy};
    locationDrafts.set(group,draft);
  }
  if (draft.confirmed!==city || (draft.busy && !busy && ['error','unavailable'].includes(status))) {
    draft.confirmed = city;
    draft.mode = city==='auto'?'auto':'manual';
    restoreLocationDraft(draft);
  }
  draft.busy = busy;
  updateLocationGroup(group,draft);
  if (draft.mode==='manual') loadLocationGroup(group,draft);
}

export function selectWeatherLocation(target, state, request) {
  const key = target.dataset.weatherLocation;
  const group = target.closest('[data-weather-location-group]');
  if (!group) return;
  if (!locationDrafts.has(group)) syncLocationGroup(group,state.weather.city,false,state.weatherStatus);
  const draft = locationDrafts.get(group);
  if (target.disabled || draft.busy || state.weatherStatus==='saving') return;
  const value = target.value;
  if (key==='mode') {
    draft.mode = value;
    if (value==='auto') {
      if (draft.confirmed!=='auto') request('weather','city','auto');
    } else loadLocationGroup(group,draft);
  } else if (key==='province') {
    const province = draft.catalog?.provinces.get(value);
    draft.province = province ? value : '';
    draft.city = province?.cities.size===1 ? province.cities.keys().next().value : '';
    draft.district = '';
  } else if (key==='city') {
    draft.city = value;
    draft.district = '';
  } else if (key==='district') {
    draft.district = value;
    if (isGeoWeatherCity(value) && value!==draft.catalog?.locate(draft.confirmed)?.[0])
      request('weather','city',value);
  }
  updateLocationGroup(group,draft);
}

export async function searchWeatherCities(input) {
  const panel = input.closest('[data-weather-city-panel]');
  if (!panel) return;
  const feedback = panel.querySelector('[data-weather-city-feedback]');
  const results = panel.querySelector('[data-weather-city-results]');
  const setFeedback = text => {
    feedback.textContent = text;
    feedback.hidden = !text;
  };
  const query = input.value.trim();
  const request = {};
  locationOptions.set(input, request);
  results.replaceChildren();
  results.hidden = true;
  if (!query || input.disabled || input.readOnly) { setFeedback(''); return; }
  const current = () => input.isConnected && locationOptions.get(input) === request;
  setFeedback(t('正在读取城市目录…','Loading city directory…'));
  try {
    const rows = await loadWeatherLocations();
    if (!current()) return;
    const matches = findWeatherLocations(rows, query);
    for (const row of matches) {
      const item = input.ownerDocument.createElement('li');
      const option = input.ownerDocument.createElement('button');
      option.type = 'button';
      option.dataset.action = 'weather-city-' + row[0];
      option.textContent = locationLabel(row);
      option.disabled = input.disabled || input.readOnly;
      item.append(option);
      results.append(item);
      cityLabels.set(row[0], locationLabel(row));
    }
    results.hidden = matches.length === 0;
    setFeedback(matches.length ? '' : t('没有找到匹配的城市','No matching cities'));
  } catch {
    if (current()) setFeedback(t('暂时无法读取城市目录，请重新输入搜索','Could not load the city directory. Edit your search to retry.'));
  }
}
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
  if(locationFailed(state))return state.weatherData.hasWeather?
    t('IP 定位失败，正在显示上次天气。可重试或手动选择城市。','IP location failed. Showing the last weather. Retry or select a city.'):
    t('IP 定位失败。可重试或手动选择城市。','IP location failed. Retry or select a city.');
  if(state.weatherData.error)return state.weatherData.hasWeather?t('天气更新失败，显示上次天气','Weather update failed. Showing the last available weather.'):t('天气暂不可用，请稍后刷新','Weather is temporarily unavailable. Refresh later.');
  if(state.weatherData.cacheWriteFailed)return t('天气已更新，本地缓存保存失败','Weather updated, but the local cache could not be saved.');
  if(state.weatherData.approximateLocation)return t('当前城市按 IP 估算。位置不准时可手动选择城市。','The current city is estimated from your IP. Select a city if it is incorrect.');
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
  const body=tab==='settings'?
    `<div class="setting-row weather-location-current"><span class="setting-row__label">${t('当前位置','Current location')}</span><span id="weather-city"><span>${h(localizedCities(p.city).find(([id])=>id===p.city)?.[1]||'')}</span></span></div>`+
    locationGroup(p.city,disabled)+
    `<div class="setting-row" data-weather-location-recovery ${failed?'':'hidden'}><label>${t('IP 定位','IP location')}</label><div class="clock-position">${locationButton('weather-location-retry',t('重试定位','Retry location'),false,disabled||state.weatherData.loading)}</div></div>`+
    settingsGroup(
      `<div class="setting-row"><label for="weather-style">${t('样式','Style')}</label>${settingsSelect('weather-style',t('样式','Style'),p.style||'1',weatherStyles(),disabled)}</div>`+
      `<div class="setting-row">${settingsWidgetSize('weather-size',p.width??400,400,disabled,'weather')}</div>`+
      `<div class="setting-row"><label for="weather-material">${t('材质设置','Material')}</label>${settingsSelect('weather-material',t('材质设置','Material'),p.material,materials(),disabled)}</div>`,t('外观','Appearance'))+
    glassSettingsSection('weather')+
    `${settingsReset('weather-reset',disabled)}`:
    `<div class="settings-details"><h3>${t('功能说明','About this widget')}</h3><p>${h(description)}</p><p>${t('组件可拖动、调整大小或锁定，位置随拖动保存。右键菜单可依次选择省份、城市和区县定位；按 F5 可刷新天气。退出 Lume 时组件一同关闭。','Drag, resize or lock the widget. Its position is saved when dragged. Use the context menu to choose a province, city and district in sequence, or press F5 to refresh the weather. The widget closes when you exit Lume.')}</p>`+
    `</div>`;
  return settingsFrame({title:t('天气','Weather'),description,tab,body,status:weatherStatus(state),error:state.weatherStatus==='error',scope:'weather'});
}
export function syncWeatherControls(root,state) {
  const disabled=state.weatherStatus==='saving';
  root.querySelectorAll('[data-action="weather-toggle"]').forEach(button=>{
    button.classList.toggle('checked',state.weather.enabled);
    button.setAttribute('aria-checked',String(state.weather.enabled));button.disabled=disabled;
  });
  syncSettingsSelect(root,'weather-style',state.weather.style||'1',weatherStyles(),disabled);
  syncWidgetSize(root,'weather-size',state.weather.width??400,400,disabled);
  const city = state.weather.city;
  const cityTrigger = root.querySelector('#weather-city');
  if (cityTrigger) cityTrigger.querySelector('span').textContent=localizedCities(city).find(([id])=>id===city)?.[1]||'';
  if (cityTrigger && isGeoWeatherCity(city) && !cityLabels.has(city)) {
    loadWeatherLocations().then(rows => {
      const row = rows.find(entry => entry[0] === city);
      if (!row || !cityTrigger.isConnected || cityTrigger.dataset.city !== city) return;
      const label = locationLabel(row);
      cityLabels.set(city, label);
      cityTrigger.querySelector('span').textContent = label;
    }).catch(() => {});
  }
  if (cityTrigger) cityTrigger.dataset.city = city;
  const location = root.querySelector('[data-weather-location-group]');
  if (location) syncLocationGroup(location,city,disabled,state.weatherStatus);
  const search = root.querySelector('[data-weather-city-search]');
  if (search) syncSettingsControlBusy(search,disabled);
  root.querySelectorAll('[data-weather-city-results] button').forEach(button => { button.disabled = disabled; });
  syncSettingsSelect(root,'weather-material',state.weather.material,materials(),disabled);
  const recovery=root.querySelector('[data-weather-location-recovery]');
  if(recovery) {
    recovery.hidden=!locationFailed(state);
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

