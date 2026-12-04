package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.text.InputFilter;
import android.text.InputType;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import java.util.ArrayList;

/** Local listeners require an explicit start; loading a saved rule only fills the form. */
final class RemoteTcpForwardDialog implements AutoCloseable {
    private final Activity activity;
    private final MobileUi ui;
    private final NativeSession session;
    private AlertDialog dialog;
    private final EditText local, service;
    private final TextView status, start;
    private final LinearLayout running, saved;
    private final ArrayList<TextView> stopButtons = new ArrayList<>();
    private String rendered = "";

    RemoteTcpForwardDialog(Activity activity, MobileUi ui, NativeSession session, String device) {
        this.activity = activity; this.ui = ui; this.session = session;
        LinearLayout body = ui.column();
        body.setPadding(ui.dp(20), ui.dp(8), ui.dp(20), ui.dp(8));
        body.addView(ui.text(device, 14, true));
        ui.gap(body, 8);
        body.addView(ui.text(L10n.tr("请先在电脑端为当前连接共享目标端口。手机应用通过 127.0.0.1 和本机端口访问。"), 13, false));
        ui.gap(body, 12);
        local = port(body, L10n.tr("本机监听端口"));
        service = port(body, L10n.tr("对端已共享的端口"));
        status = ui.text("", 13, false);
        status.setAccessibilityLiveRegion(android.view.View.ACCESSIBILITY_LIVE_REGION_POLITE);
        body.addView(status);
        start = ui.action(L10n.tr("启动转发"), MobileUi.BLUE, () -> {
            RemoteTcpForward.Preset value = input();
            if (value == null || !session.tcpForward().canStart() || session.tcpForwardBusy()) return;
            session.addTcpForward(value.local, value.service, session.tcpForward().epoch);
            refresh();
        });
        body.addView(start, new LinearLayout.LayoutParams(-1, ui.dp(48)));
        body.addView(ui.action(L10n.tr("保存规则"), MobileUi.BLUE, this::save), new LinearLayout.LayoutParams(-1, ui.dp(48)));
        ui.gap(body, 12);
        body.addView(ui.text(L10n.tr("运行中的转发"), 15, true));
        running = ui.column(); body.addView(running);
        ui.gap(body, 12);
        body.addView(ui.text(L10n.tr("已保存的规则"), 15, true));
        saved = ui.column(); body.addView(saved);
        ui.gap(body, 12);
        body.addView(ui.text(L10n.tr("关闭面板不会停止转发；断开会话后所有转发停止，重新连接需手动启动。"), 12, false));
        ScrollView scroll = new ScrollView(activity); scroll.addView(body);
        dialog = new AlertDialog.Builder(activity).setTitle(L10n.tr("TCP 端口转发"))
                .setView(scroll).setNegativeButton(L10n.tr("关闭"), null).create();
        dialog.setOnDismissListener(d -> dialog = null);
        dialog.show();
        if (dialog.getWindow() != null)
            dialog.getWindow().setSoftInputMode(android.view.WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
        renderSaved(); refresh();
    }
    private EditText port(LinearLayout body, String label) {
        body.addView(ui.text(label, 14, false));
        EditText input = new EditText(activity);
        input.setInputType(InputType.TYPE_CLASS_NUMBER);
        input.setFilters(new InputFilter[]{new InputFilter.LengthFilter(5)});
        input.setSingleLine(true); input.setContentDescription(label);
        body.addView(input); return input;
    }
    private RemoteTcpForward.Preset input() {
        int l = RemoteTcpForward.parsePort(local.getText().toString());
        int s = RemoteTcpForward.parsePort(service.getText().toString());
        if (l == 0) local.setError(L10n.tr("请输入 1–65535 的端口"));
        if (s == 0) service.setError(L10n.tr("请输入 1–65535 的端口"));
        return l == 0 || s == 0 ? null : new RemoteTcpForward.Preset(l, s);
    }
    private void save() {
        RemoteTcpForward.Preset value = input();
        if (value == null) return;
        var values = session.tcpPresets();
        if (!values.contains(value)) {
            if (values.size() >= RemoteTcpForward.MAX_RULES) {
                status.setText(RemoteTcpForward.errorMessage("limit")); return;
            }
            values.add(value);
            if (!session.saveTcpPresets(values)) { status.setText(L10n.tr("保存失败，请重试")); return; }
        }
        renderSaved(); status.setText(L10n.tr("规则已保存，启动时仍需手动确认"));
    }
    private void renderSaved() {
        saved.removeAllViews();
        for (var preset : session.tcpPresets()) {
            LinearLayout row = ui.row();
            row.addView(ui.action("127.0.0.1:" + preset.local + " → " + preset.service, MobileUi.BLUE, () -> {
                local.setText(Integer.toString(preset.local)); service.setText(Integer.toString(preset.service));
                status.setText(L10n.tr("已载入规则，尚未启动转发"));
            }), new LinearLayout.LayoutParams(0, ui.dp(52), 1));
            row.addView(ui.action(L10n.tr("删除"), MobileUi.RED, () -> {
                var values = session.tcpPresets(); values.remove(preset);
                if (session.saveTcpPresets(values)) renderSaved();
                else status.setText(L10n.tr("保存失败，请重试"));
            }), new LinearLayout.LayoutParams(-2, ui.dp(52)));
            saved.addView(row);
        }
        if (saved.getChildCount() == 0) saved.addView(ui.text(L10n.tr("暂无规则"), 13, false));
    }
    void refresh() {
        if (dialog == null) return;
        RemoteTcpForward value = session.tcpForward();
        boolean busy = session.tcpForwardBusy();
        start.setEnabled(value.canStart() && !busy);
        start.setAlpha(start.isEnabled() ? 1f : .45f);
        StringBuilder key = new StringBuilder().append(value.epoch).append(value.ready);
        for (var rule : value.rules) key.append('/').append(rule.id).append(':').append(rule.local)
                .append(':').append(rule.service).append(':').append(rule.streams).append(':').append(rule.status);
        if (!key.toString().equals(rendered)) {
            rendered = key.toString();
            status.setText(value.ready ? L10n.tr("本机监听仅供此手机上的应用访问") : L10n.tr("正在建立安全连接…"));
            running.removeAllViews(); stopButtons.clear();
            final long epoch = value.epoch;
            for (var rule : value.rules) {
                LinearLayout row = ui.row();
                TextView label = ui.text("127.0.0.1:" + rule.local + " → " + rule.service + "\n" + rule.message(), 13, false);
                label.setTextIsSelectable(true);
                row.addView(label, new LinearLayout.LayoutParams(0, -2, 1));
                TextView stop = ui.action(L10n.tr("停止"), MobileUi.RED, () -> {
                    session.removeTcpForward(rule.id, epoch); refresh();
                });
                stopButtons.add(stop);
                row.addView(stop, new LinearLayout.LayoutParams(-2, ui.dp(52)));
                running.addView(row);
            }
            if (value.rules.isEmpty()) running.addView(ui.text(L10n.tr("暂无规则"), 13, false));
        }
        for (var stop : stopButtons) { stop.setEnabled(!busy); stop.setAlpha(busy ? .45f : 1f); }
    }
    @Override public void close() { if (dialog != null) dialog.dismiss(); }
}
