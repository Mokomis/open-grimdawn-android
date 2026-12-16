package org.opengrimdawn.android;

import android.app.AlertDialog;
import android.content.Context;
import android.content.res.ColorStateList;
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

    static void styleChoiceButton(Button btn, boolean selected) {
        int r = dp(btn.getContext(), 3f);
        int stroke = Math.max(1, dp(btn.getContext(), selected ? 1.5f : 1f));

        GradientDrawable normal = new GradientDrawable();
        normal.setColor(selected ? 0xff2f2515 : 0xff192222);
        normal.setStroke(stroke, selected ? 0xffd7bd7b : 0xff635a44);
        normal.setCornerRadius(r);

        GradientDrawable focused = new GradientDrawable();
        focused.setColor(selected ? 0xff46361c : 0xff263333);
        focused.setStroke(Math.max(2, dp(btn.getContext(), 2f)), 0xffffe09a);
        focused.setCornerRadius(r);

        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, focused);
        bg.addState(new int[]{android.R.attr.state_pressed}, focused);
        bg.addState(new int[]{}, normal);

        btn.setBackground(bg);
        btn.setTextColor(selected ? 0xfffff0cc : 0xffc9c0ae);
        btn.setAllCaps(false);
        btn.setTextSize(12);
        btn.setSingleLine(true);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(dp(btn.getContext(), 8), dp(btn.getContext(), 6),
                dp(btn.getContext(), 8), dp(btn.getContext(), 6));
        btn.setFocusable(true);
        btn.setFocusableInTouchMode(false);
    }

    static void styleActionButton(Button btn, boolean primary) {
        int r = dp(btn.getContext(), 4f);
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

    static TextView sectionLabel(Context ctx, String text, int topMarginDp) {
        TextView tv = new TextView(ctx);
        tv.setText(text);
        tv.setTextSize(13);
        tv.setTextColor(0xffe5d3ad);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(ctx, topMarginDp);
        tv.setLayoutParams(lp);
        return tv;
    }
}
