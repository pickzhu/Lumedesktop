const exact = (value, keys) => value !== null && typeof value === "object" &&
  !Array.isArray(value) && keys.length === Object.keys(value).length &&
  keys.every((key) => Object.hasOwn(value, key));
const integer = (value) => Number.isSafeInteger(value) && value >= 0;
const text = (value, max) => typeof value === "string" && value.length <= max &&
  !/[\u0000-\u001f\u007f-\u009f]/u.test(value) &&
  ![...value].some((character) => /^[\ud800-\udfff]$/u.test(character));
const errorCode = (value) => typeof value === "string" && /^[a-z0-9-]{0,64}$/.test(value);
const performanceSettingsKeys = ["fullscreenBehavior", "focusBehavior", "batteryBehavior",
  "powerSaverBehavior", "remoteDesktopBehavior", "restartAfterLockScreen", "displayPausePolicy", "algorithm"];
const validPerformanceSettings = (value) => exact(value, performanceSettingsKeys) &&
  ["fullscreenBehavior", "focusBehavior", "batteryBehavior", "powerSaverBehavior", "remoteDesktopBehavior"]
    .every((key) => ["pause", "ignore"].includes(value[key])) &&
  typeof value.restartAfterLockScreen === "boolean" &&
  ["per-display", "all"].includes(value.displayPausePolicy) &&
  ["foreground", "all", "grid"].includes(value.algorithm);

export function validAccountName(value) {
  return text(value, 64) && [...value.trim()].length >= 2 && [...value].length <= 32;
}

export function validAccountCommand(action, fields) {
  if (action === "updateName")
    return exact(fields, ["value"]) && validAccountName(fields.value);
  return ["snapshot", "retryRestore", "login", "cancelLogin", "logout", "refresh", "chooseAvatar"].includes(action) &&
    exact(fields, []);
}

export function validApplicationSettingsCommand(action, fields) {
  if (action === "performanceSettings")
    return exact(fields, ["value"]) && validPerformanceSettings(fields.value);
  if (action==="removeGame") return exact(fields,["value"]) && integer(fields.value) && fields.value<16;
  if (["interfaceScale","previewInterfaceScale"].includes(action))
    return exact(fields,["value"]) && Number.isInteger(fields.value) && fields.value>=50 && fields.value<=75;
  if (action === "language")
    return exact(fields, ["value"]) && ["zh-CN", "zh-TW", "en"].includes(fields.value);
  if (action === "uiTheme")
    return exact(fields, ["value"]) && ["dark-violet", "light-blue"].includes(fields.value);
  if (action === "updateReminders")
    return exact(fields, ["value"]) && typeof fields.value === "boolean";
  if (action === "logLevel")
    return exact(fields, ["value"]) && ["off", "error", "warn", "info", "debug"].includes(fields.value);
  if (action === "autostart")
    return exact(fields, ["value"]) && typeof fields.value === "boolean";
  return ["snapshot", "checkUpdate", "downloadUpdate", "installUpdate",
    "chooseWallpaperDirectory", "chooseDataDirectory", "chooseGame"].includes(action) && exact(fields, []);
}

function validAvatar(value) {
  return typeof value === "string" && (value === "" ||
    (value.length <= 2_796_244 &&
      /^data:image\/(?:png|jpeg|webp);base64,[A-Za-z0-9+/]+={0,2}$/.test(value)));
}

export function validAccountState(message) {
  if (!exact(message, ["version", "type", "revision", "status", "busy", "error", "profile"]) ||
    message.version !== 1 || message.type !== "account-state" || !integer(message.revision) ||
    !["signed-out", "restoring", "authorizing", "signed-in"].includes(message.status) ||
    typeof message.busy !== "boolean" || !errorCode(message.error)) return false;
  if (message.status !== "signed-in") return message.profile === null;
  const p = message.profile;
  return exact(p, ["id", "displayName", "avatarUrl", "vip", "vipExpiresAt"]) &&
    text(p.id, 512) && p.id.length > 0 && text(p.displayName, 256) &&
    validAvatar(p.avatarUrl) && typeof p.vip === "boolean" && text(p.vipExpiresAt, 64);
}

