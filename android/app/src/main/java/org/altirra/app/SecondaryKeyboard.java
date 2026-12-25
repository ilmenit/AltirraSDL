package org.altirra.app;

import android.app.Presentation;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.TypedValue;
import android.view.Display;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.Window;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.TextView;

/** Hosts the Atari keyboard on Android's preferred available presentation display. */
final class SecondaryKeyboard implements DisplayManager.DisplayListener {
    private final AltirraActivity activity;
    private final DisplayManager displays;
    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private KeyboardPresentation presentation;
    private boolean resumed;
    private boolean requested;
    private boolean displayAvailable;
    private boolean presentationFailed;
    private boolean gamingMode;
    private boolean keypad5200;
    private int modifiers;
    private int keyboardPage;

    private static native void nativePopulatePage(KeyboardPresentation target, int page,
                                                  boolean is5200);
    private static native void nativeSetDisplayAvailable(boolean available);
    private static native void nativeSetVisible(boolean visible, boolean is5200);
    private static native void nativeKey(int page, int key, boolean down);
    private static native void nativeDismiss(boolean openMenu);

    SecondaryKeyboard(AltirraActivity activity) {
        this.activity = activity;
        displays = activity.getSystemService(DisplayManager.class);
    }

    void resume() {
        resumed = true;
        displays.registerDisplayListener(this, uiHandler);
        refresh();
    }

    void pause() {
        resumed = false;
        displays.unregisterDisplayListener(this);
        refresh();
    }

    void update(boolean visible, int modifiers, boolean is5200, boolean gamingMode) {
        this.modifiers = modifiers;
        boolean layoutChanged = keypad5200 != is5200 || this.gamingMode != gamingMode;
        if (keypad5200 != is5200) keyboardPage = 0;
        keypad5200 = is5200;
        this.gamingMode = gamingMode;
        if (layoutChanged) dismiss();
        if (requested != visible || layoutChanged) {
            requested = visible;
            refreshPresentation();
        }
        if (presentation != null) {
            presentation.updateModifiers();
        }
    }

    @Override public void onDisplayAdded(int id) { refresh(); }
    @Override public void onDisplayRemoved(int id) { refresh(); }

    @Override
    public void onDisplayChanged(int id) {
        // Display modes and power can change while a clamshell is in use.
        refresh();
    }

    void refresh() {
        presentationFailed = false;
        refreshPresentation();
    }

    private void refreshPresentation() {
        if (!resumed || activity.isFinishing()) {
            setDisplayAvailable(false);
            dismiss();
            return;
        }

        Display gameDisplay = Build.VERSION.SDK_INT >= 30 ? activity.getDisplay()
                : activity.getWindowManager().getDefaultDisplay();
        if (gameDisplay == null) {
            setDisplayAvailable(false);
            dismiss();
            return;
        }
        int gameDisplayId = gameDisplay.getDisplayId();
        Display[] candidates = displays.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
        boolean available = false;
        for (Display display : candidates) {
            if (isAvailable(display, gameDisplayId)) {
                available = true;
                break;
            }
        }
        setDisplayAvailable(available && !presentationFailed);
        if (!available || presentationFailed || !requested || !activity.hasWindowFocus()) {
            dismiss();
            return;
        }
        for (Display display : candidates) {
            if (isAvailable(display, gameDisplayId) && presentation != null
                    && presentation.getDisplay().getDisplayId() == display.getDisplayId()
                    && presentation.isShowing()) {
                return;
            }
        }

        dismiss();
        for (Display display : candidates) {
            if (!isAvailable(display, gameDisplayId)) continue;
            try {
                KeyboardPresentation next = new KeyboardPresentation(activity, display);
                next.setOnDismissListener(dialog -> {
                    if (presentation == next) {
                        presentation = null;
                        presentationFailed = true;
                        setDisplayAvailable(false);
                        nativeSetVisible(false, keypad5200);
                    }
                });
                next.show();
                presentation = next;
                nativeSetVisible(true, keypad5200);
                Log.i("AltirraSDL", "Atari keyboard on display " + display.getDisplayId()
                        + " (" + display.getName() + ")");
                return;
            } catch (WindowManager.InvalidDisplayException
                    | WindowManager.BadTokenException | SecurityException ex) {
                Log.w("AltirraSDL", "Cannot show Atari keyboard on " + display.getName(), ex);
            }
        }
        presentationFailed = true;
        setDisplayAvailable(false);
    }

    private void setDisplayAvailable(boolean available) {
        if (displayAvailable != available) {
            displayAvailable = available;
            nativeSetDisplayAvailable(available);
        }
    }

    private static boolean isAvailable(Display display, int gameDisplay) {
        return display.isValid() && display.getDisplayId() != gameDisplay
                && display.getState() == Display.STATE_ON;
    }

    private void dismiss() {
        if (presentation == null) return;
        KeyboardPresentation previous = presentation;
        presentation = null;
        nativeSetVisible(false, keypad5200);
        previous.dismiss();
    }

    private final class KeyboardPresentation extends Presentation {
        private LinearLayout keyboard;
        private TextView shiftKey;
        private TextView ctrlKey;
        private int keyIndex;

        KeyboardPresentation(Context context, Display display) {
            super(context, display, android.R.style.Theme_Material_NoActionBar);
        }

        @Override
        public void onDisplayChanged() {
            // Android 7–11 may cancel this dialog after this callback returns.
            // Recheck after the framework has finished handling the change.
            if (Build.VERSION.SDK_INT < 31) {
                uiHandler.post(SecondaryKeyboard.this::refresh);
            }
        }

