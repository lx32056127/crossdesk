package cn.crossdesk.mobile;

/** Latest full XUSB report; key and hat sources never clear one another. */
final class GamepadState {
    private int keys, hats, leftDigital, rightDigital, leftTrigger, rightTrigger;
    private int leftX, leftY, rightX, rightY;
    void key(int mask, boolean down) { if (down) keys |= mask; else keys &= ~mask; }
    void triggerKey(boolean left, boolean down) {
        if (left) leftDigital = down ? 255 : 0; else rightDigital = down ? 255 : 0;
    }
    void motion(float lx, float ly, float rx, float ry, float lt, float rt, float hx, float hy) {
        leftX = stick(lx); leftY = stick(-ly); rightX = stick(rx); rightY = stick(-ry);
        leftTrigger = trigger(lt); rightTrigger = trigger(rt);
        hats = (hx < -.5f ? 4 : hx > .5f ? 8 : 0) | (hy < -.5f ? 1 : hy > .5f ? 2 : 0);
    }
    int[] report() { return new int[]{keys | hats, Math.max(leftTrigger, leftDigital),
            Math.max(rightTrigger, rightDigital), leftX, leftY, rightX, rightY}; }
    void clear() { keys = hats = leftDigital = rightDigital = leftTrigger = rightTrigger = leftX = leftY = rightX = rightY = 0; }
    static float normalized(float value, float min, float max, float flat, boolean trigger) {
        if (!Float.isFinite(value) || !Float.isFinite(min) || !Float.isFinite(max) || max <= min) return 0;
        float center = trigger ? min : (min + max) / 2;
        if (Math.abs(value - center) <= Math.max(0, Float.isFinite(flat) ? flat : 0)) return 0;
        float range = trigger ? max - min : (max - min) / 2;
        return Math.max(trigger ? 0 : -1, Math.min(1, (value - center) / range));
    }
    private static int stick(float value) {
        if (!Float.isFinite(value)) return 0;
        value = Math.max(-1, Math.min(1, value));
        return Math.round(value * (value < 0 ? 32768 : 32767));
    }
    private static int trigger(float value) {
        return Float.isFinite(value) ? Math.round(Math.max(0, Math.min(1, value)) * 255) : 0;
    }
}
