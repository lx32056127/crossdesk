package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.Color;
import android.view.*;
import android.widget.*;
import java.util.function.IntConsumer;
import static cn.crossdesk.mobile.MobileUi.*;

/** Safe-area overlay: a draggable toolbar handle, an adaptive menu and a docked keyboard. */
@android.annotation.SuppressLint("ViewConstructor")
final class SessionControls extends FrameLayout {
    interface Actions {
        void disconnect(); void display(); void clipboard(); void key(int code);
        void chord(int code,int[] modifiers); void shortcut(int code); void text(String value); void mute(); void mouse();
        default boolean textEdit(int deletions,String value){return false;}
        void videoSettings(int field,int value);
        default void displayResolution(RemoteDisplayResolutions.Mode mode) { }
        void sendFile(); void saveFile(); void secureAttention();
        void rotate();
        default int displayOrientation(){return RemoteOrientation.LANDSCAPE;}
        default boolean orientationLocked(){return false;}
        default void displayOrientation(int mode){}
        void showDesktop();
        void showWindows();
        void viewOnly(boolean enabled);
        default void togglePrivacy() { }
        default void microphone() { }
        default void volume(int percent) { }
        default void power() { }
        default void tcpForward() { }
        default void gamepad() { }
        default void terminal() { }
        default void files() { }
        default void transfers() { }
        default void gamepadMenuChanged(boolean open) { }
    }
    private final MobileUi ui;
    private final Actions actions;
    private final View orb;
    private final LinearLayout dock;
    private final View operationButton, keyboardButton, desktopButton, windowsButton;
    private boolean compact, viewOnly, dockLandscape;
    private static final int DOCK_WIDTH_DP = 60, DOCK_HEIGHT_DP = 56;
    private static final int PANEL_INK = MobileUi.REMOTE_TEXT, PANEL_DIM = MobileUi.REMOTE_SECONDARY;
    private static final int PANEL_CARD = MobileUi.REMOTE_CARD;
    private static final int INK=PANEL_INK, SECONDARY=PANEL_DIM, BACKGROUND=PANEL_CARD;
    private final android.content.SharedPreferences preferences;
    private int autoHide;
    private boolean showMicrophone;
    private final Runnable hideDock = this::hideDockWhenIdle;
    private void hideDockWhenIdle(){if(menu==null&&!keyboard.isOpen()&&!orbPressed)setCompact(true);}
    private void setCompact(boolean value) {
        compact=value;
        dock.setVisibility(value || keyboard.isOpen() ? GONE : VISIBLE);
        orb.setVisibility(value ? VISIBLE : GONE);
        requestLayout();positionMouse();
    }
    private void scheduleDockHide() {
        removeCallbacks(hideDock);
        if (menu==null && !compact && (autoHide==1 || (autoHide==0 && gameActive)))
            postDelayed(hideDock,3000);
    }
    private final MobileUi.Icon toolbarGlyph;
    private final LinearLayout waiting;
    private View shield;
    private LinearLayout menu;
    private final RemoteKeyboard keyboard;
    private final IntConsumer keyboardInsetChanged;
    private VirtualMouseBar mouseBar;
    private boolean mouseVisible = true, pictureInPicture;
    private ScrollView menuScroll;
    private final ViewTreeObserver.OnGlobalLayoutListener legacyKeyboardLayout=this::legacyKeyboardLayout;
    private void legacyKeyboardLayout(){
        if(android.os.Build.VERSION.SDK_INT>=30)return;
        android.graphics.Rect visible=new android.graphics.Rect();getWindowVisibleDisplayFrame(visible);
        int height=Math.max(0,getRootView().getHeight()-visible.bottom);
        keyboardInsets(height,height>ui.dp(80),0);
    }
    private TextView videoFeedback,resolutionButton,resolutionFeedback;
    private LinearLayout bitrateRow;
    private TextView bitrateButton;
    private RemoteDisplayResolutions resolutions=new RemoteDisplayResolutions();
    private int resolutionDisplay;
    private android.app.AlertDialog resolutionDialog;
    private RemotePrivacyScreen privacy=new RemotePrivacyScreen();
    private final LinearLayout privacyNotice;
    private final TextView privacyNoticeText;
    private int videoBottom;
    private View privacyButton;
    private MobileUi.Icon privacyIcon;
    private TextView privacyFeedback,privacyCaption;
    private TextView transferLabel,saveFileButton;
    private String transferStatus="";
    private boolean hasReceivedFile;
    private RemoteMicrophone microphone = new RemoteMicrophone();
    private TextView microphoneFeedback, microphoneButton;
    void microphone(RemoteMicrophone value) { microphone = value; renderMicrophone(); }
    private void renderMicrophone() {
        if (microphoneFeedback == null || microphoneButton == null) return;
        microphoneFeedback.setText(microphone.message());
        microphoneButton.setText(microphone.active() ? L10n.tr("关闭麦克风") : L10n.tr("开启麦克风"));
        boolean enabled = microphone.active() || microphone.canStart();
        microphoneButton.setEnabled(enabled);
        microphoneButton.setAlpha(enabled ? 1f : .45f);
    }
    private String menuPage="controls";
    private RemoteNetworkStatistics.Snapshot network=new RemoteNetworkStatistics().snapshot(0);
    private RemoteVideoSettings settings=new RemoteVideoSettings(1);
    private final java.util.List<SettingRow> settingRows=new java.util.ArrayList<>();
    private TextView[][] trafficCells;
    private LinearLayout[] trafficRows;
    private static final int LOCAL_ENDPOINT = 5, REMOTE_ENDPOINT = 6, ENCRYPTION = 7;
    private TextView[] networkDetails;
    private View encryptionLock,encryptionOpen;
    private int audioVolume = 100;
    private View audioButton;
    private SeekBar volumeSlider;
    private TextView volumeLabel;
    private boolean relative=true,secureAttentionVisible;
    private boolean orbDockedLeft, orbDragging, orbPressed, orbHovered, orbIdle;
    private float orbDragX, orbY;
    private final Runnable hideIdleOrb = () -> setOrbIdle(true);
    SessionControls(Context context,MobileUi ui,IntConsumer keyboardInsetChanged,Actions actions){
        super(context);this.ui=ui;this.actions=actions;
        this.keyboardInsetChanged = keyboardInsetChanged;
        preferences=context.getSharedPreferences("settings",Context.MODE_PRIVATE);
        autoHide=preferences.getInt("toolbarAutoHide",2);
        showMicrophone=preferences.getBoolean("toolbarMicrophone",false);
        keyboard=new RemoteKeyboard(context,ui,actions,()->{dockVisibility();requestLayout();positionMouse();});
        addView(keyboard,new LayoutParams(-1,ui.dp(44),Gravity.BOTTOM));
        // This container must remain transparent to remote touch outside its controls.
        waiting=ui.column();waiting.setMinimumWidth(ui.dp(200));waiting.setGravity(Gravity.CENTER);waiting.setPadding(ui.dp(20),ui.dp(20),ui.dp(20),ui.dp(20));waiting.setBackground(ui.background(0xB0202024,14));
        ProgressBar progress=new ProgressBar(context);progress.setIndeterminateTintList(android.content.res.ColorStateList.valueOf(Color.WHITE));waiting.addView(progress,ui.size(28,28));ui.gap(waiting,12);TextView message=ui.text(L10n.tr("等待远端画面…"),14,false);message.setTextColor(Color.WHITE);message.setGravity(Gravity.CENTER);waiting.addView(message);addView(waiting,new LayoutParams(-2,-2,Gravity.CENTER));
        privacyNotice = ui.row();
        android.graphics.drawable.GradientDrawable noticeBackground = ui.background(0xF224262B, 14);
        noticeBackground.setStroke(ui.dp(1), 0xFF46494F);
        privacyNotice.setBackground(noticeBackground);
        privacyNotice.setPadding(ui.dp(14), 0, 0, 0);
        // Taps on the warning must not reach the remote desktop behind it.
        privacyNotice.setClickable(true);
        privacyNotice.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        privacyNoticeText = ui.text("", 14, false);
        privacyNotice.addView(ui.icon("eye", 0xFFFFC56D), ui.size(20, 20));
        privacyNoticeText.setTextColor(Color.WHITE);
        privacyNoticeText.setPadding(ui.dp(10), ui.dp(9), 0, ui.dp(9));
        privacyNoticeText.setMaxWidth(ui.dp(420));
        privacyNoticeText.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
        privacyNotice.addView(privacyNoticeText, new LinearLayout.LayoutParams(0, -2, 1));
        ImageButton dismissNotice = new ImageButton(context, null, android.R.attr.borderlessButtonStyle);
        dismissNotice.setImageResource(android.R.drawable.ic_menu_close_clear_cancel);
        dismissNotice.setColorFilter(0xFFD4D6DA);
        dismissNotice.setScaleType(ImageView.ScaleType.FIT_CENTER);
        dismissNotice.setPadding(ui.dp(16), ui.dp(16), ui.dp(16), ui.dp(16));
        dismissNotice.setContentDescription(L10n.tr("知道了"));
        dismissNotice.setOnClickListener(v -> privacyNotice.setVisibility(GONE));
        privacyNotice.addView(dismissNotice, ui.size(48, 48));
        LayoutParams noticeLayout = new LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL);
        noticeLayout.setMargins(ui.dp(12), 0, ui.dp(12), 0);
        privacyNotice.setVisibility(GONE);
        addView(privacyNotice, noticeLayout);
        dock = ui.column();
        dock.setPadding(0,0,0,0);
        dock.setBackgroundColor(0xD9000000);
        dock.setClickable(true);
        dock.setElevation(0);
        operationButton = tool("operate", L10n.tr("操作"), this::toggleMenu);
        keyboardButton = tool("keyboard", L10n.tr("键盘"), () -> { closeMenu(); toggleKeyboard(); });
        desktopButton = tool("display", L10n.tr("显示桌面"), () -> { closeMenu(); actions.showDesktop(); });
        windowsButton = tool("windows", L10n.tr("展示所有窗口"), () -> { closeMenu(); actions.showWindows(); });
        for (View button : new View[]{operationButton, keyboardButton, desktopButton, windowsButton})
            dock.addView(button, new LinearLayout.LayoutParams(-1, 0, 1));
        addView(dock, new LayoutParams(1, 1));
        orb = ui.iconButton("toolbar", L10n.tr("展开远程控制菜单"), this::toggleMenu);
        FrameLayout handle = (FrameLayout) orb;
        handle.removeAllViews();
        toolbarGlyph = ui.icon("toolbar", Color.WHITE);
        handle.addView(toolbarGlyph, new LayoutParams(ui.dp(24), ui.dp(24), Gravity.CENTER));
        orb.setBackground(ui.background(0xCC33353B,20));
        orb.setElevation(ui.dp(7));
        addView(orb, new LayoutParams(ui.dp(32), ui.dp(48)));
        dragToolbarHandle(orb, this::toggleMenu);
        orbY = -1;
        orb.setVisibility(GONE);
        dragToolbarHandle(operationButton,this::toggleMenu);
        orb.setOnHoverListener((v, event) -> {
            if (event.getActionMasked() == MotionEvent.ACTION_HOVER_ENTER ||
                    event.getActionMasked() == MotionEvent.ACTION_HOVER_EXIT) {
                orbHovered = event.getActionMasked() == MotionEvent.ACTION_HOVER_ENTER;
                updateOrbIdleTimer();
            }
            return false;
        });
    }
    private void dockVisibility(){if(dock!=null)dock.setVisibility(compact||keyboard.isOpen()?GONE:VISIBLE);}
    void setRelative(boolean value){relative=value;if(menu!=null&&menuPage.equals("controls"))openMenu("controls");}
    void setHostPlatform(String platform){
        keyboard.setPlatform(platform);
        boolean visible="windows".equals(platform);
        if(secureAttentionVisible==visible)return;
        secureAttentionVisible=visible;
        if(menu!=null&&menuPage.equals("security"))openMenu("security");
    }
    private NativeSession gameSession;
    private RemoteVideoView gameVideo;
    private GamePadView gamePad;
    private boolean gameActive;

    void attachGamePad(NativeSession session, RemoteVideoView video) {
        gameSession = session;
        gameVideo = video;
        video.setStreamFrameRate(settings.applied.frameRate);
        TextView unlock = ui.action(L10n.tr("解锁鼠标"), PANEL_INK, video::unlockMouse);
        unlock.setTextSize(13);
        unlock.setPadding(ui.dp(16), 0, ui.dp(16), 0);
        unlock.setBackground(ui.background(PANEL_CARD, 12));
        unlock.setVisibility(GONE);
        addView(unlock, new LayoutParams(-2, -2, Gravity.TOP | Gravity.CENTER_HORIZONTAL));
        video.captureChanged = captured -> {
            unlock.setVisibility(captured ? VISIBLE : GONE);
            if (!captured && gameActive) gamePad.release();
        };
    }
    private void toggleNativeTouch() {
        gameVideo.setNativeTouch(!gameVideo.nativeTouchEnabled());
        positionMouse();
        openMenu("controls");
    }
    void refreshTouchCapability() {
        if (gameVideo == null) return;
        if (!gameSession.supportsNativeTouch() && gameVideo.nativeTouchEnabled()) gameVideo.setNativeTouch(false);
        positionMouse();
        if (menu != null && menuPage.equals("controls")) openMenu("controls");
    }
    private void toggleGame() {
        closeMenu(); closeKeyboard(); cancelMouseInput();
        gameActive = !gameActive;
        gameVideo.setGameMode(gameActive);
        if (gamePad == null) {
            gamePad = new GamePadView(getContext(), gameSession);
            addView(gamePad, 0, new LayoutParams(-1, -1));
        }
        gamePad.setVisibility(gameActive && waiting.getVisibility() == GONE ? VISIBLE : GONE);
        positionMouse();
    }
    void attachMouseBar(FrameLayout safeArea, int controlsIndex, VirtualMouseBar bar) {
        mouseBar=bar;
        // Keep the bar above the video for split touch, and below the orb and menu.
        safeArea.addView(bar,controlsIndex,new FrameLayout.LayoutParams(ui.dp(VirtualMouseBar.WIDTH_DP),ui.dp(VirtualMouseBar.HEIGHT_DP)));
        // Separate siblings keep the desktop between the two groups available
        // to another finger while a mouse button is held.
        safeArea.addView(bar.control(1),controlsIndex+1,new FrameLayout.LayoutParams(ui.dp(VirtualMouseBar.KEY_SIZE_DP),ui.dp(VirtualMouseBar.KEY_SIZE_DP)));
        bar.setControlsVisibility(GONE);
    }
    void cancelMouseInput(){if(gameVideo!=null)gameVideo.releaseMouse();if(mouseBar!=null)mouseBar.cancelInput(); if(gameActive)gamePad.release();}
    void setPictureInPicture(boolean value){
        pictureInPicture=value;
        if(value){cancelMouseInput();closeMenu();closeKeyboard();}
        setVisibility(value?GONE:VISIBLE);positionMouse();updateOrbIdleTimer();
    }
    void setVirtualMouseVisible(boolean visible){mouseVisible=visible;positionMouse();}
    private void positionMouse(){
        if(mouseBar==null)return;
        boolean visible=!viewOnly&&!gameActive&&(gameVideo==null||!gameVideo.nativeTouchEnabled())&&!pictureInPicture&&mouseVisible&&waiting.getVisibility()==GONE;
        if (!visible) {
            if (mouseBar.getVisibility() == VISIBLE) cancelMouseInput();
            mouseBar.setControlsVisibility(GONE);
            return;
        }
        // Reserve the toolbar edge even while it is collapsed: mouse buttons
        // never move with the cursor, desktop pan/zoom, or toolbar auto-hide.
        float right = getWidth() - ui.dp(8);
        if (dockLandscape && !orbDockedLeft) right -= ui.dp(DOCK_WIDTH_DP);
        float bottom = getHeight() - ui.dp(8);
        if (keyboard.isOpen() && keyboard.getHeight() > 0)
            bottom = Math.min(bottom, keyboard.getY() - ui.dp(8));
        else if (!dockLandscape) bottom -= ui.dp(DOCK_HEIGHT_DP);
        boolean moved = mouseBar.positionControls(getWidth() / 2f, bottom, right, getHeight() / 2f);
        if (mouseBar.getVisibility() == VISIBLE && moved) cancelMouseInput();
        mouseBar.setControlsVisibility(VISIBLE);
    }
    void setAudioVolume(int percent) {
        audioVolume = Math.max(0, Math.min(100, percent));
        if (audioButton != null) audioButton.setSelected(audioVolume > 0);
        if (volumeLabel != null) volumeLabel.setText(String.format(java.util.Locale.ROOT, "%d%%", audioVolume));
        if (volumeSlider != null && volumeSlider.getProgress() != audioVolume) volumeSlider.setProgress(audioVolume);
    }
    void videoSize(int width,int height){waiting.setVisibility(GONE);if(gameActive)gamePad.setVisibility(VISIBLE);positionMouse();}
    void resetVideoStatistics(){statistics(new RemoteNetworkStatistics.Snapshot(network.report,0,0,0,Double.NaN,network.rtt,network.remoteEncoder,network.localDecoder));}
    void statistics(RemoteNetworkStatistics.Snapshot value){network=value;renderNetwork();}
    void videoSettings(RemoteVideoSettings value){
        settings=value;
        if(gameVideo!=null)gameVideo.setStreamFrameRate(value.applied.frameRate);
        renderVideoSettings();
    }
    void displayResolutions(RemoteDisplayResolutions value,int display){resolutions=value;resolutionDisplay=display;renderResolutions();}
    void privacyScreen(RemotePrivacyScreen value){privacy=value;renderPrivacy();}
    void videoBottomChanged(int bottom) {
        if (bottom == videoBottom) return;
        videoBottom = bottom;
        positionPrivacyNotice();
    }

    private void positionPrivacyNotice() {
        if (privacyNotice.getVisibility() != VISIBLE || privacyNotice.getHeight() == 0) return;
        int gap = ui.dp(12);
        int limit = keyboard.isOpen() ? keyboard.getTop() : getHeight();
        int lowestTop = limit - privacyNotice.getHeight() - gap;
        // Use the letterbox below the video when available, or overlay its lower edge.
        float y = videoBottom > 0 ? Math.min(videoBottom + gap, lowestTop) : lowestTop;
        if (mouseBar != null && mouseBar.getVisibility() == VISIBLE) {
            y = aboveOverlappingControl(y, mouseBar, gap);
            y = aboveOverlappingControl(y, mouseBar.control(1), gap);
        }
        y = aboveOverlappingControl(y, orb, gap);
        privacyNotice.setY(Math.max(0, y));
    }

    private float aboveOverlappingControl(float y, View control, int gap) {
        if (control != null && control.getVisibility() == VISIBLE &&
                privacyNotice.getRight() > control.getX() && privacyNotice.getLeft() < control.getX() + control.getWidth() &&
                y + privacyNotice.getHeight() > control.getY() && y < control.getY() + control.getHeight()) {
            return control.getY() - privacyNotice.getHeight() - gap;
        }
        return y;
    }
    void fileStatus(String status,boolean received){transferStatus=status;hasReceivedFile=received;renderFileStatus();}
    private void renderFileStatus(){
        if(transferLabel!=null){transferLabel.setText(transferStatus);transferLabel.setVisibility(transferStatus.isEmpty()?GONE:VISIBLE);}
        if(saveFileButton!=null)saveFileButton.setVisibility(hasReceivedFile?VISIBLE:GONE);
    }
    boolean isMenuOpen() { return menu != null; }

    boolean closeMenu() {
        if (menu == null) return false;
        closeMenu(false);
        return true;
    }

    private void toggleMenu() {
        if(compact){setCompact(false);}
        if (!closeMenu()) { closeKeyboard(); openMenu("controls"); }
    }

    private void closeMenu(boolean openingAnother) {
        if (resolutionDialog != null) {
            resolutionDialog.dismiss();
            resolutionDialog = null;
        }
        resolutionButton = resolutionFeedback = null;
        bitrateRow = null;
        bitrateButton = null;
        if (menu != null) removeView(menu);
        if (shield != null) removeView(shield);
        menu = null;
        menuScroll = null;
        shield = null;
        videoFeedback = transferLabel = saveFileButton = null;
        microphoneFeedback = microphoneButton = null;
        audioButton = null;
        volumeSlider = null;
        volumeLabel = null;
        privacyFeedback = privacyCaption = null;
        privacyButton = privacyIcon = null;
        trafficCells = null;
        trafficRows = null;
        networkDetails = null;
        encryptionLock = encryptionOpen = null;
        settingRows.clear();
        operationButton.setSelected(false);
        toolbarGlyph.setName("toolbar");
        orb.setContentDescription(L10n.tr("展开远程控制菜单"));
        updateOrbIdleTimer();
        actions.gamepadMenuChanged(openingAnother);
        if(!openingAnother)scheduleDockHide();
    }

    private void openMenu(String page){
        cancelMouseInput();
        int previousScroll = menuScroll != null && menuPage.equals(page) ? menuScroll.getScrollY() : 0;
        closeMenu(true);menuPage=page;removeCallbacks(hideDock);
        shield=new View(getContext()) {
            @Override public boolean dispatchTouchEvent(MotionEvent event) {
                // Let touches starting on the exposed bar reach its own buttons.
                if (event.getActionMasked() == MotionEvent.ACTION_DOWN && mouseBar != null && mouseBar.isShown()) {
                    if (mouseBar.containsControl(event.getX(), event.getY())) return false;
                }
                return super.dispatchTouchEvent(event);
            }
        };
        shield.setOnClickListener(v->closeMenu());addView(shield,new LayoutParams(-1,-1));
        menu=ui.column();
        menu.setPadding(ui.dp(12),ui.dp(12),ui.dp(12),ui.dp(12));
        menu.setBackgroundColor(MobileUi.REMOTE_BACKGROUND);
        menu.setElevation(0);
        menu.setClickable(true);
        menu.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        if (!page.equals("controls")) {
            LinearLayout header = ui.row();
            header.addView(ui.iconButton("back", L10n.tr("返回控制栏"),
                    () -> openMenu("controls")), ui.size(44, 44));
            TextView title = ui.text(pageTitle(page),16,false);
            header.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
            header.addView(ui.iconButton("close", L10n.tr("关闭控制栏"), this::closeMenu), ui.size(44, 44));
            menu.addView(header);
            ui.gap(menu, 6);
        }
        if(page.equals("video")){videoFeedback=ui.text("",12,false);videoFeedback.setTextColor(SECONDARY);videoFeedback.setPadding(0,0,0,ui.dp(9));menu.addView(videoFeedback);}
        ScrollView scroll=new ScrollView(getContext());menuScroll=scroll;menu.addView(scroll,new LinearLayout.LayoutParams(-1,0,1));LinearLayout body=ui.column();scroll.addView(body);
        if(page.equals("network")){
            // Reserve the scrollbar's width plus a gap before right-aligned statistics.
            scroll.setScrollBarStyle(View.SCROLLBARS_OUTSIDE_INSET);body.setPadding(0,0,ui.dp(6),0);
        }
        if (page.equals("controls")) {
            operationPanel(body);
        } else if (page.equals("mouse")) {
            for (RemoteCursor.Mode mode : RemoteCursor.Mode.values()) {
                String label = switch (mode) {
                    case LOCAL -> L10n.tr("主控鼠标");
                    case HOST -> L10n.tr("被控鼠标");
                    case SMART -> L10n.tr("智能鼠标");
                    case GAME -> L10n.tr("游戏鼠标");
                };
                TextView option = ui.action(label, PANEL_INK, () -> {
                    cancelMouseInput();
                    gameVideo.setMouseMode(mode);
                    closeMenu();
                });
                option.setSelected(mode == gameVideo.mouseMode());
                option.setBackground(ui.background(option.isSelected() ? BLUE : PANEL_CARD, 8));
                body.addView(option, ui.size(-1, -2));
                ui.gap(body, 8);
            }
        } else if (page.equals("files")) {
            addMenuRows(body,
                    new Control("folder", L10n.tr("远程文件管理"), false, actions::files),
                    new Control("upload", L10n.tr("发送文件"), false, actions::sendFile),
                    new Control("history", L10n.tr("传输任务"), false, actions::transfers),
                    new Control("clipboard", L10n.tr("剪贴板"), false, actions::clipboard));
            transferLabel = ui.text(transferStatus, 12, false);
            transferLabel.setTextColor(SECONDARY);
            transferLabel.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
            body.addView(transferLabel);
            saveFileButton = ui.action(L10n.tr("保存收到的文件"), BLUE, actions::saveFile);
            body.addView(saveFileButton);
            renderFileStatus();
        } else if (page.equals("display")) {
            addMenuRows(body,
                    new Control("display", L10n.tr("显示器"), false, actions::display),
                    new Control("rotate", L10n.tr("显示方向"), false, () -> openMenu("orientation")),
                    new Control("sliders", L10n.tr("画面设置"), false, () -> openMenu("video")),
                    new Control("chart", L10n.tr("网络状态"), false, () -> openMenu("network")));
        } else if (page.equals("orientation")) {
            int mode = actions.displayOrientation();
            body.addView(new SegmentedControl(ui,RemoteOrientation.labels(),mode,true,value->{
                actions.displayOrientation(value);openMenu("orientation");
            }));
            TextView description=ui.text(RemoteOrientation.description(mode),12,false);
            description.setTextColor(PANEL_DIM);description.setPadding(0,ui.dp(12),0,ui.dp(12));body.addView(description);
            if(actions.orientationLocked())body.addView(ui.action(L10n.tr("恢复重力感应"),BLUE,()->{
                actions.displayOrientation(actions.displayOrientation());openMenu("orientation");
            }));
        } else if (page.equals("security")) {
            addMenuRows(body,
                    privacy.desktopAvailable ? new Control("eye", L10n.tr("隐私屏"), false, actions::togglePrivacy) : null,
                    secureAttentionVisible && !viewOnly ? new Control("lock", "Ctrl+Alt+Del", false, actions::secureAttention) : null,
                    new Control("power", L10n.tr("电源管理"), false, actions::power),
                    new Control("terminal", L10n.tr("远程终端"), false, actions::terminal),
                    new Control("network", L10n.tr("TCP 端口转发"), false, actions::tcpForward));
            privacyFeedback = ui.text("", 12, false);
            privacyFeedback.setTextColor(SECONDARY);
            privacyFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);
            body.addView(privacyFeedback);
            renderPrivacy();
        } else if (page.equals("peripherals")) {
            addMenuRows(body,
                    !viewOnly ? new Control("gamepad", L10n.tr("实体手柄"), false, actions::gamepad) : null,
                    new Control("microphone", L10n.tr("麦克风"), microphone.active(), () -> openMenu("microphone")));
        }else if(page.equals("more")){
            addMenuRows(body,new Control("toolbar",L10n.tr("自动隐藏工具栏"),false,()->{
                String[] options={L10n.tr("按键映射启用时隐藏"),L10n.tr("全局隐藏"),L10n.tr("不隐藏")};
                resolutionDialog=ui.dialog(getContext()).setTitle(L10n.tr("自动隐藏工具栏"))
                    .setSingleChoiceItems(options,autoHide,(dialog,index)->{
                        autoHide=index;preferences.edit().putInt("toolbarAutoHide",index).apply();
                        dialog.dismiss();resolutionDialog=null;scheduleDockHide();
                    }).setNegativeButton(L10n.tr("取消"),null).show();
            }));
            addToggle(body,L10n.tr("在操作顶部显示麦克风"),showMicrophone,()->{
                showMicrophone=!showMicrophone;preferences.edit().putBoolean("toolbarMicrophone",showMicrophone).apply();
            });
        }else if(page.equals("microphone")){
            microphoneFeedback=ui.text("",13,false);microphoneFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(microphoneFeedback);ui.gap(body,12);
            microphoneButton=ui.action("",BLUE,actions::microphone);body.addView(microphoneButton);ui.gap(body,12);
            TextView help=ui.text(L10n.tr("声音只发送到当前会话；退到后台或进入画中画会停止录音，返回后需手动开启。"),12,false);help.setTextColor(SECONDARY);body.addView(help);renderMicrophone();
        }else if(page.equals("network")){
            networkPage(body);
        }else{
            TextView resolutionTitle=ui.text(L10n.tr("被控端分辨率"),12,false);resolutionTitle.setTextColor(SECONDARY);body.addView(resolutionTitle);ui.gap(body,5);
            resolutionButton=ui.action("",INK,this::chooseResolution);resolutionButton.setTextSize(13);resolutionButton.setBackground(ui.background(PANEL_CARD,8));body.addView(resolutionButton,ui.size(-1,34));
            resolutionFeedback=ui.text("",12,false);resolutionFeedback.setTextColor(SECONDARY);resolutionFeedback.setAccessibilityLiveRegion(ACCESSIBILITY_LIVE_REGION_POLITE);body.addView(resolutionFeedback);ui.gap(body,12);renderResolutions();
            settingRows.add(new SettingRow(body,0,L10n.tr("画面质量"),new String[]{L10n.tr("低"),L10n.tr("中"),L10n.tr("高")},new int[]{0,1,2}));ui.gap(body,12);
            settingRows.add(new SettingRow(body,1,L10n.tr("画面采集帧率"),new String[]{"30 fps","60 fps","120 fps","144 fps"},new int[]{30,60,120,144}));ui.gap(body,12);
            settingRows.add(new SettingRow(body,2,L10n.tr("画面偏好"),RemoteVideoSettings.preferences(),new int[]{0,1,2}));
            bitrateRow=ui.column();ui.gap(bitrateRow,12);
            TextView bitrateTitle=ui.text(L10n.tr("视频码率上限（Mbps）"),12,false);bitrateTitle.setTextColor(SECONDARY);bitrateRow.addView(bitrateTitle);ui.gap(bitrateRow,5);
            bitrateButton=ui.action("",INK,this::chooseBitrate);bitrateButton.setTextSize(13);bitrateButton.setBackground(ui.background(PANEL_CARD,8));bitrateRow.addView(bitrateButton,ui.size(-1,34));
            TextView bitrateHelp=ui.text(L10n.tr("0 为自动，1–100 为视频码率上限；实际码率随网络调整。"),11,false);bitrateHelp.setTextColor(SECONDARY);bitrateRow.addView(bitrateHelp);body.addView(bitrateRow);
            renderVideoSettings();
        }
        addView(menu, new LayoutParams(panelWidth(getWidth()), panelHeight(getHeight())));
        dock.bringToFront();
        orb.bringToFront();
        operationButton.setSelected(true);
        toolbarGlyph.setName("collapse");
        orb.setContentDescription(L10n.tr("收起远程控制菜单"));
        if (previousScroll > 0) scroll.post(() -> {
            if (scroll == menuScroll) scroll.scrollTo(0, previousScroll);
        });
        updateOrbIdleTimer();
    }
    private static final class Control {
        final String icon;
        final String label;
        final boolean selected;
        final Runnable action;

        Control(String icon, String label, boolean selected, Runnable action) {
            this.icon = icon;
            this.label = label;
            this.selected = selected;
            this.action = action;
        }
    }

    private String pageTitle(String page) {
        if (page.equals("mouse")) return L10n.tr("鼠标模式");
        return L10n.tr(switch (page) {
            case "video" -> "画面设置";
            case "microphone" -> "麦克风";
            case "files" -> "文件与剪贴板";
            case "display" -> "显示";
            case "orientation" -> "显示方向";
            case "security" -> "安全";
            case "peripherals" -> "外设";
            case "more" -> "更多设置";
            default -> "网络状态";
        });
    }

    private View tool(String icon, String label, Runnable action) {
        LinearLayout button = ui.column();
        button.setGravity(Gravity.CENTER);
        android.graphics.drawable.StateListDrawable background = new android.graphics.drawable.StateListDrawable();
        background.addState(new int[]{android.R.attr.state_selected}, ui.background(0x33FFFFFF, 0));
        background.addState(new int[]{android.R.attr.state_pressed}, ui.background(PANEL_CARD,8));
        background.addState(new int[]{}, ui.background(Color.TRANSPARENT, 10));
        button.setBackground(background);
        button.addView(ui.icon(icon, PANEL_INK), ui.size(24,24));
        ui.gap(button,6);
        TextView caption = ui.text(label,11,false);
        caption.setTextColor(PANEL_INK);
        caption.setGravity(Gravity.CENTER);
        caption.setMaxLines(2);
        caption.setAutoSizeTextTypeUniformWithConfiguration(9, 11, 1,
                android.util.TypedValue.COMPLEX_UNIT_SP);
        caption.setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        button.addView(caption, ui.size(-1, -2));
        button.setContentDescription(label);
        button.setFocusable(true);
        button.setOnClickListener(v -> action.run());
        return button;
    }

    private void operationPanel(LinearLayout body) {
        HorizontalScrollView scroll = new HorizontalScrollView(getContext());
        scroll.setHorizontalScrollBarEnabled(false);
        LinearLayout quick = ui.row();
        scroll.addView(quick);
        addQuick(quick, "power", L10n.tr("退出远控"), false, () -> {
            closeMenu(); closeKeyboard(); actions.disconnect();
        });
        addQuick(quick, "rotate", L10n.tr("旋转屏幕"), false, actions::rotate);
        audioButton = addQuick(quick, "audio", L10n.tr("声音"), audioVolume > 0, actions::mute);
        addQuick(quick, "eye", L10n.tr("仅观看"), viewOnly, this::toggleViewOnly);
        addQuick(quick, "expand", L10n.tr("全屏窗口"), compact, () -> {
            closeMenu();
            setCompact(!compact);
        });
        if(showMicrophone) addQuick(quick,"microphone",L10n.tr("麦克风"),microphone.active(),()->openMenu("microphone"));
        body.addView(scroll,ui.size(-1,64));
        LinearLayout volume = ui.row();
        volume.addView(ui.text(L10n.tr("音量"), 13, false));
        volumeSlider = new SeekBar(getContext());
        volumeSlider.setContentDescription(L10n.tr("音量"));
        volumeSlider.setMax(100);
        volumeSlider.setKeyProgressIncrement(1);
        volumeSlider.setProgressTintList(android.content.res.ColorStateList.valueOf(BLUE));
        volumeSlider.setThumbTintList(android.content.res.ColorStateList.valueOf(Color.WHITE));
        volumeSlider.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar bar, int value, boolean fromUser) {
                if (fromUser) actions.volume(value);
            }
            public void onStartTrackingTouch(SeekBar bar) { }
            public void onStopTrackingTouch(SeekBar bar) { }
        });
        volume.addView(volumeSlider, new LinearLayout.LayoutParams(0, ui.dp(48), 1));
        volumeLabel = ui.text("", 13, false);
        volumeLabel.setGravity(Gravity.END);
        volumeLabel.setFontFeatureSettings("tnum");
        volumeLabel.setMinEms(3);
        volume.addView(volumeLabel);
        setAudioVolume(audioVolume);
        body.addView(volume, ui.size(-1, -2));
        ui.gap(body,4);
        TextView section=ui.text(L10n.tr("操作"),13,false);section.setTextColor(SECONDARY);body.addView(section);
        ui.gap(body,8);

        if (!viewOnly) {
            LinearLayout mapping=ui.column();mapping.setBackground(ui.background(PANEL_CARD,8));
            addToggle(mapping,L10n.tr("启用按键映射"),gameActive,()->{toggleGame();openMenu("controls");});
            body.addView(mapping);ui.gap(body,12);
            if(gameActive) addMenuRows(mapping,
                new Control("gamepad",L10n.tr("切换操控方案"),false,()->{closeMenu();gamePad.chooseProfile();}),
                new Control("keyboard",L10n.tr("编辑当前方案"),false,()->{closeMenu();gamePad.setEditing(true);}));
            LinearLayout input = ui.column();
            input.setPadding(ui.dp(4),ui.dp(4),ui.dp(4),0);
            input.setBackground(ui.background(PANEL_CARD,8));
            LinearLayout modes = ui.row();
            for (int i = 0; i < 2; i++) {
                boolean pointer = i == 1;
                TextView mode = ui.action(L10n.tr(pointer ? "鼠标指针" : "屏幕触控"), PANEL_INK, () -> {
                    if (gameActive) toggleGame();
                    if (gameVideo != null && gameVideo.nativeTouchEnabled()) gameVideo.setNativeTouch(false);
                    if (relative != pointer) actions.mouse();
                    else openMenu("controls");
                });
                mode.setTextSize(13);mode.setTypeface(android.graphics.Typeface.DEFAULT);
                mode.setSelected(relative == pointer && !gameActive);
                mode.setBackground(ui.background(mode.isSelected()?BLUE:Color.TRANSPARENT,4));
                modes.addView(mode, new LinearLayout.LayoutParams(0, ui.dp(44), 1));
            }
            modes.setBackground(ui.background(0xFF33373D,4));input.addView(modes);
            if (!gameActive && !relative && gameSession != null && gameSession.supportsNativeTouch())
                addToggle(input, L10n.tr("原生触控"), gameVideo.nativeTouchEnabled(), this::toggleNativeTouch);
            if (!gameActive && (gameVideo == null || !gameVideo.nativeTouchEnabled()))
                addToggle(input, L10n.tr("显示鼠标按键"), mouseVisible, () -> {
                    cancelMouseInput();
                    mouseVisible = !mouseVisible;
                    positionMouse();
                    openMenu("controls");
                });
            body.addView(input);
            ui.gap(body,12);
            if (gameVideo != null) addMenuRows(body,
                    new Control("mouse", L10n.tr("鼠标模式"), false, () -> openMenu("mouse")));
        }
        addMenuRows(body,
                new Control("display", L10n.tr("显示"), false, () -> openMenu("display")),
                new Control("lock", L10n.tr("安全"), false, () -> openMenu("security")),
                new Control("gamepad", L10n.tr("外设"), false, () -> openMenu("peripherals")),
                new Control("folder", L10n.tr("文件与剪贴板"), false, () -> openMenu("files")),
                new Control("settings",L10n.tr("更多设置"),false,()->openMenu("more")));
    }

    private View addQuick(LinearLayout row, String icon, String label, boolean selected, Runnable action) {
        View button = tool(icon, label, action);
        android.graphics.drawable.StateListDrawable background = new android.graphics.drawable.StateListDrawable();
        background.addState(new int[]{android.R.attr.state_selected}, ui.background(BLUE, 10));
        background.addState(new int[]{}, ui.background(PANEL_CARD,8));
        button.setBackground(background);
        button.setSelected(selected);
        LinearLayout.LayoutParams size=ui.size(60,60);
        size.setMarginEnd(ui.dp(8));
        row.addView(button, size);
        return button;
    }

    private void addToggle(LinearLayout body, String label, boolean checked, Runnable action) {
        Switch toggle = new Switch(getContext());
        toggle.setText(label);
        toggle.setTextColor(PANEL_INK);
        toggle.setTextSize(13);toggle.setMinHeight(ui.dp(56));
        toggle.setPadding(ui.dp(12),0,ui.dp(12),0);
        toggle.setTrackTintList(new android.content.res.ColorStateList(
            new int[][]{new int[]{android.R.attr.state_checked},new int[]{}},new int[]{BLUE,0xFF33373D}));
        toggle.setThumbTintList(android.content.res.ColorStateList.valueOf(Color.WHITE));
        toggle.setChecked(checked);
        toggle.setOnCheckedChangeListener((view, value) -> action.run());
        body.addView(toggle, ui.size(-1, -2));
    }

    private void addMenuRows(LinearLayout body, Control... entries) {
        boolean dark=true;
        for (Control entry : entries) {
            if (entry == null) continue;
            LinearLayout row = ui.row();
            row.setPadding(ui.dp(12), 0, ui.dp(10), 0);
            row.setMinimumHeight(ui.dp(56));
            row.setBackground(ui.background(dark ? PANEL_CARD : BACKGROUND, 10));
            int color = dark ? PANEL_INK : INK;
            MobileUi.Icon icon = ui.icon(entry.icon, color);
            row.addView(icon, ui.size(20, 20));
            TextView caption = ui.text(entry.label,13,false);
            caption.setTextColor(color);
            caption.setPadding(ui.dp(12), 0, ui.dp(8), 0);
            row.addView(caption, new LinearLayout.LayoutParams(0, -2, 1));
            row.addView(ui.icon("arrow", dark ? PANEL_DIM : SECONDARY), ui.size(16, 16));
            row.setContentDescription(entry.label);
            row.setFocusable(true);
            row.setOnClickListener(v -> entry.action.run());
            body.addView(row, ui.size(-1, -2));
            ui.gap(body,12);
            if (entry.icon.equals("eye")) {
                privacyButton = row;
                privacyIcon = icon;
                privacyCaption = caption;
            }
        }
    }

    private void toggleViewOnly() {
        closeKeyboard();
        if (gameActive) toggleGame();
        cancelMouseInput();
        viewOnly = !viewOnly;
        actions.viewOnly(viewOnly);
        renderInputAvailability();
        positionMouse();
        openMenu("controls");
    }

    private void renderInputAvailability() {
        for (View button : new View[]{keyboardButton, desktopButton, windowsButton}) {
            button.setEnabled(!viewOnly);
            button.setAlpha(viewOnly ? .45f : 1f);
        }
    }

    void setViewOnly(boolean value) {
        viewOnly = value;
        renderInputAvailability();
    }

    private void renderPrivacy(){
        if(menu!=null&&menuPage.equals("security")&&(privacyButton!=null)!=privacy.desktopAvailable){
            openMenu("security");return;
        }
        long now=android.os.SystemClock.elapsedRealtime();privacy.tick(now);
        String warning = privacy.sessionWarning(now);
        // Acknowledging a warning hides it until the privacy state changes.
        if (!android.text.TextUtils.equals(privacyNoticeText.getText(), warning)) {
            privacyNotice.setVisibility(warning.isEmpty() ? GONE : VISIBLE);
            privacyNoticeText.setText(warning);
        }
        if (privacyFeedback != null) {
            String feedback = privacy.feedback(now);
            if (!android.text.TextUtils.equals(privacyFeedback.getText(), feedback)) privacyFeedback.setText(feedback);
            privacyFeedback.setVisibility(feedback.isEmpty() ? GONE : VISIBLE);
        }
        if(privacyButton==null)return;
        boolean enabled=privacy.enabled(now);String action=privacy.active()?L10n.tr("关闭隐私屏"):L10n.tr("开启隐私屏");
        privacyIcon.setName(enabled?"eye_off":"eye");
        privacyCaption.setText(privacy.buttonTitle(now));
        privacyButton.setSelected(enabled);
        privacyButton.setContentDescription(action+"，"+privacy.status(now));
        privacyButton.setEnabled(privacy.canToggle(now));privacyButton.setAlpha(privacyButton.isEnabled()?1f:.45f);
    }
    private final class SettingRow {
        final int field;final int[] values;final SegmentedControl group;
        SettingRow(LinearLayout body,int field,String title,String[] labels,int[] values){
            this.field=field;this.values=values;
            TextView label=ui.text(title,12,false);label.setTextColor(SECONDARY);body.addView(label);ui.gap(body,5);
            group=new SegmentedControl(ui,labels,selectionIndex(),settings.supported,index->actions.videoSettings(field,values[index]));
            group.setPadding(ui.dp(2),ui.dp(2),ui.dp(2),ui.dp(2));body.addView(group);
            for(int i=0;i<labels.length;i++){
                TextView button=(TextView)group.getChildAt(i);button.setTextSize(12);button.setMinHeight(ui.dp(28));button.setSingleLine();button.setAutoSizeTextTypeUniformWithConfiguration(9,12,1,android.util.TypedValue.COMPLEX_UNIT_SP);button.setContentDescription(title+"，"+labels[i]);
                button.setLayoutParams(new LinearLayout.LayoutParams(0,ui.dp(28),1));
            }
        }
        int selectionIndex(){int selected=field==0?settings.selection.quality:field==1?settings.selection.frameRate:settings.selection.preference;
            for(int i=0;i<values.length;i++)if(values[i]==selected)return i;return 0;
        }
        void render(){
            group.setSelection(selectionIndex());group.setOptionsEnabled(settings.supported);
            if(field==1) for(int i=0;i<values.length;i++)
                group.getChildAt(i).setVisibility(values[i]<=60||settings.highFrameRate?VISIBLE:GONE);
        }
    }
    private void renderResolutions(){
        if(resolutionButton==null)return;
        RemoteDisplayResolutions.Display display=resolutions.display(resolutionDisplay);
        boolean enabled=display!=null&&!display.modes.isEmpty()&&!resolutions.pending;
        resolutionButton.setText(display==null?L10n.tr("设备不支持"):display.current.label()+" ▾");
        resolutionButton.setEnabled(enabled);resolutionButton.setAlpha(enabled?1f:.45f);
        String feedback=resolutions.feedback();resolutionFeedback.setText(feedback);resolutionFeedback.setVisibility(feedback.isEmpty()?GONE:VISIBLE);
    }
    private void chooseResolution(){
        RemoteDisplayResolutions.Display display=resolutions.display(resolutionDisplay);
        if(display==null||resolutions.pending||display.modes.isEmpty())return;
        String[] labels=new String[display.modes.size()];int selected=-1;
        for(int i=0;i<labels.length;i++){labels[i]=display.modes.get(i).label();if(display.current.same(display.modes.get(i)))selected=i;}
        resolutionDialog=ui.dialog(getContext()).setTitle(L10n.tr("被控端分辨率"))
            .setSingleChoiceItems(labels,selected,(dialog,index)->{
                dialog.dismiss();resolutionDialog=null;
                RemoteDisplayResolutions.Display current=resolutions.display(resolutionDisplay);
                if(current!=null&&current.id==display.id&&current.key.equals(display.key))actions.displayResolution(display.modes.get(index));
            }).setNegativeButton(L10n.tr("取消"),null).show();
    }
    private void chooseBitrate(){
        if(!settings.bitrateSupported)return;
        EditText input=new EditText(getContext());input.setInputType(android.text.InputType.TYPE_CLASS_NUMBER);
        input.setFilters(new android.text.InputFilter[]{new android.text.InputFilter.LengthFilter(3)});
        input.setText(Integer.toString(settings.selection.bitrateMbps));input.selectAll();
        input.setContentDescription(L10n.tr("视频码率上限（Mbps）"));
        resolutionDialog=ui.dialog(getContext())
            .setTitle(L10n.tr("视频码率上限（Mbps）")).setMessage(L10n.tr("0 为自动，1–100 为视频码率上限；实际码率随网络调整。"))
            .setView(input).setPositiveButton(L10n.tr("确定"),null).setNegativeButton(L10n.tr("取消"),null).create();
        resolutionDialog.setOnShowListener(dialog->resolutionDialog.getButton(android.app.AlertDialog.BUTTON_POSITIVE).setOnClickListener(v->{
            int value;try{value=Integer.parseInt(input.getText().toString());}catch(NumberFormatException ignored){value=-1;}
            if(value<0||value>100){input.setError(L10n.tr("0 为自动，1–100 为视频码率上限；实际码率随网络调整。"));return;}
            resolutionDialog.dismiss();resolutionDialog=null;
            if(settings.bitrateSupported)actions.videoSettings(3,value);
        }));resolutionDialog.show();
    }
    private void renderVideoSettings(){
        if(bitrateRow!=null){
            bitrateRow.setVisibility(settings.bitrateSupported?VISIBLE:GONE);
            bitrateButton.setText(settings.selection.bitrateMbps==0?L10n.tr("自动"):settings.selection.bitrateMbps+" Mbps");
        }
        if(videoFeedback!=null){String feedback=settings.feedback();videoFeedback.setText(feedback);videoFeedback.setVisibility(feedback.isEmpty()?GONE:VISIBLE);}
        for(SettingRow row:settingRows)row.render();
    }
    private void networkPage(LinearLayout body){
        trafficCells=new TextView[4][3];trafficRows=new LinearLayout[4];String[] names={L10n.tr("视频"),L10n.tr("音频"),L10n.tr("数据"),L10n.tr("合计")};
        LinearLayout heading=trafficRow(body,"",new TextView[3],false);((TextView)heading.getChildAt(1)).setText(L10n.tr("接收"));((TextView)heading.getChildAt(2)).setText(L10n.tr("发送"));((TextView)heading.getChildAt(3)).setText(L10n.tr("丢包率"));
        for(int i=0;i<heading.getChildCount();i++)((TextView)heading.getChildAt(i)).setTextColor(SECONDARY);
        for(int i=0;i<4;i++)trafficRows[i]=trafficRow(body,names[i],trafficCells[i],i==3);
        ui.gap(body,10);ui.divider(body);ui.gap(body,10);
        String[] titles={L10n.tr("帧率"),L10n.tr("分辨率"),L10n.tr("画面延时"),L10n.tr("连接延时（RTT）"),L10n.tr("连接方式"),L10n.tr("本端地址"),L10n.tr("对端地址"),L10n.tr("媒体加密"),L10n.tr("被控端编码器"),L10n.tr("控制端解码器")};networkDetails=new TextView[titles.length];
        for(int i=0;i<titles.length;i++){LinearLayout row=ui.row();
            boolean longValue=i>=LOCAL_ENDPOINT && i!=ENCRYPTION;
            TextView title=ui.text(titles[i],12,false);title.setTextColor(SECONDARY);row.addView(title,longValue?new LinearLayout.LayoutParams(-2,-2):new LinearLayout.LayoutParams(0,-2,1));
            if(i==ENCRYPTION){encryptionLock=ui.icon("lock",GREEN);encryptionOpen=ui.icon("unlock",SECONDARY);for(View icon:new View[]{encryptionLock,encryptionOpen}){LinearLayout.LayoutParams p=ui.size(14,14);p.rightMargin=ui.dp(4);row.addView(icon,p);}}
            TextView value=ui.text("—",12,false);value.setFontFeatureSettings("tnum");
            if(longValue){
                value.setGravity(Gravity.END);
                if(i==LOCAL_ENDPOINT || i==REMOTE_ENDPOINT){
                    value.setTextDirection(TEXT_DIRECTION_LTR);
                }else{
                    value.setSingleLine();value.setEllipsize(android.text.TextUtils.TruncateAt.MARQUEE);value.setMarqueeRepeatLimit(-1);value.setSelected(true);
                }
                LinearLayout.LayoutParams p=new LinearLayout.LayoutParams(0,-2,1);p.leftMargin=ui.dp(8);row.addView(value,p);
            }else row.addView(value);
            networkDetails[i]=value;
            LinearLayout.LayoutParams layout=new LinearLayout.LayoutParams(-1,-2);
            if(i>0)layout.topMargin=ui.dp(7);
            body.addView(row,layout);
        }
        renderNetwork();
    }
    private LinearLayout trafficRow(LinearLayout body,String title,TextView[] cells,boolean total){
        LinearLayout row=ui.row();row.setPadding(ui.dp(4),ui.dp(5),ui.dp(4),ui.dp(5));body.addView(row);if(total)row.setBackground(ui.background(0x122E7ADB,5));
        TextView label=ui.text(title,11,total);row.addView(label,ui.size(28,-2));
        for(int i=0;i<3;i++){TextView cell=ui.text("—",11,total);cell.setGravity(Gravity.END);cell.setSingleLine();cell.setFontFeatureSettings("tnum");cell.setAutoSizeTextTypeUniformWithConfiguration(8,11,1,android.util.TypedValue.COMPLEX_UNIT_SP);
            LinearLayout.LayoutParams p=i==2?ui.size(46,16):new LinearLayout.LayoutParams(0,ui.dp(16),1);p.leftMargin=ui.dp(4);row.addView(cell,p);cells[i]=cell;}
        return row;
    }
    private void renderNetwork(){
        if(trafficCells==null)return;
        String[] names={L10n.tr("视频"),L10n.tr("音频"),L10n.tr("数据"),L10n.tr("合计")};
        for(int i=0;i<4;i++){
            RemoteNetworkStatistics.Traffic traffic=network.report==null?null:network.report.traffic[i];
            String in=RemoteNetworkStatistics.bitrate(traffic==null?-1:traffic.inbound),out=RemoteNetworkStatistics.bitrate(traffic==null?-1:traffic.outbound),loss=RemoteNetworkStatistics.loss(traffic==null?Double.NaN:traffic.loss);
            trafficCells[i][0].setText(in);trafficCells[i][1].setText(out);trafficCells[i][2].setText(loss);trafficRows[i].setContentDescription(L10n.format("{0}，接收 {1}，发送 {2}，丢包率 {3}",names[i],in,out,loss));
        }
        String[] values={network.fps+" FPS",network.resolution(),RemoteNetworkStatistics.latency(network.latency),
                RemoteNetworkStatistics.latency(network.rtt),network.mode(),network.localEndpoint(),
                network.remoteEndpoint(),network.report==null?"—":network.report.srtp?L10n.tr("SRTP 已启用"):L10n.tr("未启用"),
                network.remoteEncoder.isEmpty()?"—":network.remoteEncoder,network.localDecoder.isEmpty()?"—":network.localDecoder};
        // Reassigning identical text every statistics tick restarts the marquee.
        for(int i=0;i<values.length;i++)if(!android.text.TextUtils.equals(networkDetails[i].getText(),values[i]))networkDetails[i].setText(values[i]);
        networkDetails[ENCRYPTION].setTextColor(network.report!=null&&network.report.srtp?GREEN:SECONDARY);
        encryptionLock.setVisibility(network.report!=null&&network.report.srtp?VISIBLE:GONE);encryptionOpen.setVisibility(network.report!=null&&!network.report.srtp?VISIBLE:GONE);
    }
    private int panelWidth(int width) {
        int reserved=dockLandscape&&!compact?DOCK_WIDTH_DP:0;
        return Math.max(1,Math.min(width-ui.dp(reserved),ui.dp(304)));
    }
    private int panelHeight(int height){
        // First measure every row at its natural height, then cap only to the
        // safe viewport. The weighted ScrollView takes any remaining space.
        LinearLayout.LayoutParams scrollParams=(LinearLayout.LayoutParams)menuScroll.getLayoutParams();
        scrollParams.height=LayoutParams.WRAP_CONTENT;scrollParams.weight=0;
        menu.measure(MeasureSpec.makeMeasureSpec(panelWidth(getMeasuredWidth()),MeasureSpec.EXACTLY),
                     MeasureSpec.makeMeasureSpec(0,MeasureSpec.UNSPECIFIED));
        int contentHeight=menu.getMeasuredHeight();
        scrollParams.height=0;scrollParams.weight=1;
        menu.forceLayout();menuScroll.forceLayout();
        int reserved = (dockLandscape || compact) ? 12 : DOCK_HEIGHT_DP + 12;
        return Math.max(1,height-ui.dp(dockLandscape||compact?0:DOCK_HEIGHT_DP));
    }
    private void positionMenu() {
        if (menu == null) return;
        int rail=dockLandscape&&!compact?ui.dp(DOCK_WIDTH_DP):0;
        int x=orbDockedLeft?rail:getWidth()-rail-menu.getWidth();
        menu.setX(Math.max(0,x));menu.setY(0);
    }

    private void layoutDock() {
        if (compact) return;
        if (dockLandscape) {
            int width = dock.getMeasuredWidth();
            int x = orbDockedLeft ? 0 : getWidth() - width;
            dock.layout(x, 0, x + width, getHeight());
        } else {
            int height = dock.getMeasuredHeight();
            dock.layout(0, getHeight() - height, getWidth(), getHeight());
        }
    }

    private void layoutOrb() {
        int width = orb.getMeasuredWidth(), height = orb.getMeasuredHeight();
        int maxX = Math.max(0, getWidth() - width);
        int rail = dockLandscape && !compact ? ui.dp(DOCK_WIDTH_DP) : 0;
        int left = orbDragging ? Math.round(bound(orbDragX, 0, maxX))
                : orbDockedLeft ? rail : maxX - rail;
        int available = getHeight() - (!dockLandscape && !compact ? ui.dp(DOCK_HEIGHT_DP) : 0);
        float desired = orbY < 0 ? (available - height) / 2f : orbY;
        int top = Math.round(bound(desired, ui.dp(4), available - height - ui.dp(4)));
        orb.layout(Math.max(0, left), top, Math.max(0, left) + width, top + height);
    }

    private void setOrbIdle(boolean idle) {
        if (orbIdle == idle) return;
        orbIdle = idle;
        float sideOffset = idle && compact ? orb.getWidth() * (orbDockedLeft ? -.30f : .30f) : 0;
        orb.animate().translationX(sideOffset)
                .alpha(idle ? 0.72f : 1f).setDuration(160)
                .setInterpolator(new android.view.animation.DecelerateInterpolator()).start();
    }
    private void updateOrbIdleTimer() {
        removeCallbacks(hideIdleOrb);
        if (isAttachedToWindow() && hasWindowFocus() && !pictureInPicture &&
                menu == null && !orbPressed && !orbHovered) {
            if (!orbIdle) postDelayed(hideIdleOrb, 3000);
        } else {
            setOrbIdle(false);
        }
    }
    private void finishOrbTouch() {
        if (orbDragging) {
            orbDockedLeft = orb.getLeft() + orb.getWidth() / 2f < getWidth() / 2f;
            orbDragging = false;
            layoutDock();
            layoutOrb();
            positionMouse();
            positionPrivacyNotice();
        }
        orbPressed = false;
        updateOrbIdleTimer();
    }
    boolean closeKeyboard(){return keyboard.close();}
    void resetKeyboardContext(){keyboard.resetContext();}
    void keyboardInsets(int height,boolean visible,int navigation){keyboard.updateInsets(height,visible,navigation);}
    private void toggleKeyboard(){cancelMouseInput();keyboard.bringToFront();keyboard.toggle();}
    @android.annotation.SuppressLint("ClickableViewAccessibility") // Tap dispatches performClick; dragging is an additional action.
    private void dragToolbarHandle(View handle,Runnable tap){
        if (tap != null) handle.setOnClickListener(v -> tap.run());
        handle.setOnTouchListener(new View.OnTouchListener() {
            float startX, startY, originX, originY;
            boolean moved;
            int pointer = -1;

            @Override public boolean onTouch(View v, MotionEvent event) {
                switch (event.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        cancelMouseInput();
                        orbPressed = true;
                        updateOrbIdleTimer();
                        originX = orb.getLeft(); originY = orb.getTop();
                        pointer = event.getPointerId(0);
                        startX = event.getRawX(); startY = event.getRawY();
                        moved = false;
                        break;
                    case MotionEvent.ACTION_MOVE:
                        if (event.getPointerId(0) != pointer) break;
                        float dx = event.getRawX() - startX, dy = event.getRawY() - startY;
                        if (!moved && Math.hypot(dx, dy) <= ui.dp(4)) break;
                        moved = true;
                        orbDragging = true;
                        orbDragX = originX + dx;
                        orbY = bound(originY + dy, ui.dp(4), getHeight() - orb.getHeight() - ui.dp(4));
                        if (menu != null) closeMenu();
                        layoutOrb();
                        positionPrivacyNotice();
                        break;
                    case MotionEvent.ACTION_POINTER_UP:
                    case MotionEvent.ACTION_UP:
                        if (event.getPointerId(event.getActionIndex()) == pointer) {
                            if (!moved && tap != null) v.performClick();
                            finishOrbTouch();
                            pointer = -1;
                        }
                        break;
                    case MotionEvent.ACTION_CANCEL:
                        finishOrbTouch();
                        pointer = -1;
                        break;
                }
                return true;
            }
        });
    }
    void constrainPanels(){
        cancelMouseInput();
        layoutOrb();
        if(menu!=null||keyboard.isOpen())requestLayout();
        positionMouse();
    }
    @Override protected void onMeasure(int widthSpec,int heightSpec){
        boolean landscape = MeasureSpec.getSize(widthSpec) > MeasureSpec.getSize(heightSpec);
        if (dockLandscape != landscape || dock.getOrientation() != (landscape ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL)) {
            dockLandscape = landscape;
            dock.setOrientation(landscape ? LinearLayout.VERTICAL : LinearLayout.HORIZONTAL);
            for (int i = 0; i < dock.getChildCount(); i++)
                dock.getChildAt(i).setLayoutParams(new LinearLayout.LayoutParams(
                        landscape ? -1 : 0, landscape ? 0 : -1, 1));
        }
        LayoutParams dockParams = (LayoutParams) dock.getLayoutParams();
        dockParams.width = landscape ? ui.dp(DOCK_WIDTH_DP) : -1;
        dockParams.height = landscape ? -1 : ui.dp(DOCK_HEIGHT_DP);
        super.onMeasure(widthSpec,heightSpec);
        boolean resized=false;
        if(menu!=null){
            // Use this traversal's viewport, including rotation/inset changes, before drawing.
            ViewGroup.LayoutParams p=menu.getLayoutParams();int width=panelWidth(getMeasuredWidth()),height=panelHeight(getMeasuredHeight());
            // panelHeight performed an unconstrained measurement; always
            // measure again with the final cap, even when it did not change.
            p.width=width;p.height=height;resized=true;
        }
        if(keyboard.isOpen()){
            LayoutParams p=(LayoutParams)keyboard.getLayoutParams();
            int height=keyboard.preferredHeight(),inset=keyboard.bottomInset();
            if(p.height!=height||p.bottomMargin!=inset){p.height=height;p.bottomMargin=inset;resized=true;}
        }
        if(resized)super.onMeasure(widthSpec,heightSpec);
    }
    @Override protected void onLayout(boolean changed,int left,int top,int right,int bottom){
        super.onLayout(changed,left,top,right,bottom);
        keyboardInsetChanged.accept(keyboard.isOpen() ? getHeight() - keyboard.getTop() : 0);
        layoutDock();
        layoutOrb();
        // New/rebuilt menus have real dimensions now; position them in the same frame.
        positionMenu();
        positionMouse();
        positionPrivacyNotice();
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) { orbHovered = false; finishOrbTouch(); }
        else updateOrbIdleTimer();
    }
    @Override protected void onAttachedToWindow(){super.onAttachedToWindow();scheduleDockHide();if(android.os.Build.VERSION.SDK_INT<30)getViewTreeObserver().addOnGlobalLayoutListener(legacyKeyboardLayout);updateOrbIdleTimer();}
    @Override protected void onDetachedFromWindow(){removeCallbacks(hideDock);removeCallbacks(hideIdleOrb);getViewTreeObserver().removeOnGlobalLayoutListener(legacyKeyboardLayout);cancelMouseInput();super.onDetachedFromWindow();}
    @Override protected void onSizeChanged(int width,int height,int oldWidth,int oldHeight){super.onSizeChanged(width,height,oldWidth,oldHeight);post(this::constrainPanels);}
    private static float bound(float value,float min,float max){return Math.max(min,Math.min(value,Math.max(min,max)));}
}