        @Override
        protected void onCreate(Bundle state) {
            super.onCreate(state);
            Window window = getWindow();
            // The SDL activity must retain keyboard and controller focus.
            window.addFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                    | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            window.setLayout(WindowManager.LayoutParams.MATCH_PARENT,
                    WindowManager.LayoutParams.MATCH_PARENT);

            keyboard = new LinearLayout(getContext());
            keyboard.setOrientation(LinearLayout.VERTICAL);
            keyboard.setMotionEventSplittingEnabled(true);
            keyboard.setBackgroundColor(0xff171a21);
            int padding = dp(6);
            keyboard.setPadding(padding, padding, padding, padding);
            setContentView(keyboard);
            showPage(keyboardPage);
        }

        private void showPage(int nextPage) {
            keyboard.removeAllViews();
            keyboardPage = nextPage;
            keyIndex = 0;
            shiftKey = null;
            ctrlKey = null;
            nativePopulatePage(this, keyboardPage, keypad5200);
            if (keypad5200) {
                LinearLayout row = addRow(0.75f);
                addActions(row);
            }
            updateModifiers();
        }

        // Called by nativePopulatePage on the Android UI thread.
        @SuppressWarnings("unused")
        private void addRow(String[] labels, float[] weights, float height, int pageKey) {
            LinearLayout row = addRow(height);
            for (int i = 0; i < labels.length; i++) {
                final int index = keyIndex++;
                TextView key;
                if (i == pageKey) {
                    key = new TextView(getContext());
                    key.setOnClickListener(v -> showPage((keyboardPage + 1) % 3));
                    key.setContentDescription("Switch keyboard page, " + labels[i]);
                } else {
                    key = new AtariKey(keyboardPage, index);
                }
                addButton(row, key, labels[i], weights[i]);
                if (labels[i].equals("SHIFT")) shiftKey = key;
                if (labels[i].equals("CTRL")) ctrlKey = key;
            }
            if (pageKey >= 0) addActions(row);
        }

        private LinearLayout addRow(float height) {
            LinearLayout row = new LinearLayout(getContext());
            row.setMotionEventSplittingEnabled(true);
            keyboard.addView(row, new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, 0, height));
            return row;
        }

        private void addActions(LinearLayout row) {
            if (gamingMode) {
                TextView menu = new TextView(getContext());
                menu.setOnClickListener(v -> nativeDismiss(true));
                addButton(row, menu, "MENU", 1.15f);
            }
            TextView close = new TextView(getContext());
            close.setOnClickListener(v -> nativeDismiss(false));
            addButton(row, close, "CLOSE", 1.15f);
        }

        private int dp(int value) {
            return Math.round(value * getContext().getResources().getDisplayMetrics().density);
        }

        private void addButton(LinearLayout row, TextView key, String label, float weight) {
            key.setText(label);
            key.setGravity(Gravity.CENTER);
            key.setTextColor(Color.WHITE);
            key.setTypeface(Typeface.DEFAULT, Typeface.BOLD);
            key.setMaxLines(3);
            key.setPadding(dp(2), 0, dp(2), 0);
            if (Build.VERSION.SDK_INT >= 26) {
                key.setAutoSizeTextTypeUniformWithConfiguration(7, 24, 1,
                        TypedValue.COMPLEX_UNIT_SP);
            } else {
                key.setTextSize(12);
            }
            key.setFocusable(false);
            setButtonColor(key, false);
            LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(0,
                    LinearLayout.LayoutParams.MATCH_PARENT, weight);
            int gap = dp(2);
            params.setMargins(gap, gap, gap, gap);
            row.addView(key, params);
        }

        private void setButtonColor(TextView key, boolean active) {
            GradientDrawable background = new GradientDrawable();
            background.setColor(active ? 0xffb54c24 : 0xff31343e);
            background.setCornerRadius(dp(5));
            key.setBackground(background);
        }

        void updateModifiers() {
            if (shiftKey != null) setButtonColor(shiftKey, (modifiers & 1) != 0);
            if (ctrlKey != null) setButtonColor(ctrlKey, (modifiers & 2) != 0);
        }

        private final class AtariKey extends TextView {
            private final int keyPage;
            private final int index;
            private boolean held;
            private final Runnable releaseClick = () -> setHeld(false);

            AtariKey(int keyPage, int index) {
                super(KeyboardPresentation.this.getContext());
                this.keyPage = keyPage;
                this.index = index;
                setClickable(true);
            }

            private void setHeld(boolean down) {
                if (held == down) return;
                held = down;
                nativeKey(keyPage, index, down);
                setButtonColor(this, down);
                if (!down) updateModifiers();
            }

            @Override
            public boolean onTouchEvent(MotionEvent event) {
                switch (event.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        removeCallbacks(releaseClick);
                        setHeld(true);
                        break;
                    case MotionEvent.ACTION_UP:
                        if (held) performClick();
                        setHeld(false);
                        break;
                    case MotionEvent.ACTION_CANCEL:
                        setHeld(false);
                        break;
                }
                return true;
            }

            @Override
            public boolean performClick() {
                super.performClick();
                if (!held) {
                    // An accessibility click has no hold duration. Keep the
                    // key down long enough for the Atari to sample it.
                    setHeld(true);
                    postDelayed(releaseClick, 80);
                }
                return true;
            }

            @Override
            protected void onDetachedFromWindow() {
                removeCallbacks(releaseClick);
                setHeld(false);
                super.onDetachedFromWindow();
            }
        }
    }
}
