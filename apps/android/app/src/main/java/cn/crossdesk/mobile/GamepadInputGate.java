package cn.crossdesk.mobile;

/** Guarded by GamepadInput's monitor together with the selected device/report. */
final class GamepadInputGate {
    private boolean foreground, focused, menuOpen;
    private long generation;

    void foreground(boolean value) {
        foreground = value;
        if (!value) cancelStart();
    }
    void focused(boolean value) { focused = value; }
    void menuOpen(boolean value) { menuOpen = value; }
    void cancelStart() { ++generation; }
    long generation() { return generation; }
    // Starting from the device picker is valid while its dialog owns focus.
    boolean canStart(long ticket) { return foreground && ticket == generation; }
    boolean canPoll() { return foreground; }
    boolean acceptsInput() { return foreground && focused && !menuOpen; }
}
