package cn.crossdesk.mobile;

import android.annotation.SuppressLint;
import android.graphics.Color;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.InsetDrawable;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.widget.FrameLayout;
import android.widget.TextView;

/** Fixed screen controls; touches remain owned until release, even outside a key. */
@SuppressLint("ViewConstructor")
final class VirtualMouseBar extends FrameLayout {
    static final int KEY_SIZE_DP = 44, PAIR_GAP_DP = 12;
    static final int WIDTH_DP = KEY_SIZE_DP * 2 + PAIR_GAP_DP, HEIGHT_DP = KEY_SIZE_DP;
    private final android.os.Handler handler = new android.os.Handler(android.os.Looper.getMainLooper());
    private final Runnable[] stopTracking = new Runnable[3];
    private final RemoteMouseInput input;
    private final MobileUi ui;
    private final TextView[] keys = new TextView[3];
    private int generation;

    VirtualMouseBar(MobileUi ui, RemoteMouseInput input) {
        super(ui.context); this.ui = ui; this.input = input;
        setBackgroundColor(Color.TRANSPARENT);
        setMotionEventSplittingEnabled(true);
        keys[0] = key(L10n.tr("鼠标左键，按住并拖动，松开结束拖拽"), 0);
        keys[1] = key(L10n.tr("鼠标中键：轻点单击，长按拖动，上下滑动滚轮"), 1);
        keys[2] = key(L10n.tr("鼠标右键，按住并拖动，松开结束拖拽"), 2);
        addView(keys[0], new LayoutParams(ui.dp(KEY_SIZE_DP), ui.dp(KEY_SIZE_DP), android.view.Gravity.LEFT));
        addView(keys[2], new LayoutParams(ui.dp(KEY_SIZE_DP), ui.dp(KEY_SIZE_DP), android.view.Gravity.RIGHT));
        input.didCancel = this::resetTouches;
        setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
    }

    /** Left/right share the bottom center; the wheel sits independently at the right center. */
    boolean positionControls(float centerX, float bottom, float wheelRight, float centerY) {
        float size = ui.dp(KEY_SIZE_DP);
        // Match the single dp conversion used for the parent layout width.
        float pairX = Math.max(0, centerX - ui.dp(WIDTH_DP) / 2f);
        float pairY = Math.max(0, bottom - size);
        float wheelX = Math.max(0, wheelRight - size);
        float wheelY = Math.max(0, Math.min(centerY - size / 2, bottom - size));
        boolean moved = getX() != pairX || getY() != pairY ||
                keys[1].getX() != wheelX || keys[1].getY() != wheelY;
        setX(pairX); setY(pairY);
        keys[1].setX(wheelX); keys[1].setY(wheelY);
        return moved;
    }

    View control(int index) { return keys[index]; }

    void setControlsVisibility(int visibility) {
        setVisibility(visibility);
        keys[1].setVisibility(visibility);
    }

    RectF controlBounds(int index) {
        View key = keys[index];
        float x = key.getX() + (index == 1 ? 0 : getX());
        float y = key.getY() + (index == 1 ? 0 : getY());
        return new RectF(x, y, x + key.getWidth(), y + key.getHeight());
    }

    boolean containsControl(float x, float y) {
        for (int i = 0; i < keys.length; i++) if (controlBounds(i).contains(x, y)) return true;
        return false;
    }

