package com.grimhour;

import android.view.Surface;

/** The native side (jni.c). */
final class Engine {
    static final int EV_BEAT = 0, EV_HURT = 1, EV_TICK = 2, EV_QUIT = 3, EV_SETTING = 4, EV_ABOUT = 5, EV_BACK = 6;
    static final int PLAYING = 1, MENU = 2, TITLE = 4, CONTROLS = 8, CALIBRATING = 16, MAP = 32, PINCH = 64;
    static final int KEY_USE = 0xa2;
    // control settings, in the order of the CT_ enum in watch.h
    static final int MOVE_SENS = 0, TURN_SENS = 1, TURN_SPEED = 2, DEAD_ZONE = 3, REV_MOVE = 4, REV_TURN = 5,
            BODY = 6, FLICK = 8, PINCH_FIRE = 9,
            CAL_DEAD = 10, CAL_FAR = 11, CAL_NEAR = 12, CAL_RIGHT = 13, CAL_LEFT = 14;
    static final String[] CONTROL_KEYS = {"moveSens", "turnSens", "turnSpeed", "dead", "revMove", "revTurn",
            "body", "autodoor", "flick", "pinch", "calDead", "calFar", "calNear", "calRight", "calLeft", "calDone", "helpDone", "pinchLevel"};

    interface Listener { void onEngineEvent(int type, int strength); }
    static volatile Listener listener;

    static { System.loadLibrary("grimhour"); }

    /** Called on the engine thread. */
    static void onEvent(int type, int strength) {
        Listener l = listener;
        if (l != null) l.onEngineEvent(type, strength);
    }

    static native void start(String dir, String iwad);
    static native void setSurface(Surface surface);
    static native void setPaused(boolean paused, boolean save);
    static native void pointerDown(float x, float y);
    static native void pointerMove(float x, float y);
    static native void pointerUp(float x, float y, boolean cancelled);
    static native void back();
    static native void setAngles(float pitch, float roll);
    static native void pinch(boolean first, float x1, float y1, float x2, float y2);
    static native void accel(float x, float y, float z, float dt);
    static native void pause();
    static native void display(float density, float fontScale);
    static native void resume();
    static native boolean inGame();
    static native void setControl(int i, int value);
    static native int control(int i);
    static native void bezel(int direction);
    static native void tapKey(int key);
    static native void setMovement(float forward, float turn);
    static native void addYaw(float radians);
    static native int state();

    private Engine() {}
}
