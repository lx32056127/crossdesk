package cn.crossdesk.mobile;

import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.json.JSONObject;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class RemoteCursorTest {
    private JSONObject packet(long seq,int shape,int mode) throws Exception {
        return new JSONObject().put("type",8).put("cursor_state",new JSONObject()
            .put("seq",seq).put("shape",shape).put("visible",shape!=1)
            .put("render_mode",mode).put("position_valid",true).put("x",.2).put("y",.7));
    }
    @Test public void standardShapesHiddenAndEmbeddedDoNotShowFixedArrow() throws Exception {
        RemoteCursor cursor=new RemoteCursor();
        assertEquals(0,cursor.shape(0));
        assertTrue(cursor.receive(packet(1,7,1),10));assertEquals(7,cursor.shape(11));
        assertTrue(cursor.receive(packet(2,3,1),12));assertEquals(3,cursor.shape(13));
        assertTrue(cursor.receive(packet(3,7,2),14));cursor.noteInput(15,true);assertEquals(1,cursor.shape(16));
        assertTrue(cursor.receive(packet(4,7,3),17));assertEquals(1,cursor.shape(18));
        JSONObject invisible=packet(5,7,1);invisible.getJSONObject("cursor_state").put("visible",false);
        assertTrue(cursor.receive(invisible,19));assertEquals(1,cursor.shape(20));
    }
    @Test public void serialRolloverAndShapeOnlyFeedbackKeepLocalPosition() throws Exception {
        RemoteCursor cursor=new RemoteCursor();
        assertTrue(cursor.receive(packet(0xffffffffL,7,1),1));assertTrue(cursor.positionChanged);
        JSONObject next=packet(0,3,1);next.getJSONObject("cursor_state").put("position_update",false).put("x",.9);
        assertTrue(cursor.receive(next,2));assertFalse(cursor.positionChanged);assertEquals(.2,cursor.x,.0001);
        assertFalse(cursor.receive(packet(0xffffffffL,0,1),3));assertEquals(3,cursor.shape(4));
        assertFalse(cursor.receive(packet(0,0,1),5));
    }
    @Test public void smartReconcilesLatestFeedbackAtDeadlineWithoutAnotherPacket() throws Exception {
        RemoteCursor cursor=new RemoteCursor();
        assertEquals(RemoteCursor.Mode.SMART,cursor.mode);
        cursor.noteInput(100,true);
        assertTrue(cursor.receive(packet(1,7,1),110));
        JSONObject latest=packet(2,3,1);latest.getJSONObject("cursor_state").put("x",.8);
        assertTrue(cursor.receive(latest,145));
        JSONObject shape=packet(3,6,1);shape.getJSONObject("cursor_state").put("position_update",false);
        assertTrue(cursor.receive(shape,150));
        assertEquals(14,cursor.nextUpdate(150));assertEquals(6,cursor.shape(150));
        assertFalse(cursor.useHostPosition(163,false));assertTrue(cursor.useHostPosition(164,false));
        assertEquals(.8f,cursor.x,.0001f);
        assertFalse(cursor.useHostPosition(300,true));
        cursor.noteInput(301,false);
        assertFalse(cursor.useHostPosition(364,false));assertTrue(cursor.useHostPosition(365,false));
        cursor.noteInput(400,true);
        assertFalse("Never replay a pre-move sample",cursor.useHostPosition(500,false));
        assertTrue(cursor.receive(packet(4,7,1),510));assertTrue(cursor.useHostPosition(510,false));
    }
    @Test public void hostPositionIsIndependentOfLocalMovementAndHeldButtons() throws Exception {
        RemoteCursor cursor=new RemoteCursor();
        assertTrue(cursor.receive(packet(1,7,1),100));
        cursor.noteInput(110,true);
        cursor.mode=RemoteCursor.Mode.HOST;assertTrue(cursor.useHostPosition(111,true));
        cursor.mode=RemoteCursor.Mode.LOCAL;assertFalse(cursor.useHostPosition(500,false));
        cursor.mode=RemoteCursor.Mode.GAME;assertTrue(cursor.useHostPosition(112,true));
        JSONObject invalid=packet(2,3,1);invalid.getJSONObject("cursor_state").put("position_valid",false);
        assertTrue(cursor.receive(invalid,120));assertFalse(cursor.useHostPosition(121,false));
    }
    @Test public void filterOtherDisplaysBeforeAcceptingPositionShapeAndVisibility() throws Exception {
        RemoteCursor cursor=new RemoteCursor();cursor.selectDisplay(2);
        JSONObject current=packet(1,3,1);current.getJSONObject("cursor_state").put("display_id",2);
        assertTrue(cursor.receive(current,10));
        JSONObject other=packet(5,1,3);other.getJSONObject("cursor_state").put("display_id",1).put("position_update",false);
        assertFalse(cursor.receive(other,11));assertEquals(3,cursor.shape(12));
        other.getJSONObject("cursor_state").put("position_update",true).put("x",.9);
        assertTrue(cursor.receive(other,13));assertEquals(.2f,cursor.x,.0001f);
        assertTrue(cursor.otherDisplay(13));assertFalse(cursor.hasPosition(13));assertFalse(cursor.fresh(13));
        assertFalse(cursor.receive(packet(4,7,0),14));
        cursor.selectDisplay(1);assertFalse(cursor.fresh(14));assertFalse(cursor.useHostPosition(14,false));
        assertFalse(cursor.receive(packet(2,7,0),15));
        assertTrue(cursor.receive(packet(6,7,0),15));assertTrue(cursor.useHostPosition(15,false));
        assertFalse(cursor.receive(current,16));assertEquals(7,cursor.shape(17));
    }
    @Test public void shapeOnlyAndUnavailableSamplesDoNotKeepOldCoordinatesAlive() throws Exception {
        RemoteCursor cursor=new RemoteCursor();cursor.mode=RemoteCursor.Mode.HOST;
        assertTrue(cursor.receive(packet(1,7,1),20));
        JSONObject shape=packet(2,6,1);shape.getJSONObject("cursor_state").put("position_update",false);
        assertTrue(cursor.receive(shape,1000));assertEquals(520,cursor.nextUpdate(1000));
        assertTrue(cursor.useHostPosition(1519,false));assertFalse(cursor.useHostPosition(1520,false));
        assertEquals(6,cursor.shape(1520));
        assertTrue(cursor.receive(packet(3,1,RemoteCursor.UNKNOWN),2400));
        assertEquals(6,cursor.shape(2499));assertEquals(0,cursor.shape(2500));
        assertTrue(cursor.receive(packet(4,7,1),2600));assertTrue(cursor.useHostPosition(2600,false));
        cursor.invalidate();assertFalse(cursor.fresh(2601));assertFalse(cursor.receive(packet(4,3,1),2602));
        assertTrue(cursor.receive(packet(5,3,1),2603));assertTrue(cursor.useHostPosition(2603,false));
    }
    @Test public void legacyShapeWithoutPositionUsesLocalAnchor() throws Exception {
        RemoteCursor cursor=new RemoteCursor();cursor.mode=RemoteCursor.Mode.HOST;
        JSONObject old=packet(1,7,0);JSONObject state=old.getJSONObject("cursor_state");
        state.remove("position_valid");state.remove("render_mode");state.remove("x");state.remove("y");
        assertTrue(cursor.receive(old,100));assertEquals(7,cursor.shape(100));assertFalse(cursor.useHostPosition(100,false));
        state.put("visible",false).put("seq",2);
        assertTrue(cursor.receive(old,101));assertEquals(1,cursor.shape(101));assertEquals(0,cursor.shape(1601));
    }
    @Test public void customImageKeepsColorsAlphaAndHotspotAndClearsOnNewId() throws Exception {
        RemoteCursor cursor=new RemoteCursor();JSONObject data=packet(1,0,1);
        data.getJSONObject("cursor_state").put("bitmap_id",41).put("bitmap",new JSONObject()
            .put("width",2).put("height",1).put("hotspot_x",1).put("hotspot_y",0)
            .put("source_width",1920).put("source_height",1080).put("argb_runs","01ffff0000018000ff00"));
        assertTrue(cursor.receive(data,1));assertEquals(0xffff0000,cursor.bitmap.getPixel(0,0));
        assertEquals(0x8000ff00,cursor.bitmap.getPixel(1,0));assertEquals(1,cursor.hotspotX);assertEquals(1920,cursor.sourceWidth);assertEquals(1080,cursor.sourceHeight);
        JSONObject unchanged=packet(2,0,1);unchanged.getJSONObject("cursor_state").put("bitmap_id",41);
        assertTrue(cursor.receive(unchanged,2));assertNotNull(cursor.bitmap);
        assertTrue(cursor.receive(packet(3,7,1),3));assertNull(cursor.bitmap);
    }
    @Test public void nativeEventPublishesCursorChangesWithoutGenericDataCallback() throws Exception {
        var instrumentation=androidx.test.platform.app.InstrumentationRegistry.getInstrumentation();
        var count=new java.util.concurrent.atomic.AtomicInteger();
        NativeSession.Listener listener=new NativeSession.Listener(){
            public void status(String value){} public void connected(){} public void ended(String reason){}
            public void data(JSONObject value){fail("Cursor metadata must use its dedicated callback");}
            public void videoSize(int width,int height){} public void clipboard(String value){}
            public void statistics(RemoteNetworkStatistics.Snapshot value){}
            public void cursorChanged(){count.incrementAndGet();}
        };
        NativeSession session=new NativeSession(instrumentation.getTargetContext(),"127.0.0.1",1,"123456789","",listener);
        var field=NativeSession.class.getDeclaredField("RTC");field.setAccessible(true);
        var worker=(java.util.concurrent.ExecutorService)field.get(null);
        var event=NativeSession.class.getDeclaredMethod("onNativeEvent",int.class,byte[].class);event.setAccessible(true);
        try {
            byte[] data=packet(5,7,1).toString().getBytes(java.nio.charset.StandardCharsets.UTF_8);
            event.invoke(session,4,data);worker.submit(()->{}).get(5,java.util.concurrent.TimeUnit.SECONDS);
            instrumentation.waitForIdleSync();assertEquals(1,count.get());
            assertEquals(7,session.remoteCursor.shape(android.os.SystemClock.elapsedRealtime()));
            event.invoke(session,4,data);worker.submit(()->{}).get(5,java.util.concurrent.TimeUnit.SECONDS);
            instrumentation.waitForIdleSync();assertEquals(1,count.get());
        }finally{session.close();worker.submit(()->{}).get(5,java.util.concurrent.TimeUnit.SECONDS);}
    }
    @Test public void gameModeDrawsHostCursorAtItsHotspotAndHonorsHiddenState() throws Exception {
        var instrumentation=androidx.test.platform.app.InstrumentationRegistry.getInstrumentation();
        NativeSession.Listener listener=new NativeSession.Listener(){
            public void status(String value){} public void connected(){} public void ended(String reason){}
            public void data(JSONObject value){} public void videoSize(int w,int h){}
            public void clipboard(String value){} public void statistics(RemoteNetworkStatistics.Snapshot value){}
        };
        NativeSession session=new NativeSession(instrumentation.getTargetContext(),"127.0.0.1",1,"123456789","",listener);
        var relative=NativeSession.class.getDeclaredField("supportsRelativeMouse");relative.setAccessible(true);relative.setBoolean(session,true);
        JSONObject message=packet(1,0,1);
        message.getJSONObject("cursor_state").put("bitmap_id",17).put("bitmap",new JSONObject()
            .put("width",2).put("height",1).put("hotspot_x",1).put("hotspot_y",0)
            .put("source_width",400).put("source_height",300).put("argb_runs","01ffff000001ff0044ff"));
        JSONObject shifted=packet(2,0,1);
        shifted.getJSONObject("cursor_state").put("bitmap_id",17).put("visual_offset_x",.05);
        JSONObject hidden=packet(3,1,3);
        instrumentation.runOnMainSync(()->{
            RemoteVideoView view=new RemoteVideoView(instrumentation.getTargetContext(),session);
            view.measure(android.view.View.MeasureSpec.makeMeasureSpec(400,android.view.View.MeasureSpec.EXACTLY),
                    android.view.View.MeasureSpec.makeMeasureSpec(300,android.view.View.MeasureSpec.EXACTLY));
            view.layout(0,0,400,300);view.videoSize(400,300);view.setGameMode(true);
            view.setMouseMode(RemoteCursor.Mode.GAME);assertEquals(RemoteCursor.Mode.GAME,view.mouseMode());
            assertTrue(session.remoteCursor.receive(message,android.os.SystemClock.elapsedRealtime()));view.cursorChanged(0);
            android.view.View overlay=view.getChildAt(1);
            assertEquals(android.view.View.VISIBLE,overlay.getVisibility());
            android.graphics.Bitmap image=android.graphics.Bitmap.createBitmap(400,300,android.graphics.Bitmap.Config.ARGB_8888);
            overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0xffff0000,image.getPixel(79,210));assertEquals(0xff0044ff,image.getPixel(80,210));
            view.setGameMode(false);view.setMouseMode(RemoteCursor.Mode.HOST);
            view.mouseInput.virtualButton(RemoteMouseInput.LEFT,true);
            view.mouseInput.move(.75f,.5f);
            assertTrue(session.remoteCursor.receive(shifted,android.os.SystemClock.elapsedRealtime()));view.cursorChanged(0);
            image.eraseColor(0);overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0xffff0000,image.getPixel(99,210));assertEquals(0xff0044ff,image.getPixel(100,210));
            assertEquals(0,image.getPixel(320,150));
            view.setMouseMode(RemoteCursor.Mode.LOCAL);assertFalse(view.mouseInput.hasButton());
            image.eraseColor(0);overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0xff0044ff,image.getPixel(320,150));assertEquals(0,image.getPixel(100,210));
            session.setViewOnly(true);
            image.eraseColor(0);overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0xff0044ff,image.getPixel(100,210));assertEquals(0,image.getPixel(320,150));
            session.setViewOnly(false);
            view.setMouseMode(RemoteCursor.Mode.GAME);
            assertTrue(session.remoteCursor.receive(hidden,android.os.SystemClock.elapsedRealtime()));view.cursorChanged(0);
            image.eraseColor(0);overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0,image.getPixel(79,210));assertEquals(0,image.getPixel(80,210));
            assertEquals(0,image.getPixel(100,210));assertEquals(0,image.getPixel(320,150));
        });
        session.close();
    }
    @Test public void malformedBitmapCannotReplaceGoodState() throws Exception {
        RemoteCursor cursor=new RemoteCursor();assertTrue(cursor.receive(packet(1,7,1),1));
        JSONObject bad=packet(2,0,1);bad.getJSONObject("cursor_state").put("bitmap_id",1).put("bitmap",new JSONObject()
            .put("width",256).put("height",256).put("hotspot_x",0).put("hotspot_y",0).put("argb_runs","0100000000"));
        assertFalse(cursor.receive(bad,2));assertEquals(7,cursor.shape(3));
        bad.getJSONObject("cursor_state").getJSONObject("bitmap").put("width",300);
        assertFalse(cursor.receive(bad,4));
    }
    @Test public void explicitHiddenStateWinsOverRecentInputUntilStale() throws Exception {
        for(RemoteCursor.Mode mode:RemoteCursor.Mode.values()) {
            RemoteCursor cursor=new RemoteCursor();cursor.mode=mode;
            for(int reason=1;reason<=3;reason++) {
                JSONObject hidden=packet(reason,1,3);hidden.getJSONObject("cursor_state").put("hidden_reason",reason);
                assertTrue(cursor.receive(hidden,reason));cursor.noteInput(reason,true);
                assertEquals(1,cursor.shape(reason));assertFalse(cursor.useHostPosition(reason,false));
            }
            assertEquals(1,cursor.shape(1502));assertEquals(0,cursor.shape(1503));
            assertTrue(cursor.receive(packet(4,7,1),1510));assertEquals(7,cursor.shape(1510));
        }
    }
}
