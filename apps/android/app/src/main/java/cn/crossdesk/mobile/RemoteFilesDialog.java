package cn.crossdesk.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.view.View;
import android.view.ViewGroup;
import android.widget.*;
import org.json.JSONObject;
import java.util.ArrayList;
import java.util.function.Consumer;

final class RemoteFilesDialog implements AutoCloseable {
    private final Activity activity;
    private final MobileUi ui;
    private final NativeSession session;
    private final Consumer<String> upload;
    private AlertDialog dialog, child;
    private final TextView location, status, mkdir, uploadButton, up;
    private final ArrayList<RemoteFiles.Entry> entries = new ArrayList<>();
    private final BaseAdapter adapter;
    private long rendered = -1;
    private boolean started;

    RemoteFilesDialog(Activity activity, MobileUi ui, NativeSession session, String device,
                      Consumer<String> upload, Runnable transfers) {
        this.activity = activity; this.ui = ui; this.session = session; this.upload = upload;
        LinearLayout body = ui.column(); body.setPadding(ui.dp(16), ui.dp(8), ui.dp(16), 0);
        body.addView(ui.text(device, 14, true));
        location = ui.text("", 13, false); location.setTextIsSelectable(true); body.addView(location);
        LinearLayout navigation = ui.row(); body.addView(navigation);
        button(navigation, L10n.tr("主目录"), () -> session.browseFiles(""));
        button(navigation, L10n.tr("磁盘"), () -> session.browseFiles("@roots"));
        up = button(navigation, L10n.tr("上一级"), () -> session.browseFiles(session.files().parent));
        button(navigation, L10n.tr("刷新"), () -> session.browseFiles(session.files().path));
        LinearLayout actions = ui.row(); body.addView(actions);
        button(actions, L10n.tr("前往路径"), this::goToPath);
        mkdir = button(actions, L10n.tr("新建文件夹"), () -> name("mkdir", session.files().path, ""));
        uploadButton = button(actions, L10n.tr("上传到此处"), () -> upload.accept(session.files().path));
        button(actions, L10n.tr("传输任务"), transfers);
        status = ui.text("", 13, false); body.addView(status);
        ListView list = new ListView(activity);
        adapter = new BaseAdapter() {
            public int getCount() { return entries.size(); }
            public Object getItem(int index) { return entries.get(index); }
            public long getItemId(int index) { return index; }
            public View getView(int index, View convert, ViewGroup parent) {
                TextView view = convert instanceof TextView ? (TextView) convert : ui.text("", 15, false);
                var item = entries.get(index);
                view.setPadding(ui.dp(8), ui.dp(12), ui.dp(8), ui.dp(12));
                view.setText((item.directory ? "▸ " : "") + item.name + "\n" +
                    (item.directory ? L10n.tr("文件夹") : RemoteFiles.bytes(item.size)) + "  " + item.modified);
                return view;
            }
        };
        list.setAdapter(adapter);
        list.setOnItemClickListener((p, v, index, id) -> {
            if (!session.files().ready || session.files().loading) return;
            var item = entries.get(index);
            if (item.directory) session.browseFiles(item.path); else operations(item);
        });
        list.setOnItemLongClickListener((p, v, index, id) -> { operations(entries.get(index)); return true; });
        body.addView(list, new LinearLayout.LayoutParams(-1, 0, 1));
        body.addView(ui.text(L10n.tr("点击文件查看操作，长按文件夹可重命名或移入回收站。"), 12, false));
        dialog = new AlertDialog.Builder(activity).setTitle(L10n.tr("远程文件管理"))
            .setView(body).setNegativeButton(L10n.tr("关闭"), null).create();
        dialog.setOnDismissListener(d -> { dialog = null; if (child != null) child.dismiss(); session.filesVisible(false); });
        session.filesVisible(true); dialog.show();
        if (dialog.getWindow() != null) dialog.getWindow().setLayout(-1, -1);
        refresh();
    }
    private TextView button(LinearLayout row, String title, Runnable action) {
        TextView button = ui.action(title, MobileUi.BLUE, action); button.setTextSize(12);
        row.addView(button, new LinearLayout.LayoutParams(0, ui.dp(48), 1)); return button;
    }
    boolean showing() { return dialog != null; }
    void refresh() {
        if (dialog == null) return;
        var value = session.files();
        if (!started && value.ready) { started = true; session.browseFiles(value.path); }
        location.setText(value.path);
        up.setEnabled(value.ready && !value.loading && !value.parent.equals(value.path));
        boolean mutable = value.ready && !value.loading && value.canMutate && value.mutationId == 0 && !value.path.equals("@roots");
        mkdir.setEnabled(mutable); uploadButton.setEnabled(value.ready && !value.loading && !value.path.isEmpty() && !value.path.equals("@roots"));
        status.setText(!value.ready ? L10n.tr("正在建立安全连接…") : value.loading ? L10n.tr("正在读取目录…") :
            !value.error.isEmpty() ? RemoteFiles.errorMessage(value.error) : !value.notice.isEmpty() ? value.notice :
            L10n.format("{0} 个项目", value.entries.size()));
        if (rendered != value.viewRevision) {
            rendered = value.viewRevision; entries.clear(); entries.addAll(value.entries); adapter.notifyDataSetChanged();
        }
    }
    private void goToPath() {
        final long epoch = session.files().epoch;
        EditText input = new EditText(activity); input.setSingleLine(true); input.setText(session.files().path);
        child = new AlertDialog.Builder(activity).setTitle(L10n.tr("前往路径")).setView(input)
            .setNegativeButton(L10n.tr("取消"), null).setPositiveButton(L10n.tr("打开"), (d, w) -> {
                if (dialog != null && session.files().epoch == epoch) session.browseFiles(input.getText().toString());
            }).show();
    }
    private void operations(RemoteFiles.Entry item) {
        if (!session.files().ready || session.files().loading || item.link) return;
        final long epoch = session.files().epoch;
        ArrayList<String> names = new ArrayList<>(), ops = new ArrayList<>();
        if (!item.directory) { names.add(L10n.tr("下载到手机")); ops.add("download"); }
        if (session.files().canMutate && !session.files().path.equals("@roots")) {
            names.add(L10n.tr("重命名")); ops.add("rename");
            if (session.files().canTrash) { names.add(L10n.tr("移入回收站")); ops.add("trash"); }
        }
        if (names.isEmpty()) return;
        child = new AlertDialog.Builder(activity).setTitle(item.name).setItems(names.toArray(new String[0]), (d, which) -> {
            if (dialog == null || session.files().epoch != epoch) return;
            String op = ops.get(which);
            if (op.equals("rename")) name(op, item.path, item.name);
            else if (op.equals("trash")) {
                child = new AlertDialog.Builder(activity).setTitle(L10n.tr("移入回收站？")).setMessage(item.path)
                    .setNegativeButton(L10n.tr("取消"), null).setPositiveButton(L10n.tr("移入回收站"), (dd, ww) -> command(op, item.path, "", epoch)).show();
            } else command(op, item.path, "", epoch);
        }).show();
    }
    private void name(String op, String path, String old) {
        if (!session.files().ready || session.files().mutationId != 0) return;
        final long epoch = session.files().epoch;
        EditText input = new EditText(activity); input.setSingleLine(true); input.setText(old); input.selectAll();
        child = new AlertDialog.Builder(activity).setTitle(op.equals("mkdir") ? L10n.tr("新建文件夹") : L10n.tr("重命名"))
            .setView(input).setNegativeButton(L10n.tr("取消"), null).setPositiveButton(L10n.tr("确定"), null).create();
        child.show(); child.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(v -> {
            String value = input.getText().toString();
            if (!RemoteFiles.validName(value)) { input.setError(L10n.tr("名称不能包含路径或特殊字符")); return; }
            command(op, path, value, epoch); child.dismiss();
        });
    }
    private void command(String op, String path, String name, long epoch) {
        if (dialog == null || !session.files().ready || session.files().epoch != epoch) return;
        try {
            session.fileOperation(new JSONObject().put("op", op).put("path", path).put("name", name), epoch, id -> {
                if (!op.equals("download")) session.files().mutationId = id;
                else if (id != 0) session.files().notice = L10n.tr("已加入传输队列");
                refresh();
            });
        } catch (org.json.JSONException impossible) { throw new IllegalStateException(impossible); }
    }
    @Override public void close() { if (child != null) child.dismiss(); if (dialog != null) dialog.dismiss(); }
}
