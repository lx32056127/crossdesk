package cn.crossdesk.mobile;

import org.json.JSONObject;

final class RemotePower {
    final boolean known, supported, allowed, waiting;
    final String state, action, error;
    final int remaining;
    final long epoch;
    RemotePower() { this(new JSONObject()); }
    RemotePower(JSONObject value) {
        known = value.optBoolean("known"); supported = value.optBoolean("supported");
        allowed = value.optBoolean("allowed"); waiting = value.optBoolean("waiting");
        state = value.optString("state", "idle"); action = value.optString("action");
        error = value.optString("error"); remaining = value.optInt("remaining");
        epoch = value.optLong("epoch");
    }
    boolean canRequest(String operation) {
        if (!known || !supported || !allowed || waiting || epoch <= 0) return false;
        if (operation.equals("cancel")) return state.equals("scheduled");
        return (operation.equals("lock") || operation.equals("restart") || operation.equals("shutdown"))
                && !state.equals("scheduled");
    }
    static String label(String operation) {
        return L10n.tr(switch (operation) {
            case "lock" -> "锁定远端";
            case "restart" -> "重启远端";
            case "shutdown" -> "关闭远端";
            case "cancel" -> "取消电源计划";
            default -> "电源管理";
        });
    }
    String message() {
        if (!error.isEmpty()) return L10n.tr(switch (error) {
            case "unsupported" -> "远端不支持电源管理";
            case "permission_required" -> "请先在被控端授权电源管理";
            case "timeout" -> "远端未响应电源请求，请确认版本和连接";
            case "busy" -> "远端已有电源计划，请先取消";
            case "no_scheduled_operation" -> "当前会话没有可取消的电源计划";
            default -> "电源请求失败，请检查远端状态后重试";
        });
        if (!known) return L10n.tr("正在查询远端电源管理能力…");
        if (!supported) return L10n.tr("远端不支持电源管理");
        if (!allowed) return L10n.tr("请先在被控端授权电源管理");
        if (waiting) return L10n.tr("正在等待远端确认…");
        return switch (state) {
            case "scheduled" -> L10n.format("{0}：约 {1} 秒后执行", label(action), remaining);
            case "accepted" -> L10n.tr("远端系统已接受电源请求");
            case "cancelled" -> L10n.tr("电源计划已取消");
            case "failed" -> L10n.tr("电源请求失败，请检查远端状态后重试");
            default -> L10n.tr("远端已授权电源管理");
        };
    }
}
