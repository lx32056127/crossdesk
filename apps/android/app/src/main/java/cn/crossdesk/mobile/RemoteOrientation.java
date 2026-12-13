package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.view.Surface;

/** The session keeps one explicit orientation policy, including after window changes. */
final class RemoteOrientation {
    static final int LANDSCAPE = 0, PORTRAIT = 1, AUTOMATIC = 2;
    static final String PREFERENCE = "displayOrientation";
    private final Activity activity;
    private int mode = LANDSCAPE;
    private int locked = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
    private boolean active;

    RemoteOrientation(Activity activity) { this.activity = activity; }

    static int normalize(int mode) { return mode >= LANDSCAPE && mode <= AUTOMATIC ? mode : LANDSCAPE; }
    static int preference(SharedPreferences preferences) {
        // The old autoLandscape=false was also the default. It must not opt
        // existing installations into unrestricted portrait rotation.
        try { return normalize(preferences.getInt(PREFERENCE, LANDSCAPE)); }
        catch (ClassCastException ignored) { return LANDSCAPE; }
    }
    static void save(SharedPreferences preferences, int mode) {
        preferences.edit().putInt(PREFERENCE, normalize(mode)).remove("autoLandscape").apply();
    }
    static String[] labels() { return new String[]{L10n.tr("横屏"), L10n.tr("竖屏"), L10n.tr("自动旋转")}; }
    static String description(int mode) {
        return L10n.tr(switch (normalize(mode)) {
            case PORTRAIT -> "保持竖屏，重力感应仅在两个竖屏方向之间切换。";
            case AUTOMATIC -> "允许重力感应在横屏和竖屏之间切换。";
            default -> "默认横屏，重力感应仅在两个横屏方向之间切换。";
        });
    }
    void begin(int mode, boolean fullScreen) {
        active = true;
        select(mode, fullScreen);
    }
    void select(int mode, boolean fullScreen) {
        this.mode = normalize(mode);
        locked = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        update(fullScreen);
    }
    int mode() { return mode; }
    int locked() { return locked; }

    private static boolean landscape(int orientation) {
        return orientation == ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE ||
                orientation == ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE;
    }
    private static boolean portrait(int orientation) {
        return orientation == ActivityInfo.SCREEN_ORIENTATION_PORTRAIT ||
                orientation == ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT;
    }
    void restore(int orientation, boolean fullScreen) {
        boolean allowed = landscape(orientation) && mode != PORTRAIT || portrait(orientation) && mode != LANDSCAPE;
        locked = allowed ? orientation : ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        update(fullScreen);
    }
    @SuppressWarnings("deprecation") // Default display remains available on the minimum API 26.
    void rotate(boolean fullScreen) {
        if (!active || !fullScreen) return;
        int current = locked;
        if (current == ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) {
            boolean wide = activity.getResources().getConfiguration().orientation == Configuration.ORIENTATION_LANDSCAPE;
            int rotation = activity.getWindowManager().getDefaultDisplay().getRotation();
            boolean reverse = rotation == Surface.ROTATION_180 || rotation == Surface.ROTATION_270;
            current = wide ? (reverse ? ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE : ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE)
                    : (reverse ? ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT : ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
        }
        int next = switch (mode) {
            case LANDSCAPE -> current == ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE
                    ? ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE : ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE;
            case PORTRAIT -> current == ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT
                    ? ActivityInfo.SCREEN_ORIENTATION_PORTRAIT : ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT;
            default -> landscape(current) ? ActivityInfo.SCREEN_ORIENTATION_PORTRAIT : ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE;
        };
        restore(next, true);
    }
    void end() {
        active = false;
        mode = LANDSCAPE;
        locked = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
    }
    void update(boolean fullScreen) {
        if (!active) return;
        // Split-screen and PiP belong to the system. Keep the chosen mode and
        // manual direction so fullscreen restoration cannot enable FULL_SENSOR.
        int requested = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        if (fullScreen) {
            requested = locked != ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED ? locked : switch (mode) {
                case PORTRAIT -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT;
                case AUTOMATIC -> ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR;
                default -> ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE;
            };
        }
        if (activity.getRequestedOrientation() != requested) activity.setRequestedOrientation(requested);
    }
}
