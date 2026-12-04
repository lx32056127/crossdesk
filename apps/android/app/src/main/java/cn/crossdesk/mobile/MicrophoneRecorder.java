package cn.crossdesk.mobile;

import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;

/** Owned by NativeSession's RTC executor; the reader never calls back into RTC. */
final class MicrophoneRecorder implements AutoCloseable {
    private AudioRecord record;
    private Thread worker;
    private static final class Run { volatile boolean active = true; }
    private Run run;
    private MicrophonePcmBuffer buffer = new MicrophonePcmBuffer();

    boolean start(Context context) {
        close();
        if (context.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO)
                != PackageManager.PERMISSION_GRANTED) return false;
        try {
            int minimum = AudioRecord.getMinBufferSize(48000, AudioFormat.CHANNEL_IN_MONO,
                    AudioFormat.ENCODING_PCM_16BIT);
            if (minimum <= 0) return false;
            record = new AudioRecord(MediaRecorder.AudioSource.VOICE_COMMUNICATION, 48000,
                    AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT,
                    Math.max(minimum, MicrophonePcmBuffer.FRAME_BYTES * 8));
            if (record.getState() != AudioRecord.STATE_INITIALIZED) { close(); return false; }
            record.startRecording();
            if (record.getRecordingState() != AudioRecord.RECORDSTATE_RECORDING) { close(); return false; }
            buffer = new MicrophonePcmBuffer();
            final AudioRecord source = record;
            final MicrophonePcmBuffer output = buffer;
            final Run current = new Run();
            run = current;
            worker = new Thread(() -> read(source, output, current), "CrossDesk microphone");
            worker.start();
            return true;
        } catch (RuntimeException error) { close(); return false; }
    }

    private void read(AudioRecord source, MicrophonePcmBuffer output, Run current) {
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_AUDIO);
        short[] samples = new short[MicrophonePcmBuffer.FRAME_BYTES / 2];
        int used = 0;
        long started = System.nanoTime();
        try {
            while (current.active && !Thread.currentThread().isInterrupted()) {
                int count = source.read(samples, used, samples.length - used, AudioRecord.READ_BLOCKING);
                if (count <= 0) break;
                if (used == 0) started = System.nanoTime();
                used += count;
                if (used != samples.length) continue;
                byte[] pcm = new byte[MicrophonePcmBuffer.FRAME_BYTES];
                for (int i = 0; i < samples.length; ++i) {
                    pcm[i * 2] = (byte) samples[i];
                    pcm[i * 2 + 1] = (byte) (samples[i] >> 8);
                }
                output.offer(pcm, started);
                used = 0;
            }
        } catch (RuntimeException ignored) { /* Protocol timeout closes a failed device. */ }
        finally { current.active = false; output.clear(); }
    }

    byte[] poll() { return run != null && run.active ? buffer.poll(System.nanoTime()) : null; }

    @Override public void close() {
        if (run != null) run.active = false;
        run = null;
        AudioRecord old = record;
        record = null;
        if (old != null) {
            try { old.stop(); } catch (RuntimeException ignored) { }
        }
        if (worker != null) {
            worker.interrupt();
            try { worker.join(500); } catch (InterruptedException error) { Thread.currentThread().interrupt(); }
            worker = null;
        }
        if (old != null) old.release();
        buffer.clear();
    }
}
