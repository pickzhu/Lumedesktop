const exact=(value,keys)=>value && typeof value==='object' && !Array.isArray(value) &&
  Object.keys(value).length===keys.length && keys.every(key=>Object.hasOwn(value,key));
const integer=(value,min,max)=>Number.isSafeInteger(value)&&value>=min&&value<=max;
const text=(value,max)=>typeof value==='string'&&value.length<=max&&!/[\u0000-\u001f\u007f]/.test(value);
const displayText=value=>typeof value==='string'&&value.length<=512&&new TextEncoder().encode(value).length<=512&&
  !/[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f]/.test(value);
const id=value=>text(value,96)&&/^local-\d+$/.test(value);
const artwork=value=>{
  if(value==='')return true;
  const match=typeof value==='string'&&value.match(/^http:\/\/127\.0\.0\.1:([1-9]\d{0,4})\/[a-f0-9]{64}\/media\.png$/);
  return !!match&&Number(match[1])<=65535;
};

export function validMusicLibraryCommand(action,fields) {
  if(action==='snapshot')return exact(fields,[]);
  // Availability-only recheck: a drive or share mounted after startup becomes usable.
  if(action==='revalidate')return exact(fields,[]);
  // account narrows the page to one music account: '' (all), 'local' or 'nas'.
  if(action==='page')return exact(fields,['offset','limit'])&&integer(fields.offset,0,4096)&&integer(fields.limit,1,100)||
    exact(fields,['offset','limit','account'])&&['local','nas'].includes(fields.account)&&
      integer(fields.offset,0,4096)&&integer(fields.limit,1,100);
  if(action==='visibility')return exact(fields,['visible'])&&typeof fields.visible==='boolean';
  return ['play','enqueue','insertNext','remove'].includes(action)&&exact(fields,['id'])&&id(fields.id);
}
export function validMusicLibraryMessage(message) {
  if (!message || typeof message !== 'object' || Array.isArray(message)) return false;
  // The page reports which account it belongs to so the page can cache one
  // account without guessing from an earlier request.
  const scoped = Object.hasOwn(message, 'account');
  if (scoped && !['', 'local', 'nas'].includes(message.account)) return false;
  const keys = ['version','type','revision','loaded','error','total','offset','limit','tracks'].concat(scoped ? ['account'] : []);
  return exact(message,keys) &&
    message.version===1&&message.type==='music-library-state'&&integer(message.revision,0,Number.MAX_SAFE_INTEGER)&&
    typeof message.loaded==='boolean'&&text(message.error,128)&&integer(message.total,0,4096)&&
    integer(message.offset,0,4096)&&integer(message.limit,1,100)&&Array.isArray(message.tracks)&&
    message.tracks.length<=message.limit&&new Set(message.tracks.map(track=>track.id)).size===message.tracks.length&&
    message.tracks.every(track=>exact(track,['id','title','artist','album','source','artwork','duration','available','error'])&&
      id(track.id)&&['title','artist','album'].every(key=>displayText(track[key]))&&track.source===''&&artwork(track.artwork)&&
      Number.isFinite(track.duration)&&track.duration>=0&&track.duration<=1e9&&
      typeof track.available==='boolean'&&text(track.error,128));
}
export function validMusicImportMessage(message) {
  return exact(message,['version','type','revision','added','updated','unchanged','skipped','reason','error']) &&
    message.version===1&&message.type==='music-library-import'&&
    integer(message.revision,0,Number.MAX_SAFE_INTEGER)&&integer(message.added,0,4096)&&
    integer(message.updated,0,4096)&&integer(message.unchanged,0,4096)&&integer(message.skipped,0,4096)&&
    text(message.reason,64)&&text(message.error,128);
}
export function createMusicLibrary({send,onChange,onError,onImport}={}) {
  // account: the source this page belongs to ('' all, 'local' imports, 'nas' a
  // network account). Replies carry it back so one account's page is never
  // mistaken for another's.
  let state={tracks:[],total:0,offset:0,limit:100,loaded:false,error:'',pending:false,account:''};
  let revision=-1,visible=false,disposed=false;
  const emit=()=>onChange?.({...state,tracks:[...state.tracks]});
  function post(action,fields={}) {
    if(disposed||!validMusicLibraryCommand(action,fields))return false;
    // A background recheck must not blank the list with a loading state.
    if(action!=='visibility'&&action!=='revalidate'){state={...state,pending:true,error:''};emit();}
    try {if(send?.(action,fields)===true)return true;}catch{}
    state={...state,pending:false,error:'unavailable'};emit();onError?.(state.error);return false;
  }
  return {
    get state(){return {...state,tracks:[...state.tracks]};},
    load:()=>post('snapshot'),
    // Ask the host to re-inspect local files; replies as a normal page state.
    revalidate:()=>post('revalidate'),
    page:(offset,account='')=>{
      state={...state,account};
      const sent=post('page',account?{offset,limit:100,account}:{offset,limit:100});
      if(!sent)emit();
      return sent;
    },
    play:id=>post('play',{id}),
    enqueue:(id,next=false)=>post(next?'insertNext':'enqueue',{id}),
    remove:id=>post('remove',{id}),
    setVisible(value) {
      if(disposed||visible===(value===true))return;
      visible=value===true;
      // Leaving the covers in place: the host keeps the artwork leases alive while
      // the page is merely hidden, and rebuilding them is what made them flash.
      post('visibility',{visible});
      if(!visible){state={...state,pending:false};emit();}
    },
    releasePageData() {
      if(disposed)return;
      if(visible)this.setVisible(false);
      if(!state.loaded&&!state.tracks.length&&!state.total&&!state.error&&!state.pending)return;
      state={...state,tracks:[],total:0,offset:0,loaded:false,error:'',pending:false};
      emit();
    },
    receive(message) {
      if(disposed)return false;
      if(validMusicImportMessage(message)) {
        onImport?.({added:message.added,updated:message.updated,unchanged:message.unchanged,
          skipped:message.skipped,reason:message.reason,error:message.error});
        return true;
      }
      if(!validMusicLibraryMessage(message)||message.revision<=revision)return false;
      revision=message.revision;
      const {tracks,total,offset,limit,loaded,error}=message;
      state={tracks,total,offset,limit,loaded,error,pending:false,
        account:Object.hasOwn(message,'account')?message.account:state.account};emit();
      if(error)onError?.(error);
      return true;
    },
    dispose(){if(disposed)return;this.setVisible(false);disposed=true;state={...state,tracks:[]};},
  };
}
