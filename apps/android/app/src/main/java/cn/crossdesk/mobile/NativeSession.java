package cn.crossdesk.mobile;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.util.Base64;
import android.view.Surface;
import org.json.JSONArray;
import org.json.JSONObject;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.KeyStore;
import java.security.cert.X509Certificate;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import javax.net.ssl.TrustManager;
import javax.net.ssl.TrustManagerFactory;
import javax.net.ssl.X509TrustManager;

final class NativeSession implements AutoCloseable {
    static final int MAX_CLIPBOARD_BYTES = 128 * 1024;
    static { System.loadLibrary("crossdesk_android"); }
    interface Listener {
        void status(String message);
        void connected();
        void ended(String reason);
        void data(JSONObject message);
        void videoSize(int width, int height);
        void clipboard(String text);
        void statistics(RemoteNetworkStatistics.Snapshot value);
        default void fileTransfer(String name,double progress,boolean sending,File received) { }
        default void controlFeedback(String message) { }
        default void privacyChanged() { }
        default void microphoneChanged() { }
        default void powerChanged() { }
        default void tcpForwardChanged() { }
        default void gamepadChanged() { }
        default void terminalChanged() { }
        default void filesChanged() { }
        default void displayResolutionFailed(long requestId) { }
        default void signaling(int state, String deviceId) { }
        default void signalingEnded(String reason) { ended(reason); }
        default void otpChallenge(NativeSession session, String device, String nonce) { }
        default void accountResult(NativeSession owner, JSONObject message) { }
        default void cursorChanged() { }
        default void presence(JSONObject message) { }
        default void announcement(JSONObject message) { }
        default void announcementFailed(String requestId) { }
        default void hostKeyChanged(String expected, String observed) { ended(L10n.tr("直连证书无效")); }
        default void passwordRejected() { ended(L10n.tr("远端密码错误")); }
    }
    // Serializes all peer creation/API calls/destruction, including across activities.
    private static final ExecutorService RTC = Executors.newSingleThreadExecutor(r -> new Thread(r, "CrossDesk RTC"));
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Context context;
    private volatile Listener listener;
    private final SecretStore secrets;
    private final RemoteResolutionStore resolutionStore;
    private final String host, scope;
    private final boolean direct;
    private final String remote;
    private String password, identity = "";
    String expectedKey = "", verifiedKey = "";
    boolean savedCredential;
    private final int port;
    private long handle;
    private boolean remoteUnresponsive;
    void verifySignaling() {
        execute(() -> { if (!closed && handle != 0) nVerifySignaling(handle); });
    }
    private boolean signalReady, joining, started;
    private volatile boolean connected, supportsTextInput, supportsRelativeMouse, supportsNativeTouch;
    private int touchDisplay;
    final RemotePrivacyScreen privacyScreen = new RemotePrivacyScreen();
    final RemoteCursor remoteCursor = new RemoteCursor();
    private int signalState;
    private volatile long signalGeneration;
    private boolean presenceRequested;
    private volatile boolean closed;
    private Surface surface;
    private volatile AudioPlayer audio;
    private final MicrophoneRecorder microphoneRecorder = new MicrophoneRecorder();
    private volatile boolean microphoneForeground;
    private volatile RemoteMicrophone microphone = new RemoteMicrophone();
    private String microphoneReport = "";
    private volatile RemotePower power = new RemotePower();
    private String powerReport = "";
    private final TerminalRequestGate terminalGate = new TerminalRequestGate();
    private volatile RemoteTerminal terminal = new RemoteTerminal();
    RemoteTerminal terminal() { return terminal; }
    long terminalSelection() { return terminalGate.selected(); }
    void terminalVisible(boolean value) {
        terminalGate.visible(value);
        if (value) execute(this::refreshTerminal);
    }
    void selectTerminal(long id) { terminalGate.select(id); execute(this::refreshTerminal); }
    void terminalOperation(int operation, int a, int b, String text, java.util.function.Consumer<Boolean> done) {
        byte[] bytes = RemoteTerminal.input(text);
        if (bytes == null) { if (done != null) done.accept(false); return; }
        long ticket = terminalGate.generation(), tab = terminalGate.selected(), epoch = terminal.epoch;
        long requestedAt = android.os.SystemClock.elapsedRealtime();
        execute(() -> {
            long result = 0;
            if (connected && handle != 0 && terminalGate.accepts(ticket, tab, epoch, terminal.epoch,
                    android.os.SystemClock.elapsedRealtime() - requestedAt)) {
                result = nTerminalOperation(handle, epoch, operation, tab, a, b, bytes);
            }
            final boolean success = result != 0;
            final long opened = result;
            ui(() -> {
                // A timed-out request still completes its local UI operation;
                // only a changed tab/window/connection discards the callback.
                if (!terminalGate.accepts(ticket, tab, epoch, terminal.epoch, 0)) return;
                if (success && operation == 1) terminalGate.select(opened);
                if (done != null) done.accept(success);
                if (!success) listener.controlFeedback(L10n.tr("操作不可用或权限已变化，请刷新后重试"));
                execute(this::refreshTerminal);
            });
        });
    }
    void terminalHistory(java.util.function.Consumer<String> done) {
        long ticket = terminalGate.generation(), tab = terminalGate.selected(), epoch = terminal.epoch;
        long requestedAt = android.os.SystemClock.elapsedRealtime();
        execute(() -> {
            if (handle == 0 || !terminalGate.accepts(ticket, tab, epoch, terminal.epoch,
                    android.os.SystemClock.elapsedRealtime() - requestedAt)) return;
            byte[] bytes = nTerminalHistory(handle, epoch, tab);
            if (bytes != null) ui(() -> {
                if (terminalGate.accepts(ticket, tab, epoch, terminal.epoch,
                        android.os.SystemClock.elapsedRealtime() - requestedAt)) done.accept(new String(bytes, StandardCharsets.UTF_8));
            });
        });
    }
    private void refreshTerminal() {
        if (handle == 0) return;
        long selected = terminalGate.visible() ? terminalGate.selected() : 0;
        RemoteTerminal previous = terminal;
        long revision = previous.frame != null && previous.frame.id == selected ? previous.frame.revision : 0;
        byte[] bytes = nTerminalTick(handle, selected, revision);
        if (bytes == null) return;
        try {
            terminal = new RemoteTerminal(new JSONObject(new String(bytes, StandardCharsets.UTF_8)), previous);
            if (terminalGate.visible()) ui(() -> listener.terminalChanged());
        } catch (org.json.JSONException ignored) { }
    }
    private final Runnable terminalTick = new Runnable() { public void run() {
        execute(() -> {
            refreshTerminal();
            if (!closed) main.postDelayed(this, terminalGate.visible() ? 50 : 100);
        });
    }};
    private final GamepadInput gamepadInput = new GamepadInput();
    private volatile boolean gamepadForeground;
    private boolean viewOnlyRequested;
    private boolean viewOnlyOnRtc;
    boolean viewOnly() { return viewOnlyRequested; }
    void setViewOnly(boolean enabled) {
        // Queue behind releases for any buttons held before the mode changed.
        viewOnlyRequested = enabled;
        execute(() -> viewOnlyOnRtc = enabled);
    }
    private long requestedGamepadGeneration;
    private volatile RemoteGamepad gamepad = new RemoteGamepad();
    private String gamepadReport = "", requestedGamepadDescriptor = "";
    private final java.util.concurrent.atomic.AtomicBoolean gamepadInputQueued = new java.util.concurrent.atomic.AtomicBoolean();
    RemoteGamepad gamepad() { return gamepad; }
    void setGamepadForeground(boolean value) {
        value = value && !viewOnlyRequested;
        gamepadForeground = value;
        gamepadInput.foreground(value);
        if (!value) {
            stopGamepad();
        }
    }
    void setGamepadFocused(boolean value) { gamepadInput.focused(value); flushGamepadInput(); }
    void setGamepadMenuOpen(boolean value) { gamepadInput.menuOpen(value); flushGamepadInput(); }
    void clearGamepadInput() { gamepadInput.clear(); flushGamepadInput(); }
    void gamepadRemoved(int id) { gamepadInput.removed(id); flushGamepadInput(); }
    boolean gamepadKey(android.view.KeyEvent event) {
        if (!gamepadForeground || !gamepadInput.key(event)) return false;
        flushGamepadInput(); return true;
    }
    boolean gamepadMotion(android.view.MotionEvent event) {
        if (!gamepadForeground || !gamepadInput.motion(event)) return false;
        flushGamepadInput(); return true;
    }
    private void flushGamepadInput() {
        // Input events keep only the latest full state. One queued task is
        // enough, even if a joystick produces events faster than RTC drains.
        if (!gamepadInputQueued.compareAndSet(false, true)) return;
        execute(() -> { gamepadInputQueued.set(false); refreshGamepad(); });
    }
    void startGamepad(int id, String descriptor, long epoch) {
        final long requestedAt = android.os.SystemClock.elapsedRealtime();
        final long generation = gamepadInput.startGeneration();
        execute(() -> {
            if (!connected || handle == 0 || !gamepadForeground || gamepad.epoch != epoch ||
                    !gamepadInput.canStart(generation) ||
                    android.os.SystemClock.elapsedRealtime() - requestedAt > 5000) return;
            requestedGamepadDescriptor = descriptor;
            requestedGamepadGeneration = generation;
            boolean sent = nGamepadStart(handle, id, epoch);
            requestedGamepadDescriptor = "";
            refreshGamepad();
            if (!sent) ui(() -> listener.controlFeedback(L10n.tr("操作不可用或权限已变化，请刷新后重试")));
        });
    }
    void stopGamepad() {
        gamepadInput.cancelStart();
        execute(() -> { if (handle != 0) { nGamepadStop(handle); refreshGamepad(); } });
    }
    private void refreshGamepad() {
        if (handle == 0) return;
        if (!gamepadForeground) nGamepadStop(handle);
        String report = nGamepadTick(handle);
        if (report == null || report.equals(gamepadReport)) return;
        try {
            gamepad = new RemoteGamepad(new JSONObject(report)); gamepadReport = report;
            ui(() -> listener.gamepadChanged());
        } catch (org.json.JSONException ignored) { }
    }
    private final Runnable gamepadTick = new Runnable() { public void run() {
        execute(() -> {
            refreshGamepad();
            if (!closed) main.postDelayed(this, gamepad.active() ? 16 : 250);
        });
    }};
    @SuppressWarnings("unused") private boolean onGamepadOpen(int id) {
        return !closed && connected && gamepadForeground && gamepadInput.open(id, requestedGamepadDescriptor, requestedGamepadGeneration);
    }
    @SuppressWarnings("unused") private void onGamepadClose() { gamepadInput.close(); }
    @SuppressWarnings("unused") private int[] onGamepadPoll() {
        return !closed && connected && gamepadForeground ? gamepadInput.poll() : null;
    }
    @SuppressWarnings("unused") private void onGamepadRumble(int large, int small) {
        gamepadInput.rumble(!closed && gamepadForeground ? large : 0, !closed && gamepadForeground ? small : 0);
    }
    private volatile RemoteTcpForward tcpForward = new RemoteTcpForward();
    private volatile boolean tcpForwardBusy;
    private String tcpForwardReport = "";
    RemoteTcpForward tcpForward() { return tcpForward; }
    boolean tcpForwardBusy() { return tcpForwardBusy; }
    java.util.List<RemoteTcpForward.Preset> tcpPresets() {
        return RemoteTcpForward.readPresets(context.getSharedPreferences("settings", Context.MODE_PRIVATE)
                .getString("tcp_forward:" + scope + ":" + remote, "[]"));
    }
    boolean saveTcpPresets(java.util.List<RemoteTcpForward.Preset> values) {
        return context.getSharedPreferences("settings", Context.MODE_PRIVATE).edit()
                .putString("tcp_forward:" + scope + ":" + remote, RemoteTcpForward.writePresets(values)).commit();
    }
    void addTcpForward(int local, int service, long epoch) { changeTcpForward(0, local, service, epoch); }
    void removeTcpForward(int id, long epoch) { changeTcpForward(id, 0, 0, epoch); }
    private void changeTcpForward(int id, int local, int service, long epoch) {
        if (tcpForwardBusy || closed) return;
        tcpForwardBusy = true;
        final long requestedAt = android.os.SystemClock.elapsedRealtime();
        execute(() -> {
            String error = "unavailable";
            if (connected && handle != 0 && !closed && tcpForward.epoch == epoch &&
                    android.os.SystemClock.elapsedRealtime() - requestedAt <= 5000) {
                if (id > 0) error = nTcpRemove(handle, id, epoch) ? "" : "unavailable";
                else error = nTcpAdd(handle, local, service, epoch);
            }
            refreshTcpForward();
            tcpForwardBusy = false;
            final String result = error;
            ui(() -> {
                listener.tcpForwardChanged();
                if (result == null || !result.isEmpty()) listener.controlFeedback(RemoteTcpForward.errorMessage(result == null ? "unavailable" : result));
            });
        });
    }
    private void refreshTcpForward() {
        if (handle == 0) return;
        String report = nTcpTick(handle);
        if (report == null || report.equals(tcpForwardReport)) return;
        try {
            tcpForward = new RemoteTcpForward(new JSONObject(report));
            tcpForwardReport = report;
            ui(() -> listener.tcpForwardChanged());
        } catch (org.json.JSONException ignored) { }
    }
    private final Runnable tcpForwardTick = new Runnable() { public void run() {
        execute(() -> {
            if (handle != 0) refreshTcpForward();
            if (!closed) main.postDelayed(this, tcpForward.rules.isEmpty() ? 250 : 10);
        });
    }};
    RemotePower power() { return power; }
    void requestPower(String action, int delaySeconds, long epoch) {
        final long requestedAt = android.os.SystemClock.elapsedRealtime();
        execute(() -> {
            if (!connected || handle == 0 || closed ||
                    android.os.SystemClock.elapsedRealtime() - requestedAt > 5000 ||
                    delaySeconds < 0 || delaySeconds > 86400 || power.epoch != epoch) return;
            boolean sent = nPowerRequest(handle, action, delaySeconds, epoch);
            refreshPower();
            if (!sent) ui(() -> listener.controlFeedback(L10n.tr("操作不可用或权限已变化，请刷新后重试")));
        });
    }
    private void refreshPower() {
        if (handle == 0) return;
        String report = nPowerTick(handle);
        if (report == null || report.equals(powerReport)) return;
        try {
            power = new RemotePower(new JSONObject(report));
            powerReport = report;
            ui(() -> listener.powerChanged());
        } catch (org.json.JSONException ignored) { }
    }
    private final Runnable powerTick = new Runnable() { public void run() {
        execute(() -> {
            if (handle != 0) refreshPower();
            if (!closed) main.postDelayed(this, 250);
        });
    }};
    RemoteMicrophone microphone() { return microphone; }
    void setMicrophoneForeground(boolean value) {
        microphoneForeground = value;
        if (!value) execute(() -> {
            if (handle != 0) { nMicrophoneStop(handle); refreshMicrophone(); }
            microphoneRecorder.close();
        });
    }
    void toggleMicrophone() {
        execute(() -> {
            if (!connected || handle == 0) return;
            boolean failed = false;
            if (microphone.active()) nMicrophoneStop(handle);
            else if (microphoneForeground) failed = !nMicrophoneStart(handle);
            refreshMicrophone();
            if (failed) ui(() -> listener.controlFeedback(microphone.message()));
        });
    }
    private void refreshMicrophone() {
        if (handle == 0) return;
        String report = nMicrophoneTick(handle);
        if (report == null || report.equals(microphoneReport)) return;
        try {
            microphone = new RemoteMicrophone(new JSONObject(report));
            microphoneReport = report;
            ui(() -> listener.microphoneChanged());
        } catch (org.json.JSONException ignored) { }
    }
    private final Runnable microphoneTick = new Runnable() { public void run() {
        execute(() -> {
            if (connected && handle != 0) {
                if (!microphoneForeground) nMicrophoneStop(handle);
                refreshMicrophone();
            }
            if (!closed) main.postDelayed(this, microphone.active() ? 10 : 250);
        });
    }};
    @SuppressWarnings("unused") private boolean onMicrophoneStart() {
        return !closed && connected && microphoneForeground && microphoneRecorder.start(context);
    }
    @SuppressWarnings("unused") private void onMicrophoneStop() { microphoneRecorder.close(); }
    @SuppressWarnings("unused") private byte[] onMicrophoneRead() {
        return !closed && connected && microphoneForeground ? microphoneRecorder.poll() : null;
    }
    private final SessionDocuments documents;
    private final RemoteFiles remoteFiles = new RemoteFiles();
    private volatile long filesUiGeneration;
    private volatile boolean filesVisible;
    private long nextFilesUi;
    private long fileNavigation;
    RemoteFiles files() { return remoteFiles; }
    void filesVisible(boolean value) { filesVisible = value; ++filesUiGeneration; }
    void fileOperation(JSONObject request, long epoch, java.util.function.LongConsumer done) {
        long generation = filesUiGeneration, requestedAt = android.os.SystemClock.elapsedRealtime();
        byte[] bytes = request.toString().getBytes(StandardCharsets.UTF_8);
        execute(() -> {
            long result = connected && handle != 0 && filesVisible && generation == filesUiGeneration &&
                epoch == remoteFiles.epoch && android.os.SystemClock.elapsedRealtime() - requestedAt <= 5000
                ? nFileBrowserOperation(handle, epoch, bytes) : 0;
            ui(() -> {
                if (!filesVisible || generation != filesUiGeneration || epoch != remoteFiles.epoch) return;
                done.accept(result);
                if (result == 0) listener.controlFeedback(L10n.tr("操作不可用或权限已变化，请刷新后重试"));
            });
        });
    }
    void browseFiles(String path) {
        if (!remoteFiles.ready || !filesVisible) return;
        remoteFiles.loading = true; remoteFiles.error = "";
        remoteFiles.listingId = 0; ++remoteFiles.viewRevision;
        final long navigation = ++fileNavigation;
        try {
            fileOperation(new JSONObject().put("op", "list").put("path", path), remoteFiles.epoch, id -> {
                if (navigation != fileNavigation) return;
                remoteFiles.listingId = id; if (id == 0) remoteFiles.loading = false;
                listener.filesChanged();
            });
        } catch (org.json.JSONException impossible) { throw new IllegalStateException(impossible); }
        ui(() -> listener.filesChanged());
    }
    private void refreshFiles() {
        byte[] bytes = nFileBrowserTick(handle, remoteFiles.revision);
        if (bytes == null) return;
        try {
            JSONObject state = new JSONObject(new String(bytes, StandardCharsets.UTF_8));
            ui(() -> {
                remoteFiles.apply(state, android.os.SystemClock.elapsedRealtime());
                if (remoteFiles.uploadFailed) { sendingFile = false; remoteFiles.uploadFailed = false; }
                if (remoteFiles.refreshNeeded && filesVisible && !remoteFiles.loading) {
                    remoteFiles.refreshNeeded = false; browseFiles(remoteFiles.path);
                }
                listener.filesChanged();
            });
        } catch (org.json.JSONException ignored) { }
    }
    private boolean sendingFile;
    private volatile boolean clipboardSendEnabled = true, clipboardReceiveEnabled = true;
    private String clipboardPreferenceKey() { return "clipboard:" + scope + ":" + remote; }
    boolean clipboardSendEnabled() { return clipboardSendEnabled; }
    boolean clipboardReceiveEnabled() { return clipboardReceiveEnabled; }
    boolean setClipboardPolicy(boolean send, boolean receive) {
        var prefs = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        if (!prefs.edit().putBoolean(clipboardPreferenceKey() + ":send", send)
                .putBoolean(clipboardPreferenceKey() + ":receive", receive).commit()) return false;
        clipboardSendEnabled = send; clipboardReceiveEnabled = receive;
        execute(() -> { if (handle != 0) nClipboardPolicy(handle, send, receive); });
        return true;
    }
    private final Runnable fileTick=new Runnable(){public void run(){
        execute(()->{
            boolean sending=connected&&handle!=0&&nPumpFiles(handle);
            long now = android.os.SystemClock.elapsedRealtime();
            if (handle != 0 && now >= nextFilesUi) { nextFilesUi = now + 100; refreshFiles(); }
            if(!closed)main.postDelayed(this,sending?10:100);
        });
    }};
    private final RemoteNetworkStatistics networkStatistics=new RemoteNetworkStatistics();
    private final Runnable statisticsTick=new Runnable(){public void run(){
        if(closed)return;
        privacyScreen.tick(android.os.SystemClock.elapsedRealtime());
        listener.privacyChanged();
        listener.statistics(networkStatistics.snapshot(RemoteNetworkStatistics.now()));
        if(!closed)main.postDelayed(this,1000);
    }};
    private final Runnable timeout;

