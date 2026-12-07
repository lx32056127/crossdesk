package cn.crossdesk.mobile;

/** Shared button ownership and cursor position for the video surface and fixed mouse buttons. */
final class RemoteMouseInput {
    static final int LEFT = 0, RIGHT = 1, MIDDLE = 2;
    interface Sender { void send(float x, float y, int flag, int wheel); }
    interface RelativeMotion { void move(float dx, float dy); }
    RelativeMotion relativeMotion;
    private final Sender sender;
    private float x = .5f, y = .5f;
    private boolean gestureLeft;
    private int virtualButtons, hardwareButtons;
    private long revision;
    Runnable didCancel;
    float viewportWidth, viewportHeight;

    RemoteMouseInput(Sender sender) { this.sender = sender; }
    boolean hasVirtualButton() { return virtualButtons != 0; }
    long revision() { return revision; }
    private int buttons() {
        return hardwareButtons | virtualButtons | (gestureLeft ? 1 : 0);
    }
    private void sendChanges(int previous) {
        int current = buttons();
        for (int i = 0; i < 3; i++) {
            int bit = 1 << i;
            if (((previous ^ current) & bit) != 0) send(2 * i + ((current & bit) != 0 ? 1 : 2), 0);
        }
    }
    void hardwareButtons(int mask) {
        int previous = buttons();
        hardwareButtons = mask & 7;
        sendChanges(previous);
    }
    boolean hasButton(){return buttons()!=0;}
    void remotePosition(float x,float y){this.x=x;this.y=y;}
    void move(float x, float y) {
        this.x = Math.max(0, Math.min(1, x)); this.y = Math.max(0, Math.min(1, y));
        send(0, 0);
    }
    void drag(float dx, float dy) {
        if (!hasVirtualButton() || viewportWidth <= 0 || viewportHeight <= 0) return;
        if (relativeMotion != null) relativeMotion.move(dx, dy);
        else move(x + dx / viewportWidth, y + dy / viewportHeight);
    }
    void gestureLeft(boolean down) {
        if (down && hasVirtualButton()) return;
        if (gestureLeft == down) return;
        int previous = buttons();
        gestureLeft = down;
        sendChanges(previous);
    }
    void click(int down, int up) {
        if (hasVirtualButton() || (buttons() & (1 << ((down - 1) / 2))) != 0) return;
        send(down, 0); send(up, 0);
    }
    void virtualButton(int button, boolean down) {
        if (button < LEFT || button > MIDDLE) return;
        int bit = 1 << button;
        if (((virtualButtons & bit) != 0) == down) return;
        if (down) {
            gestureLeft(false);
            revision++;
        }
        int previous = buttons();
        if (down) virtualButtons |= bit; else virtualButtons &= ~bit;
        sendChanges(previous);
    }
    void scroll(int direction) {
        if (direction != 0) send(7, direction > 0 ? 1 : -1);
    }
    void hardwareScroll(int dx, int dy) {
        if (dx != 0) send(8, dx);
        if (dy != 0) send(7, dy);
    }
    void releaseAll() {
        int previous = buttons();
        hardwareButtons = virtualButtons = 0;
        gestureLeft = false;
        sendChanges(previous);
        revision++;
        if (didCancel != null) didCancel.run();
    }
    private void send(int flag, int wheel) { sender.send(x, y, flag, wheel); }
}
