package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Bitmap;
import android.graphics.Rect;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.PixelCopy;
import android.view.GestureDetector;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;

@android.annotation.SuppressLint("ViewConstructor") // Constructed only with a live session, never from XML.
final class RemoteVideoView extends FrameLayout implements SurfaceHolder.Callback {
    private final SurfaceView video;
    private int preferredFrameRate;
    private final Cursor cursor;
    private final NativeSession session;
    final RemoteMouseInput mouseInput;
    private final RemoteMouseInput.CapturedMotion capturedDelta;
    java.util.function.IntConsumer videoBottomChanged;
    Runnable remoteFocusChanged;

    private final GestureDetector gestures;
    private final int dragSlop;
    private final float pinchSlop;
    private final RemoteViewport viewport = new RemoteViewport();
    private final RemoteViewport pictureInPictureViewport = new RemoteViewport();
    private boolean pictureInPicture;
    private int frameWidth = 16, frameHeight = 9;
    private float x = .5f, y = .5f, scrollY;
    private boolean touching, dragging, twoFinger, relative, pinching, viewportPanActive;
    private boolean focusLost;
    private final Runnable cursorUpdate = this::updateCursor;
    private float lastX,lastY,twoFingerX,twoFingerY;
    private float pinchSpan;
    private long touchRevision;
    private boolean suppressPointerGesture;
    private static final int NO_MOUSE = Integer.MIN_VALUE;
    private int hardwareDragDevice = NO_MOUSE, captureDevice = NO_MOUSE;
    java.util.function.Consumer<Boolean> captureChanged;
    private final Runnable captureTimeout = this::captureTimedOut;
    private enum TrackpadPress { NONE, PENDING, DRAGGING }
    private TrackpadPress trackpadPress = TrackpadPress.NONE;
    private float trackpadDownX, trackpadDownY;
    private float hardwareX = Float.NaN, hardwareY = Float.NaN;
    private int buttonsMissingFromState;
    private float wheelX, wheelY;
    private boolean gameMode, nativeTouch;
    private final java.util.Set<Integer> contacts = new java.util.HashSet<>();

