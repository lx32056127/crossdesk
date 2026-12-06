package cn.crossdesk.mobile;

import android.app.Dialog;
import android.content.Context;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

/** The mobile connection sheet style, shared by account and device dialogs. */
final class MobileSheet extends Dialog {
    final LinearLayout content;
    private final MobileUi ui;

    @SuppressWarnings("deprecation") // Floating dialogs use window-managed IME resizing.
    MobileSheet(Context context, MobileUi ui, String title, String icon) {
        super(context);
        this.ui = ui;
        LinearLayout card = ui.column();
        card.setBackground(ui.background(MobileUi.BACKGROUND, 24));
        card.setPadding(ui.dp(22), ui.dp(10), ui.dp(22), ui.dp(22));
        card.setFocusableInTouchMode(true);
        View handle = new View(context);
        handle.setBackground(ui.background(0xFFC6C6CB, 3));
        LinearLayout.LayoutParams handleParams = ui.size(36, 5);
        handleParams.gravity = Gravity.CENTER;
        card.addView(handle, handleParams);
        ui.gap(card, 18);

        LinearLayout header = ui.row();
        FrameLayout badge = new FrameLayout(context);
        badge.setBackground(ui.background(0xFFE2EEFF, 12));
        badge.addView(ui.icon(icon, MobileUi.BLUE),
                new FrameLayout.LayoutParams(ui.dp(22), ui.dp(22), Gravity.CENTER));
        LinearLayout.LayoutParams badgeParams = ui.size(44, 44);
        badgeParams.setMarginEnd(ui.dp(12));
        header.addView(badge, badgeParams);
        TextView heading = ui.text(title, 21, true);
        if (android.os.Build.VERSION.SDK_INT >= 28) heading.setAccessibilityHeading(true);
        header.addView(heading, new LinearLayout.LayoutParams(0, -2, 1));
        header.addView(ui.iconButton("close", L10n.tr("关闭"), this::dismiss), ui.size(44, 44));
        card.addView(header);
        ui.gap(card, 16);
        content = ui.column();
        card.addView(content);

        ScrollView scroll = new ScrollView(context);
        scroll.addView(card);
        setContentView(scroll);
        Window window = getWindow();
        window.setBackgroundDrawableResource(android.R.color.transparent);
        window.setDimAmount(.22f);
        window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE |
                WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
        card.requestFocus();
    }

    @Override public void show() {
        super.show();
        updateSize();
    }

    void updateSize() {
        int width = getContext().getResources().getConfiguration().screenWidthDp;
        Window window = getWindow();
        window.setLayout(width >= 600 ? ui.dp(Math.min(520, width - 48)) : -1, -2);
        window.setGravity(width >= 600 ? Gravity.CENTER : Gravity.BOTTOM);
    }
}
