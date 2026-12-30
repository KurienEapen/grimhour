package com.wristdoom;

/**
 * Turns the watch's attitude into movement. Works only from the direction of "up" as seen by the
 * watch, so it cannot drift, and it steers equally well lying flat or held up like a wheel.
 */
final class TiltController {
    private static final int SETTLE = 10;   // samples averaged for the neutral position

    private float deadZone = 6, farRange = 18, nearRange = 18, rightRange = 18, leftRange = 18, turnSpeed = 1;
    private float calDead = 6, calFar = 18, calNear = 18, calRight = 18, calLeft = 18;
    private boolean reverseMove, reverseTurn;
    float forward, turn;                    // results; forward -1..1, turn up to +-turnSpeed, > 0 is right

    private int samples;
    private float nx, ny, nz;               // neutral up vector, summed while settling

    /** Degrees measured by the calibration: the dead zone, then how far past it full speed is. */
    void calibrate(float dead, float far, float near, float right, float left) {
        calDead = dead; calFar = far; calNear = near; calRight = right; calLeft = left;
    }

    /** Every level runs 1..10; 5 keeps the calibrated value. Call after calibrate(). */
    void configure(int moveSens, int turnSens, int turnSpeedLevel, int deadLevel, boolean revMove, boolean revTurn) {
        float move = (33 - 3 * moveSens) / 18f, turnBy = (33 - 3 * turnSens) / 18f;
        farRange = calFar * move;
        nearRange = calNear * move;
        rightRange = calRight * turnBy;
        leftRange = calLeft * turnBy;
        turnSpeed = 0.2f * turnSpeedLevel;
        deadZone = calDead * deadLevel / 5f;
        reverseMove = revMove;
        reverseTurn = revTurn;
    }

    /** Degrees the far edge is down / the right side is down, for the calibration screen. */
    static float pitchOf(float y, float z) { return (float) -Math.toDegrees(Math.atan2(y, z)); }
    static float rollOf(float x) { return -asinDeg(x); }

    void recentre() { samples = 0; nx = ny = nz = 0; forward = turn = 0; }

    /** Up vector in screen axes: x right, y towards the top of the screen, z out of the glass. */
    void update(float x, float y, float z) {
        if (samples < SETTLE) {
            nx += x; ny += y; nz += z;
            samples++;
            return;
        }
        float n = (float) Math.sqrt(nx * nx + ny * ny + nz * nz);
        if (n == 0) { recentre(); return; }
        turn = curve(-(asinDeg(x) - asinDeg(nx / n)), rightRange, leftRange) * turnSpeed * (reverseTurn ? -1 : 1);
        double pitch = Math.toDegrees(Math.atan2(y, z) - Math.atan2(ny, nz));
        if (pitch > 180) pitch -= 360;
        if (pitch < -180) pitch += 360;
        forward = curve((float) -pitch, farRange, nearRange) * (reverseMove ? -1 : 1);
    }

    private float curve(float deg, float positive, float negative) {
        float a = (Math.abs(deg) - deadZone) / (deg < 0 ? negative : positive);
        if (a <= 0) return 0;
        a = (float) Math.pow(Math.min(a, 1), 1.4);      // gentle near the centre
        return deg < 0 ? -a : a;
    }

    private static float asinDeg(float v) {
        return (float) Math.toDegrees(Math.asin(Math.max(-1, Math.min(1, v))));
    }
}
