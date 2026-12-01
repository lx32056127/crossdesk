package cn.crossdesk.mobile;

import android.app.*;
import android.content.*;
import android.content.pm.ServiceInfo;
import android.graphics.PixelFormat;
import android.hardware.display.*;
import android.media.Image;
import android.media.ImageReader;
import android.media.projection.*;
import android.os.*;
import android.util.DisplayMetrics;
import android.view.Display;
import android.widget.Toast;
import java.util.concurrent.atomic.AtomicBoolean;

/** Owns one OS-approved screen capture and exposes a persistent local stop action. */
public final class ScreenShareService extends Service implements DisplayManager.DisplayListener {
    private static final String CHANNEL = "screen_sharing";
    private static final String STOP = "cn.crossdesk.mobile.STOP_SHARING";
    private static final int NOTIFICATION = 42;
    private static volatile NativeSession owner;
    private static ScreenShareService active;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final AtomicBoolean framePending = new AtomicBoolean();
    private NativeSession session;
    private MediaProjection projection;
    private VirtualDisplay display;
    private ImageReader reader;
    private int sourceWidth, sourceHeight;
    private boolean fullScreen;

    static boolean owns(NativeSession value) { return value != null && value == owner; }
    static boolean sharing() { return owner != null; }
    static void start(Activity activity, NativeSession value, Intent grant) {
        if (value == null || value.isClosed() || owner != null) return;
        owner = value;
        try { activity.startForegroundService(new Intent(activity, ScreenShareService.class).putExtra("grant", grant)); }
        catch (RuntimeException ex) { owner = null; throw ex; }
    }
    static void stop(Context context) {
        NativeSession value = owner;
        owner = null;
        if (value != null) value.stopHosting();
        context.stopService(new Intent(context, ScreenShareService.class));
    }
    static boolean allowsInput(NativeSession value) {
        return owns(value) && active != null && active.fullScreen;
    }
    @Override public IBinder onBind(Intent intent) { return null; }
    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || STOP.equals(intent.getAction()) || owner == null) {
            stopSelf(); return START_NOT_STICKY;
        }
        if (projection != null) return START_NOT_STICKY;
        session = owner;
        try {
            NotificationManager nm = getSystemService(NotificationManager.class);
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, "屏幕共享", NotificationManager.IMPORTANCE_LOW));
            int immutable = PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT;
            PendingIntent open = PendingIntent.getActivity(this, 0, new Intent(this, MainActivity.class), immutable);
            PendingIntent stop = PendingIntent.getService(this, 0, new Intent(this, ScreenShareService.class).setAction(STOP), immutable);
            Notification notification = new Notification.Builder(this, CHANNEL).setSmallIcon(R.drawable.ic_remote_session)
                .setContentTitle("CrossDesk 正在共享本机屏幕").setContentIntent(open).setOngoing(true)
                .addAction(new Notification.Action.Builder(null, "停止共享", stop).build()).build();
            if (Build.VERSION.SDK_INT >= 29) startForeground(NOTIFICATION, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION);
            else startForeground(NOTIFICATION, notification);
            Intent grant = intent.getParcelableExtra("grant");
            projection = getSystemService(MediaProjectionManager.class).getMediaProjection(Activity.RESULT_OK, grant);
            if (projection == null) throw new IllegalStateException();
            projection.registerCallback(callback, handler);
            DisplayMetrics metrics = metrics();
            configure(metrics.widthPixels, metrics.heightPixels);
            getSystemService(DisplayManager.class).registerDisplayListener(this, handler);
            active = this;
            session.startHosting(ok -> {
                if (!owns(session)) return;
                if (ok) handler.post(capture);
                else { Toast.makeText(this, "无法读取本机共享授权", Toast.LENGTH_LONG).show(); stopSelf(); }
            });
        } catch (RuntimeException error) {
            Toast.makeText(this, "无法启动系统录屏，请重新授权", Toast.LENGTH_LONG).show();
            stopSelf();
        }
        return START_NOT_STICKY;
    }
    private final MediaProjection.Callback callback = new MediaProjection.Callback() {
        @Override public void onStop() { stopSelf(); }
        @Override public void onCapturedContentResize(int width, int height) { resize(width, height); }
    };
    private DisplayMetrics metrics() {
        DisplayMetrics metrics = new DisplayMetrics();
        getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY).getRealMetrics(metrics);
        return metrics;
    }
    private void resize(int width, int height) {
        if (projection == null || width < 2 || height < 2) return;
        try { configure(width, height); } catch (RuntimeException error) { stopSelf(); }
    }
    private void configure(int width, int height) {
        DisplayMetrics metrics = metrics();
        fullScreen = width == metrics.widthPixels && height == metrics.heightPixels;
        if (sourceWidth == width && sourceHeight == height) return;
        double scale = Math.min(1.0, 1280.0 / Math.max(width, height));
        int w = Math.max(2, (int)(width * scale) & ~1), h = Math.max(2, (int)(height * scale) & ~1);
        ImageReader next = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 3);
        try {
            if (display == null) {
                display = projection.createVirtualDisplay("CrossDesk", w, h, metrics.densityDpi,
                    DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, next.getSurface(), null, handler);
                if (display == null) throw new IllegalStateException("Virtual display unavailable");
            } else {
                display.resize(w, h, metrics.densityDpi);
                display.setSurface(next.getSurface());
            }
        } catch (RuntimeException error) { next.close(); throw error; }
        ImageReader old = reader;
        reader = next; sourceWidth = width; sourceHeight = height;
        if (old != null) session.releaseReader(old);
    }
    private final Runnable capture = new Runnable() {
        @Override public void run() {
            if (!owns(session) || session.isClosed()) { stopSelf(); return; }
            if (framePending.compareAndSet(false, true)) {
                Image image = reader.acquireLatestImage();
                session.hostFrame(image, () -> framePending.set(false));
            }
            handler.postDelayed(this, 125);
        }
    };
    @Override public void onDisplayChanged(int id) {
        if (id != Display.DEFAULT_DISPLAY) return;
        DisplayMetrics m = metrics();
        if (Build.VERSION.SDK_INT < 34) resize(m.widthPixels, m.heightPixels);
        else fullScreen = sourceWidth == m.widthPixels && sourceHeight == m.heightPixels;
    }
    @Override public void onDisplayAdded(int id) {}
    @Override public void onDisplayRemoved(int id) {}
    @Override public void onDestroy() {
        if (owner == session) owner = null;
        if (active == this) active = null;
        handler.removeCallbacks(capture);
        getSystemService(DisplayManager.class).unregisterDisplayListener(this);
        if (session != null) session.stopHosting();
        if (display != null) display.release();
        if (reader != null && session != null) session.releaseReader(reader);
        if (projection != null) { projection.unregisterCallback(callback); projection.stop(); projection = null; }
        stopForeground(STOP_FOREGROUND_REMOVE);
        super.onDestroy();
    }
}
