package cn.crossdesk.mobile;

import org.json.JSONObject;

final class RemoteGamepad {
    final boolean known, available, allowed, sending, starting, waiting;
    final long epoch;
    final String error;
    RemoteGamepad() { this(new JSONObject()); }
    RemoteGamepad(JSONObject value) {
        known = value.optBoolean("known"); available = value.optBoolean("available");
        allowed = value.optBoolean("allowed"); sending = value.optBoolean("sending");
        starting = value.optBoolean("starting"); waiting = value.optBoolean("waiting");
        error = value.optString("error"); epoch = value.optLong("epoch");
    }
    boolean active() { return sending || starting; }
    boolean canStart() { return known && available && allowed && !active() && !waiting && epoch > 0; }
    String message() {
        if (starting) return L10n.tr("正在连接手柄…");
        if (sending) return L10n.tr("手柄正在控制远端");
        if (!error.isEmpty()) return L10n.tr(switch (error) {
            case "input_failed", "input_disconnected" -> "手柄不可用或已断开，请重新选择";
            case "permission_required" -> "请先在被控端授权手柄";
            case "driver_unavailable", "output_failed" -> "请在被控端安装 ViGEmBus 驱动";
            case "busy" -> "远端手柄正在被其他会话使用";
            case "timeout" -> "远端未响应手柄请求，请确认版本和连接";
            default -> "手柄传送已停止，请检查连接后重试";
        });
        if (!known) return L10n.tr("正在查询远端手柄能力…");
        if (!available) return L10n.tr("请在被控端安装 ViGEmBus 驱动");
        if (!allowed) return L10n.tr("请先在被控端授权手柄");
        return L10n.tr("手柄已关闭");
    }
}
