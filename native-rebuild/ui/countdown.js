import {escapeHTML as h,toggle} from './dom.js';
import {settingsFrame,settingsSelect,syncSettingsSelect,settingsReset,settingsColor,syncSettingsColor,settingsGroup} from './settings-frame.js';
import {settingsWidgetSize,syncWidgetSize} from './settings-range.js';
import {glassSettingsSection} from './glass-settings.js';
import {t} from './localization.js';

const materials=()=>[['liquid-glass',t('液态玻璃','Liquid glass')],['frosted-glass',t('磨砂玻璃','Frosted glass')],['acrylic',t('亚克力材质','Acrylic')],['none',t('无材质','No material')]];
// 样式一 is a 400×190 strip by default; the other two are 190×190 squares by default.
export const countdownStyles=()=>[['1',t('样式一','Style 1')],['2',t('样式二','Style 2')],['3',t('样式三','Style 3')]];
const countdownDefaultWidth=style=>style==='1'?400:190;
export const countdownPresets=()=>[['springFestival',t('春节','Spring Festival')],['newYear',t('元旦','New Year’s Day')],['labourDay',t('劳动节','Labour Day')],
  ['dragonBoat',t('端午节','Dragon Boat Festival')],['midAutumn',t('中秋节','Mid-Autumn Festival')],['nationalDay',t('国庆节','National Day')],
  ['christmas',t('圣诞节','Christmas')],['custom',t('自定义','Custom')]];
const modes=()=>[['down',t('倒数（距离这一天还有多久）','Count down (how long until the day)')],['up',t('正数（从这一天起过了多久）','Count up (how long since the day)')]];
// Days since 1970-01-01 <-> the value of a date input, in UTC so no zone shifts it.
export const countdownDateValue=days=>Number.isInteger(days)&&days>0?new Date(days*86400000).toISOString().slice(0,10):'';
export function countdownDays(value){
  const match=/^(\d{4})-(\d{2})-(\d{2})$/.exec(value||'');if(!match)return null;
  const time=Date.UTC(Number(match[1]),Number(match[2])-1,Number(match[3]));
  const days=Math.round(time/86400000);
  return Number.isInteger(days)&&days>0&&days<=2932896&&new Date(time).getUTCDate()===Number(match[3])?days:null;
}
export function countdownSummary(p){
  if(!p.set)return t('还没有设置日期','No date set yet');
  const date=countdownDateValue(p.date).replaceAll('-','.');
  const shown=p.lunar?`${t('农历','Lunar')} ${lunarDateLabel(p.lunarMonth,p.lunarDay)} · ${date}`:date;
  const count=p.days>0?t(`还有 ${p.days} 天`,`${p.days} days to go`):p.days<0?t(`已过去 ${-p.days} 天`,`${-p.days} days since`):p.mode==='up'?t('第一天','Day one'):t('就是今天','Today');
  return `${p.title} · ${shown} · ${count}`;
}
export function countdownStatus(state){
  if(state.countdownStatus==='saving')return '';
  if(state.countdownStatus==='loading')return t('正在读取设置...','Loading settings...');
  if(state.countdownStatus==='unavailable')return t('桌面宿主未连接，倒数日设置未保存','Desktop host disconnected. Countdown settings were not saved.');
  if(state.countdownStatus==='error')return {
    runtime:t('倒数日启动失败，请检查安装文件','Could not start the countdown. Check the installation files.'),
    layer:t('无法把倒数日放到桌面层，可能有更高权限的覆盖窗口；请关闭后重试','Could not place the countdown on the desktop layer. A higher-privilege overlay may block it; close it and try again.'),
    save:t('倒数日设置保存失败，已恢复此前设置，请重试','Could not save countdown settings. Previous settings restored. Please try again.'),
    rollback:t('倒数日恢复失败，请重新启用组件','Could not restore the countdown. Enable it again.'),
  }[state.countdownError]||t('倒数日配置读取失败，当前使用默认设置；尚未保存','Could not load countdown settings. Using defaults; not yet saved.');
  if(state.countdownLoadStatus==='recovered')return t('已从备份恢复倒数日配置，尚未保存到主配置','Countdown settings restored from backup; not yet saved to the main configuration.');
  if(state.countdownMaterialStatus==='transparent-fallback')return t('当前使用兼容材质','Using a compatible material.');
  return '';
}
export function countdownNotice(state,{previousStatus,hasInlineStatus=false}={}){
  if(hasInlineStatus)return null;
  if(['error','unavailable','recovered'].includes(state.countdownStatus))return countdownStatus(state);
  if(state.countdownStatus==='saved'&&previousStatus==='saving')return t('倒数日设置已应用并保存','Countdown settings applied and saved');
  return null;
}
const custom=p=>p.preset==='custom';
const lunarMonthNames=['正月','二月','三月','四月','五月','六月','七月','八月','九月','十月','冬月','腊月'];
const lunarDayNames=['初一','初二','初三','初四','初五','初六','初七','初八','初九','初十',
  '十一','十二','十三','十四','十五','十六','十七','十八','十九','二十',
  '廿一','廿二','廿三','廿四','廿五','廿六','廿七','廿八','廿九','三十'];
