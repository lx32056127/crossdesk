package cn.crossdesk.mobile;

import org.json.JSONObject;

/** Translate account failures without displaying server payloads or credentials. */
final class AccountRequestError {
    static String code(JSONObject result) {
        String error = result.optString("error");
        if (error.isEmpty()) return result.optJSONArray("devices") != null ? "" : "INVALID_ACCOUNT_RESPONSE";
        return error.matches("[A-Z_]{1,64}") ? error : "UNKNOWN_ACCOUNT_ERROR";
    }

    static String message(JSONObject result) {
        String error = code(result);
        switch (error) {
            case "": return null;
            case "SIGNAL_NOT_READY": return L10n.tr("未连接服务器 · 点击重试");
            case "ACCOUNT_SEND_FAILED": return L10n.tr("账号请求未能发送，请重新连接服务器后重试");
            case "DEVICE_KEY_REQUIRED": return L10n.tr("设备身份验证未完成，请重新连接服务器后登录");
            case "INVALID_ACCOUNT_INPUT": return L10n.tr("账号信息格式不正确，请检查输入");
            case "DEVICE_NOT_OWNED": return L10n.tr("设备不属于当前账号，请刷新设备列表");
            case "ACCOUNT_AUTH_FAILED":
                int retry = Math.max(0, result.optInt("retry_after"));
                if (retry > 0) return L10n.format("账号操作过于频繁，请 {0} 秒后重试", retry);
                return L10n.tr("register".equals(result.optString("operation"))
                        ? "注册验证失败，请检查用户名、账号密码和邀请码"
                        : "账号验证失败，请检查用户名和账号密码（不是设备访问密码）");
            default: return L10n.format("账号操作失败（{0}），请稍后重试", error);
        }
    }

    static JSONObject sendFailure(String operation, boolean signalReady) {
        java.util.Map<String, String> fields = new java.util.HashMap<>();
        fields.put("operation", operation);
        fields.put("error", signalReady ? "ACCOUNT_SEND_FAILED" : "SIGNAL_NOT_READY");
        return new JSONObject(fields);
    }

    private AccountRequestError() {}
}
