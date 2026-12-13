const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const ts = require(process.argv[2]);
const root = process.argv[3];
let timers = new Map(), nextTimer = 0;
function load(name) {
  const exports = {};
  vm.runInNewContext(ts.transpileModule(fs.readFileSync(path.join(root, name + '.ets'), 'utf8'), {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 }
  }).outputText, { exports, console, setTimeout: fn => { timers.set(++nextTimer, fn); return nextTimer; },
    clearTimeout: id => timers.delete(id), Date, Map, Set, Number, Math, JSON,
    require: name => { if (name.startsWith('./')) return load(name.slice(2)); throw Error(name); } });
  return exports;
}
const models = load('ControllerModels');
const { RemoteViewport, MouseInput, TouchInput, MouseMode, RemoteCursor, CursorShape,
  VideoSettings, NetworkStatistics, RecentPresence, asciiKey } = models;
const viewport = new RemoteViewport(); viewport.fit(320, 200, 1920, 1080);
assert.equal(viewport.baseHeight, 180); assert.equal(viewport.top(), 10);
const before = viewport.x(100); viewport.zoom(2, 100, 100); assert.equal(viewport.x(100), before);
viewport.zoom(100, 160, 100); assert.equal(viewport.scale, 10);
viewport.pan(1e6, -1e6); assert.equal(viewport.offsetX, viewport.baseWidth * 4.5);
viewport.zoom(.00001, 160, 100); assert.equal(viewport.scale, 1); assert.equal(viewport.offsetX, 0);
assert(!viewport.contains(100, 0)); assert.equal(viewport.x(-100), 0);
const packets = [];
const mouse = new MouseInput((x, y, flag, wheel) => packets.push({ x, y, flag, wheel }));
const touch = new TouchInput(viewport, mouse);
function input(kind, points = []) { if (kind === 'down') touch.begin(); touch.touch(points.map(([x,y]) => ({x,y})), kind); }
input('down', [[100,100]]); input('move', [[120,100]]); input('up');
assert(packets.every(p => p.flag === 0)); // Relative movement never drags.
packets.length = 0; input('down', [[100,100]]); input('up'); assert.deepEqual(packets.map(p => p.flag), [1,2]);
packets.length = 0; input('down', [[100,100]]); touch.hold(); input('up'); assert.deepEqual(packets.map(p => p.flag), [3,4]);
touch.relative = false; packets.length = 0;
input('down', [[100,100]]); input('move', [[120,100]]); input('move', [[400,300]]); input('up');
assert.deepEqual(packets.map(p => p.flag), [0,1,0,0,2]); assert.equal(packets.at(-2).x, 1);
packets.length = 0;
input('down', [[100,100]]); input('down', [[100,100],[200,100]]); input('move', [[80,100],[220,100]]);
input('up', [[80,100]]); input('move', [[90,110]]); input('up');
assert(viewport.scale > 1); assert(packets.every(p => p.flag === 0));
viewport.reset(); packets.length = 0;
input('down', [[100,100]]); input('down', [[100,100],[200,100]]); input('move', [[100,125],[200,125]]); input('up');
assert.equal(packets.filter(p => p.flag === 7).length, 1);
mouse.button(true, true); const revision = mouse.revision;
packets.length = 0; input('down', [[100,100]]); input('move', [[110,100]]); input('up');
assert(mouse.left); assert(packets.every(p => p.flag === 0)); assert.equal(mouse.revision, revision);
mouse.button(false, true); mouse.drag(32,0,320,180); mouse.release();
assert.equal(packets.at(-2).flag, 2); assert.equal(packets.at(-1).flag, 4);
assert.equal(asciiKey('a'), 65); assert.equal(asciiKey('A'), 321); assert.equal(asciiKey('!'), 305); assert.equal(asciiKey('中'), 0);
const cursor = new RemoteCursor(), view = new RemoteViewport();
view.fit(600,400,1200,600); view.zoom(2,300,200); view.pan(30,-20);
const bitmap = {width:16,height:24,hotspot_x:4,hotspot_y:6,source_width:2400,source_height:1200};
const sample = {seq:0xffffffff,visible:true,shape:CursorShape.Text,render_mode:1,display_id:1,
  position_update:true,position_valid:true,x:.25,y:.5,visual_offset_x:.125,visual_offset_y:-.125,
  age:0,positionAge:0,bitmap_id:42,bitmap};
