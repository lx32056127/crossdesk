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
        RemoteCursor cursor=new RemoteCursor();cursor.platform="windows";
        assertEquals(0,cursor.shape(0));
        assertTrue(cursor.receive(packet(1,7,1),10));assertEquals(7,cursor.shape(11));
        assertTrue(cursor.receive(packet(2,3,1),12));assertEquals(3,cursor.shape(13));
        assertTrue(cursor.receive(packet(3,1,2),14));cursor.noteInput(15);assertEquals(1,cursor.shape(16));
        assertTrue(cursor.receive(packet(4,1,3),17));assertEquals(1,cursor.shape(18));
    }
    @Test public void serialRolloverAndShapeOnlyFeedbackKeepLocalPosition() throws Exception {
        RemoteCursor cursor=new RemoteCursor();
        assertTrue(cursor.receive(packet(0xffffffffL,7,1),1));assertTrue(cursor.positionChanged);
        JSONObject next=packet(0,3,1);next.getJSONObject("cursor_state").put("position_update",false).put("x",.9);
        assertTrue(cursor.receive(next,2));assertFalse(cursor.positionChanged);assertEquals(.2,cursor.x,.0001);
        assertFalse(cursor.receive(packet(0xffffffffL,0,1),3));assertEquals(3,cursor.shape(4));
        assertFalse(cursor.receive(packet(0,0,1),5));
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
        JSONObject hidden=packet(2,1,3);
        instrumentation.runOnMainSync(()->{
            RemoteVideoView view=new RemoteVideoView(instrumentation.getTargetContext(),session);
            view.measure(android.view.View.MeasureSpec.makeMeasureSpec(400,android.view.View.MeasureSpec.EXACTLY),
                    android.view.View.MeasureSpec.makeMeasureSpec(300,android.view.View.MeasureSpec.EXACTLY));
            view.layout(0,0,400,300);view.videoSize(400,300);view.setGameMode(true);
            assertTrue(session.remoteCursor.receive(message,android.os.SystemClock.elapsedRealtime()));view.cursorChanged(0);
            android.view.View overlay=view.getChildAt(1);
            assertEquals(android.view.View.VISIBLE,overlay.getVisibility());
            android.graphics.Bitmap image=android.graphics.Bitmap.createBitmap(400,300,android.graphics.Bitmap.Config.ARGB_8888);
            overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0xffff0000,image.getPixel(79,210));assertEquals(0xff0044ff,image.getPixel(80,210));
            assertTrue(session.remoteCursor.receive(hidden,android.os.SystemClock.elapsedRealtime()));view.cursorChanged(0);
            image.eraseColor(0);overlay.draw(new android.graphics.Canvas(image));
            assertEquals(0,image.getPixel(79,210));assertEquals(0,image.getPixel(80,210));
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
    @Test public void missingMouseFallbackDoesNotOverrideGameHiddenCursor() throws Exception {
        RemoteCursor cursor=new RemoteCursor();cursor.platform="windows";
        JSONObject state=packet(1,1,3);state.getJSONObject("cursor_state").put("hidden_reason",3);
        assertTrue(cursor.receive(state,1));cursor.noteInput(2);assertEquals(0,cursor.shape(3));
        JSONObject hidden=packet(2,1,3);hidden.getJSONObject("cursor_state").put("hidden_reason",1);
        assertTrue(cursor.receive(hidden,4));assertEquals(1,cursor.shape(5));
    }
}
