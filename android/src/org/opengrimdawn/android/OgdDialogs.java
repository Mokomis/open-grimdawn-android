package org.opengrimdawn.android;

import android.app.AlertDialog;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;

/** Dark-gold Grim Dawn dialog & control styling helpers. */
final class OgdDialogs {
    private OgdDialogs() {}

    static int dp(Context ctx, float dp) {
        return Math.round(dp * ctx.getResources().getDisplayMetrics().density);
    }

    static AlertDialog show(AlertDialog.Builder builder) {
        return show(builder, null);
    }

    static AlertDialog show(AlertDialog.Builder builder, View keyboardField) {
        AlertDialog dialog = builder.create();
        Window window = dialog.getWindow();
        if (window != null) {
            if (keyboardField != null) {
                window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE);
            }
            GradientDrawable panel = new GradientDrawable();
            panel.setColor(0xf5101718);
            panel.setStroke(Math.max(1, dp(dialog.getContext(), 1.5f)), 0xffaa9365);
            panel.setCornerRadius(dp(dialog.getContext(), 4f));
            window.setBackgroundDrawable(panel);
        }
        dialog.show();
        if (keyboardField != null) {
            keyboardField.requestFocus();
        }
        int titleId = dialog.getContext().getResources().getIdentifier("alertTitle", "id", "android");
        TextView title = titleId != 0 ? dialog.findViewById(titleId) : null;
        if (title != null) title.setTextColor(0xffe5d3ad);
        TextView message = dialog.findViewById(android.R.id.message);
        if (message != null) message.setTextColor(0xffe7e2d8);
        ListView list = dialog.getListView();
        if (list != null) {
            list.setDividerHeight(1);
            list.setDivider(new ColorDrawable(0xff635a44));
        }
        for (int id : new int[]{AlertDialog.BUTTON_POSITIVE, AlertDialog.BUTTON_NEGATIVE,
                AlertDialog.BUTTON_NEUTRAL}) {
            Button btn = dialog.getButton(id);
            if (btn == null) continue;
            btn.setTextColor(0xffd7bd7b);
            btn.setAllCaps(false);
        }
        return dialog;
    }

    static GradientDrawable makePanelCardBg(Context ctx) {
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(0xbb11181a);
        bg.setStroke(Math.max(1, dp(ctx, 1f)), 0x55aa9365);
        bg.setCornerRadius(dp(ctx, 6f));
        return bg;
    }

    static void styleChoiceButton(Button btn, boolean selected) {
        Context ctx = btn.getContext();
        int r = dp(ctx, 6f);
        int stroke = Math.max(1, dp(ctx, selected ? 1.5f : 1f));

        GradientDrawable normal = new GradientDrawable();
        normal.setColor(selected ? 0xdd332514 : 0xbb141c1e);
        normal.setStroke(stroke, selected ? 0xffd7bd7b : 0x66aa9365);
        normal.setCornerRadius(r);

        GradientDrawable focused = new GradientDrawable();
        focused.setColor(selected ? 0xe646351c : 0xd9233032);
        focused.setStroke(Math.max(2, dp(ctx, 2f)), 0xffffe09a);
        focused.setCornerRadius(r);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, focused);
        bg.addState(new int[]{android.R.attr.state_pressed}, focused);
        bg.addState(new int[]{}, normal);

        btn.setBackground(bg);
        btn.setTextColor(selected ? 0xfffff0cc : 0xffdcd3c0);
        btn.setAllCaps(false);
        btn.setTextSize(12);
        btn.setSingleLine(true);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(dp(ctx, 10), dp(ctx, 8), dp(ctx, 10), dp(ctx, 8));
        btn.setMinHeight(dp(ctx, 42));
        btn.setMinimumHeight(dp(ctx, 42));
        btn.setFocusable(true);
        btn.setFocusableInTouchMode(false);
    }

    static void styleActionButton(Button btn, boolean primary) {
        int r = dp(btn.getContext(), 6f);
        int stroke = Math.max(1, dp(btn.getContext(), 1.25f));

        GradientDrawable normal = new GradientDrawable();
        normal.setColor(primary ? 0xff3b2316 : 0xff192222);
        normal.setStroke(stroke, primary ? 0xffd7bd7b : 0xffaa9365);
        normal.setCornerRadius(r);

        GradientDrawable focused = new GradientDrawable();
        focused.setColor(primary ? 0xff593520 : 0xff283636);
        focused.setStroke(Math.max(2, dp(btn.getContext(), 2f)), 0xffffe09a);
        focused.setCornerRadius(r);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, focused);
        bg.addState(new int[]{android.R.attr.state_pressed}, focused);
        bg.addState(new int[]{}, normal);

        btn.setBackground(bg);
        btn.setTextColor(new ColorStateList(
                new int[][]{new int[]{-android.R.attr.state_enabled}, new int[]{}},
                new int[]{0xff6e6a60, 0xffece5d3}));
        btn.setAllCaps(false);
        btn.setTextSize(13);
        btn.setPadding(dp(btn.getContext(), 14), dp(btn.getContext(), 9),
                dp(btn.getContext(), 14), dp(btn.getContext(), 9));
        btn.setFocusable(true);
        btn.setFocusableInTouchMode(false);
    }

    static GradientDrawable makeLauncherBackdrop() {
        GradientDrawable bg = new GradientDrawable(
                GradientDrawable.Orientation.TOP_BOTTOM,
                new int[]{0xff0a0e10, 0xff13191b, 0xff090b0c});
        return bg;
    }

    static GradientDrawable makeEditionSegmentBg(boolean selected, boolean focused, Context ctx) {
        GradientDrawable gd = new GradientDrawable();
        if (focused) {
            gd.setColor(selected ? 0xff4c381a : 0xff222d2e);
            gd.setStroke(Math.max(2, dp(ctx, 1.5f)), 0xffffe09a);
        } else if (selected) {
            gd.setColor(0xff3b2c15);
            gd.setStroke(Math.max(1, dp(ctx, 1.25f)), 0xffd7bd7b);
        } else {
            gd.setColor(0x00000000);
        }
        gd.setCornerRadius(dp(ctx, 16f));
        return gd;
    }

    static void styleEditionSegment(TextView tv, boolean selected) {
        Context ctx = tv.getContext();
        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, makeEditionSegmentBg(selected, true, ctx));
        bg.addState(new int[]{android.R.attr.state_pressed}, makeEditionSegmentBg(selected, true, ctx));
        bg.addState(new int[]{}, makeEditionSegmentBg(selected, false, ctx));
        tv.setBackground(bg);
        tv.setTextColor(selected ? 0xfffff0cc : 0xff9f9786);
        tv.setTypeface(Typeface.SERIF, selected ? Typeface.BOLD : Typeface.NORMAL);
        tv.setTextSize(12);
        tv.setLetterSpacing(0.06f);
        tv.setGravity(Gravity.CENTER);
        tv.setSingleLine(true);
        tv.setPadding(dp(ctx, 14), dp(ctx, 6), dp(ctx, 14), dp(ctx, 6));
        tv.setFocusable(true);
        tv.setFocusableInTouchMode(false);
        tv.setClickable(true);
    }

    static void styleLauncherMenuRow(Button btn, boolean primary, boolean wide) {
        Context ctx = btn.getContext();
        int r = dp(ctx, 6f);

        GradientDrawable normal = new GradientDrawable();
        if (primary) {
            normal.setColor(0xcc2c1f10);
            normal.setStroke(Math.max(1, dp(ctx, 1.25f)), 0xaaD7BD7B);
        } else {
            normal.setColor(0x00000000);
        }
        normal.setCornerRadius(r);

        GradientDrawable focused = new GradientDrawable();
        focused.setColor(primary ? 0xe6493218 : 0xcc1d2526);
        focused.setStroke(Math.max(2, dp(ctx, 2f)), 0xffffe09a);
        focused.setCornerRadius(r);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, focused);
        bg.addState(new int[]{android.R.attr.state_pressed}, focused);
        bg.addState(new int[]{}, normal);

        btn.setBackground(bg);
        btn.setTextColor(new ColorStateList(
                new int[][]{new int[]{-android.R.attr.state_enabled}, new int[]{}},
                new int[]{0xff6e6a60, primary ? 0xffffe5a1 : 0xfffff1d2}));
        btn.setTypeface(Typeface.SERIF, primary ? Typeface.BOLD : Typeface.NORMAL);
        btn.setTextSize(primary ? 20 : 17);
        btn.setLetterSpacing(0.035f);
        btn.setAllCaps(false);
        btn.setSingleLine(true);
        btn.setGravity(wide ? (Gravity.START | Gravity.CENTER_VERTICAL) : Gravity.CENTER);
        btn.setPadding(dp(ctx, 18), dp(ctx, 10), dp(ctx, 18), dp(ctx, 10));
        btn.setMinHeight(dp(ctx, primary ? 56 : 48));
        btn.setMinimumHeight(dp(ctx, primary ? 56 : 48));
        btn.setShadowLayer(dp(ctx, 3f), 0, 1, 0xcc000000);
        btn.setFocusable(true);
        btn.setFocusableInTouchMode(false);
    }

    static void styleTopBarButton(TextView tv) {
        Context ctx = tv.getContext();
        int r = dp(ctx, 16f);

        GradientDrawable normal = new GradientDrawable();
        normal.setColor(0x99161c1e);
        normal.setStroke(Math.max(1, dp(ctx, 1f)), 0x88aa9365);
        normal.setCornerRadius(r);

        GradientDrawable focused = new GradientDrawable();
        focused.setColor(0xd9253032);
        focused.setStroke(Math.max(2, dp(ctx, 1.5f)), 0xffffe09a);
        focused.setCornerRadius(r);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, focused);
        bg.addState(new int[]{android.R.attr.state_pressed}, focused);
        bg.addState(new int[]{}, normal);

        tv.setBackground(bg);
        tv.setTextColor(0xffe5d3ad);
        tv.setTextSize(12);
        tv.setGravity(Gravity.CENTER);
        tv.setSingleLine(true);
        tv.setPadding(dp(ctx, 12), dp(ctx, 6), dp(ctx, 12), dp(ctx, 6));
        tv.setFocusable(true);
        tv.setFocusableInTouchMode(false);
        tv.setClickable(true);
    }

    static TextView sectionLabel(Context ctx, String text, int topMarginDp) {
        TextView tv = new TextView(ctx);
        tv.setText(text);
        tv.setTypeface(Typeface.SERIF, Typeface.BOLD);
        tv.setTextSize(12.5f);
        tv.setLetterSpacing(0.05f);
        tv.setTextColor(0xffd7bd7b);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(ctx, topMarginDp);
        tv.setLayoutParams(lp);
        return tv;
    }
}
