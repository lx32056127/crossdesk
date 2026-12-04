package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class RemoteTerminalTest {
    private static JSONObject snapshot(long epoch) throws Exception {
        return new JSONObject().put("epoch", epoch).put("known", true).put("allowed", true)
            .put("tabs", new JSONArray().put(new JSONObject().put("id", 4).put("shell", "powershell").put("state", "open")));
    }
    @Test public void grantsAndSessionStateControlInputAndFiveTabLimit() throws Exception {
        JSONObject data = snapshot(9);
        RemoteTerminal state = new RemoteTerminal(data, null);
        assertTrue(state.canOpen()); assertTrue(state.canInput(4)); assertFalse(state.canInput(5));
        for (String key : new String[]{"known", "allowed"}) {
            RemoteTerminal denied = new RemoteTerminal(new JSONObject(data.toString()).put(key, false), null);
            assertFalse(denied.canOpen()); assertFalse(denied.canInput(4));
        }
        assertFalse(new RemoteTerminal(snapshot(0), null).canInput(4));
        assertFalse(new RemoteTerminal(snapshot(9).put("unavailable", "admin_required"), null).canOpen());
        for (String stopped : new String[]{"opening", "exited", "closed", "detached", "failed"}) {
            data.getJSONArray("tabs").getJSONObject(0).put("state", stopped);
            assertFalse(new RemoteTerminal(data, null).canInput(4));
        }
        for (int id = 5; id < 9; id++) data.getJSONArray("tabs").put(new JSONObject().put("id", id));
        assertFalse(new RemoteTerminal(data, null).canOpen());
    }
    @Test public void screenCacheCannotCrossEpochOrDeletedTab() throws Exception {
        JSONObject data = snapshot(9).put("frame", new JSONObject().put("id", 4).put("revision", 7)
            .put("columns", 80).put("rows", 24).put("spans", new JSONArray()
                .put(new JSONArray().put(0).put(0).put(4).put("中文").put(0xeeeeee).put(0x121822).put(false))
                .put(new JSONArray().put(-1).put(0).put(1).put("invalid"))));
        RemoteTerminal first = new RemoteTerminal(data, null);
        assertEquals(1, first.frame.spans.size()); assertEquals("中文", first.frame.spans.get(0).text);
        assertSame(first.frame, new RemoteTerminal(snapshot(9), first).frame);
        assertNull(new RemoteTerminal(snapshot(10), first).frame);
        assertNull(new RemoteTerminal(snapshot(9).put("tabs", new JSONArray()), first).frame);
    }
    @Test public void queuedInputCannotCrossTabDialogConnectionOrTimeout() {
        TerminalRequestGate gate = new TerminalRequestGate(); gate.select(4);
        assertFalse(gate.accepts(gate.generation(), 4, 7, 7, 0));
        gate.visible(true);
        long ticket = gate.generation();
        assertTrue(gate.accepts(ticket, 4, 7, 7, 5000));
        assertFalse(gate.accepts(ticket, 4, 7, 7, 5001));
        assertFalse(gate.accepts(ticket, 4, 7, 8, 0));
        assertFalse(gate.accepts(ticket, 4, 0, 0, 0));
        gate.select(5); gate.select(4);
        assertFalse(gate.accepts(ticket, 4, 7, 7, 0));
        ticket = gate.generation(); gate.visible(false); gate.visible(true);
        assertFalse(gate.accepts(ticket, 4, 7, 7, 0));
    }
    @Test public void textLimitCountsUtf8BytesAndRejectsNul() {
        assertEquals(6, RemoteTerminal.input("中文").length);
        assertEquals(4, RemoteTerminal.input("😀").length);
        assertEquals(8000, RemoteTerminal.input(repeat('x', 8000)).length);
        assertNull(RemoteTerminal.input(repeat('x', 8001)));
        assertNull(RemoteTerminal.input(repeat('中', 2667)));
        assertNull(RemoteTerminal.input("a\0b"));
    }
    private static String repeat(char value, int count) {
        char[] chars = new char[count]; java.util.Arrays.fill(chars, value); return new String(chars);
    }
}