const target = (mode, now, held=false) => cursor.target(mode,now,held);
const draw = (at, now, ready=true) => cursor.draw(view,at,now,1200,600,ready);
// Only an authoritative position on another screen advances the watermark.
assert(!cursor.receive({...sample,position_update:false},0,100));
assert(!cursor.receive({...sample,position_valid:false},0,100));
assert(cursor.receive(sample,1,100));
assert(!cursor.receive(sample,1,110));
assert(cursor.receive({...sample,seq:0,x:.9,position_update:false,bitmap:undefined},1,120));
assert(!cursor.receive(sample,1,130));
assert(!cursor.receive({...sample,seq:0x80000000},1,130));
assert.equal(target(MouseMode.Local,130),undefined);
const remote = target(MouseMode.Remote,130,true);
assert.deepEqual({...remote},{x:.25,y:.5});
assert.deepEqual({...draw(remote,130)},{x:178,y:102,width:8,height:12,visible:true,shape:CursorShape.Text});
assert.equal(draw(remote,130,false).x,168); // Vector I-beam has a centered hotspot.
assert.equal(cursor.bitmap,bitmap);
assert(cursor.receive({...sample,seq:1,bitmap_id:43,bitmap:undefined,positionAge:40},1,140));
assert.equal(cursor.bitmap,undefined); // Never draw an old image for an unknown ID.
assert(cursor.receive({...sample,seq:2,bitmap_id:0,bitmap:undefined,position_update:false,shape:3},1,1550));
assert.equal(target(MouseMode.Remote,1599).x,.25);
assert(cursor.tick(1600)); assert.equal(target(MouseMode.Remote,1600),undefined);
assert.equal(draw(remote,1600).shape,CursorShape.Pointer); // Shape-only updates cannot renew the position.
assert(!cursor.receive({...sample,seq:3,render_mode:4},1,1800));
assert(cursor.tick(3050)); assert.equal(draw(remote,3050).shape,CursorShape.Arrow);
assert(!cursor.receive({...sample,seq:4,age:1500},1,3060));
assert(cursor.receive({...sample,seq:5,display_id:-1,bitmap:{...bitmap,source_width:0,source_height:0}},1,3100));
assert.equal(draw(remote,3100).width,16); // Older peers use decoded frame dimensions.
assert(cursor.receive({...sample,seq:6,position_valid:false},1,3110));
assert.equal(target(MouseMode.Remote,3110),undefined);
let seq=6;
for(const hidden of [{render_mode:2},{render_mode:3},{shape:CursorShape.None},{visible:false}]) {
  assert(cursor.receive({...sample,...hidden,seq:++seq},1,3120));
  assert(!draw(remote,3120).visible); assert(!draw(remote,3120,false).visible);
}
assert(cursor.tick(4620)); assert(draw(remote,4620).visible); assert.equal(cursor.bitmapId,0);
assert(cursor.receive({...sample,seq:++seq},1,4700));
cursor.input(.8,.2,4800);
assert.equal(target(MouseMode.Smart,4864),undefined); // Pre-move samples cannot snap back.
assert(cursor.receive({...sample,seq:++seq,x:.6},1,4810));
assert(cursor.receive({...sample,seq:++seq,x:.75},1,4830));
assert.equal(target(MouseMode.Remote,4830,true).x,.75);
assert.equal(target(MouseMode.Smart,4863),undefined); assert(cursor.tick(4864));
assert.equal(target(MouseMode.Smart,4864).x,.75);
mouse.gestureLeft(true); mouse.physicalButton(2,true); mouse.gestureLeft(false);
assert.equal(target(MouseMode.Smart,5000,mouse.dragging()),undefined);
mouse.physicalButton(2,false); assert(!mouse.dragging());
mouse.button(false,true); assert(mouse.dragging()); mouse.release();
cursor.input(.8,.2,5001); // Button up at the same position keeps the newest drag feedback.
assert.equal(target(MouseMode.Smart,5064),undefined); assert.equal(target(MouseMode.Smart,5065).x,.75);
const crossing = new RemoteCursor();
assert(crossing.receive({...sample,seq:0xfffffffe},1,100));
const elsewhere = {...sample,seq:0,display_id:2,x:.875,y:.75,shape:CursorShape.None,visible:false,
  visual_offset_x:-.2,bitmap_id:99,bitmap:{...bitmap,width:32},positionAge:20};
