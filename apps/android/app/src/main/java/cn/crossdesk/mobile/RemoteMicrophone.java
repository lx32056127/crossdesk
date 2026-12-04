package cn.crossdesk.mobile;

import org.json.JSONObject;

final class RemoteMicrophone {
    final boolean known, available, allowed, sending, starting, waiting;
    final String error;
    RemoteMicrophone() { this(new JSONObject()); }
    RemoteMicrophone(JSONObject value) {
        known = value.optBoolean("known"); available = value.optBoolean("available");
        allowed = value.optBoolean("allowed"); sending = value.optBoolean("sending");
        starting = value.optBoolean("starting"); waiting = value.optBoolean("waiting");
        error = value.optString("error");
    }
    boolean active() { return sending || starting; }
    boolean canStart() { return known && available && allowed && !active() && !waiting; }
    String message() {
        if (starting) return L10n.tr("正在开启麦克风…");
        if (sending) return L10n.tr("麦克风正在传送到远端");
        if (!error.isEmpty()) return L10n.tr(switch (error) {
            case "capture_failed" -> "无法打开麦克风，请检查录音权限及设备占用";
            case "capture_timeout" -> "麦克风没有提供音频，请重新开启";
            case "permission_required" -> "请先在被控端授权麦克风";
            case "cable_unavailable", "output_failed" -> "请在被控端安装并选择 VB-CABLE";
            case "busy" -> "远端麦克风正在被其他会话使用";
            case "timeout" -> "远端未响应麦克风请求，请确认版本和连接";
            default -> "麦克风传送已停止，请检查连接后重试";
        });
        if (!known) return L10n.tr("正在查询远端麦克风能力…");
        if (!available) return L10n.tr("请在被控端安装并选择 VB-CABLE");
        if (!allowed) return L10n.tr("请先在被控端授权麦克风");
        return L10n.tr("麦克风已关闭");
    }
}
