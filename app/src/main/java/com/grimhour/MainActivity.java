package com.grimhour;

import android.app.Activity;
import android.content.SharedPreferences;
import android.content.res.Configuration;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.os.Bundle;
import android.os.Process;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;

public class MainActivity extends Activity
        implements SurfaceHolder.Callback, SensorEventListener, Engine.Listener {

    private static final int FLICK_GAP_MS = 600;
    private static final float FLICK = 16;                  // m/s2 on top of gravity

    private final TiltController tilt = new TiltController();
    private final float[] matrix = new float[9];
    private final float[] up = {0, 0, 1};
    private SharedPreferences prefs;
    private SensorManager sensors;
    private Vibrator vibrator;
    private FrameLayout root;
    private ScrollView about;
    private boolean started, resumed, wasSteering;
    private boolean pinching, pinchFresh;
    private boolean feelPinch;
    private long lastAccel;
    private long lastGyro, ignoreFlickUntil;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        prefs = getSharedPreferences("settings", MODE_PRIVATE);
        sensors = getSystemService(SensorManager.class);
        vibrator = getSystemService(Vibrator.class);
        Engine.listener = this;

        getWindow().setBackgroundDrawableResource(android.R.color.black);      // the launch picture is done
        root = new FrameLayout(this);
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        view.setOnTouchListener((v, e) -> onGameTouch(e));
        root.addView(view);
        setContentView(root);
        TextView loading = label("LOADING\n\nHOLD YOUR WRIST\nCOMFORTABLY");
        root.addView(loading, new FrameLayout.LayoutParams(-1, -1));

        for (int i = 0; i < Engine.CONTROL_KEYS.length; i++)
            Engine.setControl(i, prefs.getInt(Engine.CONTROL_KEYS[i], Engine.control(i)));
        applyControls();
        showSizes(getResources().getConfiguration());
        boolean comeBack = state != null && state.getBoolean("inGame");     // the watch closed us meanwhile
        new Thread(() -> {
            try {
                String wad = findWad();
                runOnUiThread(() -> {
                    if (isDestroyed()) return;
                    root.removeView(loading);
                    started = true;
                    Engine.setPaused(!resumed, false);
                    if (comeBack) Engine.resume();
                    Engine.start(getFilesDir().getPath(), wad);
                });
            } catch (IOException e) {
                runOnUiThread(() -> loading.setText("Could not unpack the game:\n" + e.getMessage()));
            }
        }).start();
    }

    /** A WAD pushed by the user wins over the bundled Freedoom. */
    private String findWad() throws IOException {
        File ext = getExternalFilesDir(null);
        if (ext != null)
            for (String n : new String[] {"doom2.wad", "doom.wad", "doom1.wad", "freedoom2.wad"}) {
                File f = new File(ext, n);
                if (f.canRead()) return f.getPath();
            }
        File wad = new File(getFilesDir(), "freedoom1.wad");
        if (!wad.exists()) {
            File tmp = new File(getFilesDir(), "unpacking");
            try (InputStream in = getAssets().open("freedoom1.wad"); OutputStream out = new FileOutputStream(tmp)) {
                byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
            }
            if (!tmp.renameTo(wad)) throw new IOException("rename failed");
        }
        return wad.getPath();
    }

    // ------------------------------------------------------------ lifecycle

    @Override protected void onResume() {
        super.onResume();
        resumed = true;
        listen(Sensor.TYPE_GAME_ROTATION_VECTOR, SensorManager.SENSOR_DELAY_GAME);
        listen(Sensor.TYPE_LINEAR_ACCELERATION, SensorManager.SENSOR_DELAY_GAME);
        listen(Sensor.TYPE_GYROSCOPE, SensorManager.SENSOR_DELAY_GAME);
        wasSteering = false;
        if (started) Engine.setPaused(false, false);
    }

    @Override protected void onPause() {
        super.onPause();
        resumed = false;
        sensors.unregisterListener(this);
        feelPinch = false;
        Engine.setMovement(0, 0);
        if (started) Engine.setPaused(true, true);
    }

    @Override protected void onSaveInstanceState(Bundle out) {
        super.onSaveInstanceState(out);
        out.putBoolean("inGame", started && Engine.inGame());
    }

    @Override public void onConfigurationChanged(Configuration c) {
        super.onConfigurationChanged(c);
        showSizes(c);
    }

    private void showSizes(Configuration c) { Engine.display(c.densityDpi / 160f, c.fontScale); }

    @Override protected void onDestroy() {
        super.onDestroy();
        Engine.listener = null;
        Process.killProcess(Process.myPid());       // the engine's globals cannot be started twice
    }

    /** The fast sensor for pinches runs only when it is needed. */
    private void feelPinches(boolean on) {
        if (on == feelPinch || !resumed) return;
        feelPinch = on;
        lastAccel = 0;
        if (on) listen(Sensor.TYPE_ACCELEROMETER, 5000);        // microseconds: 200 a second, or what the watch can do
        else sensors.unregisterListener(this, sensors.getDefaultSensor(Sensor.TYPE_ACCELEROMETER));
    }

    private void listen(int type, int delay) {
        Sensor s = sensors.getDefaultSensor(type);
        if (s != null) sensors.registerListener(this, s, delay);
    }

    @Override public void surfaceCreated(SurfaceHolder h) {}
    @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { Engine.setSurface(h.getSurface()); }
    @Override public void surfaceDestroyed(SurfaceHolder h) { Engine.setSurface(null); }

    // ------------------------------------------------------------ sensors

    @Override public void onAccuracyChanged(Sensor s, int accuracy) {}

    @Override public void onSensorChanged(SensorEvent e) {
        float[] v = e.values;
        int state = started ? Engine.state() : 0;
        boolean playing = (state & Engine.PLAYING) != 0;
        boolean steering = playing || (state & Engine.CONTROLS) != 0;   // the controls page previews the tilt
        if (steering && !wasSteering) tilt.recentre();  // however the wrist is held now is neutral
        if (!steering && wasSteering) Engine.setMovement(0, 0);
        wasSteering = steering;
        feelPinches((state & Engine.PINCH) != 0 || playing && Engine.control(Engine.PINCH_FIRE) == 1);

        switch (e.sensor.getType()) {
            case Sensor.TYPE_GAME_ROTATION_VECTOR:
                SensorManager.getRotationMatrixFromVector(matrix, v);
                // worn on the other wrist the screen is upside down relative to the sensors
                float s = getDisplay().getRotation() == Surface.ROTATION_180 ? -1 : 1;
                up[0] = matrix[6]; up[1] = matrix[7]; up[2] = matrix[8];
                if ((state & Engine.CALIBRATING) != 0)
                    Engine.setAngles(TiltController.pitchOf(s * up[1], up[2]), TiltController.rollOf(s * up[0]));
                if (!steering) return;
                tilt.update(s * up[0], s * up[1], up[2]);
                Engine.setMovement(tilt.forward, tilt.turn);
                break;
            case Sensor.TYPE_ACCELEROMETER:
                Engine.accel(v[0], v[1], v[2], lastAccel == 0 ? 0 : (e.timestamp - lastAccel) * 1e-9f);
                lastAccel = e.timestamp;
                break;
            case Sensor.TYPE_GYROSCOPE:
                float dt = lastGyro == 0 ? 0 : (e.timestamp - lastGyro) * 1e-9f;
                lastGyro = e.timestamp;
                if (playing && dt < 0.1f && Engine.control(Engine.BODY) == 1)
                    Engine.addYaw((v[0] * up[0] + v[1] * up[1] + v[2] * up[2]) * dt);
                break;
            case Sensor.TYPE_LINEAR_ACCELERATION:
                long now = SystemClock.uptimeMillis();
                if (playing && now > ignoreFlickUntil && Engine.control(Engine.FLICK) == 1
                        && v[0] * v[0] + v[1] * v[1] + v[2] * v[2] > FLICK * FLICK) {
                    ignoreFlickUntil = now + FLICK_GAP_MS;
                    Engine.tapKey(Engine.KEY_USE);
                }
                break;
        }
    }

    // ------------------------------------------------------------ touch, bezel, buttons

    private boolean onGameTouch(MotionEvent e) {
        // from the centre of the screen, 1 = its edge
        float r = Math.min(root.getWidth(), root.getHeight()) / 2f;
        float x = (e.getX() - root.getWidth() / 2f) / r, y = (e.getY() - root.getHeight() / 2f) / r;
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_POINTER_DOWN && !pinching && (Engine.state() & Engine.MAP) != 0) {
            Engine.pointerUp(x, y, true);       // the first finger is no longer a drag
            pinching = true;
        }
        if (pinching) {                         // until every finger has left
            if (action == MotionEvent.ACTION_MOVE && e.getPointerCount() > 1) {
                Engine.pinch(pinchFresh, x, y, (e.getX(1) - root.getWidth() / 2f) / r, (e.getY(1) - root.getHeight() / 2f) / r);
                pinchFresh = false;
            } else pinchFresh = true;           // fingers came or went: measure anew
            if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) pinching = false;
            return true;
        }
        switch (action) {
            case MotionEvent.ACTION_DOWN:
                Engine.pointerDown(x, y);
                break;
            case MotionEvent.ACTION_MOVE: Engine.pointerMove(x, y); break;
            case MotionEvent.ACTION_UP: Engine.pointerUp(x, y, false); break;
            case MotionEvent.ACTION_CANCEL: Engine.pointerUp(x, y, true); break;
        }
        return true;
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (e.getAction() == MotionEvent.ACTION_SCROLL && e.isFromSource(InputDevice.SOURCE_ROTARY_ENCODER)) {
            float d = -e.getAxisValue(MotionEvent.AXIS_SCROLL);     // > 0 is clockwise
            if (about != null) about.scrollBy(0, (int) (d * 60 * getResources().getDisplayMetrics().density));
            else if (d != 0) Engine.bezel(d > 0 ? 1 : -1);
            return true;
        }
        return super.dispatchGenericMotionEvent(e);
    }

    @Override public void onBackPressed() {
        if (about != null) { closeAbout(); return; }
        int state = started ? Engine.state() : Engine.TITLE;
        if ((state & (Engine.MENU | Engine.MAP)) != 0) Engine.back();
        else if ((state & Engine.TITLE) != 0) finishAndRemoveTask();
        else Engine.pause();
    }

    // ------------------------------------------------------------ engine events

    @Override public void onEngineEvent(int type, int strength) {
        if (type == Engine.EV_QUIT) { runOnUiThread(this::finishAndRemoveTask); return; }
        if (type == Engine.EV_ABOUT) { runOnUiThread(() -> openAbout(strength == 1)); return; }
        if (type == Engine.EV_BACK) { runOnUiThread(this::onBackPressed); return; }
        if (type == Engine.EV_SETTING) { runOnUiThread(this::saveControls); return; }
        ignoreFlickUntil = SystemClock.uptimeMillis() + 250;        // do not feel our own buzz
        int amp = Math.max(1, strength * 255 / 100);
        vibrator.vibrate(type == Engine.EV_BEAT
                ? VibrationEffect.createWaveform(new long[] {0, 35, 120, 25}, new int[] {0, amp, 0, Math.max(1, amp / 2)}, -1)
                : type == Engine.EV_HURT ? VibrationEffect.createOneShot(40 + strength, amp)
                : VibrationEffect.createPredefined(VibrationEffect.EFFECT_TICK));
    }

    // ------------------------------------------------------------ settings

    private void saveControls() {
        SharedPreferences.Editor e = prefs.edit();
        for (int i = 0; i < Engine.CONTROL_KEYS.length; i++) e.putInt(Engine.CONTROL_KEYS[i], Engine.control(i));
        e.apply();
        applyControls();
    }

    private void applyControls() {
        tilt.calibrate(Engine.control(Engine.CAL_DEAD) / 10f, Engine.control(Engine.CAL_FAR) / 10f,
                Engine.control(Engine.CAL_NEAR) / 10f, Engine.control(Engine.CAL_RIGHT) / 10f,
                Engine.control(Engine.CAL_LEFT) / 10f);
        tilt.configure(Engine.control(Engine.MOVE_SENS), Engine.control(Engine.TURN_SENS),
                Engine.control(Engine.TURN_SPEED), Engine.control(Engine.DEAD_ZONE),
                Engine.control(Engine.REV_MOVE) == 1, Engine.control(Engine.REV_TURN) == 1);
    }

    // ------------------------------------------------------------ privacy and licences pages, over the game's menu

    private void openAbout(boolean privacy) {
        if (about != null) return;
        StringBuilder all = new StringBuilder(privacy
                ? asset("licences/PRIVACY.md").replaceAll("(?m)^# |\\*\\*", "").replaceAll("(?m)^- ", "\u2022 ").replaceAll("(?<=\\S)\n *(?=[^\\s\u2022])", " ")
                : asset("about.txt"));
        if (!privacy) for (String f : new String[] {"FREEDOOM-COPYING.txt", "FREEDOOM-CREDITS.txt", "BUNGEE-OFL.txt", "LICENSE"})
            all.append("\n\n----------\n\n").append(asset("licences/" + f));
        TextView text = new TextView(this);
        text.setText(all);
        text.setTextSize(12);
        text.setTextColor(0xffd8c8b8);
        LinearLayout page = new LinearLayout(this);
        page.setOrientation(LinearLayout.VERTICAL);
        int w = root.getWidth();
        page.setPadding(w / 7, w / 12, w / 7, w / 5);
        page.addView(closeButton());
        page.addView(text);
        page.addView(closeButton());
        about = new ScrollView(this);
        about.setBackgroundColor(0xff000000);
        about.setOnTouchListener(new View.OnTouchListener() {       // swipe right to close
            private float x, y;
            private boolean down;
            @Override public boolean onTouch(View v, MotionEvent e) {
                if (!down) { x = e.getX(); y = e.getY(); down = true; }
                float dx = e.getX() - x, dy = Math.abs(e.getY() - y);
                if (e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_CANCEL) {
                    down = false;
                    if (e.getActionMasked() == MotionEvent.ACTION_UP && dx > w * 0.2f && dy < dx / 2) closeAbout();
                }
                return false;
            }
        });
        about.addView(page);
        root.addView(about, new FrameLayout.LayoutParams(-1, -1));
    }

    private void closeAbout() {
        root.removeView(about);
        about = null;
    }

    private TextView closeButton() {
        TextView t = label("< BACK");
        int pad = (int) (12 * getResources().getDisplayMetrics().density);
        t.setPadding(pad, pad, pad, pad);
        t.setMinHeight(4 * pad);                // 48 dp
        t.setOnClickListener(v -> closeAbout());
        return t;
    }

    private String asset(String name) {
        try (InputStream in = getAssets().open(name)) {
            ByteArrayOutputStream all = new ByteArrayOutputStream();    // readAllBytes needs Android 13
            byte[] buf = new byte[8192];
            for (int n; (n = in.read(buf)) > 0;) all.write(buf, 0, n);
            return new String(all.toByteArray(), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return name + " is missing";
        }
    }

    private TextView label(String text) {
        TextView t = new TextView(this);
        t.setText(text);
        t.setTextSize(13);
        t.setTypeface(getResources().getFont(R.font.bungee));
        t.setTextColor(0xffff9a40);
        t.setGravity(Gravity.CENTER);
        return t;
    }
}
