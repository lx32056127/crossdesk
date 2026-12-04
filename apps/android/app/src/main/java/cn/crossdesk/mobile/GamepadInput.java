package cn.crossdesk.mobile;

import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import java.util.ArrayList;
import java.util.List;

/** Uses only the explicitly selected controller, including its own vibrator. */
final class GamepadInput implements AutoCloseable {
    private final GamepadState state = new GamepadState();
    private final GamepadInputGate gate = new GamepadInputGate();
    private int selected = -1;
    private String descriptor = "";
    private Vibrator vibrator;
    static boolean supported(InputDevice device) {
        return device != null && !device.isVirtual() && (device.supportsSource(InputDevice.SOURCE_GAMEPAD)
                || device.supportsSource(InputDevice.SOURCE_JOYSTICK));
    }
    static List<InputDevice> devices() {
        ArrayList<InputDevice> result = new ArrayList<>();
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (supported(device)) result.add(device);
        }
        return result;
    }
    synchronized long startGeneration() { return gate.generation(); }
    synchronized boolean canStart(long generation) { return gate.canStart(generation); }
    synchronized void foreground(boolean value) {
        gate.foreground(value);
        if (!value) close();
    }
    synchronized void focused(boolean value) {
        gate.focused(value);
        if (!gate.acceptsInput()) clear();
    }
    synchronized void menuOpen(boolean value) {
        gate.menuOpen(value);
        if (!gate.acceptsInput()) clear();
    }
    synchronized void cancelStart() { gate.cancelStart(); close(); }
    synchronized boolean open(int id, String expectedDescriptor, long generation) {
        if (!gate.canStart(generation)) return false;
        close();
        InputDevice device = InputDevice.getDevice(id);
        if (!supported(device) || !device.getDescriptor().equals(expectedDescriptor)) return false;
        selected = id; descriptor = device.getDescriptor();
        vibrator = device.getVibrator();
        return true;
    }
    private boolean matches(InputDevice device) {
        return supported(device) && selected == device.getId() && descriptor.equals(device.getDescriptor());
    }
    synchronized int[] poll() {
        if (!gate.canPoll() || selected < 0 || !matches(InputDevice.getDevice(selected))) { close(); return null; }
        if (!gate.acceptsInput()) state.clear();
        return state.report();
    }
    synchronized void clear() { state.clear(); rumble(0, 0); }
    synchronized void removed(int id) { if (selected == id) close(); }
    synchronized boolean key(KeyEvent event) {
        if (!gate.acceptsInput() || !matches(event.getDevice()) || (event.getAction() != KeyEvent.ACTION_DOWN && event.getAction() != KeyEvent.ACTION_UP)) return false;
        boolean down = event.getAction() == KeyEvent.ACTION_DOWN;
        if (event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_L2 || event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_R2) {
            state.triggerKey(event.getKeyCode() == KeyEvent.KEYCODE_BUTTON_L2, down); return true;
        }
        int mask = switch (event.getKeyCode()) {
            case KeyEvent.KEYCODE_DPAD_UP -> 1;
            case KeyEvent.KEYCODE_DPAD_DOWN -> 2;
            case KeyEvent.KEYCODE_DPAD_LEFT -> 4;
            case KeyEvent.KEYCODE_DPAD_RIGHT -> 8;
            case KeyEvent.KEYCODE_BUTTON_START -> 0x10;
            case KeyEvent.KEYCODE_BUTTON_SELECT -> 0x20;
            case KeyEvent.KEYCODE_BUTTON_THUMBL -> 0x40;
            case KeyEvent.KEYCODE_BUTTON_THUMBR -> 0x80;
            case KeyEvent.KEYCODE_BUTTON_L1 -> 0x100;
            case KeyEvent.KEYCODE_BUTTON_R1 -> 0x200;
            case KeyEvent.KEYCODE_BUTTON_MODE -> 0x400;
            case KeyEvent.KEYCODE_BUTTON_A -> 0x1000;
            case KeyEvent.KEYCODE_BUTTON_B -> 0x2000;
            case KeyEvent.KEYCODE_BUTTON_X -> 0x4000;
            case KeyEvent.KEYCODE_BUTTON_Y -> 0x8000;
            default -> 0;
        };
        if (mask == 0) return false;
        state.key(mask, down); return true;
    }
    synchronized boolean motion(MotionEvent event) {
        InputDevice device = event.getDevice();
        if (!gate.acceptsInput() || !matches(device) || !event.isFromSource(InputDevice.SOURCE_JOYSTICK) || event.getActionMasked() != MotionEvent.ACTION_MOVE) return false;
        state.motion(axis(event, MotionEvent.AXIS_X, false), axis(event, MotionEvent.AXIS_Y, false),
                axis(event, choose(device, MotionEvent.AXIS_Z, MotionEvent.AXIS_RX), false),
                axis(event, choose(device, MotionEvent.AXIS_RZ, MotionEvent.AXIS_RY), false),
                axis(event, choose(device, MotionEvent.AXIS_LTRIGGER, MotionEvent.AXIS_BRAKE), true),
                axis(event, choose(device, MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_GAS), true),
                axis(event, MotionEvent.AXIS_HAT_X, false), axis(event, MotionEvent.AXIS_HAT_Y, false));
        return true;
    }
    private static int choose(InputDevice device, int preferred, int fallback) {
        return device.getMotionRange(preferred) != null ? preferred : fallback;
    }
    private static float axis(MotionEvent event, int axis, boolean trigger) {
        InputDevice.MotionRange range = event.getDevice().getMotionRange(axis, event.getSource());
        if (range == null) range = event.getDevice().getMotionRange(axis);
        return range == null ? 0 : GamepadState.normalized(event.getAxisValue(axis), range.getMin(), range.getMax(), range.getFlat(), trigger);
    }
    synchronized void rumble(int large, int small) {
        if (vibrator == null) return;
        int amplitude = gate.acceptsInput() ? Math.max(0, Math.min(255, Math.max(large, small))) : 0;
        try {
            if (!vibrator.hasVibrator()) return;
            if (amplitude == 0) vibrator.cancel();
            else vibrator.vibrate(VibrationEffect.createOneShot(250, amplitude));
        } catch (RuntimeException ignored) { /* A disconnected controller may lose its vibrator. */ }
    }
    @Override public synchronized void close() {
        rumble(0, 0); vibrator = null; selected = -1; descriptor = ""; state.clear();
    }
}
