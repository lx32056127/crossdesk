package cn.crossdesk.mobile;

import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class MicrophoneTest {
    @Test public void boundsQueueAndDiscardsOldSpeech() {
        MicrophonePcmBuffer buffer = new MicrophonePcmBuffer();
        byte[] frame = new byte[960];
        buffer.offer(new byte[1], 0);
        assertNull(buffer.poll(0));
        for (int i = 0; i < 12; ++i) { frame[0] = (byte)i; buffer.offer(frame, i * 10_000_000L); }
        frame[0] = 99; // The capture worker may reuse its input.
        assertEquals(4, buffer.poll(110_000_000L)[0]);
        assertEquals(11, buffer.poll(210_000_000L)[0]);
        assertNull(buffer.poll(210_000_000L));
        buffer.offer(frame, 0);
        assertNull(buffer.poll(MicrophonePcmBuffer.MAX_AGE_NS + 1));
        buffer.offer(frame, 100);
        buffer.clear();
        assertNull(buffer.poll(100));
    }

    @Test public void startRequiresKnownAvailableAllowedIdleEndpoint() throws Exception {
        JSONObject value = new JSONObject();
        assertFalse(new RemoteMicrophone(value).canStart());
        value.put("known", true).put("available", true);
        assertFalse(new RemoteMicrophone(value).canStart());
        value.put("allowed", true);
        assertTrue(new RemoteMicrophone(value).canStart());
        value.put("waiting", true);
        assertFalse(new RemoteMicrophone(value).canStart());
        value.put("waiting", false).put("starting", true);
        assertTrue(new RemoteMicrophone(value).active());
        assertFalse(new RemoteMicrophone(value).canStart());
        value.put("starting", false).put("sending", true);
        assertTrue(new RemoteMicrophone(value).active());
        value.put("sending", false).put("available", false);
        assertFalse(new RemoteMicrophone(value).canStart());
    }
}