assert(!crossing.receive({...elsewhere,seq:0xfffffffd},1,110));
assert(!crossing.receive({...elsewhere,position_update:false},1,120));
assert(!crossing.receive({...elsewhere,position_valid:false},1,130));
assert.equal(crossing.target(MouseMode.Remote,140,false).x,.25);
assert(crossing.receive(elsewhere,1,200));
for (const mode of [MouseMode.Remote, MouseMode.Smart, MouseMode.Game])
  assert.equal(crossing.target(mode,200,false),undefined);
assert(crossing.onOtherDisplay(200));
assert.equal(crossing.bitmapId,42); assert.equal(crossing.bitmap,bitmap);
assert.deepEqual({...crossing.draw(view,remote,200,1200,600,true)},
  {x:178,y:102,width:8,height:12,visible:true,shape:CursorShape.Text});
assert(!crossing.receive(sample,1,210)); // Delayed 0xffffffff cannot restore the old display after wrap.
assert(!crossing.receive({...sample,seq:0},1,220));
assert(crossing.tick(1600)); assert.equal(crossing.bitmapId,0); // Departure did not refresh appearance.
assert(crossing.receive({...sample,seq:1,position_update:false},1,1620));
assert.equal(crossing.target(MouseMode.Remote,1679,false),undefined); assert(crossing.onOtherDisplay(1679));
assert(crossing.tick(1680)); assert(!crossing.onOtherDisplay(1680));
assert(crossing.receive({...elsewhere,seq:2},1,1690));
assert(crossing.receive({...sample,seq:3,display_id:-1},1,1700));
assert(!crossing.onOtherDisplay(1700)); assert.equal(crossing.target(MouseMode.Remote,1700,false).x,.25);
console.log('PASS: cursor wrap, cross-display invalidation, position age, bitmap reuse/hotspot transform, visibility and smart drag timing');

// Exercise the methods before the declarative builders with mock platform APIs.
const visibility = [], MouseAction = {Move:0,Press:1,Release:2}, TouchType = {Down:0,Move:1,Up:2,Cancel:3};
function component(file, image) {
  const source = fs.readFileSync(path.join(root, file + '.ets'), 'utf8')
    .split(/\n  (?:@Builder\b|build\(\))/)[0].replace('export struct', 'export class') + '\n}';
  const exports = {}, noop = () => {};
  vm.runInNewContext(ts.transpileModule(source, {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020, experimentalDecorators: true }
  }).outputText, { exports, Component: c => c, State: noop, ObjectLink: noop, Prop: noop, Watch: () => noop,
    XComponentController: class {}, CanvasRenderingContext2D: class {}, RenderingContextSettings: class {},
    MouseAction, MouseButton:{Left:0,Right:1,Middle:2}, TouchType, clearTimeout,
    require: name => name === './ControllerModels' ? models : name === '@kit.ImageKit' ? {image} :
      name === '@kit.InputKit' ? {pointer:{setPointerVisible:async value=>{visibility.push(value);}}} :
      name === '@kit.ArkUI' ? {LengthMetricsUnit:{PX:0}} : {} });
  return exports;
}
const { MobileIcon } = component('MobileWidgets');
const icon = new MobileIcon(); icon.name = 'cursor';
const arrowPaths = [...icon.paths()];
for (let shape = 0; shape <= CursorShape.Falling; shape++) {
  icon.cursorShape = shape;
  const paths = icon.paths();
  assert.equal(paths.length === 0, shape === CursorShape.None);
  if (shape > CursorShape.None) assert.notDeepEqual([...paths], arrowPaths);
}
let clock = 100, created = 0, released = 0;
const image = {PixelMapFormat:{RGBA_8888:3}, AlphaType:{UNPREMUL:3},
  createPixelMapSync: () => { created++; return {release: () => released++}; }};
