package cn.crossdesk.mobile;

import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class GamepadTest {
    @Test public void suspendsInputAndRumbleAcrossFocusAndMenusWithoutReopening() {
        GamepadInputGate gate = new GamepadInputGate();
        assertFalse(gate.canStart(gate.generation()));
        gate.foreground(true);
        long ticket = gate.generation();
        assertTrue(gate.canStart(ticket)); // The picker may still own window focus.
        assertFalse(gate.acceptsInput());
        gate.focused(true);
        assertTrue(gate.acceptsInput());
        gate.menuOpen(true);
        assertFalse(gate.acceptsInput());
        assertTrue(gate.canPoll()); // Send neutral reports, keep the authorized run.
        gate.focused(false);
        gate.menuOpen(false);
        assertFalse(gate.acceptsInput());
        gate.focused(true);
        assertTrue(gate.acceptsInput());
        assertTrue(gate.canStart(ticket));
    }
    @Test public void backgroundPipAndManualStopInvalidateQueuedStarts() {
        GamepadInputGate gate = new GamepadInputGate();
        gate.foreground(true); gate.focused(true);
        long ticket = gate.generation();
        gate.foreground(false);
        assertFalse(gate.acceptsInput());
        assertFalse(gate.canPoll());
        assertFalse(gate.canStart(ticket));
        gate.foreground(true);
        assertFalse(gate.canStart(ticket)); // Returning cannot execute an old request.
        long newTicket = gate.generation();
        assertTrue(gate.canStart(newTicket));
        gate.cancelStart();
        assertFalse(gate.canStart(newTicket));
        assertTrue(gate.canStart(gate.generation())); // Only a new explicit request.
    }
    @Test public void normalizesRangesDeadZonesAndInvalidHardwareValues() {
        assertEquals(0, GamepadState.normalized(.05f, -1, 1, .1f, false), 0);
        assertEquals(1, GamepadState.normalized(255, 0, 255, 0, false), 0);
        assertEquals(-1, GamepadState.normalized(0, 0, 255, 0, false), 0);
        assertEquals(.5f, GamepadState.normalized(127.5f, 0, 255, 0, true), .001f);
        assertEquals(0, GamepadState.normalized(-1, -1, 1, 0, true), 0);
        assertEquals(1, GamepadState.normalized(1, -1, 1, 0, true), 0);
        assertEquals(0, GamepadState.normalized(Float.NaN, -1, 1, 0, false), 0);
        assertEquals(0, GamepadState.normalized(1, 1, 1, 0, false), 0);
    }
    @Test public void preservesIndependentInputSourcesAndReleasesAllControls() {
        GamepadState state = new GamepadState();
        state.key(0x1001, true); // A and keyboard D-pad up.
        state.triggerKey(true, true);
        state.motion(-1, -1, 1, 1, .25f, .5f, 1, 0);
        assertArrayEquals(new int[]{0x1009, 255, 128, -32768, 32767, 32767, -32768}, state.report());
        state.motion(0, 0, 0, 0, .25f, 0, 0, 0);
        assertEquals(0x1001, state.report()[0]); // Releasing the hat preserves held keys.
        state.triggerKey(true, false);
        assertEquals(64, state.report()[1]); // Releasing the digital trigger preserves the analog trigger.
        state.key(0x1001, false);
        assertEquals(0, state.report()[0]);
        state.clear(); assertArrayEquals(new int[7], state.report());
    }
    @Test public void requiresRemoteDriverGrantAndFreshConnection() throws Exception {
        JSONObject value = new JSONObject().put("known", true).put("available", true)
                .put("allowed", true).put("epoch", 7);
        assertTrue(new RemoteGamepad(value).canStart());
        for (String key : new String[]{"known", "available", "allowed"})
            assertFalse(new RemoteGamepad(new JSONObject(value.toString()).put(key, false)).canStart());
        for (String key : new String[]{"sending", "starting", "waiting"})
            assertFalse(new RemoteGamepad(new JSONObject(value.toString()).put(key, true)).canStart());
        assertFalse(new RemoteGamepad(value.put("epoch", 0)).canStart());
        assertFalse(new RemoteGamepad(new JSONObject().put("epoch", 8)).active());
    }
}