    NativeSession(Context context, String host, int port, String remote, String password, Listener listener) {
        this.context = context.getApplicationContext(); this.listener = listener;
        this.host = host; this.port = port; this.remote = remote; this.password = password;
        timeout = () -> fail(remote.isEmpty() ? L10n.tr("服务器连接超时，请检查服务器地址和网络")
                : L10n.tr("连接超时，请检查设备 ID、服务器及远端在线状态"));
        direct = remote.contains(":");
        scope = host.toLowerCase(java.util.Locale.ROOT) + ":" + port;
        secrets = new SecretStore(this.context);
        resolutionStore = new RemoteResolutionStore(this.context);
        documents = new SessionDocuments(this.context);
        var prefs = this.context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        clipboardSendEnabled = prefs.getBoolean(clipboardPreferenceKey() + ":send", true);
        clipboardReceiveEnabled = prefs.getBoolean(clipboardPreferenceKey() + ":receive", true);
    }
    void start() {
        if (started || closed) return;
        started = true;
        main.postDelayed(timeout, 40000);
        execute(() -> {
            try {
                boolean controllerOnly = !remote.isEmpty();
                identity = controllerOnly ? "" : secrets.get(scope);
                String certificates = controllerOnly ? "" : exportTrust().getAbsolutePath();
                File logs = new File(context.getNoBackupFilesDir(), "logs");
                if (!logs.isDirectory() && !logs.mkdirs()) throw new IllegalStateException("Log directory unavailable");
                handle = nCreate(this, host, port, identity, logs.getAbsolutePath(), certificates, trustKey(context), controllerOnly);
                if (handle == 0) { fail(L10n.tr("原生连接初始化失败")); return; }
                nClipboardPolicy(handle, clipboardSendEnabled, clipboardReceiveEnabled);
                nFileDirectory(handle,new File(documents.directory,"received").getAbsolutePath());
                if (direct) join("");
                if (surface != null && surface.isValid()) nSurface(handle, surface);
            } catch (Exception error) { fail(L10n.tr("安全存储或证书初始化失败，请重试或清除应用数据")); }
        });
    }
    void connectAs(String deviceId) {
        if (!direct && !remote.isEmpty() && !deviceId.isEmpty()) execute(() -> join(deviceId));
    }
    boolean isClosed() { return closed; }
    // Called only on RTC, shared by every foreground/background session and UI export.
    // This key belongs to the installation, not to a signaling server or login ID.
    private static String trustKey(Context context) throws Exception {
        SecretStore store = new SecretStore(context);
        var preferences = context.getSharedPreferences("settings", Context.MODE_PRIVATE);
        String seed = store.get("device-trust:v1");
        if (seed.isEmpty()) {
            if (preferences.getBoolean("deviceTrustInitialized", false))
                throw new IllegalStateException("Device signing identity missing");
            seed = nGenerateTrustKey();
            if (seed == null) throw new IllegalStateException("Device signing identity unavailable");
            store.put("device-trust:v1", seed);
        }
        if (!preferences.edit().putBoolean("deviceTrustInitialized", true).commit())
            throw new IllegalStateException("Device signing identity marker unavailable");
        return seed;
    }
    static void pairingInfo(Context context, String deviceId, java.util.function.Consumer<JSONObject> completed) {
        Context app = context.getApplicationContext();
        RTC.execute(() -> {
            JSONObject info = null;
            try { info = new JSONObject(nTrustInfo(trustKey(app), deviceId.split("@", 2)[0])); }
            catch (Exception ignored) { }
            JSONObject result = info;
            new Handler(Looper.getMainLooper()).post(() -> completed.accept(result));
        });
    }
    // UI callbacks run on the main thread. A service-owned state can replace
    // the Activity listener without recreating either native peer.
    void setListener(Listener value) { listener = java.util.Objects.requireNonNull(value); }
    private void publishSignaling() {
        int state = signalState;
        // Only expose the public device ID, never the identity's @password suffix.
        String deviceId = identity.split("@", 2)[0];
        ui(() -> listener.signaling(state, deviceId));
    }
    private File exportTrust() throws Exception {
        TrustManagerFactory factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        factory.init((KeyStore) null);
        StringBuilder pem = new StringBuilder();
        for (TrustManager manager : factory.getTrustManagers()) {
            if (manager instanceof X509TrustManager trust) {
                for (X509Certificate certificate : trust.getAcceptedIssuers()) {
                    pem.append("-----BEGIN CERTIFICATE-----\n")
                            .append(Base64.encodeToString(certificate.getEncoded(), Base64.NO_WRAP))
                            .append("\n-----END CERTIFICATE-----\n");
                }
            }
        }
        if (pem.length() == 0) throw new IllegalStateException("Empty Android trust store");
        File output = new File(context.getNoBackupFilesDir(), "trusted-roots.pem");
        Files.write(output.toPath(), pem.toString().getBytes(StandardCharsets.US_ASCII));
        return output;
    }
    private void execute(Runnable task) { RTC.execute(() -> { if (!closed) task.run(); }); }
    private void ui(Runnable task) { main.post(() -> { if (!closed) task.run(); }); }
    private void fail(String reason) {
        ui(() -> {
            if (remote.isEmpty()) listener.signalingEnded(reason);
            else listener.ended(reason);
            close();
        });
    }
    private void join(String deviceId) {
        if (handle == 0 || joining) return;
        joining = true;
        if (!nConnect(handle, deviceId, remote, password, expectedKey, savedCredential)) fail(L10n.tr("无法发起远程连接"));
        password = "";
    }
    // Called on arbitrary native callback threads; borrowed payloads were copied by JNI.
    @SuppressWarnings("unused") private void onNativeEvent(int type, byte[] bytes) {
        execute(() -> {
            String value = new String(bytes, StandardCharsets.UTF_8);
            try {
                if (type == 3) {
                    if (value.contains("@")) {
                        identity = value;
                        secrets.put(scope, identity);
                    } else if (!identity.startsWith(value + "@")) identity = value;
                    publishSignaling(); return;
                }
                if (type == 6) { ui(() -> { if (clipboardReceiveEnabled) listener.clipboard(value); }); return; }
                JSONObject event = new JSONObject(value);
                if (type == 1) {
                    int status = event.getInt("status");
                    if (!event.getBoolean("controller")) {
                        long generation=event.optLong("generation");
                        if(signalGeneration!=generation){signalGeneration=generation;presenceRequested=false;}
                        signalState = status;
                        signalReady = status == 1;
                        if (signalReady && remote.isEmpty()) main.removeCallbacks(timeout);
                        publishSignaling();
                    }
                    if (connected) return; // ICE and media have an independent lifetime.
                    if (status == 6) fail(L10n.tr("服务器 TLS 证书校验失败"));
                    else if (status == 2) fail(L10n.tr("服务器登录失败，请检查服务器地址和网络"));
                    else if (!remote.isEmpty() && (status == 0 || status == 4)) ui(() -> listener.status(L10n.tr("正在连接信令服务器…")));
                } else if (type == 11 && !connected && remote.equals(event.optString("transmission_id"))) {
                    remoteUnresponsive = "REMOTE_UNRESPONSIVE".equals(event.optString("error_code"));
                    if (!remoteUnresponsive) {
                        String progress = "checking".equals(event.optString("status"))
                            ? L10n.tr("正在确认设备状态…") : L10n.tr("正在建立远程连接");
                        ui(() -> listener.status(progress));
                    }
                } else if (type == 2) {
                    int status = event.getInt("status");
                    String detail = event.optString("detail");
                    if (direct && detail.startsWith("HostKeyChanged:")) {
                        ui(() -> { listener.hostKeyChanged(expectedKey,detail.substring(15)); close(); });
                        return;
                    }
                    if (status == 1) {
                        if (connected) return; // Repeated transport readiness is the same desktop session.
                        verifiedKey = detail;
                        connected = true; main.removeCallbacks(timeout);
                        nReady(handle,resolutionStore.load(host,port,remote).toString().getBytes(StandardCharsets.UTF_8));
                        audio = new AudioPlayer();
                        nControl(handle, 2, 1);
                        ui(() -> { listener.connected(); if(!closed){statisticsTick.run();fileTick.run();microphoneTick.run();powerTick.run();tcpForwardTick.run();gamepadTick.run();terminalTick.run();} });
                    } else if (status == 0 || status == 2) ui(() -> listener.status(L10n.tr("正在建立安全连接…")));
                    else if (status == 6) ui(() -> { listener.passwordRejected(); close(); });
                    else {
                        String[] reasons = {"", "", "", L10n.tr("连接已断开"), L10n.tr("连接失败"), L10n.tr("远端已关闭连接"),
                                L10n.tr("远端密码错误"), L10n.tr("找不到该设备 ID"), L10n.tr("远端当前不可用")};
                        if (remoteUnresponsive && status == 8) fail(L10n.tr("对端未响应，请确认设备在线后重试。"));
                        else if (direct && status == 4) {
                            String[] lines = (detail.isEmpty() ? "IP 直连失败，请检查电脑的直连地址和网络。" : detail).split("\n");
                            for (int i = 0; i < lines.length; i++) lines[i] = L10n.tr(lines[i]);
                            fail(String.join("\n", lines));
                        }
                        else fail(status >= 0 && status < reasons.length ? reasons[status] : L10n.tr("连接已结束"));
                    }
                } else if (type == 4) {
                    if(event.optInt("type",-1)==14){
                        networkStatistics.receiveRemoteEncoder(event.getJSONObject("video_codec").getString("encoder"));
                        return;
                    }
                    JSONObject info=event.optJSONObject("host_info");
                    if(info!=null){
                        supportsTextInput=info.optBoolean("supports_text_input",false);
                        supportsNativeTouch = info.optBoolean("supports_native_touch", false);
                        boolean relative = info.optBoolean("supports_relative_mouse", false);
                        // Release on the RTC queue before the capability gate starts rejecting relative events.
                        if (supportsRelativeMouse && !relative && connected && !viewOnlyOnRtc) nReleaseRelativeMouse(handle);
                        supportsRelativeMouse = relative;
                    }
                    ui(() -> {
                        if(event.optInt("type",-1)==8){
                            if(remoteCursor.receive(event,android.os.SystemClock.elapsedRealtime()))listener.cursorChanged();
                            return;
                        }
                        if(event.optInt("type",-1)==10){
                            privacyScreen.receive(event,android.os.SystemClock.elapsedRealtime());
                            listener.privacyChanged();
                        } else if(event.optInt("type",-1)==5){
                            JSONObject service=event.optJSONObject("service_status");
                            privacyScreen.setInteractiveStage(service==null?"":service.optString("interactive_stage",""));
                            listener.privacyChanged();
                        }
                        listener.data(event);
                    });
                }
                else if (type == 5) {
                    int width = event.getInt("width"), height = event.getInt("height");
                    ui(() -> listener.videoSize(width, height));
                } else if (type == 7) networkStatistics.receive(new RemoteNetworkStatistics.Report(event),RemoteNetworkStatistics.now());
                else if (type == 14 && hosting && ScreenShareService.owns(this)) {
                    String peer = event.getString("peer"), epoch = event.getString("epoch");
                    int flag = event.getInt("flag");
                    float x = (float) event.getDouble("x"), y = (float) event.getDouble("y");
                    if (handle != 0 && nHostInputAllowed(handle, peer, epoch))
                        ui(() -> ScreenInputService.pointer(this, epoch, flag, x, y));
                }
                else if (type == 13) ui(() -> listener.otpChallenge(this, remote, event.optString("nonce")));
                else if (type == 12 && signalReady) ui(()->listener.accountResult(this, event));
                else if (type == 8 && signalReady) ui(() -> listener.announcement(event));
                else if (type == 9 && signalReady && presenceRequested) {
                    long generation=event.optLong("generation");
                    if(generation==signalGeneration)ui(()->{if(generation==signalGeneration)listener.presence(event);});
                } else if(type==10){
                    String name=event.getString("name"),path=event.optString("path");
                    double progress=event.getDouble("progress");boolean sending=event.getBoolean("sending");
                    ui(()->{if(sending&&(progress<0||progress>=1))sendingFile=false;
                        listener.fileTransfer(name,progress,sending,path.isEmpty()?null:new File(path));});
                }
            } catch (Exception error) {
                if (type == 3) fail(L10n.tr("设备身份保存失败，请检查安全存储"));
            }
        });
    }
    @SuppressWarnings("unused") private void onNativeAudio(byte[] pcm) {
        AudioPlayer player = audio;
        if (!closed && player != null) player.offer(pcm);
    }
    @SuppressWarnings("unused") private void onNativeVideoFrame(long id,double latency,int width,int height){
        if(!closed)networkStatistics.frame(id,latency,width,height,RemoteNetworkStatistics.now());
    }
    void videoSettings(RemoteVideoSettings.Values settings,long requestId,boolean subscription,boolean audioEnabled){
        if(!settings.valid()||requestId<0||requestId>0xffffffffL)return;
        execute(()->{
            boolean sent=connected&&(subscription
                ?nVideoSubscription(handle,settings.quality,settings.frameRate,settings.preference,settings.bitrateMbps,audioEnabled,requestId)
                :nVideoSettings(handle,settings.quality,settings.frameRate,settings.preference,requestId));
            if(!sent)ui(()->{
                if(!subscription){listener.data(settings.status(requestId,false));return;}
                try{listener.data(new JSONObject().put("type","deskhub_preview_status").put("version",1).put("request_id",requestId).put("accepted",false));}
                catch(org.json.JSONException impossible){throw new IllegalStateException(impossible);}
            });
        });
    }
    void displayResolution(RemoteDisplayResolutions.Request request){
        execute(()->{if(!connected||!nDisplayResolution(handle,request.displayId,request.displayKey,request.mode.width,request.mode.height,request.id))ui(()->listener.displayResolutionFailed(request.id));});
    }
    void rememberDisplayResolution(RemoteDisplayResolutions.Display display){
        if(!closed&&connected)resolutionStore.remember(host,port,remote,display);
    }
    void announcementRequest(JSONObject request,String requestId){
        byte[] bytes=request.toString().getBytes(StandardCharsets.UTF_8);
        execute(()->{if(!signalReady||identity.isEmpty()||!nAnnouncementRequest(handle,bytes))ui(()->listener.announcementFailed(requestId));});
    }
    private volatile boolean hosting;
    private String publicIdentity() { return identity.split("@", 2)[0]; }
    void startHosting(java.util.function.Consumer<Boolean> ready) {
        RTC.execute(() -> {
            hosting = !closed && handle != 0 && signalReady && ScreenShareService.owns(this)
                && nHostStart(handle, context.getNoBackupFilesDir().getAbsolutePath());
            boolean result = hosting;
            main.post(() -> ready.accept(result));
        });
    }
    void stopHosting() {
        hosting = false;
        RTC.execute(() -> { if (handle != 0) nHostStop(handle, publicIdentity()); });
    }
    void releaseReader(android.media.ImageReader reader) { RTC.execute(reader::close); }
    void hostFrame(android.media.Image image, Runnable done) {
        RTC.execute(() -> {
            try {
                if (!hosting || closed || handle == 0 || !ScreenShareService.owns(this)) return;
                if (image != null) {
                    android.media.Image.Plane p = image.getPlanes()[0];
                    if (p.getPixelStride() == 4)
                        nHostFrame(handle, p.getBuffer(), p.getRowStride(), image.getWidth(), image.getHeight());
                }
                nHostTick(handle, publicIdentity());
            } finally {
                if (image != null) image.close();
                done.run();
            }
        });
    }
    void submitOtp(String nonce, String code) {
        execute(() -> { if (handle == 0 || !nSubmitOtp(handle, nonce, code)) fail("验证码发送失败"); });
    }
    void accountRequest(JSONObject request) {
        byte[] payload = request.toString().getBytes(StandardCharsets.UTF_8);
        execute(() -> {
            try {
                boolean ready = signalReady;
                if (!ready || !nAccountRequest(handle, payload)) {
                    JSONObject failure = AccountRequestError.sendFailure(request.optString("operation"), ready);
                    ui(() -> listener.accountResult(this, failure));
                }
            } finally {
                java.util.Arrays.fill(payload, (byte) 0);
            }
        });
    }
    void presenceRequest(JSONArray ids){
        // Own the caller's list before crossing to the serialized RTC executor.
        String devices=ids.toString();
        execute(()->{
            if(!signalReady||identity.isEmpty())return;
            try{
                JSONObject request=new JSONObject().put("type","recent_connections_presence")
                    .put("user_id",identity.split("@",2)[0]).put("devices",new JSONArray(devices)).put("subscribe",true);
                if(nPresenceRequest(handle,request.toString().getBytes(StandardCharsets.UTF_8)))presenceRequested=true;
            }catch(org.json.JSONException ignored){ }
        });
    }
    void surface(Surface value) { execute(() -> { surface = value; if (handle != 0) nSurface(handle, value); }); }
    void pointer(float x, float y, int flag, int wheel) { execute(() -> { if (connected && !viewOnlyOnRtc) nPointer(handle, x, y, flag, wheel); }); }
    void pointerRelative(int flag, float dx, float dy, int wheel) {
        execute(() -> {
            if (connected && !viewOnlyOnRtc && supportsRelativeMouse) nPointerRelative(handle, flag, dx, dy, wheel);
        });
    }
    static native String gameLayout(byte[] request);
    boolean supportsNativeTouch() { return supportsNativeTouch; }
    void touch(float[] points) {
        execute(() -> { if (connected && !viewOnlyOnRtc && supportsNativeTouch) nTouch(handle, touchDisplay, points); });
    }
    boolean supportsRelativeMouse() { return supportsRelativeMouse; }
    void gameInput(int control, float x, float y, int binding) {
        // Snapshot on the UI thread. A legacy mapped button may be the first
        // input after an independent host move or an idle smart correction.
        boolean useHost = control >= 3 && x != 0 && binding < 0 && !supportsRelativeMouse &&
                remoteCursor.useHostPosition(android.os.SystemClock.elapsedRealtime(), false);
        float pointerX = useHost ? remoteCursor.x : -1, pointerY = useHost ? remoteCursor.y : -1;
        execute(() -> {
            if (connected && !viewOnlyOnRtc && (control != 2 || supportsRelativeMouse))
                nGameInput(handle, control, x, y, binding, supportsRelativeMouse, pointerX, pointerY);
        });
    }
    void key(int code, boolean down) { execute(() -> { if (connected && !viewOnlyOnRtc) nKey(handle, code, down); }); }
    void chord(int code, int[] addedModifiers, boolean releaseKey) {
        if (closed || !connected) return;
        execute(() -> {
            if (!connected || viewOnlyOnRtc) return;
            try {
                for (int modifier : addedModifiers) nKey(handle, modifier, true);
                nKey(handle, code, true);
            } finally {
                if (releaseKey) nKey(handle, code, false);
                for (int i = addedModifiers.length - 1; i >= 0; i--) nKey(handle, addedModifiers[i], false);
            }
        });
    }
    boolean textEdit(int deletions,String text) {
        byte[] bytes=text.getBytes(StandardCharsets.UTF_8);
        boolean unicode=supportsTextInput;
        if(closed||!connected||viewOnlyRequested||deletions<0||deletions>4096||bytes.length>16*1024||text.indexOf('\0')>=0)return false;
        if(!unicode)for(char ch:text.toCharArray())if(KeyMap.ascii(ch)==0)return false;
        // Validate the entire edit before deleting anything. One RTC task preserves order.
        execute(()->{
            if(!connected||viewOnlyOnRtc)return;
            for(int i=0;i<deletions;i++){nKey(handle,8,true);nKey(handle,8,false);}
            if(unicode){if(bytes.length>0)nText(handle,bytes);}
            else for(char ch:text.toCharArray()){
                int code=KeyMap.ascii(ch);boolean shift=(code&0x100)!=0;
                if(shift)nKey(handle,16,true);nKey(handle,code&255,true);nKey(handle,code&255,false);if(shift)nKey(handle,16,false);
            }
        });
        return true;
    }
    int audioVolume() {
        AudioPlayer player = audio;
        return player == null ? 100 : player.volume();
    }
    void setAudioVolume(int percent) {
        AudioPlayer player = audio;
        if (player != null) player.setVolume(percent);
    }
    void control(int type, int value) {
        if (type == 4) remoteCursor.selectDisplay(value);
        AudioPlayer player = audio;
        if (type == 2 && player != null) player.setEnabled(value != 0);
        execute(() -> {
            if (!connected) return;
            nControl(handle, type, value);
            if (type == 4) {
                touchDisplay = value;
                networkStatistics.resetVideo();
            }
        });
    }
    void lockPrivacy() { sendPrivacy(true); }
    void togglePrivacy() { sendPrivacy(false); }
    private void sendPrivacy(boolean lock) {
        if(closed||!connected)return;
        boolean enable=!privacyScreen.active();
        long request=privacyScreen.begin(android.os.SystemClock.elapsedRealtime(),lock);
        if(request<0)return;
        listener.privacyChanged();
        execute(()->{if(connected&&!nPrivacy(handle,lock?3:enable?1:2,true))ui(()->{
            privacyScreen.failed(request);listener.privacyChanged();
        });});
    }
    void sendClipboard(byte[] bytes) {
        execute(() -> {
            boolean sent = connected && clipboardSendEnabled && nClipboard(handle, bytes);
            ui(() -> listener.controlFeedback(sent ? L10n.tr("已发送，请在远端粘贴") : L10n.tr("指令发送失败，请重试")));
        });
    }
    void secureAttention(){execute(()->{
        boolean sent=connected&&!viewOnlyOnRtc&&nSecureAttention(handle);
        ui(()->listener.controlFeedback(sent?L10n.tr("已发送 Ctrl+Alt+Del"):L10n.tr("指令发送失败，请重试")));
    });}
    void sendFile(android.net.Uri uri){
        sendFile(uri, "", remoteFiles.epoch);
    }
    void sendFile(android.net.Uri uri, String destination, long epoch){
        if(closed || !connected || epoch != remoteFiles.epoch || !remoteFiles.ready)return;
        if(sendingFile){listener.controlFeedback(L10n.tr("请等待当前文件发送完成"));return;}
        sendingFile=true;listener.fileTransfer(L10n.tr("正在读取所选文件…"),0,true,null);
        documents.prepare(uri,new SessionDocuments.Prepared(){
            public void ready(File file,String name){RTC.execute(()->{
                if(closed||!connected||epoch!=remoteFiles.epoch||!nSendFile(handle,file.getAbsolutePath(),name.getBytes(StandardCharsets.UTF_8),destination.getBytes(StandardCharsets.UTF_8),epoch)){
                    file.delete();ui(()->{sendingFile=false;listener.fileTransfer(name,-1,true,null);});
                }
            });}
            public void failed(){ui(()->{sendingFile=false;listener.fileTransfer(L10n.tr("所选文件（无法读取或空间不足）"),-1,true,null);});}
        });
    }
    void saveFile(File file,android.net.Uri destination){
        if(closed)return;
        documents.save(file,destination,success->ui(()->listener.controlFeedback(success?L10n.tr("文件已保存"):L10n.tr("文件保存失败，请重试"))));
    }
    @Override public void close() {
        if (closed) return;
        closed = true; microphoneForeground = false;
        if (Looper.myLooper() == Looper.getMainLooper()) remoteCursor.invalidate();
        else main.post(remoteCursor::invalidate);
        filesVisible(false);
        main.removeCallbacks(timeout);main.removeCallbacks(statisticsTick);main.removeCallbacks(fileTick);main.removeCallbacks(microphoneTick);main.removeCallbacks(powerTick);main.removeCallbacks(tcpForwardTick);main.removeCallbacks(gamepadTick);
        gamepadForeground = false; gamepadInput.foreground(false);
        terminalGate.visible(false); main.removeCallbacks(terminalTick);
        RTC.execute(() -> {
            main.removeCallbacks(timeout);
            if (audio != null) { audio.close(); audio = null; }
            password = "";
            if (handle != 0) { nDestroy(handle); handle = 0; }
            microphoneRecorder.close();
            documents.close();
            surface = null;
        });
    }
    static native boolean nValidAppVersion(String version);
    static native boolean nHasAppUpdate(String version, byte[] releaseJson);
    static native String nCheckMobileUpdate(String version, byte[] releaseJson);
    private static native long nCreate(NativeSession owner, String host, int port, String identity, String logs, String roots, String trustKey, boolean controllerOnly);
    private static native String nGenerateTrustKey();
    private static native String nTrustInfo(String seed, String deviceId);
    static native String directEndpoint(String input);
    static native boolean isDomainEndpoint(String input);
    private static native boolean nConnect(long handle, String identity, String remote, String password, String expectedKey, boolean saved);
    private static native void nReady(long handle,byte[] displayResolutions);
    private static native void nTouch(long handle, int display, float[] points);
    private static native void nPointer(long handle, float x, float y, int flag, int wheel);
    private static native void nGameInput(long handle, int control, float x, float y, int binding,
                                          boolean relative, float pointerX, float pointerY);
    private static native void nPointerRelative(long handle,int flag,float dx,float dy,int wheel);
    private static native void nReleaseRelativeMouse(long handle);
    private static native void nKey(long handle, int code, boolean down);
    private static native void nText(long handle,byte[] text);
    private static native void nControl(long handle, int type, int value);
    private static native boolean nDisplayResolution(long handle,int displayId,String displayKey,int width,int height,long requestId);
    private static native boolean nVideoSettings(long handle,int quality,int frameRate,int preference,long requestId);
    private static native boolean nVideoSubscription(long handle,int quality,int frameRate,int preference,int bitrateMbps,boolean audioEnabled,long requestId);
    static native byte[] nEnrollmentQr(byte[] label, String secret);
    static native String nHostFactor(String path, String operation, String secret, String code, int seconds);
    private static native boolean nHostStart(long handle, String directory);
    private static native void nHostStop(long handle, String identity);
    private static native void nHostTick(long handle, String identity);
    private static native void nHostFrame(long handle, java.nio.ByteBuffer rgba, int stride, int width, int height);
    private static native boolean nHostInputAllowed(long handle, String id, String epoch);
    private static native boolean nSubmitOtp(long handle, String nonce, String code);
    private static native boolean nAccountRequest(long handle, byte[] data);
    private static native boolean nAnnouncementRequest(long handle,byte[] data);
    private static native boolean nPresenceRequest(long handle,byte[] data);
    private static native boolean nClipboard(long handle, byte[] data);
    private static native void nClipboardPolicy(long handle, boolean send, boolean receive);
    private static native boolean nSecureAttention(long handle);
    private static native boolean nPrivacy(long handle,int flag,boolean blockLocalInput);
    private static native void nFileDirectory(long handle,String directory);
    private static native boolean nSendFile(long handle,String path,byte[] name,byte[] destination,long epoch);
    private static native boolean nPumpFiles(long handle);
    private static native byte[] nFileBrowserTick(long handle, long revision);
    private static native long nFileBrowserOperation(long handle, long epoch, byte[] request);
    private static native String nMicrophoneTick(long handle);
    private static native String nPowerTick(long handle);
    private static native String nGamepadTick(long handle);
    private static native byte[] nTerminalTick(long handle, long selected, long revision);
    private static native long nTerminalOperation(long handle, long epoch, int operation, long tab, int a, int b, byte[] text);
    private static native byte[] nTerminalHistory(long handle, long epoch, long tab);
    private static native boolean nGamepadStart(long handle, int device, long epoch);
    private static native void nGamepadStop(long handle);
    private static native String nTcpTick(long handle);
    private static native String nTcpAdd(long handle, int local, int service, long epoch);
    private static native boolean nTcpRemove(long handle, int id, long epoch);
    private static native boolean nPowerRequest(long handle, String action, int delaySeconds, long epoch);
    private static native boolean nMicrophoneStart(long handle);
    private static native void nMicrophoneStop(long handle);
    private static native void nSurface(long handle, Surface surface);
    private static native void nVerifySignaling(long handle);
    private static native void nDestroy(long handle);
}