const { MobileRemoteView } = component('MobileRemoteView',image);
const screen = new MobileRemoteView(), feedback = new RemoteCursor(), sent = [];
screen.state = {activeMouseMode:MouseMode.Remote, ready:true, hasFrame:true, width:1200, height:600, virtualMouseVisible:true};
screen.controller = {cursor:feedback, now:()=>clock, cursorPixels:id=>new ArrayBuffer(id===42 ? 16*24*4 : 0),
  pointer(x,y,flag){ sent.push({x,y,flag}); feedback.input(x,y,clock); }};
screen.viewWidth = 600; screen.viewHeight = 400; screen.viewport.fixedPicture = true;
screen.mouse.virtualPointer = {x:.125,y:.5}; screen.fit(); screen.mouse.aimVirtualPointer();
function receiveCursor(changes) {
  assert(feedback.receive({...sample,...changes,seq:++seq},1,clock)); screen.cursorChanged();
}
receiveCursor({});
assert.equal(screen.cursor.x,224); assert.equal(screen.cursor.y,161); assert.equal(created,1);
assert.equal(screen.mouse.virtualPointer.x,.125); assert.equal(sent.length,1);
screen.state.activeMouseMode=MouseMode.Local; screen.updateCursor(); assert.equal(screen.cursor.x,149);
screen.state.activeMouseMode=MouseMode.Smart; screen.mouse.button(true,true);
clock+=10; receiveCursor({x:.375}); clock+=10; receiveCursor({x:.625});
clock+=100; feedback.tick(clock); screen.cursorChanged(); assert.equal(screen.mouse.x,.125);
screen.mouse.button(true,false); const afterRelease = sent.length;
assert(sent.every(p=>p.x===.125)); assert.equal(sent.at(-1).flag,2);
clock+=64; assert(feedback.tick(clock)); screen.cursorChanged();
assert.equal(screen.mouse.x,.625); assert.equal(screen.mouse.virtualPointer.x,.625); assert.equal(sent.length,afterRelease);
screen.state.virtualMouseVisible=false; screen.applyViewport(); receiveCursor({x:.375});
screen.state.virtualMouseVisible=true; screen.applyViewport();
assert.equal(screen.mouse.virtualPointer.x,.375); assert.equal(sent.length,afterRelease); assert.equal(created,1);
// Returning to the pre-correction coordinates is a new move, even without a new packet from the host.
clock+=10; screen.mouse.virtualPointer={x:.125,y:.5}; screen.mouse.aimVirtualPointer();
clock+=64; assert(feedback.tick(clock)); screen.cursorChanged(); assert.equal(screen.cursor.x,149);
receiveCursor({render_mode:2}); assert(!screen.cursor.visible);
clock+=1500; assert(feedback.tick(clock)); screen.cursorChanged();
assert.equal(released,1); assert(screen.cursor.visible); assert.equal(screen.cursor.shape,CursorShape.Arrow);
receiveCursor({bitmap_id:99}); assert.equal(screen.cursorImage,undefined); assert.equal(screen.cursor.shape,CursorShape.Text);
screen.state.activeMouseMode=MouseMode.Remote;
receiveCursor({x:.75,y:.375});
assert(screen.aimAtHost()); screen.mouse.button(true,true);
assert.equal(sent.at(-1).x,.75); assert.equal(sent.at(-1).y,.375);
receiveCursor({x:.25}); assert(!screen.aimAtHost());
screen.mouse.button(true,false); assert.equal(sent.at(-1).x,.75);
screen.physicalMouse({x:80,y:120,action:MouseAction.Press,button:0});
assert.equal(sent.at(-1).flag,1); assert.equal(sent.at(-1).x,.25);
receiveCursor({x:.625});
screen.physicalMouse({x:80,y:120,action:MouseAction.Release,button:0});
assert.equal(sent.at(-1).flag,2); assert.equal(sent.at(-1).x,.25);
const physicalMove = y => screen.physicalMouse({x:80,y,action:MouseAction.Move,button:-1});
physicalMove(100); physicalMove(110); physicalMove(0); physicalMove(120); screen.release();
screen.pointerVisibility.then(() => {
  assert.deepEqual(visibility,[false,true,false,true]);
  console.log('PASS: 29 cursor shapes, remote drawing vs. input, silent smart correction, bar restore, PixelMap and system pointer lifetime');
}).catch(error => { console.error(error); process.exitCode=1; });

