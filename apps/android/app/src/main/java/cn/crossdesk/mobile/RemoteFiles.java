package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;

/** UI state for one authenticated connection; paths are always remote paths. */
final class RemoteFiles {
    volatile long epoch;
    volatile boolean ready;
    volatile long revision = -1;
    long listingId, mutationId, viewRevision;
    boolean loading, canMutate, canTrash, refreshNeeded, uploadFailed, flowSupported;
    String path = "", parent = "", error = "", notice = "";
    final List<Entry> entries = new ArrayList<>();
    final LinkedHashMap<String, Transfer> transfers = new LinkedHashMap<>();
    private long terminalAt = -1;
    private boolean showProgress;

    static final class Entry {
        final String name, path, modified;
        final boolean directory, link;
        final long size;
        Entry(JSONObject item, String parent) {
            name = item.optString("name"); directory = item.optBoolean("directory");
            link = item.optBoolean("link"); modified = item.optString("modified");
            size = Math.max(0, item.optLong("size"));
            path = "@roots".equals(parent) ? item.optString("path") : join(parent, name);
        }
    }
    static String join(String parent, String name) {
        if (name.isEmpty() || name.equals(".") || name.equals("..") || name.indexOf('/') >= 0 ||
                name.indexOf('\\') >= 0 || name.indexOf('\0') >= 0) return "";
        String separator = parent.indexOf('\\') >= 0 || parent.matches("^[A-Za-z]:.*") ? "\\" : "/";
        return parent + (parent.endsWith("/") || parent.endsWith("\\") ? "" : separator) + name;
    }
    static boolean validName(String name) {
        return !name.isEmpty() && name.length() <= 240 && !name.equals(".") && !name.equals("..") &&
            !name.endsWith(".") && !name.endsWith(" ") && !name.matches(".*[\\x00-\\x1f\\\\/:*?\"<>|].*");
    }
    static final class Transfer {
        final long id, total, done, rate;
        final boolean sending, paused;
        final String name, status, path;
        Transfer(JSONObject item) {
            id = item.optLong("id"); sending = item.optBoolean("sending");
            total = Math.max(0, item.optLong("total")); done = Math.max(0, Math.min(total, item.optLong("done")));
            rate = Math.max(0, item.optLong("rate")); paused = item.optBoolean("paused");
            name = item.optString("name"); status = item.optString("status", "failed"); path = item.optString("path");
        }
        String key() { return (sending ? "s:" : "r:") + id; }
        boolean active() { return status.equals("active"); }
        int percent() { return total == 0 ? (status.equals("completed") ? 100 : 0) : (int) (100.0 * done / total); }
        String description() {
            String state = status.equals("completed") ? L10n.tr("已完成") : status.equals("cancelled") ? L10n.tr("已取消") :
                status.equals("failed") ? L10n.tr("传输失败") : paused ? L10n.tr("已暂停") : percent() + "%";
            return (sending ? L10n.tr("发送 ") : L10n.tr("接收 ")) + name + "\n" + state + " · " + bytes(done) + " / " + bytes(total);
        }
    }
    void apply(JSONObject state, long now) {
        long nextEpoch = state.optLong("epoch");
        if (nextEpoch != epoch) {
            epoch = nextEpoch; listingId = mutationId = 0; loading = false;
            entries.clear(); path = parent = error = notice = ""; canMutate = canTrash = false;
            transfers.clear(); terminalAt = -1; showProgress = false; ++viewRevision;
        }
        ready = epoch > 0 && state.optBoolean("ready");
        flowSupported = state.optBoolean("flow_supported");
        revision = state.optLong("revision", revision);
        JSONArray events = state.optJSONArray("events");
        if (events != null) for (int i = 0; i < events.length(); ++i) {
            JSONObject event = events.optJSONObject(i); if (event == null) continue;
            long id = event.optLong("id"); JSONObject result = event.optJSONObject("result"); if (result == null) continue;
            if (id != 0 && id == listingId) {
                if (result.optBoolean("loading")) continue;
                loading = false; ++viewRevision;
                if (!result.optBoolean("ok")) { error = result.optString("error", "failed"); continue; }
                error = ""; path = result.optString("path"); parent = result.optString("parent");
                canMutate = result.optInt("mutation_version") == 1; canTrash = result.optBoolean("trash_supported");
                entries.clear(); JSONArray items = result.optJSONArray("entries");
                if (items != null) for (int j = 0; j < Math.min(items.length(), 20000); ++j) {
                    JSONObject item = items.optJSONObject(j); if (item == null) continue;
                    Entry entry = new Entry(item, path); if (!entry.path.isEmpty()) entries.add(entry);
                }
            } else if (id != 0 && id == mutationId) {
                mutationId = 0; ++viewRevision;
                error = result.optBoolean("ok") ? "" : result.optString("error", "failed");
                if (error.isEmpty()) { refreshNeeded = true; notice = L10n.tr("操作完成"); }
            } else if (id == 0) {
                if (!result.optBoolean("ok")) {
                    error = result.optString("error", "failed");
                    if (error.equals("already_finished")) { notice = errorMessage(error); error = ""; }
                }
                else if ("queued".equals(result.optString("message"))) notice = L10n.tr("已加入传输队列");
                uploadFailed |= result.optBoolean("upload_failed"); ++viewRevision;
            }
        }
        JSONArray items = state.optJSONArray("transfers");
        if (items != null) {
            LinkedHashMap<String, Transfer> next = new LinkedHashMap<>();
            for (int i = 0; i < Math.min(128, items.length()); ++i) {
                JSONObject item = items.optJSONObject(i); if (item == null) continue;
                Transfer value = new Transfer(item); if (value.id <= 0 || value.id > 0xffffffffL) continue;
                if (!transfers.containsKey(value.key())) { showProgress = true; terminalAt = -1; }
                next.put(value.key(), value);
            }
            transfers.clear(); transfers.putAll(next);
        }
        boolean active = transfers.values().stream().anyMatch(Transfer::active);
        if (active || transfers.isEmpty()) terminalAt = -1;
        else if (terminalAt < 0) terminalAt = now;
    }
    boolean shouldShowProgress() { return showProgress; }
    void hideProgress() { showProgress = false; }
    boolean shouldAutoHide(long now) { return terminalAt >= 0 && now - terminalAt >= 5000; }
    static String bytes(long value) {
        if (value < 1024) return value + " B";
        if (value < 1024L * 1024) return String.format(Locale.getDefault(), "%.1f KiB", value / 1024.0);
        if (value < 1024L * 1024 * 1024) return String.format(Locale.getDefault(), "%.1f MiB", value / (1024.0 * 1024));
        return String.format(Locale.getDefault(), "%.2f GiB", value / (1024.0 * 1024 * 1024));
    }
    static String errorMessage(String error) {
        return switch (error) {
            case "" -> "";
            case "timeout" -> L10n.tr("文件操作超时，请确认电脑端版本后重试");
            case "already_exists" -> L10n.tr("同名文件已存在，请使用其他名称");
            case "unsupported", "trash_unavailable" -> L10n.tr("电脑端暂不支持此操作");
            case "symbolic_link" -> L10n.tr("暂不支持操作符号链接");
            case "too_many_entries", "too_many_files" -> L10n.tr("目录项目过多，请进入子目录操作");
            case "disconnected" -> L10n.tr("连接已断开");
            case "already_finished" -> L10n.tr("文件传输已结束");
            default -> L10n.tr("文件操作失败，请检查路径、权限和可用空间");
        };
    }
}
