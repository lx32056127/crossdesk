const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const path = require('node:path');
const ts = require(process.argv[2]), root = process.argv[3];
const commands = [], events = [], toasts = [], timers = new Map(), intervals = new Map(); let timerId = 0, time = 100;
let preferences = new Map(), secrets = new Map(), records = new Map(), saves = [], platforms = [];
class Store {
  constructor(){this.directory='/private/mobile';}
  flag(k,f=false){return preferences.get(k)??f;} number(k,f){return preferences.get(k)??f;} text(k,f=''){return preferences.get(k)??f;}
  put(k,v){preferences.set(k,v);} static scope(s,p){return `${s.trim().toLowerCase().replace(/\.$/,'')}:${p}`;}
  async secret(k){return secrets.get(k)??'';} async saveSecret(k,v){secrets.set(k,v);} async removeSecret(k){secrets.delete(k);}
  async trustKey(){return 'fixture-device-key';}
  recent(s){return records.get(s)??[];} clearPreviews(){this.cleared=true;}
  setSessionPreferences(s,id,value){this.recent(s).find(d=>d.id===id).sessionPreferences=value;}
  async saveRecent(s,d,p){saves.push({scope:s,device:{...d},password:p});records.set(s,[d]);if(d.remember)secrets.set(`password:${s}:${d.id}`,p);}
  metadata(s,id,n,p){for(const d of this.recent(s))if(d.id===id){d.name=n;d.platform=p;}}
  async delete(s,id){records.set(s,this.recent(s).filter(d=>d.id!==id));secrets.delete(`password:${s}:${id}`);}
  async savePreview(){this.previewSaved=true;} discardRaw(){} discardOutgoing(){}
}
class Platform {
  constructor(c,end,release,feedback){this.context=c;this.end=end;this.release=release;platforms.push(this);this.choosing=false;this.pipActive=false;}
  resume(){} async connected(){this.active=true;} async background(){this.release();}
  disconnect(){this.active=false;} dispose(){this.disconnect();} setMuted(){} cancelRequests(){} orientation(){} videoSize(){} async surface(){}
  async version(){this.versionCalls=(this.versionCalls??0)+1;return undefined;}
  async choose(){return undefined;} save(){} openLink(){}
}
const modules={};
function load(name){
  if(modules[name])return modules[name];const exports={}; modules[name]=exports;
  vm.runInNewContext(ts.transpileModule(fs.readFileSync(path.join(root,name+'.ets'),'utf8'),{
    compilerOptions:{module:ts.ModuleKind.CommonJS,target:ts.ScriptTarget.ES2020,experimentalDecorators:true}
  }).outputText,{exports,console,Observed:c=>c,Date,Map,Set,Number,Math,JSON,Uint8Array,ArrayBuffer,
    setTimeout:fn=>{timers.set(++timerId,fn);return timerId;},clearTimeout:id=>timers.delete(id),
    setInterval:fn=>{intervals.set(++timerId,fn);return timerId;},clearInterval:id=>intervals.delete(id),
    require:name=>{
      if(name==='libcrossdesk.so')return {__esModule:true,default:{mobileCommand:s=>commands.push(JSON.parse(s)),
        mobilePoll:()=>JSON.stringify(events.splice(0)),mobileCursorRgba:(s,c,id)=>new Uint32Array([s,c,id]).buffer}};
      if(name==='@kit.AbilityKit')return {bundleManager:{BundleFlag:{GET_BUNDLE_INFO_DEFAULT:0},getBundleInfoForSelfSync:()=>({versionName:'1.6.1'})}};
      if(name==='@kit.ArkUI')return {display:{getDefaultDisplaySync:()=>({width:1080,height:2400})},promptAction:{showToast({message}){toasts.push(message);}}};
      if(name==='@kit.ArkTS')return {util:{TextDecoder:{create:()=>({decodeWithStream:()=> 'Privacy policy'})},TextEncoder:class{encodeInto(s){return Buffer.from(s);}}}};
      if(name==='@kit.BasicServicesKit')return {systemDateTime:{TimeType:{STARTUP:0},getUptime:()=>time},pasteboard:{}};
      if(name==='./MobileStore')return {MobileStore:Store};
      if(name==='./MobilePlatform')return {MobilePlatform:Platform,MobileLifecycle:{}};
      if(name.startsWith('./'))return load(name.slice(2));throw Error(name);
    }});return exports;
}
const {MobileController}=load('MobileController');
const {MouseMode}=load('ControllerModels');
const context={cacheDir:'/private/cache',filesDir:'/private',resourceManager:{getRawFileContentSync:()=>new Uint8Array([1])}};
const flush=async()=>{for(let i=0;i<8;i++)await Promise.resolve();};
function feed(c,event){events.push({session:c.session,...event});c.poll();}
(async()=>{
  const c=new MobileController(context);await flush();assert.equal(commands.length,0);assert.equal(platforms[0].versionCalls,undefined);
  assert.equal(c.state.mouseMode,MouseMode.Smart);
  preferences.set('gameMode',true);c.selectProfile('');assert.equal(c.state.mouseMode,MouseMode.Game);
  preferences.set('mouseMode',MouseMode.Local);c.selectProfile('');assert.equal(c.state.mouseMode,MouseMode.Local);
  preferences.set('mouseMode',9);c.selectProfile('');assert.equal(c.state.mouseMode,MouseMode.Smart);
  preferences.delete('mouseMode');preferences.delete('gameMode');c.selectProfile('');
  assert.equal(c.state.modal,'consent');await c.consent();await flush();
  assert(commands.some(c=>c.op==='start'));const start=commands.find(c=>c.op==='start');assert.equal(start.identity,'');
  feed(c,{type:'identity',identity:'123456789@secret'});await flush();
  assert.equal(secrets.get('identity:api.crossdesk.cn:9099'),'123456789@secret');
  feed(c,{type:'identity',identity:'123456789'});await flush();
  assert.equal(secrets.get('identity:api.crossdesk.cn:9099'),'123456789@secret'); // Public reconnect report cannot erase the password.
  feed(c,{type:'signal',status:1,controller:false,generation:1,id:'123456789'});
  assert.equal(c.state.signal,1);assert(commands.some(c=>c.op==='signal'&&c.message.type==='announcements_list'));
  await c.requestConnection('987654321');assert.equal(c.state.modal,'password');c.state.remember=true;c.begin('correct');
  const connect=commands.filter(c=>c.op==='connect').at(-1);assert.equal(connect.password,'correct');assert.equal(c.state.password,'');
  feed(c,{type:'data',connection:connect.connection,message:{type:3,host_info:{host_name:'Early desktop',platform:'windows',app_version:'1.6.1',supports_video_settings:true,displays:[{name:'Early display'}]}}});
  assert.equal(c.state.displays.length,1);assert(!commands.some(c=>c.op==='videoSettings'));
  assert.equal(c.state.mouseMode,MouseMode.Smart);
  const cursor={seq:1,display_id:0,position_update:true,position_valid:true,x:.75,y:.6,shape:3,visible:true,
    render_mode:1,age:0,positionAge:0,bitmap_id:0,visual_offset_x:0,visual_offset_y:0};
  const feedback={type:'cursor',connection:connect.connection,displayId:0,cursor};
  let redraws=0;c.cursorChanged=()=>redraws++;
  feed(c,feedback);assert.equal(redraws,0); // Early host metadata is allowed, cursor feedback is not.
  feed(c,{type:'connection',connection:connect.connection,status:1});await flush();assert(c.state.ready);assert.equal(saves.length,1);assert.equal(saves[0].password,'correct');
  assert(commands.some(c=>c.op==='videoSettings'));assert.equal(saves[0].device.name,'Early desktop');
  assert.equal(c.state.audioVolume,100);assert(!c.state.muted);
  const beforeVolume=commands.length;
  c.setAudioVolume(37.2);c.setAudioVolume(37);c.setAudioVolume(NaN);
  assert.equal(commands.length,beforeVolume+1);
  assert.deepEqual(commands.at(-1),{op:'mute',connection:connect.connection,volume:37,muted:false});
  c.mute();assert(c.state.muted);assert.equal(c.state.audioVolume,37);
  platforms[0].onMute(false);assert(!c.state.muted);assert.equal(commands.at(-1).volume,37);
  c.setAudioVolume(-1);assert(c.state.muted);c.setAudioVolume(50);assert(!c.state.muted);
  assert.equal(commands.at(-1).volume,50);c.setAudioVolume(101);assert.equal(c.state.audioVolume,100);
  feed(c,{type:'connection',connection:connect.connection,status:1});await flush();assert.equal(saves.length,1);
  feed(c,{type:'data',connection:connect.connection,message:{type:3,host_info:{host_name:'Desktop',platform:'windows',app_version:'1.6.1',supports_video_settings:true,displays:[{name:'Display1'}]}}});
  assert(c.video.supported);assert(commands.some(c=>c.op==='videoSettings'));assert.equal(c.state.displays.length,1);
  c.updateVideo(1,60);const settings=commands.filter(c=>c.op==='videoSettings').at(-1);
  feed(c,{type:'data',connection:connect.connection,message:{type:12,video_settings:{quality:settings.quality,frame_rate:60,preference:settings.preference,request_id:settings.request,accepted:false}}});
  assert.equal(c.state.videoRate,30);assert(c.video.failed);
  feed(c,{...feedback,session:c.session-1});feed(c,{...feedback,connection:undefined});
  feed(c,{...feedback,connection:connect.connection+1});feed(c,{...feedback,displayId:1});
  feed(c,{type:'data',connection:connect.connection,message:{type:8,cursor_state:cursor}});
  assert.equal(redraws,0);
  feed(c,feedback);assert.equal(redraws,1);feed(c,feedback);assert.equal(redraws,1);
  assert.deepEqual([...new Uint32Array(c.cursorPixels(0xffffffff))],[c.session,connect.connection,0xffffffff]);
  c.setMouseMode(MouseMode.Remote);assert.equal(preferences.get('mouseMode'),MouseMode.Remote);
  c.pointer(.2,.4,0,0);assert.deepEqual(commands.at(-1),{op:'pointer',connection:connect.connection,x:.2,y:.4,flag:0,scroll:0});
  assert.equal(c.cursor.target(c.state.activeMouseMode,time,false).x,.75);
  time+=1499;c.poll();assert.equal(c.state.activeMouseMode,MouseMode.Remote);
  time++;c.poll();assert.equal(c.state.activeMouseMode,MouseMode.Local);
  assert.equal(toasts.at(-1),'已切换到主控鼠标');const announcements=toasts.length;
  feed(c,feedback);assert.equal(toasts.length,announcements);assert.equal(c.state.activeMouseMode,MouseMode.Local);
  feed(c,{...feedback,cursor:{...cursor,seq:2,position_update:false}});assert.equal(c.state.activeMouseMode,MouseMode.Local);
  feed(c,{...feedback,cursor:{...cursor,seq:3}});assert.equal(c.state.activeMouseMode,MouseMode.Remote);
  c.setMouseMode(MouseMode.Game);assert.equal(c.state.activeMouseMode,MouseMode.Local);
  const host=supports=>feed(c,{type:'data',connection:connect.connection,message:{type:3,host_info:{
    host_name:'Desktop',platform:'windows',app_version:'1.6.1',supports_relative_mouse:supports,
    supports_video_settings:true,displays:[{name:'One'},{name:'Two'}]}}});
  host(true);c.setMouseMode(MouseMode.Game);c.gameInput(2,5,-3,0);
  assert.equal(commands.at(-1).op,'gameInput');assert.equal(commands.at(-1).flag,2);
  c.pointer(.5,.5,0,0);assert.equal(commands.at(-1).op,'gameInput');
  c.unlockMouse();assert.equal(commands.at(-1).op,'release');assert.equal(c.state.activeMouseMode,MouseMode.Local);
  c.setMouseMode(MouseMode.Game);c.gameInput(3,1,0,-1);host(false);
  assert.equal(c.state.activeMouseMode,MouseMode.Local);assert.equal(commands.at(-1).op,'release');
  c.gameInput(2,2,3,0);assert.equal(commands.at(-1).op,'release');
  c.setMouseMode(MouseMode.Smart);c.setDevicePreferencesEnabled(true);
  c.store.setSessionPreferences(c.scope(),'987654321',{gameMode:true});c.selectProfile('987654321');
  assert.equal(c.state.mouseMode,MouseMode.Game);assert.equal(c.state.activeMouseMode,MouseMode.Local);
  c.setMouseMode(MouseMode.Remote);
  assert.equal(preferences.get('mouseMode'),MouseMode.Smart);
  assert.equal(c.store.recent(c.scope())[0].sessionPreferences.mouseMode,MouseMode.Remote);
  c.selectDisplay(1);assert.equal(c.cursor.target(MouseMode.Remote,time,false),undefined);
  feed(c,{...feedback,cursor:{...cursor,seq:4}});assert.equal(c.cursor.target(MouseMode.Remote,time,false),undefined);
  const nextDisplay={...feedback,displayId:1,cursor:{...cursor,display_id:1,seq:5}};
  feed(c,nextDisplay);assert.equal(c.cursor.target(MouseMode.Remote,time,false).x,.75);
  // The event envelope belongs to display 1, but the reported position left for display 0.
  // Native strips foreign pixels/geometry and can deliver a subsequent local shape in the same poll.
  const departure={...nextDisplay,cursor:{...cursor,seq:7,visible:false,shape:0,render_mode:0,x:0,y:0,age:40,positionAge:40}};
  const shape={...nextDisplay,cursor:{...nextDisplay.cursor,seq:8,position_update:false,shape:7}};
  time+=1470;
  feed(c,{...departure,displayId:0}); // A stale envelope after a display switch is still ignored.
  feed(c,{...departure,cursor:{...departure.cursor,position_update:false}});
  assert.equal(c.cursor.target(MouseMode.Remote,time,false).x,.75);
  const beforeDeparture=redraws, beforeToasts=toasts.length;
  events.push({session:c.session,...departure});feed(c,shape);
  assert.equal(redraws,beforeDeparture+2);assert(c.cursor.onOtherDisplay(time));
  feed(c,{...nextDisplay,cursor:{...nextDisplay.cursor,seq:6}});
  assert.equal(c.cursor.target(MouseMode.Remote,time,false),undefined);
  time+=1459;c.poll();assert.equal(c.state.activeMouseMode,MouseMode.Remote);assert.equal(toasts.length,beforeToasts);
  time++;c.poll();assert.equal(c.state.activeMouseMode,MouseMode.Local);assert.equal(toasts.length,beforeToasts+1);
  feed(c,{...departure,cursor:{...departure.cursor,seq:9}});
  assert.equal(c.state.activeMouseMode,MouseMode.Remote);assert(c.cursor.onOtherDisplay(time));
  feed(c,{...nextDisplay,cursor:{...nextDisplay.cursor,seq:10}});
  assert(!c.cursor.onOtherDisplay(time));assert.equal(c.cursor.target(MouseMode.Remote,time,false).x,.75);
  assert(!c.viewOnly);c.platform.pipActive=true;assert(c.viewOnly);c.platform.pipActive=false;
  console.log('PASS: dedicated cursor events, departure ordering/expiry, live fallback/recovery, game release and per-device mode');
  c.background();await flush();assert(c.state.ready);assert(c.viewOnly);assert(!commands.slice(-2).some(c=>c.op==='disconnect'));assert(commands.some(c=>c.op==='release'));
  feed(c,nextDisplay);assert.equal(c.cursor.target(MouseMode.Remote,time,false),undefined);
  c.resume();await flush();c.end('');assert.equal(c.state.mouseMode,MouseMode.Smart);
  await c.requestConnection('987654321');assert.equal(c.state.mouseMode,MouseMode.Remote);
  assert.equal(c.state.modal,'connecting'); // Encrypted remembered password, no prompt.
  const second=commands.filter(c=>c.op==='connect').at(-1);
  feed(c,{type:'connection',connection:connect.connection,status:1});assert(!c.state.ready); // Superseded session.
  feed(c,{type:'connection',connection:second.connection,status:6});assert.equal(c.state.modal,'password');assert.match(c.state.notice,/密码错误/);
  const previousSession=c.session;c.saveSettings('private.example','9443');await flush();
  assert.equal(c.scope(),'private.example:9443');assert.equal(c.state.recent.length,0);
  feed(c,{session:previousSession,type:'identity',identity:'000000000@stale'});assert.notEqual(c.state.identity,'000000000');
  c.setPreviews(true);assert(c.state.previews);c.revoke();await flush();assert(!c.state.consent);assert(c.store.cleared);
  const calls=platforms[0].versionCalls;c.resume();await c.checkLocal(true);assert.equal(platforms[0].versionCalls,calls);
  c.destroy();assert.equal(intervals.size,0);
  console.log('PASS: consent-before-network, encrypted identity/password use, duplicate/stale callbacks, controller-only lifecycle, ACK rollback, background retention, server isolation and revocation');
})().catch(e=>{console.error(e);process.exitCode=1;});
