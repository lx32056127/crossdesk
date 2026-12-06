package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.pm.ActivityInfo;

/** Applies the selected orientation policy for the whole remote session. */
final class RemoteOrientation {
    private final Activity activity;
    private boolean autoLandscape;
    private int locked = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;

    RemoteOrientation(Activity activity) {
        this.activity = activity;
    }

    void begin(boolean autoLandscape, boolean fullScreenPhone) {
        this.autoLandscape = autoLandscape;
        locked = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
        update(fullScreenPhone);
    }

    boolean autoLandscape() { return autoLandscape; }

    int locked() { return locked; }

    void restore(int orientation, boolean fullScreenPhone) {
        locked = orientation;
        update(fullScreenPhone);
    }

    void rotate(boolean fullScreenPhone) {
        if (!fullScreenPhone) return;
        boolean landscape = activity.getResources().getConfiguration().orientation ==
                android.content.res.Configuration.ORIENTATION_LANDSCAPE;
        restore(landscape ? ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
                : ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE, true);
    }

    void end() {
        autoLandscape = false;
        locked = ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;
    }

    void update(boolean fullScreenPhone) {
        int orientation = ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR;
        if (fullScreenPhone) {
            if (locked != ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED) orientation = locked;
            else if (autoLandscape) orientation = ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE;
        }
        if (activity.getRequestedOrientation() != orientation) activity.setRequestedOrientation(orientation);
    }
}