// The OS still reports A after the smart overlay has silently moved to B.
const hardware = (action,button=0,x=150,y=125) => screen.physicalMouse({x,y,action,button});
const wheel = () => screen.physicalAxis({x:150,y:125,getVerticalAxisValue:()=>1,getHorizontalAxisValue:()=>-1});
const settle = () => { clock+=RemoteCursor.SETTLE; assert(feedback.tick(clock)); screen.cursorChanged(); };
function expectPackets(flags,x,y) {
  assert.deepEqual(sent.splice(0),flags.map(flag=>({x,y,flag})));
}
screen.state.activeMouseMode=MouseMode.Smart;
clock+=10; hardware(MouseAction.Move); sent.length=0;
clock+=10; receiveCursor({x:.625,y:.375}); assert.equal(screen.cursor.x,224);
settle(); assert.equal(screen.cursor.x,449); // Includes visual offset and bitmap hotspot; input must not.
hardware(MouseAction.Move); hardware(MouseAction.Press);
clock+=10; receiveCursor({x:.75,y:.5}); settle();
hardware(MouseAction.Move); wheel(); hardware(MouseAction.Press,1); hardware(MouseAction.Release,1);
hardware(MouseAction.Release); wheel(); // Repeated axes inside the post-release settle interval.
expectPackets([1,7,8,3,4,2,7,8],.625,.375);
settle(); wheel(); wheel(); hardware(MouseAction.Press); hardware(MouseAction.Move);
expectPackets([7,8,7,8,1],.75,.5);
clock+=10; receiveCursor({x:.875}); hardware(MouseAction.Move,0,300,200);
hardware(MouseAction.Release); expectPackets([0,2],.5,.5);
settle(); assert.equal(screen.mouse.x,.5); // Pre-move feedback cannot regain ownership, even in the same millisecond.
clock++; receiveCursor({x:.125,render_mode:2}); assert(!screen.cursor.visible);
hardware(MouseAction.Press,0,300,200); hardware(MouseAction.Release);
expectPackets([1,2],.5,.5); // An embedded, undisplayed correction is not an input origin.
receiveCursor({position_update:false});

const bar = (type,button,y=50) => screen.barTouch({type,changedTouches:[{id:button,screenX:30,screenY:y}]},button);
screen.state.activeMouseMode=MouseMode.Local; screen.updateCursor();
assert.notEqual(screen.mouse.virtualPointer.x,.5);
bar(TouchType.Down,0); bar(TouchType.Up,0); expectPackets([0,1,0,2],.5,.5);
hardware(MouseAction.Move,0,225,125); sent.length=0;
bar(TouchType.Down,1); bar(TouchType.Move,1,70); bar(TouchType.Up,1,70);
expectPackets([0,7],.375,.25);
screen.state.activeMouseMode=MouseMode.Smart;
clock++; hardware(MouseAction.Move); sent.length=0;
clock++; receiveCursor({x:.875}); clock+=RemoteCursor.SETTLE; // Timer elapsed, but not drawn yet.
bar(TouchType.Down,2); bar(TouchType.Up,2); expectPackets([0,3,0,4],.25,.25);
clock++; hardware(MouseAction.Move,0,225,200); sent.length=0;
clock++; receiveCursor({x:.625,y:.375}); settle();
screen.beginMouseBarDrag(); clock++; receiveCursor({x:.25,y:.5});
clock++; screen.dragMouseBar({offsetX:75,offsetY:37.5}); expectPackets([0],.75,.5);
screen.release();
console.log('PASS: stationary physical clicks/axes, drag ownership, real motion and physical-to-virtual handoff');

