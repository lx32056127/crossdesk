package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import java.util.ArrayList;
import static org.junit.Assert.*;

public class RemoteTcpForwardTest {
    @Test public void portsDoNotWrapOrAcceptPartialInput() {
        for (String invalid : new String[]{"", "0", "-1", "65536", "4294967297", "3.5", "+80", "80x", "１２３"})
            assertEquals(invalid, 0, RemoteTcpForward.parsePort(invalid));
        assertEquals(65535, RemoteTcpForward.parsePort("65535"));
        assertEquals(8080, RemoteTcpForward.parsePort(" 8080 "));
    }
    @Test public void configurationDoesNotRestorePermissionOrStartListening() throws Exception {
        String saved = "[{\"local\":8080,\"service\":80,\"epoch\":7,\"enabled\":true},"
                + "{\"local\":8080,\"service\":80},{\"local\":65536,\"service\":80},"
                + "{\"local\":4294967297,\"service\":80},{\"local\":-1,\"service\":80},"
                + "{\"local\":80.5,\"service\":80},{\"local\":\"80\",\"service\":80}]";
        var presets = RemoteTcpForward.readPresets(saved);
        assertEquals(1, presets.size());
        JSONObject written = new JSONArray(RemoteTcpForward.writePresets(presets)).getJSONObject(0);
        assertEquals(2, written.length());
        assertEquals(8080, written.getInt("local"));
        assertEquals(80, written.getInt("service"));
        RemoteTcpForward empty = new RemoteTcpForward();
        assertFalse(empty.canStart()); assertTrue(empty.rules.isEmpty());
        assertTrue(RemoteTcpForward.readPresets("broken").isEmpty());
    }
    @Test public void capsStoredAndLiveRulesAndRequiresFreshEpoch() throws Exception {
        ArrayList<RemoteTcpForward.Preset> presets = new ArrayList<>();
        JSONArray rules = new JSONArray();
        for (int i = 1; i <= 40; i++) {
            presets.add(new RemoteTcpForward.Preset(1000 + i, 80));
            rules.put(new JSONObject().put("id", i).put("local", 1000 + i).put("service", 80));
        }
        assertEquals(32, RemoteTcpForward.readPresets(RemoteTcpForward.writePresets(presets)).size());
        JSONObject state = new JSONObject().put("epoch", 1).put("ready", true);
        assertTrue(new RemoteTcpForward(state).canStart());
        assertFalse(new RemoteTcpForward(state.put("epoch", 0)).canStart());
        assertFalse(new RemoteTcpForward(state.put("epoch", -1)).canStart());
        assertFalse(new RemoteTcpForward(state.put("epoch", 2).put("ready", false)).canStart());
        RemoteTcpForward full = new RemoteTcpForward(state.put("ready", true).put("rules", rules));
        assertEquals(32, full.rules.size()); assertFalse(full.canStart());
        RemoteTcpForward after = new RemoteTcpForward(new JSONObject().put("epoch", 3));
        assertTrue(after.rules.isEmpty()); assertFalse(after.canStart()); assertNotEquals(full.epoch, after.epoch);
    }
}
