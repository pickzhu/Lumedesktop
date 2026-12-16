// Synology Audio Station account: login form state, and the catalog the shell
// reports back. The music library renders the songs; this module owns the account.
const exact=(value,keys)=>value && typeof value==='object' && !Array.isArray(value) &&
  Object.keys(value).length===keys.length && keys.every(key=>Object.hasOwn(value,key));
const integer=(value,min,max)=>Number.isSafeInteger(value)&&value>=min&&value<=max;
const text=(value,max)=>typeof value==='string'&&value.length<=max&&!/[\u0000-\u001f\u007f]/.test(value);
const line=(value,max)=>typeof value==='string'&&value.length<=max&&!/[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f]/.test(value);
const STATUSES=['signed-out','loading','signed-in','error'];

export function validMusicNasCommand(action,fields) {
  if(action==='snapshot'||action==='refresh'||action==='logout')return exact(fields,[]);
  if(action==='login')return exact(fields,['server','user','password'])&&
    text(fields.server,128)&&fields.server.trim().length>0&&
    text(fields.user,128)&&fields.user.length>0&&
    text(fields.password,256)&&fields.password.length>0;
  return false;
}

export function validMusicNasMessage(message) {
  return exact(message,['version','scope','type','status','server','user','tracks','error','revision']) &&
    message.version===1&&message.scope==='musicNas'&&message.type==='music-nas-state'&&
    STATUSES.includes(message.status)&&line(message.server,128)&&line(message.user,128)&&
    integer(message.tracks,0,100000)&&text(message.error,128)&&
    integer(message.revision,0,Number.MAX_SAFE_INTEGER);
}

export function musicNasError(reason) {
  return {'invalid-server':'服务器地址不可用，请填局域网 IP 和端口，例如 192.168.3.8:8000',
    'invalid-account':'请填写群晖用户名','invalid-password':'请填写群晖密码',
    account:'账号或密码不正确','permission':'该账号没有使用 Audio Station 的权限',
    otp:'该账号开启了两步验证，请先在群晖里为它关闭或改用专用账号',
    blocked:'登录失败次数过多，群晖已暂时封锁该 IP，请稍后再试',
    'login-failed':'登录群晖失败，请检查地址、账号和密码',
    'list-failed':'读取 Audio Station 曲库失败','sign-in-failed':'群晖登录已失效，请重新登录',
    'no-account':'还没有登录群晖'}[reason]||reason||'群晖 NAS 操作失败';
}

export function createMusicNas({send,onChange,onError,onSync}={}) {
  let state={status:'signed-out',server:'',user:'',tracks:0,error:'',revision:0,pending:false};
  let revision=-1,disposed=false;
  const listeners=new Set();
  const emit=()=>{onChange?.({...state});for(const listener of listeners)listener({...state});};
  function post(action,fields={}) {
    if(disposed||!validMusicNasCommand(action,fields))return false;
    state={...state,pending:true,error:''};emit();
    try {if(send?.(action,fields)===true)return true;}catch{}
    state={...state,pending:false,error:'unavailable'};emit();onError?.('群晖 NAS 操作失败，请重试');return false;
  }
  return {
    get state(){return {...state};},
    subscribe(listener){listeners.add(listener);return ()=>listeners.delete(listener);},
    load:()=>post('snapshot'),
    refresh:()=>post('refresh'),
    login:({server,user,password}={})=>post('login',{server:String(server||'').trim(),user:String(user||''),password:String(password||'')}),
    logout:()=>post('logout'),
    receive(message) {
      if(disposed||!validMusicNasMessage(message)||message.revision<=revision)return false;
      revision=message.revision;
      const previous=state.status;
      state={status:message.status,server:message.server,user:message.user,tracks:message.tracks,
        error:message.error,revision:message.revision,pending:message.status==='loading'};
      emit();
      if(message.status==='error')onError?.(musicNasError(message.error));
      if(message.status==='signed-in'&&previous==='loading')onSync?.(message);
      return true;
    },
    dispose(){if(disposed)return;disposed=true;},
  };
}
