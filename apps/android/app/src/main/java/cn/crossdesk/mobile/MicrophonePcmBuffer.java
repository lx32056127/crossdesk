package cn.crossdesk.mobile;

import java.util.ArrayDeque;

/** Complete 10 ms mono S16 frames. Old speech must never catch up after a stall. */
final class MicrophonePcmBuffer {
    static final int FRAME_BYTES = 960;
    static final long MAX_AGE_NS = 100_000_000L;
    private static final int MAX_FRAMES = 8;
    private static final class Frame {
        final byte[] pcm;
        final long time;
        Frame(byte[] pcm, long time) { this.pcm = pcm; this.time = time; }
    }
    private final ArrayDeque<Frame> frames = new ArrayDeque<>();
    synchronized void offer(byte[] pcm, long now) {
        if (pcm == null || pcm.length != FRAME_BYTES) return;
        while (frames.size() >= MAX_FRAMES) frames.removeFirst();
        frames.addLast(new Frame(pcm.clone(), now));
    }
    synchronized byte[] poll(long now) {
        while (!frames.isEmpty()) {
            Frame frame = frames.removeFirst();
            if (now >= frame.time && now - frame.time <= MAX_AGE_NS) return frame.pcm;
        }
        return null;
    }
    synchronized void clear() { frames.clear(); }
}