    boolean nativeTouchEnabled() { return nativeTouch; }
    void setNativeTouch(boolean enabled) {
        releaseMouse();
        nativeTouch = enabled && session.supportsNativeTouch();
    }
    private void cancelContacts() {
        if (contacts.isEmpty()) return;
        contacts.clear();
        session.touch(new float[0]);
    }
    private void nativeTouch(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL) { cancelContacts(); return; }
        float[] frame = new float[4 * Math.min(event.getPointerCount(), 10)];
        int size = 0;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (event.getToolType(i) != MotionEvent.TOOL_TYPE_FINGER) continue;
            int id = event.getPointerId(i);
            float px = event.getX(i), py = event.getY(i);
            int phase = 1;
            if (action != MotionEvent.ACTION_MOVE) {
                if (i != event.getActionIndex()) continue;
                if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_POINTER_DOWN) {
                    if (!viewport.contains(px, py) || contacts.size() >= 10 || !contacts.add(id)) continue;
                    if (contacts.size() == 1 && remoteFocusChanged != null) remoteFocusChanged.run();
                    phase = 0;
                } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_POINTER_UP) {
                    phase = 2;
                } else continue;
            }
            if (!contacts.contains(id)) continue;
            frame[size++] = id;
            frame[size++] = phase;
            frame[size++] = viewport.normalizedX(px);
            frame[size++] = viewport.normalizedY(py);
            if (phase == 2) contacts.remove(id);
        }
        if (size > 0) session.touch(size == frame.length ? frame : java.util.Arrays.copyOf(frame, size));
        if (contacts.isEmpty()) finishPointerGesture();
    }
    RemoteCursor.Mode mouseMode() { return session.remoteCursor.mode; }
    private boolean gameMouse() { return mouseMode() == RemoteCursor.Mode.GAME; }
    void setMouseMode(RemoteCursor.Mode mode) {
        releaseMouse();
        session.remoteCursor.mode = mode;
        refreshCursorVisibility();
    }
    private void fallbackToLocal() {
        releaseMouse();
        session.remoteCursor.mode = RemoteCursor.Mode.LOCAL;
        updateCursor();
        android.widget.Toast.makeText(getContext(), L10n.tr("已切换到主控鼠标"), android.widget.Toast.LENGTH_SHORT).show();
    }
    void refreshCursorVisibility() {
        if (gameMouse() && (!session.supportsRelativeMouse() || session.viewOnly())) fallbackToLocal();
        cursor.setVisibility(pictureInPicture ? GONE : VISIBLE);
        updateCursor();
    }
    void setGameMode(boolean active) {
        releaseMouse();
        gameMode = active;
        refreshCursorVisibility();
    }
    void setRelative(boolean value) { releaseMouse(); relative=value; }
    void setPictureInPicture(boolean value) {
        if(pictureInPicture==value)return;
        releaseMouse();pictureInPicture=value;refreshCursorVisibility();fit();
    }
    Rect pictureInPictureBounds() {
        Rect bounds=new Rect();video.getGlobalVisibleRect(bounds);return bounds;
    }
    boolean unlockMouse() {
        if (captureDevice == NO_MOUSE) return false;
        releaseMouse();
        return true;
    }
    void releaseMouse() {
        boolean captured = captureDevice != NO_MOUSE;
        captureDevice = NO_MOUSE;
        removeCallbacks(captureTimeout);
        if (captured) {
            if (cursor.hasPointerCapture()) cursor.releasePointerCapture();
            if (captureChanged != null) captureChanged.accept(false);
        }
        clearHardwarePress();
        hardwareX = hardwareY = Float.NaN;
        capturedDelta.reset();
        wheelX = wheelY = 0;
        cancelContacts();
        mouseInput.releaseAll();
        if (gameMouse() && !gameMode) session.gameInput(0, 0, 0, 0);
        touching = dragging = twoFinger = false;
        suppressPointerGesture = true;
        updateCursor();
    }
    private boolean suppressPointerGesture() {
        return suppressPointerGesture || mouseInput.hasVirtualButton() || touchRevision != mouseInput.revision();
    }
    RemoteVideoView(Context context, NativeSession session) {
        super(context); this.session = session;
        mouseInput = new RemoteMouseInput(this::sendMouse);
        capturedDelta = new RemoteMouseInput.CapturedMotion((dx,dy) -> session.pointerRelative(0, dx, dy, 0));
        mouseInput.relativeMotion = this::moveRelative;
        mouseInput.beforeStationaryInput = this::aimAtHost;
        setBackgroundColor(Color.BLACK);
        video = new SurfaceView(context); video.getHolder().addCallback(this);
        addView(video, new LayoutParams(1, 1, android.view.Gravity.CENTER));
        cursor = new Cursor(context);
        // Keep input in container coordinates so transforms never move its hit area.
        addView(cursor, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));
        gestures = new GestureDetector(context, new GestureDetector.SimpleOnGestureListener() {
            @Override public boolean onDown(MotionEvent e) { return point(e); }
            @Override public boolean onSingleTapUp(MotionEvent e) {
                if (!twoFinger && !suppressPointerGesture() && point(e)) cursor.performClick(); return true;
            }
            @Override public void onLongPress(MotionEvent e) { if (!twoFinger && !dragging && !suppressPointerGesture() && point(e)) click(3, 4); }
            @Override public boolean onScroll(MotionEvent first, MotionEvent current, float dx, float dy) {
                if (twoFinger) return true;
                if (!usesRelativeMotion(current) && !dragging && !suppressPointerGesture()) {
                    if (!point(first)) return true;
                    mouseInput.gestureLeft(true); dragging = true;
                }
                point(current);
                return true;
            }
        });
        // Let the remote desktop detect double-clicks; the default listener consumes the second tap.
        gestures.setOnDoubleTapListener(null);
        // Detect a change in finger spacing even when the fingers start close together.
        dragSlop = ViewConfiguration.get(context).getScaledTouchSlop();
        pinchSlop = dragSlop * .5f;
        cursor.setOnGenericMotionListener((v, event) -> {
            if (pictureInPicture || focusLost || session.viewOnly() || session.isClosed()) return false;
            if (isMouse(event)) return hardwareMouse(event);
            if (!point(event)) return true;
            if (event.getActionMasked() == MotionEvent.ACTION_SCROLL) {
                float delta = event.getAxisValue(MotionEvent.AXIS_VSCROLL);
                if (delta != 0) mouseInput.scroll(delta > 0 ? 1 : -1);
            }
            return true;
        });
        setContentDescription(L10n.tr("远程桌面：轻触点击，拖动移动，长按右键，双指捏合缩放，放大后双指拖动画面，原始比例下双指上下滑动滚动"));
    }
    void videoSize(int width, int height) {
        if (width <= 0 || height <= 0) return;
        frameWidth = width; frameHeight = height; fit();
    }
    void cursorChanged(int display) {
        session.remoteCursor.selectDisplay(display);
        updateCursor();
    }
    private boolean pointerBusy() {
        return touching || dragging || twoFinger || !contacts.isEmpty() || mouseInput.hasButton() || trackpadPress != TrackpadPress.NONE;
    }
    private void finishPointerGesture() {
        touching = dragging = twoFinger = false;
        session.remoteCursor.noteInput(SystemClock.elapsedRealtime(), false);
        updateCursor();
    }
    // Start a new gesture at the displayed hotspot. Subsequent samples can
    // move the overlay but must not change the origin of an active drag.
    private void aimAtHost() {
        RemoteCursor state = session.remoteCursor;
        if (gameMouse() || pointerBusy() || !state.useHostPosition(SystemClock.elapsedRealtime(), false)) return;
        x = state.x; y = state.y;
        mouseInput.remotePosition(x, y);
    }
    private void updateCursor() {
        removeCallbacks(cursorUpdate);
        RemoteCursor state = session.remoteCursor;
        long now = SystemClock.elapsedRealtime();
        if (focusLost || pictureInPicture || session.isClosed()) state.invalidate();
        // Only idle smart feedback may rebase the next touchpad movement. A host
        // cursor is drawn independently, even while the user is dragging.
        if (state.mode == RemoteCursor.Mode.SMART && state.useHostPosition(now, pointerBusy())) {
            x = state.x; y = state.y;
            mouseInput.remotePosition(x, y);
        }
        cursor.invalidate();
        long delay = state.nextUpdate(now);
        if (delay > 0 && isAttachedToWindow()) postDelayed(cursorUpdate, delay);
    }
    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        focusLost = !focused;
        if (!focused) releaseMouse(); else updateCursor();
    }
    void setFixedPicture(boolean fixed){viewport.setFixedPicture(fixed);applyViewport();}
    void resetViewport() { session.remoteCursor.invalidate(); releaseMouse(); viewport.reset(); applyViewport(); }
    void setKeyboardInset(int inset) {
        if (viewport.setKeyboardInset(inset)) applyViewport();
    }
    static Rect previewCrop(int width,int height){
        int w=width,h=height;
        if((long)width*RemotePreviewStore.HEIGHT>(long)height*RemotePreviewStore.WIDTH)w=Math.max(1,height*RemotePreviewStore.WIDTH/RemotePreviewStore.HEIGHT);
        else h=Math.max(1,width*RemotePreviewStore.HEIGHT/RemotePreviewStore.WIDTH);
        return new Rect((width-w)/2,(height-h)/2,(width+w)/2,(height+h)/2);
    }
    void capturePreview(java.util.function.Consumer<Bitmap> completion){
        // Copy only the decoded-video Surface, excluding cursor, controls, keyboard and black margins.
        if(!isAttachedToWindow()||!video.getHolder().getSurface().isValid()){completion.accept(null);return;}
        Bitmap image=Bitmap.createBitmap(RemotePreviewStore.WIDTH,RemotePreviewStore.HEIGHT,Bitmap.Config.ARGB_8888);
        try{
            PixelCopy.request(video.getHolder().getSurface(),previewCrop(frameWidth,frameHeight),image,result->{
                if(result==PixelCopy.SUCCESS)completion.accept(image);else{image.recycle();completion.accept(null);}
            },new Handler(Looper.getMainLooper()));
        }catch(IllegalArgumentException error){image.recycle();completion.accept(null);}
    }
    private void fit() {
        if (getWidth() == 0 || getHeight() == 0) return;
        RemoteViewport active=pictureInPicture?pictureInPictureViewport:viewport;
        active.fit(getWidth(), getHeight(), frameWidth, frameHeight);
        video.setLayoutParams(new LayoutParams(active.baseWidth(),active.baseHeight(),android.view.Gravity.CENTER));
        applyViewport();
    }
    private void applyViewport() {
        // Transform the existing Surface without enlarging its decoder buffers.
        RemoteViewport active=pictureInPicture?pictureInPictureViewport:viewport;
        video.setScaleX(active.scale()); video.setScaleY(active.scale());
        video.setTranslationX(active.offsetX()); video.setTranslationY(active.offsetY());
        mouseInput.viewportWidth = active.width(); mouseInput.viewportHeight = active.height();
        if (videoBottomChanged != null) videoBottomChanged.accept(Math.round(active.top() + active.height()));
        cursor.invalidate();
    }
    private void sendMouse(float x, float y, int flag, int wheel) {
        session.remoteCursor.noteInput(SystemClock.elapsedRealtime(), flag == 0 && (this.x != x || this.y != y));
        this.x = x; this.y = y;
        if((flag==1||flag==3||flag==5)&&remoteFocusChanged!=null)remoteFocusChanged.run();
        if (gameMouse()) {
            if (flag != 0) session.pointerRelative(flag, 0, 0, wheel);
        } else session.pointer(x,y,flag,wheel);
        updateCursor();
    }
    @Override protected void onSizeChanged(int w,int h,int oldw,int oldh) {
        cancelContacts();
        post(this::fit);
    }
    private void moveRelative(float dx, float dy) {
        if (pictureInPicture || viewport.width() <= 0 || viewport.height() <= 0) return;
        if (!Float.isFinite(dx) || !Float.isFinite(dy) || (dx == 0 && dy == 0)) return;
        if (gameMouse()) {
            float density = getResources().getDisplayMetrics().density;
            GamePadView.look(session, dx / density, dy / density);
            return;
        }
        float nextX = Math.max(0, Math.min(1, x + dx / viewport.width()));
        float nextY = Math.max(0, Math.min(1, y + dy / viewport.height()));
        viewport.panForPointer(nextX, nextY, y, dy, 18 * getResources().getDisplayMetrics().density);
        applyViewport();
        mouseInput.move(nextX, nextY);
    }
    private boolean usesRelativeMotion(MotionEvent event) {
        return (relative || gameMouse()) && !isMouse(event);
    }
    private boolean point(MotionEvent e) {
        if (gameMode) return false;
        boolean hardware = isMouse(e);
        boolean touchpad = usesRelativeMotion(e) || (!hardware && mouseInput.hasVirtualButton());
        float px=e.getX(),py=e.getY();
        if (!touchpad && !viewport.contains(px,py)) return false;
        if(touchpad){
            if(e.getActionMasked()==MotionEvent.ACTION_MOVE){
                moveRelative(px-lastX,py-lastY);
                lastX=px;lastY=py;
                return true;
            }
        }else{
            int action = e.getActionMasked();
            if ((action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE) &&
                    (px != lastX || py != lastY) &&
                    viewport.panForAbsolutePointer(px, py, 18 * getResources().getDisplayMetrics().density)) {
                applyViewport();
            }
        }
        lastX=px;lastY=py;
        if (!gameMouse()) mouseInput.move(touchpad ? x : viewport.normalizedX(px), touchpad ? y : viewport.normalizedY(py));
        return true;
    }
    private void click(int down, int up) { mouseInput.click(down,up); }
    static boolean isMouse(MotionEvent event) {
        return event.getToolType(0) == MotionEvent.TOOL_TYPE_MOUSE ||
            event.isFromSource(InputDevice.SOURCE_MOUSE) || event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE);
    }

    void inputDeviceRemoved(int id) {
        if (captureDevice == id) releaseMouse();
        else if (hardwareDragDevice == id) {
            mouseInput.hardwareButtons(0);
            clearHardwarePress();
        }
    }

    private void clearHardwarePress() {
        hardwareDragDevice = NO_MOUSE;
        trackpadPress = TrackpadPress.NONE;
        buttonsMissingFromState = 0;
    }

    private boolean canCapture() {
        return gameMouse() && session.supportsRelativeMouse() && !session.viewOnly() && !session.isClosed()
                && !pictureInPicture && hasWindowFocus() && cursor.isShown();
    }
    private void captureTimedOut() {
        if (captureDevice != NO_MOUSE && !cursor.hasPointerCapture()) fallbackToLocal();
    }
    private void requestCapture(int device) {
        if (captureDevice != NO_MOUSE || !canCapture()) return;
        cursor.setFocusableInTouchMode(true);
        if (!cursor.requestFocus()) { fallbackToLocal(); return; }
        captureDevice = device;
        try {
            cursor.requestPointerCapture();
            postDelayed(captureTimeout, 1000);
        } catch (IllegalStateException | SecurityException error) {
            fallbackToLocal();
        }
    }
    private void capturedMouse(MotionEvent event) {
        if (captureDevice == NO_MOUSE || !cursor.hasPointerCapture()) return;
        if (!canCapture() || event.getActionMasked() == MotionEvent.ACTION_CANCEL) { releaseMouse(); return; }
        if (captureDevice != event.getDeviceId()) return;
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_SCROLL) hardwareScroll(event);
        else if (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE) {
            capturedMotion(event, capturedDelta);
        } else if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS ||
                action == MotionEvent.ACTION_BUTTON_RELEASE || action == MotionEvent.ACTION_UP) {
            updateButtons(event);
        }
    }
    static void capturedMotion(MotionEvent event, RemoteMouseInput.RelativeMotion send) {
        // Captured mice report deltas in X/Y. Trackpads can retain absolute X/Y
        // and expose displacement only through AXIS_RELATIVE_X/Y.
        for (int i = 0; i <= event.getHistorySize(); i++) {
            boolean current = i == event.getHistorySize();
            float dx = current ? event.getAxisValue(MotionEvent.AXIS_RELATIVE_X) : event.getHistoricalAxisValue(MotionEvent.AXIS_RELATIVE_X, i);
            float dy = current ? event.getAxisValue(MotionEvent.AXIS_RELATIVE_Y) : event.getHistoricalAxisValue(MotionEvent.AXIS_RELATIVE_Y, i);
            if (dx == 0 && dy == 0 && event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) {
                dx = current ? event.getX() : event.getHistoricalX(i);
                dy = current ? event.getY() : event.getHistoricalY(i);
            }
            if (Float.isFinite(dx) && Float.isFinite(dy) && (dx != 0 || dy != 0)) send.move(dx,dy);
        }
    }
    private void hardwareScroll(MotionEvent event) {
        wheelX += event.getAxisValue(MotionEvent.AXIS_HSCROLL);
        wheelY += event.getAxisValue(MotionEvent.AXIS_VSCROLL);
        int dx = (int) wheelX, dy = (int) wheelY;
        mouseInput.hardwareScroll(dx, dy);
        wheelX -= dx;
        wheelY -= dy;
    }
    private void updateButtons(MotionEvent event) {
        int action = event.getActionMasked();
        int buttons = event.getButtonState();
        if (action == MotionEvent.ACTION_UP) {
            buttons = buttonsMissingFromState = 0;
        } else if (action == MotionEvent.ACTION_BUTTON_PRESS) {
            buttonsMissingFromState |= event.getActionButton() & ~buttons;
        } else if (action == MotionEvent.ACTION_BUTTON_RELEASE) {
            buttonsMissingFromState &= ~event.getActionButton();
            buttons &= ~event.getActionButton();
        }
        buttons |= buttonsMissingFromState;
        buttons &= MotionEvent.BUTTON_PRIMARY | MotionEvent.BUTTON_SECONDARY | MotionEvent.BUTTON_TERTIARY;
        mouseInput.hardwareButtons(buttons);
        if (buttons == 0) clearHardwarePress();
    }
    private boolean hardwareMouse(MotionEvent event) {
        if (!hasWindowFocus()) return false;
        int action = event.getActionMasked();
        int device = event.getDeviceId();
        if (gameMouse()) {
            // Consume the activation click locally so locking never fires a game action.
            if ((action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS) &&
                    viewport.contains(event.getX(),event.getY())) requestCapture(device);
            return true;
        }
        if (gameMode || event.isFromSource(InputDevice.SOURCE_MOUSE_RELATIVE)) return false;
        return absoluteMouse(event);
    }
    boolean absoluteMouse(MotionEvent event) {
        int action = event.getActionMasked(), device = event.getDeviceId();
        if (action == MotionEvent.ACTION_CANCEL || action == MotionEvent.ACTION_UP) {
            if (hardwareDragDevice == device) {
                if (action == MotionEvent.ACTION_UP && trackpadPress == TrackpadPress.PENDING)
                    mouseInput.hardwareButtons(MotionEvent.BUTTON_PRIMARY);
                mouseInput.hardwareButtons(0);
                clearHardwarePress();
            }
            return true;
        }
        if (action == MotionEvent.ACTION_MOVE && hardwareDragDevice == device &&
                trackpadPress != TrackpadPress.NONE && event.getButtonState() == 0) {
            if (trackpadPress == TrackpadPress.PENDING) {
                if (Math.hypot(event.getX() - trackpadDownX, event.getY() - trackpadDownY) <= dragSlop) return true;
                mouseInput.hardwareButtons(MotionEvent.BUTTON_PRIMARY);
                trackpadPress = TrackpadPress.DRAGGING;
            }
            hardwareX = event.getX(); hardwareY = event.getY();
            point(event);
            return true;
        }
        // Android delivers DOWN, BUTTON_PRESS, BUTTON_RELEASE and UP for one
        // click. Never re-read the system coordinate on the trailing edges.
        boolean inside = viewport.contains(event.getX(),event.getY());
        boolean motion = action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_HOVER_MOVE;
        boolean start = action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS ||
                action == MotionEvent.ACTION_SCROLL;
        boolean moved = event.getX() != hardwareX || event.getY() != hardwareY;
        if (inside && motion && moved) {
            point(event);
        } else if (inside && start && !pointerBusy()) {
            if (session.remoteCursor.useHostPosition(SystemClock.elapsedRealtime(), false)) aimAtHost();
            else if (moved || mouseMode() == RemoteCursor.Mode.LOCAL) point(event);
        }
        if (inside && (motion || start)) { hardwareX = event.getX(); hardwareY = event.getY(); }
        if (action == MotionEvent.ACTION_SCROLL && inside) {
            hardwareScroll(event);
        } else if (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS ||
                   action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_BUTTON_RELEASE) {
            if (inside && (action == MotionEvent.ACTION_DOWN || action == MotionEvent.ACTION_BUTTON_PRESS)) {
                if (hardwareDragDevice != device) {
                    mouseInput.hardwareButtons(0);
                    clearHardwarePress();
                }
                hardwareDragDevice = device;
                // A buttonless DOWN can precede either a tap or an explicit secondary press.
                if (action == MotionEvent.ACTION_DOWN && event.getButtonState() == 0) {
                    trackpadDownX = event.getX();
                    trackpadDownY = event.getY();
                    trackpadPress = TrackpadPress.PENDING;
                    return true;
                }
            }
            if (hardwareDragDevice == device) {
                trackpadPress = TrackpadPress.NONE;
                updateButtons(event);
            }
        }
        return true;
    }
    private boolean touch(MotionEvent e) {
        if (pictureInPicture || focusLost || session.isClosed()) return false;
        if (isMouse(e)) return !session.viewOnly() && hardwareMouse(e);
        if (gameMode) return false;
        // Local two-finger zoom and pan remain available to viewers.
        if (!session.viewOnly() && !gameMouse() && nativeTouchEnabled() && session.supportsNativeTouch()
                && e.getToolType(0) == MotionEvent.TOOL_TYPE_FINGER) {
            nativeTouch(e);
            if (e.getActionMasked() == MotionEvent.ACTION_CANCEL) finishPointerGesture();
            return true;
        }
        int action = e.getActionMasked();
        // A cancelled drag cannot resume on a different display or input route.
        if (!touching && action != MotionEvent.ACTION_DOWN) return true;
        if (action == MotionEvent.ACTION_DOWN) {
            if (relative && !session.viewOnly()) aimAtHost();
            touching = true;
            twoFinger = pinching = viewportPanActive = false;
            touchRevision = mouseInput.revision();
            suppressPointerGesture = mouseInput.hasVirtualButton();
        }
        if (action == MotionEvent.ACTION_POINTER_DOWN) {
            if (dragging) { mouseInput.gestureLeft(false); dragging = false; }
            twoFinger = true;
            MotionEvent cancel = MotionEvent.obtain(e); cancel.setAction(MotionEvent.ACTION_CANCEL);
            gestures.onTouchEvent(cancel); cancel.recycle();
        }
        if (twoFinger && e.getPointerCount() >= 2 && (action == MotionEvent.ACTION_MOVE ||
                action == MotionEvent.ACTION_POINTER_DOWN || action == MotionEvent.ACTION_POINTER_UP)) {
            updateTwoFingers(e);
        } else if (!twoFinger && !session.viewOnly()) {
            gestures.onTouchEvent(e);
        }
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            if (dragging) mouseInput.gestureLeft(false);
            finishPointerGesture();
            viewport.finishGesture(); applyViewport();
            viewportPanActive = false;
        }
        return true;
    }
    private void updateTwoFingers(MotionEvent event) {
        int action = event.getActionMasked();
        int lifted = action == MotionEvent.ACTION_POINTER_UP ? event.getActionIndex() : -1;
        int count = event.getPointerCount() - (lifted >= 0 ? 1 : 0);
        float focusX = 0, focusY = 0;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (i == lifted) continue;
            focusX += event.getX(i);
            focusY += event.getY(i);
        }
        focusX /= count;
        focusY /= count;
        float radiusSum = 0;
        for (int i = 0; i < event.getPointerCount(); i++) {
            if (i == lifted) continue;
            radiusSum += (float) Math.hypot(event.getX(i) - focusX, event.getY(i) - focusY);
        }
        float span = Math.max(pinchSlop, 2 * radiusSum / count);
        boolean canMoveViewport = !mouseInput.hasVirtualButton() && viewport.width() > 0;
        if (action == MotionEvent.ACTION_MOVE && canMoveViewport) {
            moveTwoFingers(focusX, focusY, span);
        } else {
            // A change of contacts establishes a new baseline without moving the image.
            pinchSpan = span;
            pinching = pinching && count >= 2 && canMoveViewport;
            viewportPanActive = viewport.isZoomed() && viewport.contains(focusX, focusY);
            scrollY = focusY;
        }
        twoFingerX = focusX;
        twoFingerY = focusY;
    }
    private void moveTwoFingers(float focusX, float focusY, float span) {
        // Accumulate small span changes until the pinch threshold is crossed.
        if (Math.abs(span - pinchSpan) >= pinchSlop) pinching = true;
        if (pinching) {
            viewport.zoomBy(span / pinchSpan, twoFingerX, twoFingerY);
            pinchSpan = span;
        }
        if (pinching || viewport.isZoomed()) {
            // Pinches can start in the letterbox. A pan alone starts over the image.
            if (pinching || viewportPanActive || viewport.contains(focusX, focusY)) {
                viewportPanActive = true;
                viewport.panBy(focusX - twoFingerX, focusY - twoFingerY);
                applyViewport();
            }
        } else if (!session.viewOnly() && viewport.contains(focusX, focusY)) {
            float delta = focusY - scrollY;
            if (Math.abs(delta) > 16 * getResources().getDisplayMetrics().density) {
                mouseInput.scroll(delta > 0 ? 1 : -1);
                scrollY = focusY;
            }
        }
    }
    @Override public boolean performClick() { super.performClick(); return true; }
    void setStreamFrameRate(int fps) {
        int preferred = fps > 60 ? fps : 0;
        if (preferred == preferredFrameRate) return;
        preferredFrameRate = preferred;
        applySurfaceFrameRate(video.getHolder().getSurface());
    }
    private void applySurfaceFrameRate(Surface surface) {
        if (Build.VERSION.SDK_INT >= 30 && surface.isValid())
            surface.setFrameRate(preferredFrameRate, Surface.FRAME_RATE_COMPATIBILITY_DEFAULT);
    }
    @Override public void surfaceCreated(SurfaceHolder holder) {
        Surface surface = holder.getSurface();
        if (preferredFrameRate != 0) applySurfaceFrameRate(surface);
        session.surface(surface);
    }
    @Override public void surfaceChanged(SurfaceHolder holder,int format,int width,int height) { }
    @Override public void surfaceDestroyed(SurfaceHolder holder) { session.remoteCursor.invalidate(); releaseMouse(); session.surface(null); }
    @Override protected void onAttachedToWindow() { super.onAttachedToWindow(); updateCursor(); }
    @Override protected void onDetachedFromWindow() { session.remoteCursor.invalidate(); releaseMouse(); super.onDetachedFromWindow(); }
    private final class Cursor extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path arrow = new Path();
        private final float arrowWidth = 12, arrowHeight = 15;
        Cursor(Context context) {
            super(context); setPointerIcon(android.view.PointerIcon.getSystemIcon(context,android.view.PointerIcon.TYPE_NULL)); setClickable(true); setContentDescription(L10n.tr("远程桌面触控区域"));
            // Match the iOS RemoteCursorArrowShape in density-independent units.
            arrow.moveTo(arrowWidth*.08f,arrowHeight*.04f);
            arrow.lineTo(arrowWidth*.08f,arrowHeight*.78f);
            arrow.lineTo(arrowWidth*.34f,arrowHeight*.60f);
            arrow.lineTo(arrowWidth*.55f,arrowHeight*.94f);
            arrow.lineTo(arrowWidth*.73f,arrowHeight*.84f);
            arrow.lineTo(arrowWidth*.52f,arrowHeight*.51f);
            arrow.lineTo(arrowWidth*.88f,arrowHeight*.49f);
            arrow.close();
        }
        @Override public void onPointerCaptureChange(boolean captured) {
            super.onPointerCaptureChange(captured);
            RemoteVideoView.this.removeCallbacks(captureTimeout);
            if (!captured) { unlockMouse(); return; }
            if (captureDevice == NO_MOUSE || !canCapture() || !isFocused()) {
                if (!unlockMouse()) releasePointerCapture(); // Late grant after cancellation.
                return;
            }
            if (captureChanged != null) captureChanged.accept(true);
        }
        @Override protected void onFocusChanged(boolean focused, int direction, Rect previous) {
            super.onFocusChanged(focused, direction, previous);
            if (!focused) unlockMouse();
        }
        @Override public boolean onCapturedPointerEvent(MotionEvent event) {
            capturedMouse(event);
            return true;
        }
        // GestureDetector calls performClick only after resolving tap vs drag/long press.
        @android.annotation.SuppressLint("ClickableViewAccessibility")
        @Override public boolean onTouchEvent(MotionEvent event) { return touch(event); }
        @Override public boolean performClick() { super.performClick(); click(1, 2); return true; }
        @Override protected void onDraw(Canvas canvas) {
            RemoteCursor state=session.remoteCursor;
            if ((gameMode || gameMouse()) && session.supportsRelativeMouse() && !state.hasState()) return;
            long now=SystemClock.elapsedRealtime();
            boolean fresh=!session.isClosed() && state.fresh(now);
            int shape=fresh?state.shape(now):0;
            if(shape==1 || pictureInPicture || (state.mode==RemoteCursor.Mode.HOST && state.otherDisplay(now)))return;
            boolean host=fresh && (session.viewOnly() ? state.hasPosition(now) : state.useHostPosition(now,pointerBusy()));
            if (!host && (session.viewOnly() || gameMouse())) return;
            float tipX=viewport.left()+((host?state.x:x)+(fresh?state.offsetX:0))*viewport.width();
            float tipY=viewport.top()+((host?state.y:y)+(fresh?state.offsetY:0))*viewport.height();
            int saved=canvas.save();
            canvas.clipRect(viewport.left(),viewport.top(),viewport.left()+viewport.width(),viewport.top()+viewport.height());
            canvas.translate(tipX,tipY);
            if(fresh && state.bitmap!=null) {
                // Bitmap pixels share the video transform. Hotspot offsets only
                // affect drawing, never the coordinates sent to the host.
                float sx=viewport.width()/Math.max(1,state.sourceWidth>0?state.sourceWidth:frameWidth),
                      sy=viewport.height()/Math.max(1,state.sourceHeight>0?state.sourceHeight:frameHeight);
                canvas.scale(sx,sy);
                paint.setColor(Color.WHITE);paint.setAlpha(255);paint.setFilterBitmap(true);
                canvas.drawBitmap(state.bitmap,-state.hotspotX,-state.hotspotY,paint);
            } else {
                float density=getResources().getDisplayMetrics().density;canvas.scale(density,density);
                RemoteCursorGlyph.draw(canvas,paint,shape);
            }
            canvas.restoreToCount(saved);
        }
    }
}
