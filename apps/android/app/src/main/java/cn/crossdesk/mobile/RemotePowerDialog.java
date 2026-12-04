package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.text.InputFilter;
import android.text.InputType;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.LinkedHashMap;
import java.util.Map;

/** Connection-scoped power controls. Opening or dismissing never sends an action. */
final class RemotePowerDialog implements AutoCloseable {
    private final Activity activity;
    private final MobileUi ui;
    private final NativeSession session;
    private final String device;
    private AlertDialog dialog;
    private TextView status;
    private final Map<String, TextView> actions = new LinkedHashMap<>();
    private String confirming = "";
    private String confirmationMessage = "";
    private long confirmationEpoch;
    private int minutes;

    RemotePowerDialog(Activity activity, MobileUi ui, NativeSession session, String device) {
        this.activity = activity; this.ui = ui; this.session = session; this.device = device;
        panel();
    }
    private void show(AlertDialog value) {
        dialog = value;
        value.setOnDismissListener(ignored -> {
            if (dialog == value) { dialog = null; status = null; actions.clear(); confirming = ""; }
        });
        value.show();
        if (value.getWindow() != null)
            value.getWindow().setSoftInputMode(android.view.WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
        refresh();
    }
    private void panel() {
        close();
        LinearLayout body = ui.column();
        int padding = ui.dp(20);
        body.setPadding(padding, ui.dp(8), padding, ui.dp(8));
        status = ui.text("", 14, false);
        status.setAccessibilityLiveRegion(android.view.View.ACCESSIBILITY_LIVE_REGION_POLITE);
        body.addView(status);
        ui.gap(body, 12);
        TextView delayLabel = ui.text(L10n.tr("延迟（分钟，0 为立即执行）"), 14, false);
        body.addView(delayLabel);
        EditText delay = new EditText(activity);
        delay.setInputType(InputType.TYPE_CLASS_NUMBER);
        delay.setFilters(new InputFilter[]{new InputFilter.LengthFilter(4)});
        delay.setText(Integer.toString(minutes));
        delay.setContentDescription(delayLabel.getText());
        body.addView(delay);
        ui.gap(body, 8);
        for (String action : new String[]{"lock", "restart", "shutdown", "cancel"}) {
            TextView button = ui.action(RemotePower.label(action),
                    action.equals("shutdown") || action.equals("restart") ? MobileUi.RED : MobileUi.BLUE, () -> {
                if (!session.power().canRequest(action)) return;
                int selected = 0;
                if (!action.equals("cancel")) {
                    try { selected = Integer.parseInt(delay.getText().toString()); }
                    catch (NumberFormatException ignored) { selected = -1; }
                    if (selected < 0 || selected > 1440) {
                        delay.setError(L10n.tr("请输入 0–1440 分钟")); return;
                    }
                    minutes = selected;
                }
                confirm(action, selected * 60, session.power().epoch);
            });
            actions.put(action, button);
            body.addView(button, new LinearLayout.LayoutParams(-1, ui.dp(48)));
        }
        ui.gap(body, 8);
        body.addView(ui.text(L10n.tr("断开连接或撤销授权会取消本会话的电源计划。"), 12, false));
        ScrollView scroll = new ScrollView(activity); scroll.addView(body);
        show(new AlertDialog.Builder(activity).setTitle(L10n.tr("电源管理"))
                .setView(scroll).setNegativeButton(L10n.tr("关闭"), null).create());
    }
    private void confirm(String action, int delaySeconds, long epoch) {
        close();
        confirming = action; confirmationEpoch = epoch;
        String timing = action.equals("cancel") ? L10n.tr("取消当前会话的电源计划")
                : delaySeconds == 0 ? L10n.tr("立即执行")
                : L10n.format("{0} 分钟后执行", delaySeconds / 60);
        String message = device + "\n\n" + timing;
        if (action.equals("restart") || action.equals("shutdown"))
            message += "\n\n" + L10n.tr("请先保存远端工作；执行后远程连接会断开。");
        confirmationMessage = message;
        AlertDialog confirmation = new AlertDialog.Builder(activity)
                .setTitle(RemotePower.label(action)).setMessage(message)
                .setNegativeButton(L10n.tr("返回"), (d, which) -> panel())
                .setPositiveButton(L10n.tr("确认执行"), (d, which) -> {
                    RemotePower current = session.power();
                    if (current.epoch == epoch && current.canRequest(action))
                        session.requestPower(action, delaySeconds, epoch);
                    panel();
                }).create();
        show(confirmation);
    }
    void refresh() {
        RemotePower value = session.power();
        if (status != null) status.setText(value.message());
        for (var entry : actions.entrySet()) {
            boolean enabled = value.canRequest(entry.getKey());
            entry.getValue().setEnabled(enabled);
            entry.getValue().setAlpha(enabled ? 1f : .45f);
        }
        if (dialog != null && !confirming.isEmpty()) {
            boolean enabled = value.epoch == confirmationEpoch && value.canRequest(confirming);
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setEnabled(enabled);
            dialog.setMessage(confirmationMessage + (enabled ? "" : "\n\n" + value.message()));
        }
    }
    @Override public void close() {
        AlertDialog current = dialog;
        dialog = null; status = null; actions.clear(); confirming = "";
        if (current != null) current.dismiss();
    }
}
