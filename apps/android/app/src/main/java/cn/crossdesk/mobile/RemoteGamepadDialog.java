package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.view.InputDevice;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.List;

final class RemoteGamepadDialog implements AutoCloseable {
    private final NativeSession session;
    private final MobileUi ui;
    private final Activity activity;
    private AlertDialog dialog;
    private final TextView status, start, stop;
    private final RadioGroup devices;
    private List<InputDevice> inputs;
    private int selected = -1;

    RemoteGamepadDialog(Activity activity, MobileUi ui, NativeSession session, String device) {
        this.activity = activity; this.ui = ui; this.session = session;
        LinearLayout body = ui.column();
        body.setPadding(ui.dp(20), ui.dp(8), ui.dp(20), ui.dp(8));
        body.addView(ui.text(device, 14, true));
        ui.gap(body, 8);
        status = ui.text("", 14, false);
        status.setAccessibilityLiveRegion(android.view.View.ACCESSIBILITY_LIVE_REGION_POLITE);
        body.addView(status);
        ui.gap(body, 8);
        devices = new RadioGroup(activity); body.addView(devices);
        body.addView(ui.action(L10n.tr("刷新设备"), MobileUi.BLUE, this::refreshDevices), new LinearLayout.LayoutParams(-1, ui.dp(48)));
        start = ui.action(L10n.tr("开启手柄"), MobileUi.BLUE, () -> {
            if (!session.gamepad().canStart() || selected < 0 || selected >= inputs.size()) return;
            InputDevice input = inputs.get(selected);
            session.startGamepad(input.getId(), input.getDescriptor(), session.gamepad().epoch);
            close();
        });
        stop = ui.action(L10n.tr("关闭手柄"), MobileUi.RED, () -> { session.stopGamepad(); refresh(); });
        body.addView(start, new LinearLayout.LayoutParams(-1, ui.dp(48)));
        body.addView(stop, new LinearLayout.LayoutParams(-1, ui.dp(48)));
        body.addView(ui.text(L10n.tr("仅转发所选实体手柄。进入后台或画中画会停止，返回后需手动开启。"), 12, false));
        ScrollView scroll = new ScrollView(activity); scroll.addView(body);
        dialog = new AlertDialog.Builder(activity).setTitle(L10n.tr("实体手柄"))
                .setView(scroll).setNegativeButton(L10n.tr("关闭"), null).create();
        dialog.setOnDismissListener(d -> dialog = null);
        dialog.show(); refreshDevices(); refresh();
    }
    void refreshDevices() {
        if (dialog == null) return;
        devices.setOnCheckedChangeListener(null);
        devices.removeAllViews(); selected = -1; inputs = GamepadInput.devices();
        for (int i = 0; i < inputs.size(); i++) {
            RadioButton button = new RadioButton(activity);
            button.setId(android.view.View.generateViewId());
            button.setTag(i); button.setText(inputs.get(i).getName());
            devices.addView(button);
        }
        devices.setOnCheckedChangeListener((group, id) -> {
            RadioButton button = group.findViewById(id);
            selected = button == null ? -1 : (Integer)button.getTag(); refresh();
        });
        if (inputs.isEmpty()) {
            TextView empty = ui.text(L10n.tr("未检测到实体手柄，请通过蓝牙或 USB 连接"), 13, false);
            devices.addView(empty);
        }
        refresh();
    }
    void refresh() {
        if (dialog == null) return;
        RemoteGamepad value = session.gamepad();
        status.setText(value.message());
        start.setEnabled(value.canStart() && selected >= 0);
        stop.setEnabled(value.active());
        start.setAlpha(start.isEnabled() ? 1f : .45f); stop.setAlpha(stop.isEnabled() ? 1f : .45f);
        for (int i = 0; i < devices.getChildCount(); i++) devices.getChildAt(i).setEnabled(!value.active());
    }
    @Override public void close() { if (dialog != null) dialog.dismiss(); }
}