export function validApplicationSettingsState(message) {
  const base = ["version", "type", "revision", "language", "performanceSettings", "autostart", "busy",
    "error", "update"];
  const hasTheme = Object.hasOwn(message || {}, "uiTheme");
  if (Object.hasOwn(message||{},"gamePrograms")) {
    if (!Array.isArray(message.gamePrograms)||message.gamePrograms.length>16||!message.gamePrograms.every(p=>text(p,2048)&&p.length>0))return false;
    base.push("gamePrograms");
  }
  const settingsKeys=Object.hasOwn(message||{},"updateReminders")?[...base,"updateReminders"]:base;
  const withPaths = [...settingsKeys, "dataDirectory", "wallpaperDirectory"];
  for (const key of ["pendingDataDirectory", "dataDirectoryError"])
    if (Object.hasOwn(message||{},key)) withPaths.push(key);
  // Older states carry no paths; accept both shapes so a host upgrade cannot
  // lock the page out, but validate the paths whenever they are present.
  const withScale=Object.hasOwn(message||{},'interfaceScale');
  const keys=withScale?[...settingsKeys,'interfaceScale']:settingsKeys;
  const pathKeys=withScale?[...withPaths,'interfaceScale']:withPaths;
  const shapes=[settingsKeys,withPaths,keys,pathKeys];
  const themed=hasTheme?shapes.map(shape=>[...shape,"uiTheme"]):shapes;
  // 日志级别随版本新增：旧状态没有这个键，两种形状都接受，存在时再校验取值。
  const hasLogLevel=Object.hasOwn(message||{},"logLevel");
  const validShapes=[...themed,...themed.map(shape=>[...shape,"logLevel"])];
  if (!validShapes.some(shape=>exact(message,shape))) return false;
  if (hasLogLevel && !["off","error","warn","info","debug"].includes(message.logLevel)) return false;
  if (withScale && (!Number.isInteger(message.interfaceScale)||message.interfaceScale<50||message.interfaceScale>75))return false;
  for (const key of ["dataDirectory","wallpaperDirectory","pendingDataDirectory"])
    if (Object.hasOwn(message,key) && !text(message[key],32767)) return false;
  if (Object.hasOwn(message,"dataDirectoryError") && !errorCode(message.dataDirectoryError)) return false;
  if (hasTheme && !["dark-violet","light-blue"].includes(message.uiTheme)) return false;
  if (message.version !== 1 || message.type !== "app-settings-state" || !integer(message.revision) ||
    !["zh-CN", "zh-TW", "en"].includes(message.language) ||
    !validPerformanceSettings(message.performanceSettings) ||
    !["autostart", "busy"].every((key) => typeof message[key] === "boolean") ||
    (Object.hasOwn(message||{},"updateReminders")&&typeof message.updateReminders!=="boolean") ||
    !errorCode(message.error)) return false;
  const update = message.update;
  return exact(update, ["status", "version", "progress"]) &&
    ["idle", "checking", "current", "available", "incompatible", "downloading", "ready",
      "installing", "error"].includes(update.status) &&
    text(update.version, 64) && (update.version === "" || /^\d+(?:\.\d+){1,3}$/.test(update.version)) &&
    Number.isFinite(update.progress) && update.progress >= 0 && update.progress <= 100;
}

export function validUpdateNotice(message) {
  return exact(message, ["version","type","kind","updateVersion","error","manual"]) &&
    message.version === 1 && message.type === "app-update-notice" &&
    ["current","incompatible","disabled","error","available"].includes(message.kind) &&
    text(message.updateVersion,64) &&
    (message.kind === "error" ? message.updateVersion === "" : /^\d+(?:\.\d+){1,3}$/.test(message.updateVersion)) &&
    errorCode(message.error) && typeof message.manual === "boolean";
}
