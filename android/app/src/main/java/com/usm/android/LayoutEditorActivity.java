package com.usm.android;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.SeekBar;
import android.widget.TextView;

/** Drag the on-screen buttons where you want them; size per button, overall size and opacity. Saved as you go. */
public class LayoutEditorActivity extends Activity {
    private TouchControlsView tcv;
    private TextView sel;
    private SeekBar size;
    private boolean updating;

    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    private SeekBar bar(LinearLayout parent, String label, int max, int cur, SeekBar.OnSeekBarChangeListener l) {
        TextView t = new TextView(this);
        t.setText(label);
        t.setTextColor(Color.WHITE);
        t.setTextSize(12);
        parent.addView(t);
        SeekBar s = new SeekBar(this);
        s.setMax(max);
        s.setProgress(cur);
        s.setOnSeekBarChangeListener(l);
        parent.addView(s, new LinearLayout.LayoutParams(dp(260), ViewGroup.LayoutParams.WRAP_CONTENT));
        return s;
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);

        FrameLayout root = new FrameLayout(this);
        ImageView bg = new ImageView(this);
        bg.setScaleType(ImageView.ScaleType.CENTER_CROP);
        bg.setImageResource(R.drawable.launcher_hero);   // a stand-in for the game picture
        root.addView(bg, new FrameLayout.LayoutParams(-1, -1));
        View dim = new View(this);
        dim.setBackgroundColor(Color.argb(120, 0, 0, 0));
        root.addView(dim, new FrameLayout.LayoutParams(-1, -1));

        tcv = new TouchControlsView(this, null, true);
        root.addView(tcv, new FrameLayout.LayoutParams(-1, -1));

        LinearLayout panel = new LinearLayout(this);
        panel.setOrientation(LinearLayout.VERTICAL);
        panel.setBackgroundColor(Color.argb(170, 0, 0, 0));
        panel.setPadding(dp(14), dp(10), dp(14), dp(10));
        panel.setGravity(Gravity.CENTER_HORIZONTAL);

        TextView hint = new TextView(this);
        hint.setText("Drag a button to move it. Tap it to resize.");
        hint.setTextColor(Color.WHITE);
        panel.addView(hint);
        sel = new TextView(this);
        sel.setText("Selected: none");
        sel.setTextColor(Color.YELLOW);
        panel.addView(sel);

        size = bar(panel, "Selected button size", 150, 50, new SimpleSeek(p -> {
            if (!updating) tcv.setSelectedScale((50 + p) / 100f);   // 0.5x .. 2.0x
        }));
        bar(panel, "All buttons size", 100, Prefs.p(this).getInt("tc_scale", 100) - 60, new SimpleSeek(p -> {
            Prefs.p(this).edit().putInt("tc_scale", 60 + p).apply();   // 60% .. 160%
            tcv.reload();
        }));
        bar(panel, "Opacity", 90, Prefs.p(this).getInt("tc_alpha", 60) - 10, new SimpleSeek(p -> {
            Prefs.p(this).edit().putInt("tc_alpha", 10 + p).apply();   // 10% .. 100%
            tcv.reload();
        }));

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        Button reset = new Button(this);
        reset.setText("Reset");
        reset.setOnClickListener(v -> { tcv.resetLayout(); recreate(); });
        Button done = new Button(this);
        done.setText("Done");
        done.setOnClickListener(v -> finish());
        row.addView(reset);
        row.addView(done);
        panel.addView(row);

        FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER);
        root.addView(panel, lp);
        setContentView(root);

        tcv.setOnSelect(label -> {
            sel.setText("Selected: " + label);
            updating = true;
            size.setProgress(Math.round(tcv.selectedScale() * 100) - 50);
            updating = false;
        });
    }

    private static final class SimpleSeek implements SeekBar.OnSeekBarChangeListener {
        private final java.util.function.IntConsumer c;
        SimpleSeek(java.util.function.IntConsumer c) { this.c = c; }
        @Override public void onProgressChanged(SeekBar s, int p, boolean user) { if (user) c.accept(p); }
        @Override public void onStartTrackingTouch(SeekBar s) {}
        @Override public void onStopTrackingTouch(SeekBar s) {}
    }
}