    @SuppressLint("ClickableViewAccessibility") // Touch sends real down/up; performClick serves accessibility only.
    private TextView key(String description, int index) {
        TextView key = index == 1 ? new WheelKey(ui) : new MouseKey(ui,index);
        key.setGravity(android.view.Gravity.CENTER);
        key.setContentDescription(description);
        key.setClickable(true); key.setFocusable(true);
        highlight(key, index, false);
        int button = index == 0 ? RemoteMouseInput.LEFT : index == 1 ? RemoteMouseInput.MIDDLE : RemoteMouseInput.RIGHT;
        key.setOnClickListener(v -> {
            input.virtualButton(button, true);
            input.virtualButton(button, false);
        });
        if (index == 1) {
            key.setAccessibilityDelegate(new View.AccessibilityDelegate() {
                @Override public void onInitializeAccessibilityNodeInfo(View host, android.view.accessibility.AccessibilityNodeInfo info) {
                    super.onInitializeAccessibilityNodeInfo(host, info);
                    info.setScrollable(true);
                    info.addAction(android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction.ACTION_SCROLL_FORWARD);
                    info.addAction(android.view.accessibility.AccessibilityNodeInfo.AccessibilityAction.ACTION_SCROLL_BACKWARD);
                }
                @Override public boolean performAccessibilityAction(View host, int action, android.os.Bundle args) {
                    if (action == android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_FORWARD || action == android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD) {
                        int direction = action == android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_FORWARD ? -1 : 1;
                        ((WheelKey)key).advance(-direction * ui.dp(10));
                        input.scroll(direction); return true;
                    }
                    return super.performAccessibilityAction(host, action, args);
                }
            });
        }
        final int slop = ViewConfiguration.get(getContext()).getScaledTouchSlop();
        class KeyTouch implements View.OnTouchListener {
            int pointer = -1, startedGeneration;
            float lastX, lastY, startX, startY, remainder;
            boolean scrolled, held;
            final Runnable longPress = () -> {
                if (pointer < 0 || startedGeneration != generation || scrolled) return;
                held = true;
                input.virtualButton(button, true);
                key.performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS);
            };
            void cancelTracking() {
                handler.removeCallbacks(longPress);
                if (held) input.virtualButton(button, false);
                pointer = -1; remainder = 0; held = scrolled = false;
                highlight(key, index, false);
            }
            @Override public boolean onTouch(View v, MotionEvent event) {
                int action = event.getActionMasked();
                if (action == MotionEvent.ACTION_DOWN) {
                    cancelTracking();
                    pointer = event.getPointerId(0); startedGeneration = generation;
                    startX = lastX = event.getRawX(); startY = lastY = event.getRawY();
                    highlight(key, index, true);
                    if (index == 1) handler.postDelayed(longPress, ViewConfiguration.getLongPressTimeout());
                    else { held = true; input.virtualButton(button, true); }
                    return true;
                }
                if (startedGeneration != generation || pointer == -1) return true;
                if (action == MotionEvent.ACTION_MOVE) {
                    int p = event.findPointerIndex(pointer);
                    if (p < 0) return true;
                    float x = event.getRawX() + (event.getX(p) - event.getX());
                    float y = event.getRawY() + (event.getY(p) - event.getY());
                    float dx = x - lastX, dy = y - lastY;
                    lastX = x; lastY = y;
                    if (held) { input.drag(dx, dy); return true; }
                    if (!scrolled && Math.hypot(x - startX, y - startY) > slop) {
                        scrolled = true;
                        handler.removeCallbacks(longPress);
                    }
                    remainder += dy;
                    if (!scrolled) return true;
                    ((WheelKey)key).advance(dy);
                    float step = ui.dp(10);
                    int ticks = (int)(remainder / step);
                    for (int i = 0; i < Math.min(Math.abs(ticks), 32); i++) input.scroll(ticks > 0 ? -1 : 1);
                    remainder -= ticks * step;
                }
                if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL ||
                    (action == MotionEvent.ACTION_POINTER_UP && event.getPointerId(event.getActionIndex()) == pointer)) {
                    boolean middleClick = index == 1 && !held && !scrolled && action != MotionEvent.ACTION_CANCEL;
                    cancelTracking();
                    if (middleClick) key.performClick();
                }
                return true;
            }
        }
        KeyTouch touch = new KeyTouch();
        stopTracking[index] = touch::cancelTracking;
        key.setOnTouchListener(touch);
        return key;
    }
    private void highlight(TextView key, int index, boolean pressed) {
        key.setPressed(pressed);
        key.setTextColor(pressed ? MobileUi.BLUE : 0xFFD6D7DB);
        GradientDrawable face=ui.background(pressed?0xBB626269:0x99333338,index==1?8:30);
        int horizontal=ui.dp(index==1?10:1),vertical=ui.dp(index==1?2:0);
        key.setBackground(new InsetDrawable(face,horizontal,vertical,horizontal,vertical));
        key.invalidate();
    }
    private static final class MouseKey extends TextView {
        private final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
        private final int side;
        MouseKey(MobileUi ui,int side){super(ui.context);this.side=side;}
        @Override protected void onDraw(Canvas canvas){
            super.onDraw(canvas);canvas.save();
            float density=getResources().getDisplayMetrics().density;
            canvas.translate(getWidth()/2f,getHeight()/2f);canvas.scale(density,density);
            paint.setStyle(Paint.Style.FILL);paint.setColor(getCurrentTextColor());
            canvas.drawRoundRect(-7,-10,7,10,6,6,paint);
            paint.setColor(MobileUi.BLUE);
            canvas.drawRoundRect(side==0?-6:0,-9,side==0?0:6,-1,2,2,paint);
            canvas.restore();
        }
    }

    void cancelInput() {
        input.releaseAll();
    }
    private void resetTouches() {
        generation++;
        for (Runnable stop : stopTracking) if (stop != null) stop.run();
    }
    /** Flat, uniformly colored treads follow the finger, wrapping every 5 dp. */
    private static final class WheelKey extends TextView {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path clip = new Path();
        private final float density;
        private float phase = 2;
        WheelKey(MobileUi ui) {
            super(ui.context); density = getResources().getDisplayMetrics().density;
            clip.addRoundRect(new RectF(0,0,12,24),2,2,Path.Direction.CW);
        }
        void advance(float distance) {
            phase = (phase + distance / density * .65f) % 5;
            invalidate();
        }
        @Override protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            canvas.save();
            canvas.translate((getWidth()-12*density)/2f, (getHeight()-24*density)/2f);
            canvas.scale(density,density);
            canvas.clipPath(clip);
            paint.setColor(getCurrentTextColor());
            for (int i=-1;i<=6;i++) {
                float y=i*5+phase;
                canvas.drawRect(0,y,12,y+1.5f,paint);
            }
            canvas.restore();
        }
    }
    @Override protected void onDetachedFromWindow() { cancelInput(); super.onDetachedFromWindow(); }
    @Override public void onWindowFocusChanged(boolean focused) { super.onWindowFocusChanged(focused); if (!focused) cancelInput(); }
}
