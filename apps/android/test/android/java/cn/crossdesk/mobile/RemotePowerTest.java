package cn.crossdesk.mobile;

import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class RemotePowerTest {
    private JSONObject granted() throws Exception {
        return new JSONObject().put("known", true).put("supported", true)
                .put("allowed", true).put("epoch", 7).put("state", "idle");
    }
    @Test public void requiresCapabilityGrantAndLiveConnection() throws Exception {
        assertFalse(new RemotePower().canRequest("shutdown"));
        JSONObject state = granted();
        assertTrue(new RemotePower(state).canRequest("shutdown"));
        for (String gate : new String[]{"known", "supported", "allowed"}) {
            JSONObject revoked = new JSONObject(state.toString()).put(gate, false);
            assertFalse(new RemotePower(revoked).canRequest("shutdown"));
        }
        assertFalse(new RemotePower(state.put("epoch", 0)).canRequest("shutdown"));
        assertFalse(new RemotePower(state.put("epoch", -1)).canRequest("shutdown"));
    }
    @Test public void pendingAndScheduledRequestsCannotBeOverwritten() throws Exception {
        JSONObject state = granted();
        assertFalse(new RemotePower(state).canRequest("cancel"));
        assertFalse(new RemotePower(state).canRequest("hibernate"));
        assertFalse(new RemotePower(state.put("waiting", true)).canRequest("restart"));
        state.put("waiting", false).put("state", "scheduled");
        RemotePower scheduled = new RemotePower(state);
        assertTrue(scheduled.canRequest("cancel"));
        assertFalse(scheduled.canRequest("lock"));
        assertFalse(scheduled.canRequest("restart"));
        assertFalse(scheduled.canRequest("shutdown"));
        assertFalse(new RemotePower(state.put("allowed", false)).canRequest("cancel"));
    }
    @Test public void disconnectSnapshotClearsPriorAuthority() throws Exception {
        RemotePower before = new RemotePower(granted());
        RemotePower after = new RemotePower(new JSONObject().put("epoch", 8));
        assertNotEquals(before.epoch, after.epoch);
        assertFalse(after.canRequest("lock"));
        assertFalse(after.canRequest("cancel"));
    }
}
