package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class RemoteFilesTest {
    private static JSONObject state(long epoch, JSONArray transfers) throws Exception {
        JSONObject result = new JSONObject().put("epoch", epoch).put("ready", true).put("revision", 1);
        if (transfers != null) result.put("transfers", transfers);
        return result;
    }
    private static JSONObject transfer(int id, String status, boolean sending, long done, long total) throws Exception {
        return new JSONObject().put("id", id).put("status", status).put("sending", sending).put("done", done).put("total", total).put("name", "中文 🎮.bin");
    }
    @Test public void progressUsesRealBytesAndClosesFiveSecondsAfterAllTasksFinish() throws Exception {
        RemoteFiles model = new RemoteFiles();
        JSONArray tasks = new JSONArray().put(transfer(1, "active", true, 5, 10)).put(transfer(1, "active", false, 4, 16));
        model.apply(state(2, tasks), 100);
        assertEquals(2, model.transfers.size());
        assertEquals(50, model.transfers.get("s:1").percent()); assertEquals(25, model.transfers.get("r:1").percent());
        assertTrue(model.shouldShowProgress()); assertFalse(model.shouldAutoHide(100000));
        model.hideProgress(); model.apply(state(2, tasks), 200); assertFalse(model.shouldShowProgress());
        tasks.put(0, transfer(1, "completed", true, 10, 10));
        model.apply(state(2, tasks), 300); assertFalse(model.shouldAutoHide(100000));
        tasks.put(1, transfer(1, "cancelled", false, 4, 16));
        model.apply(state(2, tasks), 400);
        model.apply(state(2, null), 1000);
        assertFalse(model.shouldAutoHide(5399)); assertTrue(model.shouldAutoHide(5400));
        tasks.put(transfer(2, "completed", true, 0, 0));
        model.apply(state(2, tasks), 10000);
        assertTrue(model.shouldShowProgress()); assertFalse(model.shouldAutoHide(14999));
        assertTrue(model.shouldAutoHide(15000)); assertEquals(100, model.transfers.get("s:2").percent());
    }
    @Test public void staleListingCannotReplaceNewNavigationOrNewConnection() throws Exception {
        RemoteFiles model = new RemoteFiles(); model.apply(state(1, null), 0); model.listingId = 8;
        JSONObject result = new JSONObject().put("ok", true).put("path", "C:\\中文").put("parent", "C:\\")
            .put("mutation_version", 1).put("trash_supported", true).put("entries", new JSONArray().put(new JSONObject().put("name", "🎮.bin")));
        JSONObject old = new JSONObject().put("id", 7).put("result", result);
        model.apply(state(1, null).put("events", new JSONArray().put(old)), 100);
        assertTrue(model.entries.isEmpty());
        model.apply(state(1, null).put("events", new JSONArray().put(old.put("id", 8))), 101);
        assertTrue(model.canMutate); assertTrue(model.canTrash);
        assertEquals("C:\\中文\\🎮.bin", model.entries.get(0).path);
        model.apply(state(2, null).put("events", new JSONArray().put(old)), 200);
        assertTrue(model.entries.isEmpty()); assertFalse(model.canMutate); assertEquals(0, model.listingId);
    }
    @Test public void remotePathAndNameValidationKeepsWindowsPathsAndRejectsTraversal() throws Exception {
        assertEquals("C:\\game.bin", RemoteFiles.join("C:\\", "game.bin"));
        assertEquals("C:\\Users\\a", RemoteFiles.join("C:\\Users", "a"));
        assertEquals("/home/a", RemoteFiles.join("/home", "a"));
        for (String name : new String[]{"", ".", "..", "../a", "a/b", "a\\b", "x\0y"}) assertEquals("", RemoteFiles.join("C:\\", name));
        assertTrue(RemoteFiles.validName("中文 🎮.bin"));
        for (String name : new String[]{"", "..", "a/b", "a\\b", "a:", "end.", "end ", "a\nb"}) assertFalse(name, RemoteFiles.validName(name));
    }
    @Test public void errorsDoNotPretendMutationSucceededAndEpochRevokesCapabilities() throws Exception {
        RemoteFiles model = new RemoteFiles(); model.apply(state(1, null).put("flow_supported", true), 0);
        assertTrue(model.flowSupported); model.mutationId = 15;
        JSONObject failure = new JSONObject().put("id", 15).put("result", new JSONObject().put("ok", false).put("error", "already_exists"));
        model.apply(state(1, null).put("events", new JSONArray().put(failure)), 100);
        assertEquals("already_exists", model.error); assertEquals(0, model.mutationId); assertFalse(model.refreshNeeded);
        model.apply(state(2, null).put("ready", false), 200);
        assertFalse(model.ready); assertFalse(model.flowSupported); assertTrue(model.error.isEmpty());
    }
}
