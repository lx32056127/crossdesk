package cn.crossdesk.mobile;

/** Stops delayed terminal input crossing a tab, dialog, or connection change. */
final class TerminalRequestGate {
    private boolean visible;
    private long generation, selected;
    synchronized void visible(boolean value) { visible = value; if (!value) ++generation; }
    synchronized boolean visible() { return visible; }
    synchronized void select(long id) { if (selected != id) { selected = id; ++generation; } }
    synchronized long selected() { return selected; }
    synchronized long generation() { return generation; }
    synchronized boolean accepts(long ticket, long tab, long epoch, long currentEpoch, long ageMs) {
        return visible && generation == ticket && selected == tab && epoch > 0 &&
                epoch == currentEpoch && ageMs >= 0 && ageMs <= 5000;
    }
}
