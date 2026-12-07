package cn.crossdesk.mobile;

import android.content.Context;
import android.os.SystemClock;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;
import androidx.test.platform.app.InstrumentationRegistry;
import org.json.JSONObject;
import org.junit.Test;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import static org.junit.Assert.*;

public class FixedMouseControlsTest {
    private static final class Packet {
        final float x, y; final int flag, wheel;
        Packet(float x, float y, int flag, int wheel) { this.x=x; this.y=y; this.flag=flag; this.wheel=wheel; }
    }
    private static List<Integer> flags(List<Packet> packets) {
        List<Integer> result=new ArrayList<>(); for(Packet packet:packets)result.add(packet.flag); return result;
    }
    private static View key(VirtualMouseBar bar,int index){return bar.control(index);}
    private static void touch(View key,int action,float x,float y){
        long now=SystemClock.uptimeMillis();MotionEvent event=MotionEvent.obtain(now,now,action,x,y,0);
        try{key.dispatchTouchEvent(event);}finally{event.recycle();}
    }
    private static void layout(View view,int w,int h){
        view.measure(View.MeasureSpec.makeMeasureSpec(w,View.MeasureSpec.EXACTLY),View.MeasureSpec.makeMeasureSpec(h,View.MeasureSpec.EXACTLY));view.layout(0,0,w,h);
    }
    @Test public void fixedButtonsClickTheCurrentPointerAndRespectPhysicalButtonOwnership(){
        List<Packet> packets=new ArrayList<>();RemoteMouseInput input=new RemoteMouseInput((x,y,f,w)->packets.add(new Packet(x,y,f,w)));
        input.remotePosition(.17f,.81f);
        input.virtualButton(RemoteMouseInput.LEFT,true);input.virtualButton(RemoteMouseInput.MIDDLE,true);input.virtualButton(RemoteMouseInput.RIGHT,true);
        input.hardwareButtons(7);input.releaseAll();input.releaseAll();
        assertEquals(List.of(1,5,3,2,4,6),flags(packets));
        for(Packet p:packets){assertEquals(.17f,p.x,.0001f);assertEquals(.81f,p.y,.0001f);}
        packets.clear();input.hardwareButtons(1);input.virtualButton(RemoteMouseInput.LEFT,true);input.virtualButton(RemoteMouseInput.LEFT,false);
        assertEquals(List.of(1),flags(packets));input.hardwareButtons(0);assertEquals(List.of(1,2),flags(packets));
    }
    @Test public void middleTapClicksButWheelSwipeDoesNotClickOrMovePointer(){
        InstrumentationRegistry.getInstrumentation().runOnMainSync(()->{
            Context context=InstrumentationRegistry.getInstrumentation().getTargetContext();MobileUi ui=new MobileUi(context,true);
            List<Packet> packets=new ArrayList<>();RemoteMouseInput input=new RemoteMouseInput((x,y,f,w)->packets.add(new Packet(x,y,f,w)));
            input.remotePosition(.3f,.6f);VirtualMouseBar bar=new VirtualMouseBar(ui,input);layout(bar,ui.dp(140),ui.dp(48));
            View middle=key(bar,1);touch(middle,MotionEvent.ACTION_DOWN,20,20);touch(middle,MotionEvent.ACTION_UP,20,20);
            assertEquals(List.of(5,6),flags(packets));packets.clear();
            touch(middle,MotionEvent.ACTION_DOWN,20,20);touch(middle,MotionEvent.ACTION_MOVE,20,20+ui.dp(65));touch(middle,MotionEvent.ACTION_UP,20,20+ui.dp(65));
            assertFalse(packets.isEmpty());for(Packet p:packets){assertEquals(7,p.flag);assertEquals(-1,p.wheel);assertEquals(.3f,p.x,.0001f);assertEquals(.6f,p.y,.0001f);}
            assertFalse(input.hasButton());bar.cancelInput();
        });
    }
    @Test public void middleHoldDragsAndCancelReleasesWithoutWheelEvents() throws Exception {
        var instrumentation=InstrumentationRegistry.getInstrumentation();List<Packet> packets=new ArrayList<>();CountDownLatch pressed=new CountDownLatch(1);
        VirtualMouseBar[] bar={null};RemoteMouseInput[] input={null};
        instrumentation.runOnMainSync(()->{
            MobileUi ui=new MobileUi(instrumentation.getTargetContext(),true);
            input[0]=new RemoteMouseInput((x,y,f,w)->{packets.add(new Packet(x,y,f,w));if(f==5)pressed.countDown();});
            input[0].viewportWidth=input[0].viewportHeight=500;
            bar[0]=new VirtualMouseBar(ui,input[0]);layout(bar[0],ui.dp(140),ui.dp(48));touch(key(bar[0],1),MotionEvent.ACTION_DOWN,20,20);
        });
        try{
            assertTrue(pressed.await(ViewConfiguration.getLongPressTimeout()+2000L,TimeUnit.MILLISECONDS));
            instrumentation.runOnMainSync(()->{
                touch(key(bar[0],1),MotionEvent.ACTION_MOVE,70,80);touch(key(bar[0],1),MotionEvent.ACTION_CANCEL,70,80);
                assertEquals(List.of(5,0,6),flags(packets));assertEquals(.6f,packets.get(1).x,.0001f);assertEquals(.62f,packets.get(1).y,.0001f);assertFalse(input[0].hasButton());
            });
        }finally{instrumentation.runOnMainSync(()->bar[0].cancelInput());}
    }
    @Test public void cancelPendingMiddlePressCannotGenerateADelayedClick() throws Exception {
        var instrumentation=InstrumentationRegistry.getInstrumentation();CountDownLatch sent=new CountDownLatch(1);
        instrumentation.runOnMainSync(()->{
            MobileUi ui=new MobileUi(instrumentation.getTargetContext(),true);RemoteMouseInput input=new RemoteMouseInput((x,y,f,w)->sent.countDown());
            VirtualMouseBar bar=new VirtualMouseBar(ui,input);layout(bar,ui.dp(140),ui.dp(48));
            touch(key(bar,1),MotionEvent.ACTION_DOWN,20,20);bar.cancelInput();touch(key(bar,1),MotionEvent.ACTION_UP,20,20);
        });
        assertFalse(sent.await(ViewConfiguration.getLongPressTimeout()+100L,TimeUnit.MILLISECONDS));
    }
    private static NativeSession session(Context context){
        return new NativeSession(context,"127.0.0.1",1,"123456789","",new NativeSession.Listener(){
            public void status(String v){}public void connected(){}public void ended(String v){}public void data(JSONObject v){}
            public void videoSize(int w,int h){}public void clipboard(String v){}public void statistics(RemoteNetworkStatistics.Snapshot v){}
        });
    }
    private static final SessionControls.Actions ACTIONS=new SessionControls.Actions(){
        public void disconnect(){}public void display(){}public void clipboard(){}public void key(int v){}public void chord(int k,int[] m){}
        public void shortcut(int v){}public void text(String v){}public void mute(){}public void mouse(){}public void videoSettings(int f,int v){}
        public void sendFile(){}public void saveFile(){}public void secureAttention(){}public void rotate(){}public void showDesktop(){}
        public void showWindows(){}public void viewOnly(boolean v){}
    };
    private static Object field(Object object,String name){
        try{var f=object.getClass().getDeclaredField(name);f.setAccessible(true);return f.get(object);}catch(Exception e){throw new AssertionError(e);}
    }
    private static void compact(SessionControls controls,boolean value){
        try{var method=SessionControls.class.getDeclaredMethod("setCompact",boolean.class);method.setAccessible(true);method.invoke(controls,value);}catch(Exception e){throw new AssertionError(e);}
    }
    private static float[] positions(VirtualMouseBar bar) {
        float[] result=new float[6];
        for(int i=0;i<3;i++){result[i*2]=bar.controlBounds(i).left;result[i*2+1]=bar.controlBounds(i).top;}
        return result;
    }
    private static void assertUuPositions(VirtualMouseBar bar,int width,int height,MobileUi ui,boolean landscape) {
        android.graphics.RectF left=bar.controlBounds(0),middle=bar.controlBounds(1),right=bar.controlBounds(2);
        assertEquals("Left/right pair is centered on the screen",width/2f,(left.centerX()+right.centerX())/2f,.001f);
        assertTrue(left.right<right.left);
        assertEquals(left.top,right.top,.001f);
        assertEquals(height-ui.dp(landscape?8:64),left.bottom,.001f);
        assertEquals("Wheel is independently centered vertically",height/2f,middle.centerY(),.001f);
        assertEquals(width-ui.dp(landscape?68:8),middle.right,.001f);
    }
    @Test public void uuPositionsStayFixedDuringLocalAndRemoteMotionZoomAndToolbarChanges(){
        var instrumentation=InstrumentationRegistry.getInstrumentation();NativeSession session=session(instrumentation.getTargetContext());
        try{instrumentation.runOnMainSync(()->{
            Context context=instrumentation.getTargetContext();MobileUi ui=new MobileUi(context,true);FrameLayout root=new FrameLayout(context);
            RemoteVideoView video=new RemoteVideoView(context,session);SessionControls controls=new SessionControls(context,ui,video::setKeyboardInset,ACTIONS);
            VirtualMouseBar bar=new VirtualMouseBar(ui,video.mouseInput);root.addView(video,new FrameLayout.LayoutParams(-1,-1));root.addView(controls,new FrameLayout.LayoutParams(-1,-1));
            controls.attachGamePad(session,video);controls.attachMouseBar(root,1,bar);layout(root,ui.dp(800),ui.dp(400));video.videoSize(1600,900);controls.videoSize(1600,900);layout(root,ui.dp(800),ui.dp(400));
            assertUuPositions(bar,root.getWidth(),root.getHeight(),ui,true);float[] before=positions(bar);
            RemoteViewport viewport=(RemoteViewport)field(video,"viewport");float vx=viewport.left(),vy=viewport.top();
            try{assertTrue(session.remoteCursor.receive(new JSONObject("{\"type\":8,\"cursor_state\":{\"seq\":1,\"shape\":0,\"visible\":true,\"render_mode\":1,\"position_valid\":true,\"x\":0.1,\"y\":0.2}}"),SystemClock.elapsedRealtime()));}catch(Exception e){throw new AssertionError(e);}
            video.cursorChanged(0);assertEquals(vx,viewport.left(),.001f);assertEquals(vy,viewport.top(),.001f);
            video.mouseInput.move(.9f,.8f);video.mouseInput.virtualButton(RemoteMouseInput.LEFT,true);video.mouseInput.drag(40,-35);video.mouseInput.virtualButton(RemoteMouseInput.LEFT,false);
            viewport.zoomBy(2,ui.dp(300),ui.dp(180));viewport.panBy(30,20);video.videoSize(1600,900);
            assertArrayEquals(before,positions(bar),.001f);
            compact(controls,true);layout(root,ui.dp(800),ui.dp(400));assertArrayEquals(before,positions(bar),.001f);
            compact(controls,false);layout(root,ui.dp(800),ui.dp(400));assertArrayEquals(before,positions(bar),.001f);
            layout(root,ui.dp(400),ui.dp(800));assertUuPositions(bar,root.getWidth(),root.getHeight(),ui,false);
            RemoteKeyboard keyboard=(RemoteKeyboard)field(controls,"keyboard");video.mouseInput.virtualButton(RemoteMouseInput.MIDDLE,true);keyboard.toggle();controls.keyboardInsets(ui.dp(520),true,0);layout(root,ui.dp(400),ui.dp(800));
            for(int i=0;i<3;i++)assertTrue(bar.controlBounds(i).bottom<=keyboard.getY());
            assertFalse("Keyboard relocation releases held buttons",video.mouseInput.hasButton());controls.closeKeyboard();controls.cancelMouseInput();
        });}finally{session.close();}
    }
    private static void multiTouch(View view,int action,float[][] points) {
        MotionEvent.PointerProperties[] properties=new MotionEvent.PointerProperties[points.length];
        MotionEvent.PointerCoords[] coordinates=new MotionEvent.PointerCoords[points.length];
        for(int i=0;i<points.length;i++){
            properties[i]=new MotionEvent.PointerProperties();properties[i].id=i;properties[i].toolType=MotionEvent.TOOL_TYPE_FINGER;
            coordinates[i]=new MotionEvent.PointerCoords();coordinates[i].x=points[i][0];coordinates[i].y=points[i][1];coordinates[i].pressure=1;coordinates[i].size=1;
        }
        long now=SystemClock.uptimeMillis();MotionEvent event=MotionEvent.obtain(now,now,action,points.length,properties,coordinates,0,0,1,1,0,0,android.view.InputDevice.SOURCE_TOUCHSCREEN,0);
        try{view.dispatchTouchEvent(event);}finally{event.recycle();}
    }
    @Test public void secondFingerReachesDesktopWhileFirstFingerHoldsFixedButton(){
        InstrumentationRegistry.getInstrumentation().runOnMainSync(()->{
            Context context=InstrumentationRegistry.getInstrumentation().getTargetContext();MobileUi ui=new MobileUi(context,true);
            List<Packet> packets=new ArrayList<>();RemoteMouseInput input=new RemoteMouseInput((x,y,f,w)->packets.add(new Packet(x,y,f,w)));
            FrameLayout root=new FrameLayout(context);root.setMotionEventSplittingEnabled(true);
            List<String> touches=new ArrayList<>();View video=new View(context);video.setOnTouchListener((v,e)->{touches.add(e.getActionMasked()+":"+e.getPointerId(0));return true;});
            root.addView(video,new FrameLayout.LayoutParams(-1,-1));VirtualMouseBar bar=new VirtualMouseBar(ui,input);root.addView(bar,new FrameLayout.LayoutParams(ui.dp(VirtualMouseBar.WIDTH_DP),ui.dp(VirtualMouseBar.HEIGHT_DP)));root.addView(bar.control(1),new FrameLayout.LayoutParams(ui.dp(44),ui.dp(44)));
            layout(root,ui.dp(400),ui.dp(800));bar.positionControls(root.getWidth()/2f,root.getHeight()-ui.dp(64),root.getWidth()-ui.dp(8),root.getHeight()/2f);
            android.graphics.RectF left=bar.controlBounds(0);float[] first={left.centerX(),left.centerY()};
            assertFalse(bar.containsControl(ui.dp(100),ui.dp(200)));
            multiTouch(root,MotionEvent.ACTION_DOWN,new float[][]{first});assertTrue(input.hasVirtualButton());
            multiTouch(root,MotionEvent.ACTION_POINTER_DOWN|(1<<MotionEvent.ACTION_POINTER_INDEX_SHIFT),new float[][]{first,{ui.dp(100),ui.dp(200)}});
            multiTouch(root,MotionEvent.ACTION_MOVE,new float[][]{first,{ui.dp(130),ui.dp(220)}});
            assertTrue("A new finger outside the buttons reaches the desktop",touches.contains(MotionEvent.ACTION_DOWN+":1"));
            assertTrue(touches.contains(MotionEvent.ACTION_MOVE+":1"));assertTrue(input.hasVirtualButton());
            multiTouch(root,MotionEvent.ACTION_POINTER_UP|(1<<MotionEvent.ACTION_POINTER_INDEX_SHIFT),new float[][]{first,{ui.dp(130),ui.dp(220)}});
            assertTrue(input.hasVirtualButton());multiTouch(root,MotionEvent.ACTION_UP,new float[][]{first});assertFalse(input.hasButton());
            assertEquals(List.of(1,2),flags(packets));bar.cancelInput();
        });
    }
}
