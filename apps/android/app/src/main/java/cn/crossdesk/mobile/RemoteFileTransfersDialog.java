package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.widget.*;
import org.json.JSONObject;
import java.io.File;
import java.util.LinkedHashMap;
import java.util.function.Consumer;

/** Closing hides progress; only the per-file Cancel action cancels a transfer. */
final class RemoteFileTransfersDialog implements AutoCloseable {
    private final Activity activity;
    private final MobileUi ui;
    private final NativeSession session;
    private final Consumer<File> save;
    private AlertDialog dialog, child;
    private final LinearLayout tasks;
    private final TextView status;
    private final LinkedHashMap<String, Row> rows = new LinkedHashMap<>();
    private final long openedAt = android.os.SystemClock.elapsedRealtime();
    private final boolean automatic;
    RemoteFileTransfersDialog(Activity activity, MobileUi ui, NativeSession session, Consumer<File> save, boolean automatic) {
        this.activity = activity; this.ui = ui; this.session = session; this.save = save; this.automatic = automatic;
        LinearLayout body = ui.column(); body.setPadding(ui.dp(16), ui.dp(8), ui.dp(16), 0);
        status = ui.text(L10n.tr("传输结束后 5 秒自动隐藏；关闭窗口不会取消传输。"), 13, false); body.addView(status);
        body.addView(ui.text(L10n.tr("会话结束前请保存收到的文件。"), 12, false));
        ScrollView scroll = new ScrollView(activity); tasks = ui.column(); scroll.addView(tasks);
        body.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        dialog = new AlertDialog.Builder(activity).setTitle(L10n.tr("文件传输进度")).setView(body)
            .setNegativeButton(L10n.tr("关闭"), null).create();
        dialog.setOnDismissListener(d -> { dialog = null; if (child != null) child.dismiss(); session.files().hideProgress(); session.filesVisible(false); });
        session.filesVisible(true); dialog.show();
        if (dialog.getWindow() != null) dialog.getWindow().setLayout(-1, -1);
        refresh();
    }
    boolean showing() { return dialog != null; }
    private final class Row {
        final LinearLayout body = ui.column();
        final TextView label = ui.text("", 14, false), pause, rate, cancel, saveButton;
        final ProgressBar bar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        RemoteFiles.Transfer value;
        String rendered = "";
        Row(RemoteFiles.Transfer value) {
            this.value = value; body.addView(label); body.addView(bar); bar.setMax(100);
            LinearLayout buttons = ui.row(); body.addView(buttons);
            pause = action(buttons, "", () -> command(this.value, "flow", !this.value.paused, this.value.rate));
            rate = action(buttons, L10n.tr("限速"), () -> rates(this.value));
            cancel = action(buttons, L10n.tr("取消传输"), () -> command(this.value, "cancel", false, 0));
            saveButton = action(buttons, L10n.tr("保存"), () -> save.accept(new File(this.value.path)));
            body.setPadding(0, 0, 0, ui.dp(12)); tasks.addView(body);
        }
        void render(RemoteFiles.Transfer value) {
            this.value = value;
            String description = value.description();
            String key = description + '\n' + value.path + '\n' + value.rate + ':' + value.paused + ':' + session.files().ready + ':' + session.files().flowSupported;
            if (key.equals(rendered)) return;
            rendered = key;
            if (!description.contentEquals(label.getText())) label.setText(description);
            bar.setProgress(value.percent());
            pause.setText(value.paused ? L10n.tr("继续传输") : L10n.tr("暂停"));
            rate.setText(value.rate == 0 ? L10n.tr("限速") : RemoteFiles.bytes(value.rate) + "/s");
            pause.setEnabled(value.active() && session.files().ready && session.files().flowSupported);
            rate.setEnabled(value.active() && session.files().ready && session.files().flowSupported);
            cancel.setEnabled(value.active() && session.files().ready);
            saveButton.setVisibility(!value.sending && value.status.equals("completed") && !value.path.isEmpty() ? android.view.View.VISIBLE : android.view.View.GONE);
        }
    }
    private TextView action(LinearLayout row, String text, Runnable run) {
        TextView result = ui.action(text, MobileUi.BLUE, run); result.setTextSize(12);
        row.addView(result, new LinearLayout.LayoutParams(0, ui.dp(48), 1)); return result;
    }
    void refresh() {
        if (dialog == null) return;
        var state = session.files();
        for (var value : state.transfers.values()) {
            Row row = rows.get(value.key());
            if (row == null) { row = new Row(value); rows.put(value.key(), row); }
            row.render(value);
        }
        // Keep stable row views during updates so a touch cannot target a new file.
        var iterator = rows.entrySet().iterator();
        while (iterator.hasNext()) {
            var entry = iterator.next();
            if (!state.transfers.containsKey(entry.getKey())) { tasks.removeView(entry.getValue().body); iterator.remove(); }
        }
        if (!state.error.isEmpty()) status.setText(RemoteFiles.errorMessage(state.error));
        long now = android.os.SystemClock.elapsedRealtime();
        if (child == null && state.shouldAutoHide(now) && (automatic || now - openedAt >= 5000)) close();
    }
    private void rates(RemoteFiles.Transfer file) {
        final long epoch = session.files().epoch;
        String[] labels = {L10n.tr("不限速"), "1 MiB/s", "5 MiB/s", "10 MiB/s"};
        long[] rates = {0, 1024 * 1024, 5 * 1024 * 1024, 10 * 1024 * 1024};
        child = new AlertDialog.Builder(activity).setTitle(L10n.tr("限速")).setItems(labels, (d, which) -> {
            var current = session.files().transfers.get(file.key());
            if (dialog != null && epoch == session.files().epoch && current != null && current.active()) command(current, "flow", current.paused, rates[which]);
        }).create();
        child.setOnDismissListener(d -> child = null); child.show();
    }
    private void command(RemoteFiles.Transfer file, String operation, boolean paused, long rate) {
        if (dialog == null || !file.active()) return;
        try {
            session.fileOperation(new JSONObject().put("op", operation).put("id", file.id).put("sending", file.sending)
                .put("paused", paused).put("rate", rate), session.files().epoch, id -> refresh());
        } catch (org.json.JSONException impossible) { throw new IllegalStateException(impossible); }
    }
    @Override public void close() { if (child != null) child.dismiss(); if (dialog != null) dialog.dismiss(); }
}
