package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.text.InputFilter;
import android.text.InputType;
import android.view.View;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.EditText;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.List;

/** A local terminal window; typed commands go only to its explicitly selected tab. */
final class RemoteTerminalDialog implements AutoCloseable {
    private final Activity activity;
    private final MobileUi ui;
    private final NativeSession session;
    private AlertDialog dialog, history;
    private final TextView status, powershell, cmd, end, send, execute, historyButton;
    private final EditText input;
    private final Spinner tabs;
    private final TerminalCanvas screen;
    private final List<TextView> keys = new ArrayList<>();
    private String tabSignature = "";
    private List<RemoteTerminal.Tab> listed = new ArrayList<>();
    private boolean updatingTabs, resizePending, inputPending, closing;
    private long resizedTab;
    private long previousTab, previousEpoch;
    private long nextResizeAt;
    private int resizedColumns, resizedRows;

    RemoteTerminalDialog(Activity activity, MobileUi ui, NativeSession session, String device) {
        this.activity = activity; this.ui = ui; this.session = session;
        LinearLayout body = ui.column(); body.setPadding(ui.dp(8), 0, ui.dp(8), 0);
        status = ui.text("", 12, false); body.addView(status);
        LinearLayout commands = ui.row();
        powershell = action(commands, "+ PowerShell", () -> operate(1, 0, 0, ""));
        cmd = action(commands, "+ CMD", () -> operate(1, 1, 0, ""));
        end = action(commands, L10n.tr("结束终端"), () -> operate(2, 0, 0, ""));
        historyButton = action(commands, L10n.tr("历史 / 复制"), () -> session.terminalHistory(this::showHistory));
        body.addView(horizontal(commands));
        tabs = new Spinner(activity); body.addView(tabs, new LinearLayout.LayoutParams(-1, ui.dp(44)));
        tabs.setOnItemSelectedListener(new android.widget.AdapterView.OnItemSelectedListener() {
            public void onNothingSelected(android.widget.AdapterView<?> parent) { }
            public void onItemSelected(android.widget.AdapterView<?> parent, View view, int index, long id) {
                if (!updatingTabs && index >= 0 && index < listed.size()) {
                    long selected = listed.get(index).id;
                    if (selected != session.terminalSelection()) {
                        input.setText(""); session.selectTerminal(selected); refresh();
                    }
                }
            }
        });
        screen = new TerminalCanvas(activity);
        body.addView(screen, new LinearLayout.LayoutParams(-1, 0, 1));
        LinearLayout shortcuts = ui.row();
        String[] labels = {"Enter", "Tab", "Esc", "⌫", "↑", "↓", "←", "→", "Home", "End", "Del", "PgUp", "PgDn", "Ctrl+C"};
        for (int i = 0; i < labels.length; i++) {
            final int key = i;
            keys.add(action(shortcuts, labels[i], () -> operate(4, key, 0, "")));
        }
        body.addView(horizontal(shortcuts));
        input = new EditText(activity);
        input.setTextSize(14); input.setTypeface(Typeface.MONOSPACE);
        input.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        input.setMaxLines(3); input.setFilters(new InputFilter[]{new InputFilter.LengthFilter(8000)});
        input.setHint(L10n.tr("终端输入（最多 8000 字节）")); input.setSaveEnabled(false);
        body.addView(input, new LinearLayout.LayoutParams(-1, -2));
        LinearLayout inputActions = ui.row();
        send = action(inputActions, L10n.tr("发送文本"), () -> sendText(false));
        execute = action(inputActions, L10n.tr("发送并回车"), () -> sendText(true));
        body.addView(horizontal(inputActions));
        body.addView(ui.text(L10n.tr("关闭窗口保留终端；结束终端会停止其中的进程。"), 11, false));
        dialog = new AlertDialog.Builder(activity).setTitle(L10n.tr("远程终端") + " · " + device)
                .setView(body).setNegativeButton(L10n.tr("关闭"), null).create();
        dialog.setOnDismissListener(ignored -> {
            closing = true; dialog = null; session.terminalVisible(false);
            input.setText(""); if (history != null) history.dismiss();
        });
        dialog.show();
        if (dialog.getWindow() != null) {
            dialog.getWindow().setLayout(-1, -1);
            dialog.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE | WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
        }
        session.terminalVisible(true);
        refresh();
    }
    private TextView action(LinearLayout row, String label, Runnable run) {
        TextView button = ui.action(label, MobileUi.BLUE, run);
        button.setPadding(ui.dp(12), 0, ui.dp(12), 0);
        row.addView(button, new LinearLayout.LayoutParams(-2, ui.dp(44)));
        return button;
    }
    private HorizontalScrollView horizontal(LinearLayout row) {
        HorizontalScrollView scroll = new HorizontalScrollView(activity); scroll.addView(row); return scroll;
    }
    private void operate(int operation, int a, int b, String text) {
        session.terminalOperation(operation, a, b, text, success -> refresh());
    }
    private void sendText(boolean enter) {
        if (inputPending || !session.terminal().canInput(session.terminalSelection())) return;
        String text = input.getText().toString();
        if (RemoteTerminal.input(text) == null) { input.setError(L10n.tr("终端输入（最多 8000 字节）")); return; }
        if (text.isEmpty() && !enter) return;
        inputPending = true; refresh();
        session.terminalOperation(3, enter ? 1 : 0, 0, text, success -> {
            inputPending = false;
            if (success && input.getText().toString().equals(text)) input.setText("");
            refresh();
        });
    }
    private void showHistory(String text) {
        if (dialog == null) return;
        if (history != null) history.dismiss();
        TextView content = ui.text(text, 12, false); content.setTypeface(Typeface.MONOSPACE);
        content.setTextIsSelectable(true); content.setPadding(ui.dp(12), ui.dp(8), ui.dp(12), ui.dp(8));
        ScrollView scroll = new ScrollView(activity); scroll.addView(content);
        history = new AlertDialog.Builder(activity).setTitle(L10n.tr("历史 / 复制"))
                .setView(scroll).setNegativeButton(L10n.tr("关闭"), null).create();
        history.setOnDismissListener(ignored -> history = null); history.show();
    }
    void refresh() {
        if (dialog == null || closing) return;
        RemoteTerminal value = session.terminal();
        StringBuilder signature = new StringBuilder();
        ArrayList<String> labels = new ArrayList<>();
        for (RemoteTerminal.Tab tab : value.tabs) { String label = RemoteTerminal.label(tab); labels.add(label); signature.append(label).append('\n'); }
        long selected = session.terminalSelection();
        if (value.tab(selected) == null && !value.tabs.isEmpty()) {
            selected = value.tabs.get(0).id; session.selectTerminal(selected);
        }
        if (!tabSignature.equals(signature.toString())) {
            updatingTabs = true; listed = value.tabs; tabSignature = signature.toString();
            ArrayAdapter<String> adapter = new ArrayAdapter<>(activity, android.R.layout.simple_spinner_item, labels);
            adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item); tabs.setAdapter(adapter);
            updatingTabs = false;
        }
        for (int i = 0; i < listed.size(); i++) if (listed.get(i).id == selected && tabs.getSelectedItemPosition() != i) {
            updatingTabs = true; tabs.setSelection(i); updatingTabs = false;
        }
        RemoteTerminal.Tab tab = value.tab(selected);
        if (previousTab != selected || previousEpoch != value.epoch) {
            previousTab = selected; previousEpoch = value.epoch;
            inputPending = resizePending = false;
            input.setText("");
        }
        status.setText(value.message() + (tab != null && !tab.error.isEmpty() ? "\n" + L10n.tr("操作失败") : ""));
        enabled(powershell, value.canOpen()); enabled(cmd, value.canOpen()); enabled(end, tab != null);
        enabled(historyButton, tab != null);
        boolean canInput = value.canInput(selected);
        enabled(send, canInput && !inputPending); enabled(execute, canInput && !inputPending);
        input.setEnabled(canInput);
        for (TextView key : keys) enabled(key, canInput);
        screen.frame(value.frame != null && value.frame.id == selected ? value.frame : null);
        int columns = screen.columns(), rows = screen.rows();
        if (canInput && !resizePending && android.os.SystemClock.elapsedRealtime() >= nextResizeAt &&
                screen.getWidth() > 0 && screen.getHeight() > 0 &&
                (selected != resizedTab || columns != resizedColumns || rows != resizedRows)) {
            resizePending = true;
            final long tabId = selected;
            session.terminalOperation(5, columns, rows, "", success -> {
                resizePending = false;
                nextResizeAt = android.os.SystemClock.elapsedRealtime() + (success ? 0 : 2000);
                if (success) { resizedTab = tabId; resizedColumns = columns; resizedRows = rows; }
            });
        }
    }
    private static void enabled(View view, boolean enabled) { view.setEnabled(enabled); view.setAlpha(enabled ? 1f : .45f); }
    @Override public void close() {
        closing = true; session.terminalVisible(false);
        if (history != null) { history.dismiss(); history = null; }
        if (dialog != null) dialog.dismiss();
    }

    private static final class TerminalCanvas extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final float cellWidth, lineHeight, baseline;
        private RemoteTerminal.Frame frame;
        TerminalCanvas(Activity context) {
            super(context); setBackgroundColor(0xff121822);
            paint.setTypeface(Typeface.MONOSPACE); paint.setTextSize(13 * getResources().getDisplayMetrics().scaledDensity);
            cellWidth = paint.measureText("M");
            Paint.FontMetrics metrics = paint.getFontMetrics();
            lineHeight = (float)Math.ceil(metrics.descent - metrics.ascent + metrics.leading);
            baseline = -metrics.ascent;
            setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        }
        int columns() { return Math.max(20, Math.min(240, (int)(getWidth() / cellWidth))); }
        int rows() { return Math.max(5, Math.min(100, (int)(getHeight() / lineHeight))); }
        void frame(RemoteTerminal.Frame value) { if (value != frame) { frame = value; invalidate(); } }
        @Override protected void onDraw(Canvas canvas) {
            if (frame == null) return;
            for (RemoteTerminal.Span span : frame.spans) {
                float left = span.column * cellWidth, top = span.row * lineHeight, width = span.width * cellWidth;
                paint.setColor(span.background); canvas.drawRect(left, top, left + width, top + lineHeight, paint);
                paint.setColor(span.foreground); paint.setFakeBoldText(span.bold);
                canvas.save(); canvas.clipRect(left, top, left + width, top + lineHeight);
                canvas.translate(left, top);
                float measured = paint.measureText(span.text);
                if (measured > 0) canvas.scale(width / measured, 1);
                canvas.drawText(span.text, 0, baseline, paint); canvas.restore();
            }
        }
    }
}
