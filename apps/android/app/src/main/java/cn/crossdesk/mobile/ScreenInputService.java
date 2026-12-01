package cn.crossdesk.mobile;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.GestureDescription;
import android.graphics.Path;
import android.os.SystemClock;
import android.util.DisplayMetrics;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityEvent;

/** Converts left-button press/release on a shared full display into one Android gesture. */
public final class ScreenInputService extends AccessibilityService {
    private static ScreenInputService current;
    private String foregroundPackage = "", pressedSession = "";
    private long downAt;
    private float downX, downY;
    @Override protected void onServiceConnected() { current = this; }
    @Override public void onAccessibilityEvent(AccessibilityEvent event) {
        CharSequence name = event.getPackageName();
        foregroundPackage = name == null ? "" : name.toString();
    }
    @Override public void onInterrupt() { pressedSession = ""; }
    @Override public void onDestroy() { if (current == this) current = null; super.onDestroy(); }
    static void pointer(NativeSession source, String epoch, int flag, float x, float y) {
        ScreenInputService service = current;
        if (service == null || !ScreenShareService.allowsInput(source)) return;
        service.gesture(epoch, flag, x, y);
    }
    private void gesture(String epoch, int flag, float x, float y) {
        // Device settings and local sharing/2FA dialogs belong to the phone's user.
        if (foregroundPackage.isEmpty() || foregroundPackage.equals(getPackageName()) ||
            foregroundPackage.equals("com.android.settings") || foregroundPackage.equals("com.android.systemui") ||
            foregroundPackage.endsWith(".permissioncontroller")) { pressedSession = ""; return; }
        DisplayMetrics m = new DisplayMetrics();
        getSystemService(WindowManager.class).getDefaultDisplay().getRealMetrics(m);
        x *= m.widthPixels - 1; y *= m.heightPixels - 1;
        long now = SystemClock.uptimeMillis();
        if (flag == 1) { pressedSession = epoch; downAt = now; downX = x; downY = y; return; }
        if (!pressedSession.equals(epoch)) return;
        pressedSession = "";
        if (now - downAt > 5000) return;
        Path path = new Path();
        path.moveTo(downX, downY);
        if (x != downX || y != downY) path.lineTo(x, y);
        GestureDescription.StrokeDescription stroke = new GestureDescription.StrokeDescription(path, 0,
            Math.max(40, Math.min(now - downAt, 1500)));
        dispatchGesture(new GestureDescription.Builder().addStroke(stroke).build(), null, null);
    }
}
