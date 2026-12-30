package com.wristdoom;

import static org.junit.Assert.*;
import org.junit.Test;

public class TiltControllerTest {
    /** Up vector for a watch pitched (top edge raised) then rolled (right side down), in degrees. */
    private static float[] up(double pitch, double roll) {
        double p = Math.toRadians(pitch), r = Math.toRadians(roll);
        return new float[] {(float) -Math.sin(r), (float) (Math.sin(p) * Math.cos(r)), (float) (Math.cos(p) * Math.cos(r))};
    }
    private static TiltController at(double pitch, double roll) {
        TiltController t = new TiltController();
        feed(t, pitch, roll, 10);
        return t;
    }
    private static void feed(TiltController t, double pitch, double roll, int n) {
        float[] u = up(pitch, roll);
        while (n-- > 0) t.update(u[0], u[1], u[2]);
    }

    @Test public void restingPositionIsStill() {
        for (int pitch : new int[] {0, 35, 60, 85}) {
            TiltController t = at(pitch, 5);
            feed(t, pitch + 4, 9, 1);
            assertEquals(0, t.forward, 0);
            assertEquals(0, t.turn, 0);
        }
    }
    @Test public void directionsAreRightFromAnyRestingAngle() {
        for (int pitch : new int[] {0, 35, 60, 80}) {
            TiltController t = at(pitch, 0);
            feed(t, pitch - 30, 0, 1); assertEquals(1, t.forward, .001);
            feed(t, pitch + 30, 0, 1); assertEquals(-1, t.forward, .001);
            feed(t, pitch, 30, 1);     assertEquals(1, t.turn, .001); assertEquals(0, t.forward, .001);
            feed(t, pitch, -30, 1);    assertEquals(-1, t.turn, .001);
        }
    }
    @Test public void responseIsGradual() {
        TiltController t = at(40, 0);
        feed(t, 40, 10, 1); float small = t.turn;
        feed(t, 40, 18, 1); float big = t.turn;
        assertTrue(small > 0 && small < big && big < 1);
    }
    @Test public void recentreAdoptsTheNewAngle() {
        TiltController t = at(0, 0);
        t.recentre();
        feed(t, 50, -20, 11);
        assertEquals(0, t.forward, 0);
        assertEquals(0, t.turn, 0);
    }
    @Test public void settingsChangeTheFeel() {
        TiltController t = at(40, 0);
        feed(t, 40, 14, 1); float normal = t.turn;
        t.configure(5, 9, 5, 5, false, false); feed(t, 40, 14, 1); assertTrue(t.turn > normal);
        t.configure(5, 1, 5, 5, false, false); feed(t, 40, 14, 1); assertTrue(t.turn < normal && t.turn > 0);
        t.configure(5, 5, 5, 10, false, false); feed(t, 40, 11, 1); assertEquals(0, t.turn, 0);
        t.configure(5, 5, 10, 5, false, false); feed(t, 40, 40, 1); assertEquals(2, t.turn, .001);
        t.configure(5, 5, 5, 5, true, true); feed(t, 40, 40, 1); assertEquals(-1, t.turn, .001);
        feed(t, 0, 0, 1); assertEquals(-1, t.forward, .001);
    }
    @Test public void defaultsMatchLevelFive() {
        TiltController a = at(40, 0), b = at(40, 0);
        b.configure(5, 5, 5, 5, false, false);
        feed(a, 27, 13, 1); feed(b, 27, 13, 1);
        assertEquals(a.turn, b.turn, 1e-5); assertEquals(a.forward, b.forward, 1e-5);
    }
    @Test public void calibrationSetsEachDirection() {
        TiltController t = at(40, 0);
        t.calibrate(4, 20, 10, 30, 8);
        t.configure(5, 5, 5, 5, false, false);
        feed(t, 40, 3.9, 1); assertEquals(0, t.turn, 0);
        feed(t, 40, 12.1, 1); assertTrue(t.turn < .5);
        feed(t, 40, -12.1, 1); assertEquals(-1, t.turn, .001);
        feed(t, 25.9, 0, 1); assertTrue(t.forward > 0 && t.forward < .5);
        feed(t, 54.1, 0, 1); assertEquals(-1, t.forward, .001);
    }
    @Test public void calibrationAnglesFollowTheWatch() {
        float[] a = up(40, 0), far = up(25, 0), right = up(40, 15);
        assertEquals(15, TiltController.pitchOf(far[1], far[2]) - TiltController.pitchOf(a[1], a[2]), .01);
        assertEquals(15, TiltController.rollOf(right[0]) - TiltController.rollOf(a[0]), .01);
    }
}
