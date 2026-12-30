// Runs the real engine and watch layer on a PC with a fake clock, for tests and screenshots.
//   hosttest IWAD shots OUTDIR   play the opening through the watch controls, saving frames
//   hosttest IWAD map E M TICS   wander one map, drawing every frame
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "doomstat.h"
#include "doomkeys.h"
#include "doomgeneric.h"
#include "g_game.h"
#include "watch.h"
#include "p_local.h"
#include "r_state.h"
#include "d_main.h"
#include "f_finale.h"
#include "p_inter.h"
extern int messageToPrint;
static int N = 450;                 // screen size; SIZE, DENSITY and FONT in the environment change what watch this is
static float density = 2, font = 1;
static uint32_t frame[480 * 480], ms = 1;
static int events[7];
void DG_SleepMs(uint32_t n) { ms += n; }
uint32_t DG_GetTicksMs(void) { return ms; }
void Platform_Event(int t, int s) { (void)s; events[t]++; }
uint32_t *Platform_LockFrame(int *w, int *h, int *s) { *w = *h = *s = N; return frame; }
void Platform_UnlockFrame(void) {}
// Everything written on the last frame: big enough to read, inside the round screen, not on top of each other?
static struct { char s[48]; float px, x0, y0, x1, y1; int minor; } seen[64];
static int seen_n, text_bad;
static void Seen(const char *s, int n, float px, float x0, float y0, float x1, float y1, int minor)
{
    if (seen_n == 64) return;
    snprintf(seen[seen_n].s, 48, "%.*s", n, s);
    seen[seen_n].px = px; seen[seen_n].x0 = x0; seen[seen_n].y0 = y0; seen[seen_n].x1 = x1; seen[seen_n].y1 = y1; seen[seen_n++].minor = minor;
}
static void readable(const char *where)
{
    int i, j; float r = N / 2.f;
    for (i = 0; i < seen_n; i++)
    {
        float sp = seen[i].px / .72f / density / font, x = fmaxf(fabsf(seen[i].x0 - r), fabsf(seen[i].x1 - r)), y = fmaxf(fabsf(seen[i].y0 - r), fabsf(seen[i].y1 - r));
        if (sp < (seen[i].minor ? 9.7f : 11.7f)) { printf("TEXT %s: '%s' is %.1f sp\n", where, seen[i].s, sp); text_bad++; }
        if (hypotf(x, y) > r + 1) { printf("TEXT %s: '%s' is cut off\n", where, seen[i].s); text_bad++; }
        for (j = 0; j < i; j++) if (seen[i].x0 < seen[j].x1 && seen[j].x0 < seen[i].x1 && seen[i].y0 < seen[j].y1 && seen[j].y0 < seen[i].y1)
            { printf("TEXT %s: '%s' on '%s'\n", where, seen[i].s, seen[j].s); text_bad++; }
    }
}
static void run(int n);
// Moving pictures must stay clear of the words: everything around each text is the same on every frame of a cycle.
static void steady(const char *where)
{
    static uint32_t first[480 * 480]; int f, i, x, y; char bad[64] = { 0 };
    run(1); memcpy(first, frame, sizeof first);
    for (f = 0; f < 110; f++, run(1))
        for (i = 0; i < seen_n; i++)
            for (y = seen[i].y0 - 2; seen[i].s[1] && strcmp(seen[i].s, "USE") && y < seen[i].y1 + 2 && !bad[i]; y++)      // the finger may press USE
                for (x = seen[i].x0; x < seen[i].x1; x++)
                    if (frame[y * N + x] != first[y * N + x]) { printf("TEXT %s: the picture touches '%s'\n", where, seen[i].s); text_bad++; bad[i] = 1; break; }
}
static void run(int n) { int16_t a[2 * 1260]; while (n--) { seen_n = 0; Watch_Frame(); Watch_Mix(a, 1260, 44100); } }
static void shot(const char *dir, const char *name)
{
    char p[512]; int i; FILE *f;
    readable(name);
    snprintf(p, sizeof p, "%s/%s.ppm", dir, name); f = fopen(p, "wb");
    fprintf(f, "P6 %d %d 255\n", N, N);
    for (i = 0; i < N * N; i++)
    {   // black out what the round screen hides
        float dx = i % N - N / 2.f, dy = i / N - N / 2.f; uint32_t c = frame[i];
        if (!getenv("SQUARE") && dx * dx + dy * dy > N * N / 4.f) c = 0x404040;
        fputc(c & 255, f); fputc(c >> 8 & 255, f); fputc(c >> 16 & 255, f);
    }
    fclose(f);
}
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } else printf("ok   %s\n", #c); } while (0)
static void tapat(float x, float y) { Watch_PointerDown(x, y); Watch_PointerUp(x, y, 0); run(12); }
static void tap(void) { tapat(0, -.1f); }
static void swipe(float x, float y) { int i; Watch_PointerDown(x, y); for (i = 1; i <= 10; i++) Watch_PointerMove(x + .08f * i, y + .01f * i); Watch_PointerUp(x + .8f, y + .1f, 0); run(3); }
static void ring(float deg)    // drag along the edge from 12 o'clock, clockwise if positive
{
    int i; float a = -1.5708f;
    Watch_PointerDown(cosf(a) * .9f, sinf(a) * .9f);
    for (i = 1; i <= 20; i++) { a = -1.5708f + deg * i / 20 * .01745f; Watch_PointerMove(cosf(a) * .9f, sinf(a) * .9f); }
    Watch_PointerUp(cosf(a) * .9f, sinf(a) * .9f, 0); run(15);
}
// Put the player 40 units in front of the first line with this special, facing it.
static line_t *face(int special, int secret)
{
    int i; mobj_t *mo = players[0].mo;
    for (i = 0; i < numlines; i++)
    {
        line_t *l = &lines[i];
        double dx = l->dx / 65536., dy = l->dy / 65536., len = hypot(dx, dy);
        if (l->special != special || !!(l->flags & ML_SECRET) != secret || len < 32) continue;
        if (!P_TeleportMove(mo, l->v1->x + l->dx / 2 + (fixed_t)(dy / len * 40 * 65536), l->v1->y + l->dy / 2 - (fixed_t)(dx / len * 40 * 65536))) continue;
        mo->z = mo->floorz; mo->momx = mo->momy = 0; mo->angle = (angle_t)(int64_t)(atan2(dx, -dy) / 6.283185307 * 4294967296.);
        return l;
    }
    return NULL;
}
// Hold the watch at an angle for some seconds, trembling by `shake` degrees.
static void hold(float pitch, float roll, float shake, float sec)
{
    uint32_t t = ms;
    while (ms - t < sec * 1000) { Watch_SetAngles(pitch + shake * sinf(ms * .02f), roll + shake * cosf(ms * .017f)); run(1); }
}
// An accelerometer at 100 Hz: gravity swinging by `tilt` m/s2 at `hz`, sensor noise, and maybe one pinch or knock.
static float noise(void) { static unsigned r = 1; r = r * 1103515245 + 12345; return ((r >> 16 & 1023) / 512.f - 1) * .06f; }
static void feel(float sec, float tilt, float hz, float jolt)
{
    static float at, ahz = 1, phase; float s;      // the arm moves smoothly from one motion into the next
    static uint32_t last;
    for (s = 0; s < sec; s += .01f)
    {
        float j = s < .1f ? 0 : jolt * expf(-(s - .1f) / .02f) * cosf((s - .1f) * 6.283f * 28), a;
        at += (tilt - at) * .03f; ahz += (hz - ahz) * .03f; phase += ahz * .06283f; a = at * sinf(phase);
        Watch_Accel(a + noise() + j * .6f, 5 + a * .5f + noise() + j * .5f, 8.2f - a * .3f + noise() + j * .7f, ms - last > 200 ? 0 : .01f); ms += 10; last = ms;    // as after the sensor was off
        if (Watch_State() & (ST_PINCH | ST_PLAYING)) { uint32_t was = ms; Watch_Frame(); ms = was; }
    }
}
static int calibrate(const char *o, float fwd, float back, float left, float right, float shake)
{
    float p = -40, r = 175;     // an arbitrary rest position; roll chosen to cross the +-180 seam
#define R(x) ((x) > 180 ? (x) - 360 : (x))
    hold(p, r, shake, .5f); if (o) shot(o, "25-cal-intro"); tapat(0, .3f);
    hold(p, r, shake, 2); if (o) shot(o, "26-cal-still"); hold(p, r, shake, 1.5f);
    hold(p + fwd / 2, r, 0, .5f); hold(p + fwd, r, shake, .5f); if (o) shot(o, "27-cal-forward"); hold(p + fwd, r, shake, .7f);
    hold(p + fwd, r, shake, 2); if (o) shot(o, "28-cal-wrong");     // still forward when asked for back
    hold(p + back, r, shake, 1.4f); hold(p, R(r + left), shake, 1.4f);
    hold(p, R(r + right), shake, .2f); if (o) shot(o, "29-cal-right"); hold(p, R(r + right), shake, 1.2f);
    hold(p, r, shake, 1.2f);
    return (Watch_State() & ST_CONTROLS) && !(Watch_State() & ST_CALIBRATING);
}
int main(int argc, char **argv)
{
    int fails = 0, i;
    player_t *p = &players[0];
    (void)argc;
    if (getenv("SIZE")) N = atoi(getenv("SIZE"));
    if (getenv("FONT")) font = atof(getenv("FONT"));
    Watch_Display(density, font); watch_text_seen = Seen;
    if (!strcmp(argv[2], "resume"))     // after "shots": the watch closed the app, and the player returns
    {
        Watch_SetControl(CT_HELP_DONE, 1); Watch_SetControl(CT_CAL_DONE, 1); Watch_Resume(); Watch_Start(argv[1]); run(60);
        CHECK(Watch_InGame() && !strcmp(Menu_Title(), "PAUSED")); i = leveltime; run(30); CHECK(leveltime == i);
        tap(); run(10); CHECK(Watch_State() == ST_PLAYING && leveltime > i); return fails;
    }
    Watch_Start(argv[1]); Watch_SetControl(CT_CAL_DONE, 1); Watch_SetControl(CT_HELP_DONE, 1);
    if (!strcmp(argv[2], "map"))
    {
        int e = atoi(argv[3]), m = atoi(argv[4]), n = atoi(argv[5]);
        G_DeferedInitNew(sk_hard, e, m); run(5);
        p->cheats |= CF_GODMODE; srand(e * 100 + m);
        for (i = 0; i < n; i++)
        {
            if (i % 40 == 0) Watch_SetMovement(rand() % 4 ? 1 : -1, (rand() % 3 - 1) * .7f);
            if (i % 50 == 0) Watch_TapKey(KEY_USE);
            if (i % 90 == 0) Watch_TapKey(KEY_FIRE);
            run(1);
        }
        printf("MAP OK E%dM%d\n", e, m); return 0;
    }
    const char *o = argv[3];
run(60); shot(o, "1-title"); CHECK(!(Watch_State() & ST_PLAYING)); run(1500); CHECK(gamestate == GS_DEMOSCREEN && !demoplayback);
    tap(); CHECK(Watch_State() & ST_MENU); shot(o, "2-menu");
    events[EV_TICK] = 0; ring(50); CHECK(Menu_Selected() == 2); CHECK(events[EV_TICK] > 0); shot(o, "3-menu-ring");
    ring(-50); CHECK(Menu_Selected() == 0 && !strcmp(Menu_Text(1), "HOW TO PLAY")); tapat(0, .5f);
    for (i = 1; i <= 8; i++) { char n[16]; snprintf(n, sizeof n, "%d-help%d", 39 + i, i); run(i * 7); shot(o, n); steady(n); if (i < 8) tapat(.8f, -.2f); }     // help pages
    CHECK(Menu_Selected() == 1 && gamestate == GS_DEMOSCREEN); tapat(-.8f, -.2f); Watch_PointerDown(.4f, 0); Watch_PointerUp(-.4f, 0, 0); run(3); tapat(0, .82f);
    events[EV_BACK] = 0; swipe(-.4f, 0); CHECK(events[EV_BACK] == 1); swipe(-.95f, .1f); CHECK(events[EV_BACK] == 2 && Menu_Selected() == 1);
    ring(24.5f); CHECK(Menu_Selected() == 2); tap(); CHECK(!strcmp(Menu_Title(), "OPTIONS")); for (i = 0; i < Menu_Count(); i++) CHECK(strcmp(Menu_Text(i), "END GAME"));
    ring(-24.5f); CHECK(!strcmp(Menu_Text(Menu_Selected()), "LICENCES")); events[EV_ABOUT] = 0; tap(); CHECK(events[EV_ABOUT] == 1); ring(-24.5f); CHECK(!strcmp(Menu_Text(Menu_Selected()), "PRIVACY")); tap(); CHECK(events[EV_ABOUT] == 2); shot(o, "55-privacy");
    ring(-24.5f); CHECK(!strcmp(Menu_Text(Menu_Selected()), "SOUND")); tap(); shot(o, "4-sound");
    char v[8]; strcpy(v, Menu_Value(0)); tapat(.5f, -.1f); CHECK(atoi(Menu_Value(0)) == atoi(v) + 1); tapat(-.5f, -.1f); CHECK(!strcmp(v, Menu_Value(0)));
    tapat(0, .85f); CHECK(!strcmp(Menu_Title(), "OPTIONS")); Watch_Back(); run(5); CHECK(!strcmp(Menu_Title(), ""));
    tapat(0, .85f); CHECK(Watch_State() & ST_TITLE); tap(); ring(-50); tap(); CHECK(!strcmp(Menu_Title(), "EPISODE")); shot(o, "5-episode");
    tap(); CHECK(!strcmp(Menu_Title(), "SKILL")); shot(o, "6-skill");
    Watch_PointerDown(0, .3f); Watch_PointerUp(0, -.3f, 0); run(5); CHECK(Menu_Selected() == 3);
    tapat(0, .5f); CHECK(messageToPrint); shot(o, "7-nightmare"); tapat(-.4f, .3f); CHECK(!messageToPrint && !(Watch_State() & ST_PLAYING));
    tap(); tap(); tap(); ring(-50); CHECK(Menu_Selected() == 2); tap(); run(80); CHECK(Watch_State() & ST_PLAYING);
    int ammo = p->ammo[am_clip]; tapat(-.2f, -.72f); CHECK(!strcmp(Menu_Title(), "PAUSED") && (Watch_State() & ST_MENU)); Watch_Back(); run(5); CHECK(Watch_State() & ST_PLAYING);
    tapat(-.2f, -.85f); shot(o, "18-pause"); CHECK(!strcmp(Menu_Text(Menu_Selected()), "RESUME"));
    ring(76); CHECK(!strcmp(Menu_Text(Menu_Selected()), "CONTROLS")); shot(o, "19-pause-ring"); tap(); CHECK(Watch_State() & ST_CONTROLS);
    CHECK(!strcmp(Menu_Text(0), "CALIBRATE")); ring(24.5f);
    events[EV_SETTING] = 0; tapat(.5f, -.1f); CHECK(Watch_GetControl(CT_MOVE_SENS) == 6 && events[EV_SETTING]); tapat(-.5f, -.1f); tapat(-.5f, -.1f); CHECK(Watch_GetControl(CT_MOVE_SENS) == 4);
    Watch_SetMovement(.6f, -.7f); run(2); shot(o, "20-slider"); Watch_SetMovement(0, 0); tapat(0, .45f); CHECK(Menu_Selected() == 2 && Watch_GetControl(CT_TURN_SENS) == 5);
    ring(101); tapat(0, .46f); CHECK(Menu_Selected() == 7 && !Watch_GetControl(CT_BODY)); tap(); CHECK(Watch_GetControl(CT_BODY)); shot(o, "21-toggle");
    ring(101); CHECK(Menu_Selected() == 11); tap(); CHECK(!Watch_GetControl(CT_BODY) && Watch_GetControl(CT_MOVE_SENS) == 5);
    tapat(0, .85f); CHECK(!strcmp(Menu_Title(), "PAUSED")); ring(-50); tap(); CHECK(!strcmp(Menu_Title(), "SAVE")); tapat(0, .85f); CHECK(!strcmp(Menu_Title(), "PAUSED"));
    ring(-24.5f); tap(); run(5); CHECK(Watch_State() & ST_PLAYING);
    CHECK(p->ammo[am_clip] == ammo); tap(); run(20); CHECK(p->ammo[am_clip] < ammo);
    angle_t a = p->mo->angle; Watch_SetMovement(0, 1); run(6); CHECK((int)(p->mo->angle - a) < 0);
    Watch_SetMovement(0, 0); run(2); a = p->mo->angle; Watch_AddYaw(.5f); run(4); CHECK((int)(p->mo->angle - a) > 0);
    fixed_t x = p->mo->x, y = p->mo->y; Watch_SetMovement(1, 0); run(15); CHECK(p->mo->x != x || p->mo->y != y);
    Watch_SetMovement(0, 0); run(25); ammo = p->ammo[am_clip];
    ring(-26); run(80); CHECK(p->readyweapon == wp_fist); ring(26); run(80); CHECK(p->readyweapon == wp_pistol);
    CHECK(p->ammo[am_clip] == ammo);                // the ring never fires
    Watch_Bezel(-1); run(80); CHECK(p->readyweapon == wp_fist); Watch_Bezel(1); run(80);
    shot(o, "8-play"); events[EV_HURT] = events[EV_BEAT] = 0; run(100); CHECK(!events[EV_HURT] && !events[EV_BEAT]);
    P_DamageMobj(p->mo, NULL, NULL, 25); run(3); CHECK(events[EV_HURT] == 1); p->armorpoints = 50; p->cards[0] = p->cards[2] = 1; run(8); shot(o, "9-hurt");
    int slow, fast; uint32_t t0; run(60); events[EV_BEAT] = 0; p->health = p->mo->health = 38; for (t0 = ms; ms - t0 < 10000;) run(1); slow = events[EV_BEAT];
    events[EV_BEAT] = 0; p->health = p->mo->health = 4; for (t0 = ms; ms - t0 < 10000;) run(1); fast = events[EV_BEAT]; printf("beats in 10 s: %d at 38 health, %d at 4\n", slow, fast); CHECK(slow >= 9 && slow <= 12 && fast >= 20 && fast <= 23);
    shot(o, "10-low"); p->health = p->mo->health = 63; run(100);
    Watch_AutoSave(); p->health = p->mo->health = 9; G_LoadGame(".savegame/doomsav5.dsg"); run(60); CHECK(p->health == 63);
    Watch_TapKey(KEY_F2); run(5); CHECK(!strcmp(Menu_Title(), "SAVE")); shot(o, "11-save"); tap(); run(20);
    CHECK((Watch_State() & ST_PLAYING) && fopen(".savegame/doomsav0.dsg", "rb")); p->health = p->mo->health = 9;
    Watch_TapKey(KEY_F3); run(5); CHECK(!strcmp(Menu_Title(), "LOAD") && !strncmp(Menu_Text(Menu_Selected()), "AUTO", 4)); shot(o, "12-load");
    tap(); run(60); CHECK(p->health == 63);
    // the map: freezes everything, zooms, drags, recentres, and closes with the X or Back
    for (i = 0; i < numlines; i++) if (i % 5) lines[i].flags |= ML_MAPPED;
    fixed_t hx = p->mo->x, hy = p->mo->y; int lt, hash; mobj_t *imp = P_SpawnMobj(hx, hy, ONFLOORZ, MT_TROOPSHOT); imp->momx = FRACUNIT; imp->target = p->mo;
    ammo = p->ammo[am_clip]; i = events[EV_BACK]; swipe(-.95f, 0); CHECK(events[EV_BACK] == i + 1 && p->ammo[am_clip] == ammo && p->readyweapon == wp_pistol);     // back, without a shot
    ammo = p->ammo[am_clip]; a = p->mo->angle; tapat(.2f, -.8f); CHECK(Watch_State() == ST_MAP); CHECK(!strcmp(Hud_MapTitle(), "E1M1: Outer Prison")); shot(o, "13-map");
    lt = leveltime; hash = imp->x; Watch_SetMovement(1, 1); Watch_AddYaw(1); run(100);
    CHECK(leveltime == lt && imp->x == hash && p->mo->x == hx && p->mo->y == hy && p->mo->angle == a);
    ring(50); shot(o, "32-map-close"); ring(-100); ring(-100); shot(o, "33-map-far"); ring(100);
    Watch_PointerDown(.3f, .2f); for (i = 1; i <= 10; i++) Watch_PointerMove(.3f - .05f * i, .2f - .04f * i); Watch_PointerUp(-.2f, -.2f, 0); run(3); shot(o, "34-map-drag");
    Watch_PointerDown(-.3f, 0); Watch_PointerUp(-.3f, 0, 1); Watch_Pinch(1, -.2f, 0, .2f, 0); for (i = 1; i <= 10; i++) Watch_Pinch(0, -.2f - .04f * i, 0, .2f + .04f * i, 0); run(3); shot(o, "36-map-pinch");
    tapat(-.8f, 0); tapat(-.8f, .1f); run(3); shot(o, "37-map-minus"); tapat(.8f, 0); tapat(.7f, 0);
    CHECK(Watch_State() == ST_MAP); Watch_PointerDown(0, 0); Watch_PointerUp(0, 0, 0); run(3); Watch_PointerDown(0, 0); Watch_PointerUp(0, 0, 0); run(1); shot(o, "35-map-centred");
    remove(".savegame/doomsav5.dsg"); Watch_AutoSave(); CHECK(fopen(".savegame/doomsav5.dsg", "rb") && Watch_State() == ST_MAP && leveltime == lt);    // app left with the map open
    Watch_SetMovement(0, 0); tapat(0, -.8f); CHECK(Watch_State() == ST_PLAYING); run(10); CHECK(leveltime > lt && p->ammo[am_clip] == ammo && p->mo->x == hx);
    tapat(.35f, -.75f); CHECK(Watch_State() == ST_MAP); Watch_Back(); run(3); CHECK(Watch_State() == ST_PLAYING); run(30); CHECK(p->ammo[am_clip] == ammo);
    tapat(.2f, -.8f); Watch_Bezel(1); Watch_Bezel(1); run(5); tapat(-.3f, -.75f); run(60); CHECK(Watch_State() == ST_PLAYING && p->readyweapon == wp_pistol);
    Watch_Pause(); run(3); for (i = 0; i < Menu_Count(); i++) CHECK(strcmp(Menu_Text(i), "MAP")); CHECK(!strcmp(Menu_Text(4), "HOW TO PLAY")); Watch_Back(); run(5); CHECK(Watch_State() == ST_PLAYING);
    p->health = p->mo->health = 0; p->playerstate = PST_DEAD; run(20); tap(); run(60); CHECK(p->playerstate == PST_LIVE && p->health == 100);
    for (i = 1; i <= 3; i++)        // doors and switches, on a map with both
    {
        G_DeferedInitNew(sk_baby, 1, i); run(60); p->cheats |= CF_GODMODE;
        if (face(1, 0) && face(11, 0)) break;
    }
    printf("using E1M%d\n", i);
    line_t *l = face(1, 0); CHECK(l); fixed_t shut = l->backsector->ceilingheight; ammo = p->ammo[am_clip];
    run(40); CHECK(l->backsector->ceilingheight == shut); shot(o, "14-door");       // standing still: only offered
    Watch_SetMovement(1, 0); run(60); CHECK(l->backsector->ceilingheight > shut + 40 * FRACUNIT);
    Watch_SetMovement(0, 0); face(11, 0); run(900); CHECK(p->ammo[am_clip] == ammo && !l->backsector->specialdata && l->backsector->ceilingheight == shut);
    Watch_SetControl(CT_AUTO_DOORS, 0); l = face(1, 0); shut = l->backsector->ceilingheight; Watch_SetMovement(.3f, 0); run(50); CHECK(l->backsector->ceilingheight == shut);
    Watch_SetMovement(0, 0); line_t *l2 = face(1, 0); CHECK(l2); printf("door %d then %d, moving %d\n", (int)(l - lines), (int)(l2 - lines), l2->backsector->specialdata != NULL);
    l = l2; run(10); shut = l->backsector->ceilingheight; tapat(0, .8f); run(40); CHECK(l->backsector->ceilingheight > shut); Watch_SetControl(CT_AUTO_DOORS, 1);
    l = face(11, 0); CHECK(l); Watch_SetMovement(.3f, 0); run(60); CHECK(gamestate == GS_LEVEL);    // never ends the level by itself
    Watch_SetMovement(0, 0); face(11, 0); run(10); shot(o, "15-switch"); tapat(0, .8f); run(120); CHECK(p->ammo[am_clip] == ammo); shot(o, "16-stats"); CHECK(gamestate == GS_INTERMISSION); tap(); run(300); CHECK(gamestate == GS_LEVEL && gamemap == i + 1);
    Watch_TapKey(KEY_ESCAPE); run(5); ring(-26); if (strcmp(Menu_Text(Menu_Selected()), "QUIT")) ring(200);
    CHECK(!strcmp(Menu_Text(Menu_Selected()), "QUIT")); tap(); shot(o, "17-quit"); tapat(-.4f, .3f); CHECK(!Watch_HasQuit());
    G_DeferedInitNew(sk_easy, 1, 8); run(60); P_GivePower(p, pw_allmap); p->message = "YOU NEED A BLUE KEY TO OPEN THIS DOOR"; run(3); shot(o, "22-message");
    remove(".savegame/doomsav5.dsg"); Watch_Pause(); run(3); Watch_AutoSave(); CHECK(fopen(".savegame/doomsav5.dsg", "rb"));     // app left while paused
    Watch_Back(); run(5); gameaction = ga_victory; F_StartFinale(); run(900); shot(o, "23-story"); CHECK(gamestate == GS_FINALE);
    G_DeferedInitNew(sk_easy, 1, 1); run(60);
    // calibration, on a fresh level with a first-time player
    G_DeferedInitNew(sk_easy, 1, 1); Watch_SetControl(CT_CAL_DONE, 0); Watch_SetControl(CT_HELP_DONE, 0); run(100); CHECK(Watch_State() == ST_MENU); int lt2 = leveltime; shot(o, "48-help-first"); for (i = 0; i < 7; i++) { tap(); CHECK(Watch_State() == ST_MENU); }
    CHECK(leveltime == lt2); tap(); CHECK(Watch_GetControl(CT_HELP_DONE)); run(100); CHECK(Watch_State() & ST_CALIBRATING);
    CHECK(calibrate(o, 40, -20, -30, 24, .5f));
    printf("cal: dead %d far %d near %d right %d left %d\n", Watch_GetControl(CT_CAL_DEAD), Watch_GetControl(CT_CAL_FAR), Watch_GetControl(CT_CAL_NEAR), Watch_GetControl(CT_CAL_RIGHT), Watch_GetControl(CT_CAL_LEFT));
    CHECK(abs(Watch_GetControl(CT_CAL_DEAD) - 35) <= 3); CHECK(abs(Watch_GetControl(CT_CAL_FAR) - 305) <= 15 && abs(Watch_GetControl(CT_CAL_NEAR) - 135) <= 15);
    CHECK(abs(Watch_GetControl(CT_CAL_LEFT) - 220) <= 15 && abs(Watch_GetControl(CT_CAL_RIGHT) - 169) <= 15); CHECK(!Watch_GetControl(CT_REV_MOVE) && !Watch_GetControl(CT_REV_TURN));
    Watch_SetMovement(.6f, -.5f); run(2); shot(o, "30-cal-try"); Watch_SetMovement(0, 0); tapat(.4f, .5f);
    CHECK((Watch_State() & ST_PLAYING) && Watch_GetControl(CT_CAL_DONE)); run(200); CHECK(Watch_State() & ST_PLAYING);
    Watch_Pause(); run(3); ring(76); tap(); tap(); CHECK(Watch_State() & ST_CALIBRATING);        // again, tilting the opposite way round, shakier
    CHECK(calibrate(NULL, -30, 30, 30, -30, 2)); CHECK(Watch_GetControl(CT_REV_MOVE) && Watch_GetControl(CT_REV_TURN)); CHECK(Watch_GetControl(CT_CAL_DEAD) > 50);
    i = Watch_GetControl(CT_CAL_DEAD); tapat(-.4f, .5f); CHECK(Watch_State() & ST_CALIBRATING); tapat(0, .3f); hold(0, 0, 10, 4); shot(o, "31-cal-shaky");
    tapat(0, .85f); CHECK((Watch_State() & ST_CONTROLS) && !strcmp(Menu_Title(), "CONTROLS")); CHECK(Watch_GetControl(CT_CAL_DEAD) == 35 || abs(Watch_GetControl(CT_CAL_DEAD) - 35) <= 3);   // cancel restores
    CHECK(!Watch_GetControl(CT_REV_MOVE)); Watch_ResetControls(); CHECK(Watch_GetControl(CT_CAL_DEAD) == 60);
    // pinch to fire: learn the pinch, then shots on pinches only
    ring(-49); CHECK(!strcmp(Menu_Text(Menu_Selected()), "PINCH TO FIRE") && !strcmp(Menu_Value(Menu_Selected()), "OFF")); tap(); CHECK(Watch_State() & ST_PINCH); shot(o, "50-pinch-intro"); steady("pinch intro");
    tapat(0, .45f); feel(1.5f, .2f, 1, 0); run(1); shot(o, "51-pinch-still"); feel(1.5f, .2f, 1, 0); for (i = 0; i < 5; i++) { feel(.6f, .5f, 1, 2.2f + i * .3f); if (i == 2) { run(1); shot(o, "52-pinch-learn"); } }
    feel(.3f, 0, 1, 0); feel(.16f, 0, 1, 2.6f); run(1); shot(o, "53-pinch-try"); CHECK(Watch_State() & ST_PINCH); tapat(.4f, .55f);
    CHECK(Watch_GetControl(CT_PINCH) && (Watch_State() & ST_CONTROLS)); printf("pinch level %d\n", Watch_GetControl(CT_PINCH_LEVEL)); CHECK(!strcmp(Menu_Value(Menu_Selected()), "ON")); shot(o, "54-pinch-on");
    Watch_Back(); run(3); Watch_Back(); run(30); CHECK(Watch_State() & ST_PLAYING); p->ammo[am_clip] = 50; p->cheats |= CF_GODMODE;
    feel(8, 4, .8f, 0); printf("false shots: steering %d", 50 - p->ammo[am_clip]); feel(4, 5, 2, 0); printf(", brisk %d", 50 - p->ammo[am_clip]);
    feel(3, 2, 4, 0); printf(", trembling %d\n", 50 - p->ammo[am_clip]); CHECK(p->ammo[am_clip] == 50);         // steering, brisk steering, trembling
    feel(1, 0, 1, 60); CHECK(p->ammo[am_clip] == 50);                                              // a knock on the table
    for (i = 0; i < 10; i++) feel(1, 3, .8f, 2.2f + i % 4 * .3f); printf("10 pinches while steering: %d shots\n", 50 - p->ammo[am_clip]); CHECK(p->ammo[am_clip] == 40);
    ammo = p->ammo[am_clip]; Watch_PointerDown(.4f, -.1f); feel(.05f, 0, 1, 0); Watch_PointerUp(.4f, -.1f, 0); feel(.8f, 0, 1, 2.5f); CHECK(p->ammo[am_clip] == ammo - 1);  // a tap shakes the watch but is one shot
    Watch_SetControl(CT_PINCH, 0); p->cheats &= ~CF_GODMODE; run(30); Watch_Pause(); run(3); ring(76); tap();
    Watch_Back(); run(3); Watch_Back(); run(5); CHECK(Watch_State() & ST_PLAYING);
    remove(".savegame/doomsav5.dsg"); Watch_Pause(); run(3); ring(-24.5f); shot(o, "24-exit"); CHECK(!strcmp(Menu_Text(Menu_Selected()), "SAVE & EXIT")); tap(); CHECK(Watch_HasQuit() && fopen(".savegame/doomsav5.dsg", "rb"));
    printf("unreadable texts: %d\n", text_bad); CHECK(!text_bad);
    printf(fails ? "%d FAILED\n" : "ALL PASSED\n", fails); return fails;
}
