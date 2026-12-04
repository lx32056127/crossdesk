package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

final class RemoteTcpForward {
    static final int MAX_RULES = 32;
    final boolean ready;
    final long epoch;
    final List<Rule> rules;
    static final class Rule {
        final int id, local, service, streams;
        final String status;
        Rule(JSONObject value) {
            id = value.optInt("id"); local = value.optInt("local");
            service = value.optInt("service"); streams = value.optInt("streams");
            status = value.optString("status");
        }
        String message() {
            if (streams > 0) return L10n.format("活动连接：{0}", streams);
            return switch (status) {
                case "对端未响应" -> L10n.tr("远端未响应，请检查端口共享");
                case "连接已关闭" -> L10n.tr("连接已关闭，请检查远端服务与共享权限");
                default -> L10n.tr("等待本机应用连接");
            };
        }
    }
    RemoteTcpForward() { this(new JSONObject()); }
    RemoteTcpForward(JSONObject value) {
        ready = value.optBoolean("ready"); epoch = value.optLong("epoch");
        ArrayList<Rule> parsed = new ArrayList<>();
        JSONArray array = value.optJSONArray("rules");
        if (array != null) for (int i = 0; i < Math.min(array.length(), MAX_RULES); i++) {
            JSONObject entry = array.optJSONObject(i);
            if (entry == null) continue;
            Rule rule = new Rule(entry);
            if (rule.id > 0 && validPort(rule.local) && validPort(rule.service)) parsed.add(rule);
        }
        rules = Collections.unmodifiableList(parsed);
    }
    boolean canStart() { return ready && epoch > 0 && rules.size() < MAX_RULES; }
    static boolean validPort(int port) { return port > 0 && port <= 65535; }
    static int parsePort(String value) {
        if (value == null || !value.trim().matches("[0-9]{1,5}")) return 0;
        int port = Integer.parseInt(value.trim());
        return validPort(port) ? port : 0;
    }
    static String errorMessage(String error) {
        return L10n.tr(switch (error) {
            case "duplicate" -> "此本机端口已配置";
            case "limit" -> "最多保存或启动 32 条端口规则";
            case "invalid_port" -> "请输入 1–65535 的端口";
            case "listen_failed" -> "无法监听端口，请更换未占用的端口后重试";
            default -> "操作不可用或权限已变化，请刷新后重试";
        });
    }

    // Saved values are configuration only: no sockets, connection epoch or grants.
    static final class Preset {
        final int local, service;
        Preset(int local, int service) { this.local = local; this.service = service; }
        @Override public boolean equals(Object other) {
            return other instanceof Preset p && p.local == local && p.service == service;
        }
        @Override public int hashCode() { return local * 31 + service; }
        JSONObject json() throws JSONException {
            return new JSONObject().put("local", local).put("service", service);
        }
    }
    static List<Preset> readPresets(String text) {
        ArrayList<Preset> result = new ArrayList<>();
        try {
            JSONArray array = new JSONArray(text);
            for (int i = 0; i < Math.min(array.length(), 256) && result.size() < MAX_RULES; i++) {
                JSONObject entry = array.optJSONObject(i);
                if (entry == null) continue;
                // Reject fractions, strings and overflow instead of optInt truncation.
                Object local = entry.opt("local"), service = entry.opt("service");
                if (!(local instanceof Number) || !(service instanceof Number)) continue;
                long l = ((Number)local).longValue(), s = ((Number)service).longValue();
                if (l <= 0 || l > 65535 || s <= 0 || s > 65535 ||
                        ((Number)local).doubleValue() != l || ((Number)service).doubleValue() != s) continue;
                Preset preset = new Preset((int)l, (int)s);
                if (!result.contains(preset)) result.add(preset);
            }
        } catch (JSONException ignored) { }
        return result;
    }
    static String writePresets(List<Preset> presets) {
        JSONArray values = new JSONArray();
        try {
            for (Preset preset : presets) {
                if (values.length() >= MAX_RULES) break;
                if (validPort(preset.local) && validPort(preset.service)) values.put(preset.json());
            }
        } catch (JSONException impossible) { throw new IllegalStateException(impossible); }
        return values.toString();
    }
}