screen.state.activeMouseMode=MouseMode.Remote;
clock++; receiveCursor({x:.5}); assert(screen.cursor.visible);
clock++; receiveCursor(elsewhere);
assert(!screen.cursor.visible); assert(!screen.aimAtHost());
assert.equal(screen.cursorImageId,42); assert.equal(screen.mouse.x,.75);
receiveCursor({position_update:false}); assert(!screen.cursor.visible);
screen.state.activeMouseMode=MouseMode.Game; screen.updateCursor(); assert(!screen.cursor.visible);
for (const mode of [MouseMode.Local, MouseMode.Smart]) {
  screen.state.activeMouseMode=mode; screen.updateCursor();
  assert(screen.cursor.visible); assert.equal(screen.cursor.shape,CursorShape.Text);
  assert.equal(screen.cursor.x,524); // Current local hotspot, not either display's reported position.
}
screen.controller.viewOnly=true; screen.updateCursor(); assert(!screen.cursor.visible);
receiveCursor({x:.5}); assert(screen.cursor.visible); assert.equal(screen.cursor.x,374);
assert.equal(sent.length,0);
console.log('PASS: no synthetic viewer, host or game cursor after departure; local and smart retain their input point');
const settings = new VideoSettings(1, 1280); assert.equal(settings.selection.quality, 0);
assert.equal(settings.begin({quality:1,frameRate:30,preference:1}), -1); settings.support(true);
const one = {quality:2,frameRate:60,preference:0}, two = {quality:1,frameRate:30,preference:2};
const id1 = settings.begin(one), id2 = settings.begin(two);
settings.receive(one, id1, true); assert(settings.pending); assert.equal(settings.applied.quality, 2);
settings.receive(two, id2, false); assert(!settings.pending); assert.equal(settings.selection.quality, 2);
const id3 = settings.begin(two); settings.expire(id2); assert(settings.pending); settings.expire(id3); assert.equal(settings.selection.quality, 2);
settings.receive(two,id3+1,true); assert.equal(settings.selection.quality,2);
settings.requestId = 0xffffffff; settings.appliedRequestId = 0xffffffff;
const wrapped = settings.begin(two); assert.equal(wrapped,0); settings.receive(two,wrapped,true); assert.equal(settings.selection.preference,2);
settings.support(false); assert(!settings.pending);
const network = new NetworkStatistics();
const traffic = {inbound:8000000,outbound:10000,loss:.02};
const directReport={rtt:40,mode:0,srtp:true,video:traffic,audio:traffic,data:traffic,total:traffic,localEndpoint:'192.0.2.21:49010'};
network.receive(directReport, 100);
assert.equal(network.localEndpoint(100),directReport.localEndpoint);assert.equal(network.remoteEndpoint(100),'—');
const pair={...directReport,remoteEndpoint:'[fd00:cd:7::20]:47038'};
network.receive(pair, 120);
assert.equal(network.remoteEndpoint(3119),pair.remoteEndpoint);assert.equal(network.localEndpoint(3120),'—');
network.receive({...pair,rtt:80,mode:1,srtp:false}, 200);
assert.equal(network.localEndpoint(201),'—');assert.equal(network.remoteEndpoint(201),'—');
assert.equal(network.rtt,50); assert.equal(network.mode(201),'TURN 中继'); assert.equal(network.mode(3200),'—');
network.frame(6,7000,1920,1080,200); network.frame(6,1,1920,1080,250); assert.equal(network.fps(250),6); assert.equal(network.latency(250),7000);
assert.equal(network.fps(1200),0); network.reset(); assert.equal(network.width,0);
const subscriptions = []; const presence = new RecentPresence(ids => subscriptions.push([...ids]));
presence.watch(['111111111'],0); presence.connect(true,10); assert.equal(subscriptions.length,1);
presence.receive({type:'presence_update',id:'111111111',online:true},20); assert(!presence.online('111111111',21));
presence.receive({type:'presence',devices:[{id:'111111111',online:true},{id:'222222222',online:true}]},30);
assert(presence.online('111111111',31)); assert(!presence.online('222222222',31)); assert(!presence.online('111111111',60030));
presence.tick(30010); assert.equal(subscriptions.length,2); presence.connect(false,40000); presence.connect(true,41000); assert(!presence.online('111111111',41001));
const { AnnouncementInbox } = load('AnnouncementInbox');
const { announcementSpans, announcementByteLength, isAnnouncementURL } = load('AnnouncementText');
const spans = announcementSpans('说明\r\n[下载](HTTP://example.com/a(b))；https://example.com/end. <b>普通文本</b>');
assert.equal(spans.map(p=>p.text).join(''),'说明\n下载；https://example.com/end. <b>普通文本</b>');
assert.deepEqual(Array.from(spans.filter(p=>p.url),p=>p.url),['HTTP://example.com/a(b)','https://example.com/end']);
assert(!isAnnouncementURL('javascript:alert(1)'));assert(!isAnnouncementURL('https://a\\b'));assert(!isAnnouncementURL('https://'));
assert.equal(announcementByteLength('中'.repeat(80)),240);assert.equal(announcementByteLength('😀'),4);
const requests = []; const saved = new Map(); let failSave = false;
const inbox = new AnnouncementInbox(r => requests.push({...r}), s => saved.get(s) ?? '{}', (s,v) => { if(failSave)throw Error(); saved.set(s,v); });
inbox.configure('server:9099:identity'); inbox.connect(true);
function answer(request, entries, total, revision=1) { inbox.receive({type:'announcements',request_id:request.request_id,summary_only:request.summary_only,offset:request.offset,total,catalog_revision:revision,items:entries}); }
const entries = Array.from({length:21},(_,i)=>({id:i+1,revision:1,title:`Title ${i+1}`,body:'Body',updated_at:1700000000}));
const first = requests.at(-1); answer(first,entries,21); assert.equal(requests.at(-1).summary_only,false);
answer(requests.at(-1),entries.slice(0,20),21); assert.equal(inbox.items.length,20); assert.equal(inbox.unread,21);
inbox.markRead(inbox.items[0]); assert.equal(inbox.unread,20);
failSave = true; inbox.dismiss(inbox.items[0]); assert.equal(inbox.total,21); assert(inbox.saveFailed);
failSave = false; inbox.dismiss(inbox.items[0]); answer(requests.at(-1),entries.slice(20),21); assert.equal(inbox.items.length,20); assert.equal(inbox.total,20);
const stale = requests.at(-1); inbox.refresh(); answer(stale,[],0); assert(inbox.loading); answer(requests.at(-1),entries.map(e=>({...e,revision:2})),21,2);
answer(requests.at(-1),entries.slice(0,20).map(e=>({...e,revision:2})),21,2); assert.equal(inbox.unread,21);
inbox.more(); answer(requests.at(-1),entries.slice(20).map(e=>({...e,revision:2})),21,2); assert.equal(inbox.items.length,21);
inbox.connect(false); const count=requests.length; inbox.more(); assert.equal(requests.length,count);
inbox.connect(true); for(const timer of [...timers.values()])timer(); assert(inbox.failed);
inbox.configure('utf8');inbox.connect(true);answer(requests.at(-1),[entries[0]],1);
answer(requests.at(-1),[{...entries[0],title:'中'.repeat(81)}],1);assert(inbox.failed);assert.equal(inbox.items.length,0);
console.log('PASS: mobile viewport/gestures, shared button ownership, keyboard, video ACK ordering, network expiry, presence and announcement pagination/revisions');
