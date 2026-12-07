package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;
import static org.junit.Assert.*;

public class AccountRequestErrorTest {
    private static JSONObject failure(String operation, String error) throws Exception {
        return new JSONObject().put("operation", operation).put("error", error);
    }

    @Test public void successfulEmptyDeviceListIsNotAnErrorButMissingListIs() throws Exception {
        assertNull(AccountRequestError.message(new JSONObject().put("devices", new JSONArray())));
        assertEquals("INVALID_ACCOUNT_RESPONSE", AccountRequestError.code(new JSONObject()));
        assertNotNull(AccountRequestError.message(new JSONObject().put("devices", "invalid")));
    }

    @Test public void explicitErrorCannotBeOverriddenByADeviceList() throws Exception {
        JSONObject reply = failure("login", "ACCOUNT_AUTH_FAILED").put("devices", new JSONArray());
        assertEquals("ACCOUNT_AUTH_FAILED", AccountRequestError.code(reply));
        assertNotNull(AccountRequestError.message(reply));
    }

    @Test public void accountCooldownAndCredentialsHaveDifferentInstructions() throws Exception {
        JSONObject reply = failure("login", "ACCOUNT_AUTH_FAILED");
        assertEquals(L10n.tr("账号验证失败，请检查用户名和账号密码（不是设备访问密码）"), AccountRequestError.message(reply));
        reply.put("retry_after", 37);
        assertEquals(L10n.format("账号操作过于频繁，请 {0} 秒后重试", 37), AccountRequestError.message(reply));
        reply.put("retry_after", -1).put("operation", "register");
        assertEquals(L10n.tr("注册验证失败，请检查用户名、账号密码和邀请码"), AccountRequestError.message(reply));
    }

    @Test public void localTransportFailuresRemainDistinctFromAuthenticationFailures() {
        JSONObject disconnected = AccountRequestError.sendFailure("login", false);
        JSONObject failedSend = AccountRequestError.sendFailure("login", true);
        assertEquals("login", disconnected.optString("operation"));
        assertEquals("SIGNAL_NOT_READY", AccountRequestError.code(disconnected));
        assertEquals("ACCOUNT_SEND_FAILED", AccountRequestError.code(failedSend));
        assertNotEquals(AccountRequestError.message(disconnected), AccountRequestError.message(failedSend));
    }

    @Test public void untrustedServerTextAndCredentialsAreNeverIncludedInFeedback() throws Exception {
        JSONObject reply = failure("login", "secret-password@example.invalid").put("password", "secret-password");
        assertEquals("UNKNOWN_ACCOUNT_ERROR", AccountRequestError.code(reply));
        assertFalse(AccountRequestError.message(reply).contains("secret-password"));
        assertTrue(AccountRequestError.message(failure("login", "NEW_SERVER_ERROR")).contains("NEW_SERVER_ERROR"));
    }
}