export const lunarDateLabel=(month,day)=>`${lunarMonthNames[(month||1)-1]||'正月'}${lunarDayNames[(day||1)-1]||'初一'}`;
export const lunarMonths=()=>lunarMonthNames.map((name,index)=>[String(index+1),name]);
export const lunarDays=()=>lunarDayNames.map((name,index)=>[String(index+1),name]);
export function countdownPage(state,tab='settings'){
  const description=t('在桌面倒数到一个日子，或者从一个日子起正数：节日、生日、纪念日、截止日。','Count down to a day on your desktop, or up from one: a holiday, a birthday, an anniversary, a deadline.');
  const disabled=state.countdownStatus==='saving',p=state.countdown;
  const defaultWidth=countdownDefaultWidth(p.style||'1');
  const body=tab==='settings'?
    settingsGroup(
      `<div class="setting-row"><label data-countdown-summary>${h(countdownSummary(p))}</label><div class="clock-position"><button type="button" class="settings-reset-button clock-position-button" data-action="countdown-edit" ${disabled?'disabled':''}><span class="settings-reset-button__label">${t('编辑标题和日期','Edit title and date')}</span></button></div></div>`+
      `<div class="setting-row"><label for="countdown-preset">${t('日子','Day')}</label>${settingsSelect('countdown-preset',t('日子','Day'),p.preset,countdownPresets(),disabled)}</div>`+
      `<div class="setting-row"><label>${t('农历','Lunar calendar')}</label>${toggle(!!p.lunar,t('按农历设置日子','Set the day by the lunar calendar'),'countdown-lunar',disabled)}</div>`+
      `<div class="setting-row"><label for="countdown-mode">${t('计数方式','Counting')}</label>${settingsSelect('countdown-mode',t('计数方式','Counting'),p.mode,modes(),disabled)}</div>`+
      `<div class="setting-row" data-countdown-custom${custom(p)&&!p.lunar?'':' hidden'}><label for="countdown-date">${t('日期','Date')}</label><input id="countdown-date" class="settings-date" type="date" data-countdown-date min="1970-01-02" max="9999-12-31" value="${h(countdownDateValue(p.date))}" ${disabled?'disabled':''}></div>`+
      `<div class="setting-row" data-countdown-lunar-month${custom(p)&&p.lunar?'':' hidden'}><label for="countdown-lunar-month">${t('农历月份','Lunar month')}</label>${settingsSelect('countdown-lunar-month',t('农历月份','Lunar month'),String(p.lunarMonth||1),lunarMonths(),disabled)}</div>`+
      `<div class="setting-row" data-countdown-lunar-day${custom(p)&&p.lunar?'':' hidden'}><label for="countdown-lunar-day">${t('农历日','Lunar day')}</label>${settingsSelect('countdown-lunar-day',t('农历日','Lunar day'),String(p.lunarDay||1),lunarDays(),disabled)}</div>`+
      `<div class="setting-row" data-countdown-yearly${custom(p)&&p.mode==='down'?'':' hidden'}><label>${p.lunar?t('每年重复（农历固定）','Repeat every year (lunar)'):t('每年重复','Repeat every year')}</label>${toggle(p.lunar?true:p.yearly,p.lunar?t('农历日期每年重复，不可关闭','Lunar dates repeat every year and cannot be turned off'):t('每年重复','Repeat every year'),'countdown-yearly',disabled||!!p.lunar)}</div>`,
      t('事件','Event'))+
    settingsGroup(
      `<div class="setting-row"><label for="countdown-style">${t('倒数日样式','Style')}</label>${settingsSelect('countdown-style',t('倒数日样式','Style'),p.style||'1',countdownStyles(),disabled)}</div>`+
      `<div class="setting-row">${settingsWidgetSize('countdown-size',p.width??defaultWidth,defaultWidth,disabled,'countdown')}</div>`+
      settingsColor('countdown-color',t('文字颜色','Text color'),p.color,disabled)+
      settingsColor('countdown-accent',t('强调色','Accent color'),p.accent,disabled)+
      `<div class="setting-row"><label for="countdown-material">${t('材质设置','Material')}</label>${settingsSelect('countdown-material',t('材质设置','Material'),p.material,materials(),disabled)}</div>`,
      t('外观','Appearance'))+
    glassSettingsSection('countdown')+
    settingsReset('countdown-reset',disabled):
    `<div class="settings-details"><h3>${t('功能说明','About this widget')}</h3><p>${h(description)}</p>
      <p>${t('默认倒数到下一个春节。「日子」里可以换成元旦、劳动节、端午、中秋、国庆、圣诞，这些节日每年自动换到下一次；选「自定义」后用自己的标题和日期。','It starts on the next Spring Festival. Day offers New Year’s Day, Labour Day, the Dragon Boat and Mid-Autumn festivals, National Day and Christmas, which move to their next date by themselves; Custom uses a title and date of your own.')}</p>
      <p>${t('「计数方式」选正数时从所选日期起累计天数，适合纪念日，显示为「已过去 N 天」。倒数时打开「每年重复」，生日、纪念日每年自动续上。','With Count up the days since the chosen date add up, which suits an anniversary; shown as the days since. With Count down, Repeat every year keeps a birthday or anniversary coming round.')}</p>
      <p>${t('样式一是长条，样式二、三是方形。文字默认白色，可调；样式三的天数用强调色，默认也是白色，可以单独改。想同时看几个日子，在组件上右键「新建倒数日」，每个都能单独设置。','Style 1 is a strip, styles 2 and 3 squares. Text is white by default and can be changed; style 3 shows the days in the accent colour, also white by default, which can be set on its own. For several days at once, right-click the widget and choose New countdown; each has its own settings.')}</p>
    </div>`;
  return settingsFrame({title:t('倒数日','Countdown'),description,tab,body,status:countdownStatus(state),error:state.countdownStatus==='error',scope:'countdown'});
}
export function syncCountdownControls(root,state){
  const disabled=state.countdownStatus==='saving',p=state.countdown;
  root.querySelectorAll('[data-action="countdown-toggle"]').forEach(button=>{
    button.classList.toggle('checked',p.enabled);button.setAttribute('aria-checked',String(p.enabled));button.disabled=disabled;
  });
  root.querySelectorAll('[data-action="countdown-lunar"]').forEach(button=>{
    button.classList.toggle('checked',!!p.lunar);button.setAttribute('aria-checked',String(!!p.lunar));button.disabled=disabled;
  });
  root.querySelectorAll('[data-action="countdown-yearly"]').forEach(button=>{
    const on=p.lunar?true:p.yearly;
    button.classList.toggle('checked',on);button.setAttribute('aria-checked',String(on));button.disabled=disabled||!!p.lunar;
  });
  const summary=root.querySelector('[data-countdown-summary]');if(summary)summary.textContent=countdownSummary(p);
  const edit=root.querySelector('[data-action="countdown-edit"]');if(edit)edit.disabled=disabled;
  const customRow=root.querySelector('[data-countdown-custom]');if(customRow)customRow.hidden=!(custom(p)&&!p.lunar);
  const lunarMonthRow=root.querySelector('[data-countdown-lunar-month]');if(lunarMonthRow)lunarMonthRow.hidden=!(custom(p)&&p.lunar);
  const lunarDayRow=root.querySelector('[data-countdown-lunar-day]');if(lunarDayRow)lunarDayRow.hidden=!(custom(p)&&p.lunar);
  const yearlyRow=root.querySelector('[data-countdown-yearly]');if(yearlyRow)yearlyRow.hidden=!(custom(p)&&p.mode==='down');
  const date=root.querySelector('[data-countdown-date]');
  if(date){date.disabled=disabled;if(date.ownerDocument.activeElement!==date)date.value=countdownDateValue(p.date);}
  syncSettingsSelect(root,'countdown-preset',p.preset,countdownPresets(),disabled);
  syncSettingsSelect(root,'countdown-mode',p.mode,modes(),disabled);
  syncSettingsSelect(root,'countdown-lunar-month',String(p.lunarMonth||1),lunarMonths(),disabled);
  syncSettingsSelect(root,'countdown-lunar-day',String(p.lunarDay||1),lunarDays(),disabled);
  syncSettingsSelect(root,'countdown-style',p.style||'1',countdownStyles(),disabled);
  const defaultWidth=countdownDefaultWidth(p.style||'1');
  syncWidgetSize(root,'countdown-size',p.width??defaultWidth,defaultWidth,disabled);
  syncSettingsSelect(root,'countdown-material',p.material,materials(),disabled);
  syncSettingsColor(root,'countdown-color',p.color,disabled);
  syncSettingsColor(root,'countdown-accent',p.accent,disabled);
  const reset=root.querySelector('[data-action="countdown-reset"]');if(reset)reset.disabled=disabled;
  const status=root.querySelector('[data-settings-scope="countdown"] .status');
  if(status){status.textContent=countdownStatus(state);status.hidden=!status.textContent;
    status.setAttribute('role',state.countdownStatus==='error'?'alert':'status');status.classList.toggle('error',state.countdownStatus==='error');}
}
