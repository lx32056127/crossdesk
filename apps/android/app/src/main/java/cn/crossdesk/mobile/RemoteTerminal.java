package cn.crossdesk.mobile;

import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import org.json.JSONArray;
import org.json.JSONObject;

final class RemoteTerminal {
    static final class Tab {
        final long id;
        final String shell, state, error;
        final int exit;
        Tab(JSONObject value) {
            id = value.optLong("id"); shell = value.optString("shell");
            state = value.optString("state"); error = value.optString("error"); exit = value.optInt("exit");
        }
    }
    static final class Span {
        final int row, column, width, foreground, background;
        final String text;
        final boolean bold;
        Span(JSONArray value) {
            row = value.optInt(0); column = value.optInt(1); width = value.optInt(2);
            text = value.optString(3); foreground = 0xff000000 | value.optInt(4);
            background = 0xff000000 | value.optInt(5); bold = value.optBoolean(6);
        }
    }
    static final class Frame {
        final long id, revision;
        final int columns, rows;
        final List<Span> spans;
        Frame(JSONObject value) {
            id = value.optLong("id"); revision = value.optLong("revision");
            columns = Math.max(20, Math.min(240, value.optInt("columns", 80)));
            rows = Math.max(5, Math.min(100, value.optInt("rows", 24)));
            ArrayList<Span> parsed = new ArrayList<>();
            JSONArray array = value.optJSONArray("spans");
            for (int i = 0; array != null && i < Math.min(24000, array.length()); i++) {
                JSONArray item = array.optJSONArray(i);
                if (item == null) continue;
                Span span = new Span(item);
                if (span.row >= 0 && span.row < rows && span.column >= 0 && span.column < columns &&
                        span.width > 0 && span.width <= columns - span.column && span.text.length() <= 8192) parsed.add(span);
            }
            spans = java.util.Collections.unmodifiableList(parsed);
        }
    }
    final boolean known, allowed;
    final String unavailable;
    final long epoch;
    final List<Tab> tabs;
    final Frame frame;
    RemoteTerminal() { this(new JSONObject(), null); }
    RemoteTerminal(JSONObject value, RemoteTerminal previous) {
        known = value.optBoolean("known"); allowed = value.optBoolean("allowed");
        unavailable = value.optString("unavailable"); epoch = value.optLong("epoch");
        ArrayList<Tab> parsed = new ArrayList<>();
        JSONArray array = value.optJSONArray("tabs");
        for (int i = 0; array != null && i < Math.min(5, array.length()); i++) {
            JSONObject item = array.optJSONObject(i);
            if (item != null) {
                Tab tab = new Tab(item);
                if (tab.id > 0 && parsed.stream().noneMatch(t -> t.id == tab.id)) parsed.add(tab);
            }
        }
        tabs = java.util.Collections.unmodifiableList(parsed);
        JSONObject update = value.optJSONObject("frame");
        Frame next = update == null ? null : new Frame(update);
        if (next == null && previous != null && previous.epoch == epoch) next = previous.frame;
        frame = next != null && tab(next.id) != null ? next : null;
    }
    Tab tab(long id) { for (Tab tab : tabs) if (tab.id == id) return tab; return null; }
    boolean permitted() { return epoch > 0 && known && allowed && unavailable.isEmpty(); }
    boolean canOpen() { return permitted() && tabs.size() < 5; }
    boolean canInput(long id) { Tab tab = tab(id); return permitted() && tab != null && tab.state.equals("open"); }
    static byte[] input(String text) {
        if (text == null || text.indexOf('\0') >= 0 || text.length() > 8000) return null;
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        return bytes.length <= 8000 ? bytes : null;
    }
    String message() {
        if (!known) return L10n.tr("正在查询终端能力…");
        if (!unavailable.isEmpty()) return L10n.tr("被控端需使用 Windows，并以管理员身份运行 CrossDesk");
        if (!allowed) return L10n.tr("请在被控端为当前连接授予管理员终端权限");
        return L10n.tr("已授权，可新建 PowerShell 或 CMD");
    }
    static String label(Tab tab) {
        String state = switch (tab.state) {
            case "opening" -> L10n.tr("正在连接");
            case "open" -> L10n.tr("已连接");
            case "exited" -> L10n.tr("已退出") + " (" + tab.exit + ")";
            case "detached" -> L10n.tr("已断开");
            case "closed" -> L10n.tr("已关闭");
            default -> L10n.tr("操作失败");
        };
        return (tab.shell.equals("powershell") ? "PowerShell" : "CMD") + " #" + tab.id + " · " + state;
    }
}
