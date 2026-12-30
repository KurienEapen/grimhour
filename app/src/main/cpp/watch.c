#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "doomdef.h"
#include "doomstat.h"
#include "doomkeys.h"
#include "doomgeneric.h"
#include "d_main.h"
#include "g_game.h"
#include "hu_stuff.h"
#include "i_sound.h"
#include "i_system.h"
#include "i_swap.h"
#include "m_controls.h"
#include "m_menu.h"
#include "p_local.h"
#include "r_main.h"
#include "r_state.h"
#include "sounds.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"
#include "p_saveg.h"
#include "watch.h"
#include "third_party/bungee.h"
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "third_party/stb_truetype.h"

extern int messageToPrint, screenblocks;
extern boolean messageNeedsInput;
extern int pagetic;
extern wbstartstruct_t wminfo;

static atomic_int quit_flag;
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// ---------------------------------------------------------------- input

#define QSIZE 64
#define MIN_HOLD_MS 70      // two tics: a shorter tap could vanish between ticcmds
static struct { uint8_t down, key; } queue[QSIZE];
static unsigned q_head, q_tail;
static uint32_t down_at[256];
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;

void Watch_Key(int pressed, int key)
{
    pthread_mutex_lock(&q_lock);
    if (q_tail - q_head < QSIZE)
    {
        queue[q_tail % QSIZE].down = pressed;
        queue[q_tail % QSIZE].key = key;
        q_tail++;
    }
    pthread_mutex_unlock(&q_lock);
}

void Watch_TapKey(int key) { Watch_Key(1, key); Watch_Key(0, key); }

int DG_GetKey(int *pressed, unsigned char *key)
{
    int got = 0;
    pthread_mutex_lock(&q_lock);
    if (q_head != q_tail)
    {
        int d = queue[q_head % QSIZE].down, k = queue[q_head % QSIZE].key;
        uint32_t now = DG_GetTicksMs();
        if (d || menuactive || now - down_at[k] >= MIN_HOLD_MS)
        {
            if (d) down_at[k] = now;
            *pressed = d;
            *key = k;
            q_head++;
            got = 1;
        }
    }
    pthread_mutex_unlock(&q_lock);
    return got;
}

// Calibration steps, in order
enum { CAL_NONE, CAL_INTRO, CAL_STILL, CAL_FORWARD, CAL_BACK, CAL_LEFT, CAL_RIGHT, CAL_CENTRE, CAL_TRY,
       PIN_INTRO, PIN_STILL, PIN_LEARN, PIN_TRY };      // and those for pinch to fire
static atomic_int cal_step;
enum { CAL_OK = 1, CAL_CANCEL, CAL_REDO };
static atomic_int cal_request;              // from the finger to the engine thread

static atomic_int map_open;
int Watch_MapOpen(void) { return map_open; }

int Watch_State(void)
{
    int s = 0;
    if (menuactive) s |= ST_MENU | (cal_step == CAL_NONE ? Menu_IsControls() ? ST_CONTROLS : 0
                                    : cal_step >= PIN_INTRO ? ST_PINCH : cal_step == CAL_TRY ? ST_CONTROLS : ST_CALIBRATING);
    else if (gamestate == GS_DEMOSCREEN) s |= ST_TITLE;
    if (gamestate == GS_LEVEL && usergame && !demoplayback && !menuactive) s |= map_open ? ST_MAP : ST_PLAYING;
    return s;
}

// How to play: 0 = closed, else the page
#define HELP_PAGES 8
static atomic_int help_page, help_closed;
static int help_first_run;

static void HelpGo(int dir)
{
    int to = help_page + dir;
    if (to < 1) return;
    if (to > HELP_PAGES) { help_page = 0; help_closed = 1; }
    else help_page = to;
}

// ---- touch; UI thread only

#define RING 0.80f                          // touches beyond this are on the edge ring
#define RING_STEP 0.42f                     // 24 degrees per step
static enum { P_NONE, P_HOLD, P_RING, P_MENU, P_MAP } ptr;
static float ptr_x, ptr_y, ring_angle, ring_acc;
static int held_key, ring_used, system_ring;
static atomic_int skip_stats;

// ---- the map: a view of its own, in map units, y up
static _Atomic float map_x, map_y, map_radius = 900;         // radius: what the edge of the screen reaches
static float map_box[4], map_widest;        // bounds of the level: left, bottom, right, top
static atomic_int map_wanted, map_touched;
static uint32_t map_since, map_tapped;
#define MAP_CLOSEST 250.0f

static void MapZoom(int dir)                // > 0 is closer
{
    map_radius = clampf(map_radius * (dir > 0 ? 0.8f : 1.25f), MAP_CLOSEST, map_widest);
    map_touched = 1;
}

void Watch_Pinch(int first, float x1, float y1, float x2, float y2)
{
    static float last;
    float apart = fmaxf(hypotf(x2 - x1, y2 - y1), 0.1f), was = map_radius, now;
    if (first || !map_open) { last = apart; map_tapped = 0; return; }
    now = clampf(was * last / apart, MAP_CLOSEST, map_widest);
    last = apart;
    // what is between the fingers stays there
    map_x = clampf(map_x + (x1 + x2) / 2 * (was - now), map_box[0], map_box[2]);
    map_y = clampf(map_y - (y1 + y2) / 2 * (was - now), map_box[1], map_box[3]);
    map_radius = now;
    map_touched = 1;
}

static void MapDrag(float dx, float dy)     // the map follows the finger
{
    map_x = clampf(map_x - dx * map_radius, map_box[0], map_box[2]);
    map_y = clampf(map_y + dy * map_radius, map_box[1], map_box[3]);
    map_touched = 1;
}

static void MapCentre(void)
{
    map_x = players[consoleplayer].mo->x / 65536.0f;
    map_y = players[consoleplayer].mo->y / 65536.0f;
}

static void Step(int dir)
{
    if (help_page) { if (dir < 0 || help_page < HELP_PAGES) HelpGo(dir); return; }
    if (cal_step) return;
    if (map_open) { MapZoom(dir); return; }
    if (menuactive) Watch_TapKey(dir > 0 ? KEY_DOWNARROW : KEY_UPARROW);
    else Watch_TapKey(dir > 0 ? key_nextweapon : key_prevweapon);
}

// The physical bezel, or the touch bezel when it is switched on in the watch's settings.
void Watch_Bezel(int dir)
{
    if (ptr == P_RING) system_ring = ring_used = 1;     // the system is tracking this finger too
    Step(dir);
}

// The nearest visible item before or after item i, or -1. Does not wrap.
static int Neighbour(int i, int dir)
{
    int n = Menu_Count();
    for (i += dir; i >= 0 && i < n; i += dir)
        if (Menu_Status(i) != -1) return i;
    return -1;
}

static atomic_int pause_wanted;
void Watch_Pause(void) { pause_wanted = 1; }

// ---- control settings, kept by the platform between runs
#define CONTROL_DEFAULTS { 5, 5, 5, 5, 0, 0, 0, 1, 1, 0, 60, 180, 180, 180, 180, 0, 0, 100 }
static const int control_default[CT_ALL] = CONTROL_DEFAULTS;
static atomic_int control[CT_ALL] = CONTROL_DEFAULTS;
static atomic_int controls_changed;

int Watch_GetControl(int i) { return i >= 0 && i < CT_ALL ? control[i] : 0; }
void Watch_SetControl(int i, int v)
{
    int cal = i >= CT_CAL_DEAD && i < CT_CAL_DONE;
    int lo = cal ? 10 : i < CT_TOGGLES, hi = cal ? 900 : i < CT_TOGGLES ? 10 : 1;
    if (i < 0 || i >= CT_ALL) return;
    if (i == CT_PINCH_LEVEL) { lo = 20; hi = 3000; }
    control[i] = v < lo ? lo : v > hi ? hi : v;
    controls_changed = 1;
}
void Watch_ResetControls(void)
{
    int i;
    for (i = 0; i < CT_CAL_DONE; i++) Watch_SetControl(i, control_default[i]);
}

void Watch_Back(void)
{
    if (help_page) { HelpGo(HELP_PAGES); return; }
    if (cal_step) { cal_request = CAL_CANCEL; return; }
    if (map_open) { map_open = 0; return; }
    if (menuactive) Watch_TapKey(!messageToPrint && Menu_HasParent() ? KEY_BACKSPACE : KEY_ESCAPE);
}

// ---- sizes people can touch and read: 48 dp, and 12 sp (10 for asides), in units of the screen's radius
static _Atomic float dp_radius = 112.5f, dp_density = 2, font_scale = 1;
void Watch_Display(float density, float font) { dp_density = density; font_scale = clampf(font, 0.8f, 1.3f); }
static float Touch48(void) { return clampf(48 / dp_radius, 0.3f, 0.5f); }
static float CapSize(float sp) { return sp * 0.72f * font_scale / dp_radius; }      // height of Bungee's capitals

static int InUseButton(float x, float y) { return fabsf(x) < 0.5f && y > 1 - Touch48(); }
// pause and map share the top of the screen; on the map all of it is the X
static int InTopButtons(float x, float y) { return fabsf(x) < 0.6f && y < Touch48() - 1; }

static void MenuTap(float x, float y)
{
    if (help_page)
    {
        if (y > 1 - Touch48()) Watch_Back();
        else HelpGo(x < -0.5f ? -1 : 1);
        return;
    }
    if (cal_step)
    {
        int try = cal_step == CAL_TRY || cal_step == PIN_TRY;
        cal_request = y > 1 - Touch48() && !try ? CAL_CANCEL : try && x < 0 ? CAL_REDO : CAL_OK;
        return;
    }

    int sel = Menu_Selected(), slider = Menu_Status(sel) == 2;
    int dir = y < -0.5f ? -1 : y > 1 - 2 * Touch48() ? 1 : 0;

    if (messageToPrint)
        Watch_TapKey(!messageNeedsInput ? KEY_ENTER : x < 0 ? KEY_ESCAPE : key_menu_confirm);
    else if (y > 1 - Touch48()) Watch_Back();
    else if (dir && Neighbour(sel, dir) >= 0)
    {
        int to = Neighbour(sel, dir);
        Step(dir);                                      // tapping a neighbour picks it
        if (Menu_Status(to) == 1 && !Menu_IsControls()) Watch_TapKey(KEY_ENTER);
    }
    else if (slider) Watch_TapKey(x < 0 ? KEY_LEFTARROW : KEY_RIGHTARROW);
    else if (!dir) Watch_TapKey(KEY_ENTER);
}

static void Tap(float x, float y)
{
    if (menuactive) MenuTap(x, y);
    else if (Watch_State() & ST_PLAYING)
        // the use button works even when it is not shown, for finding secrets
        Watch_TapKey(InUseButton(x, y) || players[consoleplayer].playerstate == PST_DEAD ? KEY_USE : KEY_FIRE);
    else if (gamestate == GS_DEMOSCREEN || demoplayback) Watch_TapKey(KEY_ESCAPE);  // open the menu
    else if (gamestate == GS_INTERMISSION) skip_stats = 1;
    else Watch_TapKey(KEY_USE);
}

static atomic_uint pinch_quiet;             // no pinches are felt until then: touches and buzzes shake the watch
static float drag_x, drag_y;
static int map_dragged;

void Watch_PointerDown(float x, float y)
{
    drag_x = x;
    drag_y = y;
    ptr_x = x;
    ptr_y = y;
    ring_used = 0;
    map_dragged = 0;
    if (x * x + y * y > RING * RING || ((Watch_State() & ST_PLAYING) && (InTopButtons(x, y) || InUseButton(x, y))))
    {
        ptr = P_RING;
        ring_angle = atan2f(y, x);
        ring_acc = 0;
    }
    else if (Watch_State() & ST_PLAYING)
    {
        ptr = P_HOLD;
        held_key = players[consoleplayer].playerstate == PST_DEAD ? KEY_USE : KEY_FIRE;
        Watch_Key(1, held_key);
    }
    else ptr = map_open && !InTopButtons(x, y) ? P_MAP : P_MENU;
}

void Watch_PointerMove(float x, float y)
{
    float a, d;
    if (ptr == P_MAP && map_open)
    {
        if (!map_dragged && hypotf(x - ptr_x, y - ptr_y) < 0.06f) return;      // a tap is never quite still
        if (map_dragged) MapDrag(x - drag_x, y - drag_y);
        map_dragged = 1;
        drag_x = x;
        drag_y = y;
        return;
    }
    if (ptr == P_RING && !ring_used && ptr_x < -0.6f && x - ptr_x > 0.4f && fabsf(y - ptr_y) < 0.25f)
    {
        ptr = P_NONE;                                       // a swipe in from the left edge goes back, everywhere
        Platform_Event(EV_BACK, 0);
        return;
    }
    // near the centre the angle is meaningless
    if (ptr != P_RING || system_ring || x * x + y * y < 0.16f) return;
    a = atan2f(y, x);
    d = a - ring_angle;
    if (d > (float)M_PI) d -= 2 * (float)M_PI;
    if (d < -(float)M_PI) d += 2 * (float)M_PI;
    ring_angle = a;
    ring_acc += d;
    for (; ring_acc >= RING_STEP; ring_acc -= RING_STEP) { Step(1); ring_used = 1; }
    for (; ring_acc <= -RING_STEP; ring_acc += RING_STEP) { Step(-1); ring_used = 1; }
}

void Watch_PointerUp(float x, float y, int cancelled)
{
    float dx = x - ptr_x, dy = y - ptr_y;
    int was = ptr;

    ptr = P_NONE;
    pinch_quiet = DG_GetTicksMs() + 250;
    if (was == P_HOLD) Watch_Key(0, held_key);
    if (was == P_HOLD || was == P_NONE || cancelled || ring_used) return;
    if (map_open)
    {
        uint32_t now = DG_GetTicksMs();
        if (map_dragged || fabsf(dx) >= 0.2f || fabsf(dy) >= 0.2f) map_tapped = 0;
        else if (InTopButtons(ptr_x, ptr_y)) map_open = 0;
        else if (fabsf(ptr_y) < 0.26f && fabsf(ptr_x) > 1 - Touch48()) { MapZoom(ptr_x > 0 ? 1 : -1); map_tapped = 0; }
        else if (map_tapped && now - map_tapped < 400) { MapCentre(); map_tapped = 0; }
        else map_tapped = now;
        return;
    }
    if (was == P_MAP) return;                               // closed under the finger
    if (fabsf(dx) < 0.2f && fabsf(dy) < 0.2f)
    {
        if ((Watch_State() & ST_PLAYING) && InTopButtons(ptr_x, ptr_y))
        {
            if (ptr_x < 0) Watch_Pause();
            else map_wanted = 1;
        }
        else Tap(ptr_x, ptr_y);
    }
    else if (was == P_MENU && dx > 0.35f && fabsf(dy) < dx / 2 && help_page <= 1) Platform_Event(EV_BACK, 0);     // to the right is back
    else if (was == P_MENU && menuactive && !messageToPrint)
    {
        if (help_page) { if (dx > 0 || help_page < HELP_PAGES) HelpGo(dx < 0 ? 1 : -1); }
        else if (fabsf(dy) > fabsf(dx)) Step(dy < 0 ? 1 : -1);   // the list follows the finger
    }
}

static _Atomic float move_forward, move_turn;
static atomic_int yaw_units;

void Watch_SetMovement(float f, float t) { move_forward = f; move_turn = t; }
void Watch_AddYaw(float rad) { atomic_fetch_add(&yaw_units, (int)(rad * 65536.0f / 6.2831853f)); }

void Watch_AddMovement(int *forward, short *angleturn)
{
    int yaw = atomic_exchange(&yaw_units, 0);
    if (!(Watch_State() & ST_PLAYING)) return;
    *forward += (int)(clampf(move_forward, -1, 1) * 50);            // 50 = running
    *angleturn += (short)clampf(yaw - clampf(move_turn, -2, 2) * 1150, -8000, 8000);
}

void Watch_Help(void)
{
    help_first_run = 0;
    help_page = 1;
}

static void HelpFrame(void)
{
    if (atomic_exchange(&help_closed, 0))
    {
        Watch_SetControl(CT_HELP_DONE, 1);
        if (help_first_run) Menu_Close();
    }
    if (!control[CT_HELP_DONE] && !help_page && (Watch_State() & ST_PLAYING) && leveltime > TICRATE / 2)
    {
        Menu_OpenPause();                       // holds the game still behind it
        Watch_Help();
        help_first_run = 1;
    }
}

static void MapFrame(void)
{
    int i;
    if (gamestate != GS_LEVEL || !usergame || menuactive) map_open = 0;
    if (!atomic_exchange(&map_wanted, 0) || !(Watch_State() & ST_PLAYING) || !players[consoleplayer].mo) return;
    map_box[0] = map_box[1] = 1e6f;
    map_box[2] = map_box[3] = -1e6f;
    for (i = 0; i < numvertexes; i++)
    {
        float x = vertexes[i].x / 65536.0f, y = vertexes[i].y / 65536.0f;
        map_box[0] = fminf(map_box[0], x); map_box[2] = fmaxf(map_box[2], x);
        map_box[1] = fminf(map_box[1], y); map_box[3] = fmaxf(map_box[3], y);
    }
    map_widest = fmaxf(MAP_CLOSEST, 0.6f * hypotf(map_box[2] - map_box[0], map_box[3] - map_box[1]));
    map_radius = clampf(map_radius, MAP_CLOSEST, map_widest);
    MapCentre();
    map_since = DG_GetTicksMs();
    map_touched = 0;
    map_tapped = 0;
    move_forward = move_turn = 0;
    map_open = 1;
    Platform_Event(EV_TICK, 0);
}

// ---------------------------------------------------------------- calibration

static _Atomic float raw_pitch, raw_roll;       // degrees, as the watch lies in the world
static atomic_int raw_seen;
static float cal_pitch, cal_roll;               // now, relative to the measured rest position
static float cal_dead, cal_rest[2], cal_peak[CAL_TRY], cal_progress;
static float cal_lo[2], cal_hi[2], cal_sum[2], cal_hold;
static int cal_n, cal_shaky, cal_wrong, cal_first_run, cal_backup[CT_ALL];
static uint32_t cal_since;

void Watch_SetAngles(float pitch, float roll) { raw_pitch = pitch; raw_roll = roll; raw_seen = 1; }

static float Wrap(float d) { return d > 180 ? d - 360 : d < -180 ? d + 360 : d; }

static void CalGo(int step)
{
    cal_step = step;
    cal_since = DG_GetTicksMs();
    cal_progress = 0;
    cal_n = 0;
    cal_wrong = 0;
}

void Watch_Calibrate(void)
{
    int i;
    for (i = 0; i < CT_ALL; i++) cal_backup[i] = control[i];
    cal_request = 0;
    cal_first_run = !control[CT_CAL_DONE];
    cal_shaky = 0;
    raw_seen = 0;
    move_forward = move_turn = 0;
    CalGo(CAL_INTRO);
}

static void CalApply(void)
{
    // full speed comes a little before the comfortable limit
#define RANGE(peak) (int)(10 * clampf(fabsf(peak) * 0.85f - cal_dead, 4, 60))
    int fwd = cal_peak[CAL_FORWARD] > 0, right = cal_peak[CAL_RIGHT] > 0, i;
    for (i = 0; i < CT_TOGGLES; i++) if (i != CT_TURN_SPEED) Watch_SetControl(i, 5);
    Watch_SetControl(CT_REV_MOVE, !fwd);        // whatever felt like forward is forward
    Watch_SetControl(CT_REV_TURN, !right);
    Watch_SetControl(CT_CAL_DEAD, (int)(cal_dead * 10));
    Watch_SetControl(CT_CAL_FAR, RANGE(cal_peak[fwd ? CAL_FORWARD : CAL_BACK]));
    Watch_SetControl(CT_CAL_NEAR, RANGE(cal_peak[fwd ? CAL_BACK : CAL_FORWARD]));
    Watch_SetControl(CT_CAL_RIGHT, RANGE(cal_peak[right ? CAL_RIGHT : CAL_LEFT]));
    Watch_SetControl(CT_CAL_LEFT, RANGE(cal_peak[right ? CAL_LEFT : CAL_RIGHT]));
}

static void CalFinish(void)
{
    if (cal_step < PIN_INTRO) Watch_SetControl(CT_CAL_DONE, 1);     // done or declined: do not offer it again
    move_forward = move_turn = 0;
    CalGo(CAL_NONE);
    if (cal_first_run) Menu_Close();
}

// ---- pinch to fire. Thumb and finger meeting send a short, sharp jolt through the wrist. Steering is slow, so
// what is left above about 15 Hz is mostly pinches; how strong they are is learned from the player.

static float pin_in[3], pin_hp1[3], pin_hp2[3], pin_env, pin_peak, pin_len;
static int pin_active, pin_warm;
static _Atomic float pin_noise, pin_start;  // the loudest rest; where a jolt begins while learning
static _Atomic float pin_learned[5];
static atomic_int pin_count, pin_level;
static atomic_uint pin_flash, pin_release;

static void Pinched(float peak)
{
    uint32_t now = DG_GetTicksMs();
    int n = pin_count;
    pin_flash = now | 1;
    pinch_quiet = now + 260;                // one shot each; also outlasts the hand's echo
    if (cal_step == PIN_LEARN && n < 5) { pin_learned[n] = peak; pin_count = n + 1; }
    else if ((Watch_State() & ST_PLAYING) && players[consoleplayer].playerstate == PST_LIVE)
    {
        Watch_Key(1, KEY_FIRE);
        pin_release = (now + 250) | 1;
    }
}

void Watch_Accel(float x, float y, float z, float dt)
{
    float in[3] = { x, y, z }, k, sum = 0, from;
    int i, step = cal_step;
    if (dt <= 0 || dt > 0.1f) { pin_warm = 0; dt = 0.01f; }
    k = tanf(fminf(dt * 47.1f, 0.785f));    // two 15 Hz high-pass stages, right at any sensor rate
    for (i = 0; i < 3; i++)
    {
        float hp, was = pin_hp1[i];
        if (!pin_warm) { pin_in[i] = in[i]; pin_hp1[i] = pin_hp2[i] = was = 0; }
        pin_hp1[i] = (in[i] - pin_in[i] + (1 - k) * was) / (1 + k);
        hp = pin_hp2[i] = (pin_hp1[i] - was + (1 - k) * pin_hp2[i]) / (1 + k);
        pin_in[i] = in[i];
        sum += hp * hp;
    }
    if (!pin_warm) { pin_env = 0; pin_active = 0; }
    pin_warm = 1;
    pin_env = fmaxf(sqrtf(sum), pin_env * expf(-dt / 0.018f));

    if (ptr != P_NONE || (int)(DG_GetTicksMs() - pinch_quiet) < 0) { pin_active = 0; pin_len = 1; return; }
    if (step == PIN_STILL) { if (pin_env > pin_noise) pin_noise = pin_env; return; }
    from = step == PIN_LEARN ? pin_start : (step == PIN_TRY ? pin_level : control[CT_PINCH_LEVEL]) / 100.0f;
    if (!pin_active)
    {
        if (pin_env <= from * 0.5f) pin_len = 0;                // calm again
        if (pin_env <= from || pin_len > 0) return;
        pin_active = 1;
        pin_peak = 0;
    }
    pin_peak = fmaxf(pin_peak, pin_env);
    pin_len += dt;
    if (pin_len > 0.17f) pin_active = 0;                        // shaking, not a pinch
    else if (pin_env < pin_peak * 0.4f || pin_env < from * 0.5f)
    {
        pin_active = 0;
        if (step == PIN_LEARN || pin_peak < from * 9) Pinched(pin_peak);        // harder still is a knock
    }
}

void Watch_PinchSetup(void)
{
    int i;
    for (i = 0; i < CT_ALL; i++) cal_backup[i] = control[i];
    cal_request = 0;
    cal_first_run = cal_shaky = 0;
    CalGo(PIN_INTRO);
}

static void PinchFrame(int ask, float t)    // the setup screens
{
    float v[5], swap;
    int i, j;
    switch (cal_step)
    {
      case PIN_INTRO:
        if (ask) CalGo(PIN_STILL);
        break;
      case PIN_STILL:
        if (!cal_n) { pin_noise = 0; if (t > 0.6f) cal_n = 1; break; }
        cal_progress = clampf((t - 0.6f) / 1.8f, 0, 1);
        if (pin_noise > 1.5f) { cal_shaky = 1; CalGo(PIN_STILL); break; }
        if (cal_progress < 1) break;
        cal_shaky = 0;
        pin_start = fmaxf(pin_noise * 2.5f, 0.35f);
        pin_count = 0;
        CalGo(PIN_LEARN);
        break;
      case PIN_LEARN:
        cal_progress = pin_count / 5.0f;
        if (pin_count < 5) break;
        for (i = 0; i < 5; i++) v[i] = pin_learned[i];
        for (i = 0; i < 4; i++) for (j = i + 1; j < 5; j++) if (v[j] < v[i]) { swap = v[i]; v[i] = v[j]; v[j] = swap; }
        // easily reached by the weaker ones, but clear of the noise; one odd reading is ignored
        pin_level = (int)(100 * fmaxf(v[1] * 0.55f, pin_noise * 1.8f));
        pin_flash = 0;
        CalGo(PIN_TRY);
        break;
      case PIN_TRY:
        if (ask == CAL_REDO) CalGo(PIN_INTRO);
        else if (ask)
        {
            Watch_SetControl(CT_PINCH_LEVEL, pin_level);
            Watch_SetControl(CT_PINCH, 1);
            CalFinish();
        }
        break;
    }
}

static void CalFrame(void)
{
    uint32_t now = DG_GetTicksMs();
    int step = cal_step, ask = atomic_exchange(&cal_request, 0), i;
    float t = (now - cal_since) / 1000.0f, v, other, was;

    if (!step)
    {
        if (!control[CT_CAL_DONE] && control[CT_HELP_DONE] && (Watch_State() & ST_PLAYING) && leveltime > TICRATE) Menu_OpenCalibration();
        return;
    }
    if (ask == CAL_CANCEL)
    {
        for (i = 0; i < CT_ALL; i++) Watch_SetControl(i, cal_backup[i]);
        CalFinish();
        return;
    }
    if (step >= PIN_INTRO) { PinchFrame(ask, t); return; }
    cal_pitch = Wrap(raw_pitch - cal_rest[0]);
    cal_roll = Wrap(raw_roll - cal_rest[1]);

    switch (step)
    {
      case CAL_INTRO:
        if (ask) CalGo(CAL_STILL);
        break;

      case CAL_STILL:                           // rest position and natural wobble
        if (!raw_seen || t < 0.6f) break;       // let the tap's shake settle
        if (!cal_n++)
        {
            cal_rest[0] = raw_pitch; cal_rest[1] = raw_roll;
            for (i = 0; i < 2; i++) cal_lo[i] = cal_hi[i] = cal_sum[i] = 0;
            break;
        }
        cal_progress = clampf((t - 0.6f) / 2.4f, 0, 1);
        for (i = 0; i < 2; i++)
        {
            v = i ? cal_roll : cal_pitch;
            if (v < cal_lo[i]) cal_lo[i] = v;
            if (v > cal_hi[i]) cal_hi[i] = v;
            cal_sum[i] += v;
        }
        v = fmaxf(cal_hi[0] - cal_lo[0], cal_hi[1] - cal_lo[1]);
        if (v > 12) { cal_shaky = 1; CalGo(CAL_STILL); break; }
        if (cal_progress < 1) break;
        for (i = 0; i < 2; i++) cal_rest[i] = Wrap(cal_rest[i] + cal_sum[i] / (cal_n - 1));
        cal_dead = clampf(2.5f + v, 3, 10);
        cal_shaky = 0;
        CalGo(CAL_FORWARD);
        Platform_Event(EV_TICK, 0);
        break;

      case CAL_FORWARD: case CAL_BACK: case CAL_LEFT: case CAL_RIGHT:
        v = step <= CAL_BACK ? cal_pitch : cal_roll;
        other = step <= CAL_BACK ? cal_roll : cal_pitch;
        was = step == CAL_BACK || step == CAL_RIGHT ? cal_peak[step - 1] : 0;   // must be the opposite way
        cal_wrong = t > 1.5f && was * v > 0 && fabsf(v) > cal_dead + 6;
        if (fabsf(v) < cal_dead + 6 || fabsf(v) < fabsf(other) || was * v > 0 || !cal_n || fabsf(v - cal_hold) > fmaxf(3, cal_dead))    // allow for their wobble
        {
            cal_n = 1;                          // not there yet, or still moving
            cal_hold = cal_sum[0] = v;
            cal_since = cal_wrong ? cal_since : now;
            if (was * v > 0) cal_since = now - (uint32_t)(t * 1000);
            cal_progress = 0;
            break;
        }
        cal_sum[0] += v;
        cal_n++;
        cal_progress = clampf(t / 0.8f, 0, 1);
        if (cal_progress < 1) break;
        cal_peak[step] = cal_sum[0] / cal_n;
        CalGo(step + 1);
        Platform_Event(EV_TICK, 0);
        break;

      case CAL_CENTRE:
        if (fabsf(cal_pitch) > cal_dead + 3 || fabsf(cal_roll) > cal_dead + 3) cal_since = now;
        else if ((cal_progress = clampf(t / 0.7f, 0, 1)) >= 1)
        {
            CalApply();
            CalGo(CAL_TRY);
            Platform_Event(EV_TICK, 0);
        }
        break;

      case CAL_TRY:                             // the platform now steers with the new settings
        if (ask == CAL_REDO) { move_forward = move_turn = 0; raw_seen = 0; CalGo(CAL_INTRO); }
        else if (ask) CalFinish();
        break;
    }
}

// ---------------------------------------------------------------- doors and switches

static int show_use;
static line_t *facing;

static int IsDoor(int special)
{
    return special == 1 || (special >= 26 && special <= 28) || (special >= 31 && special <= 34)
        || special == 117 || special == 118;
}

static int IsSwitch(int special)        // the cases P_UseSpecialLine handles, doors aside
{
    static const uint8_t list[] = { 7, 9, 11, 14, 15, 18, 20, 21, 23, 29, 41, 42, 43, 45, 49, 50, 51, 55,
        60, 61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 99, 101, 102, 103, 111, 112, 113, 114, 115, 116,
        122, 123, 127, 131, 132, 133, 134, 135, 136, 137, 138, 139, 140 };
    return special && memchr(list, special, sizeof list) != NULL;
}

// Follows PTR_UseTraverse, but only looks.
static boolean LookTraverse(intercept_t *in)
{
    line_t *l = in->d.line;
    mobj_t *mo = players[consoleplayer].mo;
    if (!l->special)
    {
        P_LineOpening(l);
        return openrange > 0;
    }
    if (P_PointOnLineSide(mo->x, mo->y, l) == 0) facing = l;
    return false;
}

static void DoorsFrame(void)
{
    static uint32_t next_try;
    player_t *p = &players[consoleplayer];
    uint32_t now = DG_GetTicksMs();
    int a, door;

    show_use = 0;
    facing = NULL;
    if (!(Watch_State() & ST_PLAYING) || p->playerstate != PST_LIVE || !p->mo) return;
    a = p->mo->angle >> ANGLETOFINESHIFT;
    P_PathTraverse(p->mo->x, p->mo->y, p->mo->x + (USERANGE >> FRACBITS) * finecosine[a],
                   p->mo->y + (USERANGE >> FRACBITS) * finesine[a], PT_ADDLINES, LookTraverse);
    if (!facing || (facing->flags & ML_SECRET)) return;     // do not give secrets away
    door = IsDoor(facing->special);
    if (door)
    {
        sector_t *s = facing->backsector;
        // leave it alone while it moves or stands open: using it again would shut it
        if (!s || s->specialdata || s->ceilingheight - s->floorheight >= p->mo->height) return;
        if (control[CT_AUTO_DOORS] && move_forward > 0.05f && (int)(now - next_try) >= 0)
        {
            Watch_TapKey(KEY_USE);
            next_try = now + 1500;                          // a locked door says so, but not constantly
        }
    }
    show_use = door || IsSwitch(facing->special);
}

// ---------------------------------------------------------------- health effects

#define LOW_HEALTH 40
static float hurt_glow, beat_glow, beat_phase;
static uint32_t effects_last;
static atomic_int thump_pos = -1;

static void EffectsFrame(void)
{
    static int last_health, last_playing, last_item;
    int playing = Watch_State() & ST_PLAYING, health = players[consoleplayer].health;
    uint32_t now = DG_GetTicksMs();
    float dt = clampf((now - effects_last) / 1000.0f, 0, 0.2f);

    effects_last = now;
    hurt_glow = clampf(hurt_glow - dt * 1.6f, 0, 1);
    beat_glow = clampf(beat_glow - dt * 2.5f, 0, 1);
    if (playing && last_playing && health < last_health)
    {
        int lost = last_health - health;
        hurt_glow = clampf(hurt_glow + 0.4f + lost / 40.0f, 0, 1);
        pinch_quiet = effects_last + 260;
        Platform_Event(EV_HURT, (int)clampf(30 + lost * 2, 0, 100));
    }
    if (playing && health > 0 && health <= LOW_HEALTH)
    {
        // a heartbeat that quickens from 60 to 140 a minute as health runs out
        float danger = 1 - (float)health / LOW_HEALTH;
        beat_phase += dt * (60 + 80 * danger) / 60;
        if (beat_phase >= 1)
        {
            beat_phase = fmodf(beat_phase, 1);
            beat_glow = 0.55f + 0.45f * danger;
            thump_pos = 0;
            if (!control[CT_PINCH]) Platform_Event(EV_BEAT, (int)(40 + 60 * danger));   // constant buzzing would hide pinches
        }
    }
    else beat_phase = 0.9f;
    if (menuactive && Menu_Selected() != last_item) Platform_Event(EV_TICK, 0);
    last_item = Menu_Selected();
    last_health = health;
    last_playing = playing;
}

// ---------------------------------------------------------------- drawing

static uint32_t Tint(uint32_t c, int a)     // blend towards blood red, a = 0..255
{
    int r = c & 255, g = (c >> 8) & 255, b = (c >> 16) & 255;
    r += (190 - r) * a >> 8;
    g -= g * a >> 8;
    b -= b * a >> 8;
    return 0xff000000u | b << 16 | g << 8 | r;
}

// ---- drawing at the watch's own resolution, on top of the scaled game picture

static uint32_t *cv;                        // canvas
static int cv_w, cv_h, cv_stride;
static float cv_r;                          // radius; layout below is in units of it, from the centre
static const uint32_t *cv_pal;
enum { WARM, DULL, ALERT, SHADOW };

#define RGB(r, g, b) (0xff000000u | (uint32_t)(b) << 16 | (g) << 8 | (r))
#define CREAM RGB(255, 226, 150)

static void Blend(int x, int y, uint32_t c, int a)          // a = 0..255
{
    uint32_t *p, o;
    if (x < 0 || x >= cv_w || y < 0 || y >= cv_h || a <= 0) return;
    p = &cv[y * cv_stride + x];
    if (a >= 255) { *p = c; return; }
    o = *p;
    a += a >> 7;
    *p = 0xff000000u | ((((c & 0xff00ff) * a + (o & 0xff00ff) * (256 - a)) >> 8) & 0xff00ff)
       | ((((c & 0xff00) * a + (o & 0xff00) * (256 - a)) >> 8) & 0xff00);
}

// Molten metal: light at the top of the letters, deep orange at the bottom. t = 0..1
static uint32_t Shade(int style, float t)
{
    int r = 255, g = (int)(228 - 128 * t), b = (int)(130 - 95 * t);
    if (style == SHADOW) return 0xff000000u;
    if (style == ALERT) return RGB(255, (int)(110 - 80 * t), (int)(90 - 70 * t));
    if (style == DULL) { r = 190; g = (int)(165 - 85 * t); b = (int)(120 - 75 * t); }
    return RGB(r, g, b);
}

static stbtt_fontinfo font;
static float font_cap;                                      // height of a capital, font units
typedef struct { int ch, px, w, h, x, y; unsigned char *bits; } glyph_t;

static glyph_t *Glyph(int ch, int px)                       // px = capital height in pixels
{
    static glyph_t cache[1024];
    glyph_t *g = &cache[(ch * 131 + px * 7919) & 1023];
    if (g->ch != ch || g->px != px)
    {
        float s = px / font_cap;
        if (g->bits) stbtt_FreeBitmap(g->bits, NULL);
        g->bits = stbtt_GetCodepointBitmap(&font, s, s, ch, &g->w, &g->h, &g->x, &g->y);
        g->ch = ch;
        g->px = px;
    }
    return g;
}

static float Advance(int ch)                                // in capital heights
{
    int adv, lsb;
    stbtt_GetCodepointHMetrics(&font, ch, &adv, &lsb);
    return adv / font_cap;
}

static int Upper(int c) { return c == '\n' ? ' ' : c >= 'a' && c <= 'z' ? c - 32 : (unsigned char)c; }

// Centred on (cx, cy); capitals are `size` tall unless that would exceed width.
#ifdef HOSTTEST
void (*watch_text_seen)(const char *s, int n, float cap_px, float x0, float y0, float x1, float y1, int minor);
#endif

static void FontInit(void)
{
    if (!font_cap)
    {
        int x0, y0, x1, y1;
        stbtt_InitFont(&font, bungee_ttf, 0);
        stbtt_GetCodepointBox(&font, 'H', &x0, &y0, &x1, &y1);
        font_cap = y1;
    }
}

// Never smaller than the user can read, never past the round edge. DULL is for asides.
static void Text(float cx, float cy, float size, float width, const char *s, int len, int style)
{
    float w = 0, pen, edge;
    int i, px, x, y, top;

    FontInit();
    size = fmaxf(size, CapSize(style == DULL ? 10 : 12));
    edge = fminf(fabsf(cy) + size / 2, 0.99f);
    width = fminf(width, 2 * (sqrtf(1 - edge * edge) - fabsf(cx) - 0.03f));
    for (i = 0; i < len && s[i]; i++) w += Advance(Upper(s[i]));
    if (w <= 0) return;
    if (w * size > width) size = width / w;
    px = (int)(size * cv_r + 0.5f);
    if (px < 6) px = 6;
    pen = cv_w / 2.0f + cx * cv_r - w * px / 2;
    top = (int)(cv_h / 2.0f + cy * cv_r - px / 2.0f);
#ifdef HOSTTEST
    if (watch_text_seen && style != SHADOW) watch_text_seen(s, len, px, pen, top, pen + w * px, top + px, style == DULL);
#endif
    for (i = 0; i < len && s[i]; i++)
    {
        glyph_t *g = Glyph(Upper(s[i]), px);
        for (y = 0; g->bits && y < g->h; y++)
        {
            int oy = px + g->y + y;                         // from the top of the capitals
            uint32_t c = Shade(style, clampf((float)oy / px, 0, 1));
            for (x = 0; x < g->w; x++) Blend((int)pen + g->x + x, top + oy, c, g->bits[y * g->w + x]);
        }
        pen += Advance(Upper(s[i])) * px;
    }
}
static void Label(float cx, float cy, float size, float width, const char *s, int style)
{
    Text(cx, cy, size, width, s, strlen(s), style);
}

// Instructions: quiet in colour, but as large as anything that has to be read.
static void Info(float cy, float size, float width, const char *s, int alert)
{
    int n = strlen(s);
    size = fmaxf(size, CapSize(12));
    Text(0, cy, size, width, s, n, alert ? ALERT : DULL);
}

// How much of s fits on a line, breaking at spaces.
static int WrapLine(const char *s, float size, float width)
{
    int i, fit = 0;
    float w = 0;
    FontInit();
    for (i = 0; s[i]; i++)
    {
        if (s[i] == '\n' && s[i + 1] == '\n') return i;
        if (s[i] == ' ' || s[i] == '\n') fit = i;
        w += Advance(Upper(s[i])) * size;
        if (w > width) return fit ? fit : i ? i : 1;
    }
    return i;
}

static void Outlined(float cx, float cy, float size, float width, const char *s, int style)
{
    float d = 0.013f;
    Label(cx - d, cy - d, size, width, s, SHADOW);
    Label(cx + d, cy - d, size, width, s, SHADOW);
    Label(cx - d, cy + d, size, width, s, SHADOW);
    Label(cx + d, cy + d, size, width, s, SHADOW);
    Label(cx, cy, size, width, s, style);
}

// A horizontal pill, or a disc when half == r. Smooth edges.
static void Pill(float cx, float cy, float half, float r, uint32_t c)
{
    float px = cv_w / 2.0f + cx * cv_r, py = cv_h / 2.0f + cy * cv_r, R = r * cv_r, H = half * cv_r;
    int x, y;
    for (y = (int)(py - R) - 1; y <= py + R + 1; y++)
        for (x = (int)(px - H) - 1; x <= px + H + 1; x++)
        {
            float dx = fabsf(x + 0.5f - px) - (H - R), dy = y + 0.5f - py;
            float d = sqrtf((dx > 0 ? dx * dx : 0) + dy * dy);
            Blend(x, y, c, (int)(clampf(R - d + 0.5f, 0, 1) * 255));
        }
}
static void Dot(float cx, float cy, float r, uint32_t c) { Pill(cx, cy, r, r, c); }

static void DrawMessage(void)
{
    char *s = Menu_Message(), *end = strstr(s, "\n\npress"), *e;
    int lines = 1, i;
    if (!end) end = s + strlen(s);
    for (e = s; e < end; e++) lines += *e == '\n';
    for (i = 0; s < end; i++, s = e + 1)
    {
        for (e = s; e < end && *e != '\n'; e++) {}
        Text(0, -0.3f + (i - (lines - 1) / 2.0f) * 0.2f, 0.14f, 1.5f, s, e - s, WARM);
    }
    if (messageNeedsInput)
    {
        Label(-0.42f, 0.35f, 0.2f, 0.6f, "NO", WARM);
        Label(0.42f, 0.35f, 0.2f, 0.6f, "YES", WARM);
    }
    else Label(0, 0.6f, 0.11f, 1.1f, "TAP TO CLOSE", DULL);
}

static void Clear(uint32_t c)
{
    int x, y;
    for (y = 0; y < cv_h; y++) for (x = 0; x < cv_w; x++) cv[y * cv_stride + x] = c;
}

// The rim fills clockwise from the top as a step completes.
static void ProgressRing(float p)
{
    int i;
    for (i = 0; i < 90; i++)
    {
        float a = i / 90.0f * 6.2831853f - 1.5707963f;
        Dot(cosf(a) * 0.95f, sinf(a) * 0.95f, 0.022f, i < p * 90 ? RGB(255, 140, 50) : RGB(60, 28, 18));
    }
}

static void Arrow(float dx, float dy, uint32_t c)       // pointing from the middle to the rim
{
    int i;
    for (i = 0; i <= 60; i++)
    {
        float k = i / 60.0f, half = 0.13f * (1 - k), d = 0.32f + 0.14f * k, u;
        for (u = 0; u <= half; u += 0.005f)
        {
            Dot(dx * d - dy * u, dy * d + dx * u, 0.007f, c);
            Dot(dx * d + dy * u, dy * d - dx * u, 0.007f, c);
        }
    }
}

// Thumb and finger, `gap` apart, and a spark when they meet.
static void PinchPicture(float cy, float s, float gap, int spark)
{
    uint32_t skin = RGB(255, 205, 150), dark = RGB(190, 130, 90);
    int i;
    for (i = 0; i <= 30; i++)               // thumb from the left, finger from the right, both curling up
    {
        float k = i / 30.0f, x = 0.55f * (1 - k), y = 0.5f - 0.75f * k + 0.25f * k * k;
        Dot((-x - gap - 0.1f) * s, cy + y * s, (0.13f - 0.02f * k) * s, k < 0.8f ? dark : skin);
        Dot((x + gap + 0.1f) * s, cy + (y - 0.05f) * s, (0.12f - 0.02f * k) * s, k < 0.8f ? dark : skin);
    }
    for (i = 0; spark && i < 5; i++)
    {
        float a = -2.6f + i * 0.51f;
        int j;
        for (j = 0; j < 10; j++) Dot(cosf(a) * (0.2f + j * 0.018f) * s, cy + (sinf(a) * (0.2f + j * 0.018f) - 0.12f) * s, 0.02f * s, RGB(255, 140, 50));
    }
}

static void DrawPinchSetup(void)
{
    int step = cal_step, lit = pin_flash && DG_GetTicksMs() - pin_flash < 260;
    float w = 0.5f + 0.5f * sinf(DG_GetTicksMs() / 1000.0f * 5);
    char n[8];

    if (step == PIN_INTRO)
    {
        Label(0, -0.6f, 0.12f, 1.4f, "PINCH TO FIRE", WARM);
        PinchPicture(-0.36f, 0.3f, w * 0.12f, w < 0.15f);
        Info(-0.06f, 0.08f, 1.8f, "USE THE HAND THAT", 0);
        Info(0.09f, 0.08f, 1.8f, "WEARS THE WATCH", 0);
        Pill(0, 0.34f, 0.5f, 0.14f, RGB(255, 130, 50));
        Pill(0, 0.34f, 0.48f, 0.12f, RGB(45, 14, 8));
        Label(0, 0.34f, 0.12f, 0.8f, "START", WARM);
        return;
    }
    if (step != PIN_TRY) ProgressRing(cal_progress);
    if (step == PIN_STILL)
    {
        Label(0, -0.3f, 0.17f, 1.5f, "HOLD STILL", WARM);
        Info(0.1f, 0.09f, 1.6f, cal_shaky ? "TOO SHAKY!" : "FINGERS APART", cal_shaky);
    }
    else if (step == PIN_LEARN)
    {
        Label(0, -0.6f, 0.12f, 1.4f, "PINCH FIRMLY", WARM);
        PinchPicture(-0.18f, 0.42f, lit ? 0 : 0.1f, lit);
        snprintf(n, sizeof n, "%d", 5 - pin_count);
        Label(0, 0.28f, 0.2f, 0.5f, n, WARM);
        Info(0.53f, 0.08f, 1.4f, DG_GetTicksMs() - cal_since > 9000 && !pin_count ? "TAP HARDER" : "MORE TIMES", 0);
    }
    else
    {
        Label(0, -0.76f, 0.13f, 0.9f, "TRY IT", WARM);
        PinchPicture(-0.3f, 0.45f, lit ? 0 : 0.1f, lit);
        Label(0, 0.1f, 0.13f, 1.0f, lit ? "BANG!" : "PINCH", lit ? ALERT : DULL);
        Info(0.31f, 0.075f, 1.75f, "TILTING: NO FIRE", 0);
        Label(-0.42f, 0.56f, 0.14f, 0.6f, "REDO", DULL);
        Label(0.42f, 0.56f, 0.14f, 0.6f, "KEEP", WARM);
    }
}

static void DrawCalibration(void)
{
    static const char *name[] = { "", "", "", "TILT FORWARD", "TILT BACK", "TURN LEFT", "TURN RIGHT", "", "" };
    static const signed char ax[] = { 0, 0, 0, 0, 0, -1, 1 }, ay[] = { 0, 0, 0, -1, 1, 0, 0 };
    int step = cal_step;
    float x, y;

    Clear(0xff000000u);
    if (step != CAL_TRY && step != PIN_TRY) Label(0, 0.8f, 0.09f, 0.8f, cal_first_run ? "SKIP" : "CANCEL", DULL);
    if (step >= PIN_INTRO) { DrawPinchSetup(); return; }
    if (step == CAL_INTRO)
    {
        Label(0, -0.6f, 0.15f, 1.3f, "CALIBRATE", WARM);
        Info(-0.24f, 0.095f, 1.75f, "HOLD YOUR WRIST", 0);
        Info(-0.07f, 0.095f, 1.75f, "THE WAY YOU PLAY", 0);
        Pill(0, 0.32f, 0.5f, 0.15f, RGB(255, 130, 50));
        Pill(0, 0.32f, 0.48f, 0.13f, RGB(45, 14, 8));
        Label(0, 0.32f, 0.13f, 0.8f, "START", WARM);
        return;
    }
    if (step == CAL_TRY)
    {
        float d = 0.12f;
        x = clampf(move_turn, -2, 2) / fmaxf(control[CT_TURN_SPEED] * 0.2f, 0.2f);
        y = -clampf(move_forward, -1, 1);
        Label(0, -0.76f, 0.13f, 0.9f, "TRY IT", WARM);
        Dot(0, -0.12f, 0.46f, RGB(110, 60, 40));
        Dot(0, -0.12f, 0.445f, RGB(30, 8, 5));
        Dot(0, -0.12f, d, RGB(75, 38, 26));             // standing still
        Dot(x * 0.37f, -0.12f + y * 0.37f, 0.07f, x || y ? RGB(255, 60, 30) : RGB(220, 220, 220));
        Label(-0.42f, 0.56f, 0.14f, 0.6f, "REDO", DULL);
        Label(0.42f, 0.56f, 0.14f, 0.6f, "DONE", WARM);
        return;
    }
    ProgressRing(cal_progress);
    x = clampf(cal_roll / 45, -1, 1) * 0.29f;
    y = clampf(-cal_pitch / 45, -1, 1) * 0.29f;
    if (step == CAL_STILL)
    {
        Label(0, -0.4f, 0.17f, 1.5f, "HOLD STILL", WARM);
        Info(0.42f, 0.09f, 1.5f, cal_shaky ? "TOO SHAKY!" : "MEASURING", cal_shaky);
        Dot(0, 0, 0.16f, RGB(75, 38, 26));
        if (cal_n > 1) Dot(clampf(cal_roll / 12, -1, 1) * 0.15f, clampf(-cal_pitch / 12, -1, 1) * 0.15f, 0.06f, CREAM);
        return;
    }
    if (step == CAL_CENTRE)
    {
        Label(0, -0.42f, 0.15f, 1.5f, "RELAX", WARM);
        Info(0.45f, 0.09f, 1.5f, "BACK TO START", 0);
        Dot(0, 0, 0.16f, RGB(75, 38, 26));
        Dot(x, y, 0.06f, CREAM);
        return;
    }
    Arrow(ax[step], ay[step], cal_progress > 0 ? RGB(255, 140, 50) : RGB(120, 62, 40));
    Dot(0, 0, 0.13f, RGB(75, 38, 26));
    Dot(x, y, 0.06f, CREAM);
    Label(0, -0.56f, 0.12f, 1.35f, name[step], WARM);
    Info(0.57f, 0.08f, 1.45f, cal_wrong ? "THE OTHER WAY" : cal_progress > 0 ? "HOLD IT THERE" : "NOT TOO FAR", cal_wrong);
}

// One big item in the middle, its neighbours above and below.
static void DrawHelp(void);

static void DrawMenu(void)
{
    int sel = Menu_Selected(), prev = Neighbour(sel, -1), next = Neighbour(sel, 1), i, n = 0, at = 0;
    float u = Touch48(), mid = 0.25f - u, below = 1 - 1.5f * u;      // each in the middle of what it takes to tap it

    if (cal_step) { DrawCalibration(); return; }
    if (help_page) { DrawHelp(); return; }
    if (messageToPrint) { DrawMessage(); return; }
    Label(0, -0.82f, 0.09f, 0.95f, Menu_Title(), DULL);
    Label(0, 0.78f, 0.1f, 0.9f, "< BACK", WARM);
    if (Menu_Status(sel) == 2)
    {
        float vy = -0.13f;
        if (prev >= 0) Label(0, -0.61f, 0.08f, 1.4f, Menu_Text(prev), DULL);
        if (next >= 0) Label(0, 0.45f, 0.08f, 1.5f, Menu_Text(next), DULL);
        Outlined(0, -0.4f, 0.14f, 1.72f, Menu_Text(sel), WARM);
        Outlined(-0.55f, vy, 0.22f, 0.4f, "-", WARM);
        Outlined(0, vy, 0.24f, 0.6f, Menu_Value(sel), WARM);
        Outlined(0.55f, vy, 0.22f, 0.4f, "+", WARM);
        if (Menu_IsControls())
        {
            float t = clampf(move_turn, -2, 2) / 2, f = clampf(move_forward, -1, 1);
            // live preview, clear of the words: where the current tilt would take you
            Dot(0, 0.19f, 0.16f, RGB(110, 60, 40));
            Dot(0, 0.19f, 0.147f, RGB(24, 8, 6));
            Dot(0, 0.19f, 0.04f, RGB(75, 38, 26));
            Dot(t * 0.11f, 0.19f - f * 0.11f, 0.034f, f || t ? RGB(255, 60, 30) : RGB(200, 200, 200));
        }
    }
    else
    {
        if (prev >= 0) Label(0, -0.62f, 0.13f, 1.4f, Menu_Text(prev), DULL);
        if (next >= 0) Label(0, below, 0.13f, 1.5f, Menu_Text(next), DULL);
        Label(0, Menu_Value(sel)[0] ? mid - 0.07f : mid, 0.21f, 1.76f, Menu_Text(sel), WARM);
        Label(0, mid + 0.13f, 0.12f, 0.6f, Menu_Value(sel), WARM);
    }
    for (i = 0; i < Menu_Count(); i++)
        if (Menu_Status(i) != -1) { if (i == sel) at = n; n++; }
    for (i = 0; n > 1 && i < n; i++)            // where we are in the list
    {
        float a = 0.04f + i * 0.075f;           // below the widest words
        Dot(cosf(a) * 0.94f, sinf(a) * 0.94f, i == at ? 0.032f : 0.018f, i == at ? CREAM : 0xff707070u);
    }
}

static void TextOutlined(float y, const char *s, int n)
{
    int i;
    for (i = 0; i < 4; i++)
        Text(i & 1 ? 0.013f : -0.013f, y + (i & 2 ? 0.013f : -0.013f), 0.09f, 1.6f, s, n, SHADOW);
    Text(0, y, 0.09f, 1.6f, s, n, WARM);
}

static void DrawHudMessage(const char *s)
{
    float size = fmaxf(0.09f, CapSize(12));
    int n = WrapLine(s, size, 1.35f), line;
    for (line = 0; *s && line < 4; line++)
    {
        TextOutlined(-0.62f + line * size * 1.45f, s, n);
        s += n;
        while (*s == ' ') s++;
        n = WrapLine(s, size, 1.45f);
    }
}

static void DrawHud(void)
{
    player_t *p = &players[consoleplayer];
    ammotype_t ammo = weaponinfo[p->readyweapon].ammo;
    static const uint32_t key_colour[3] = { 0xffff7040u, 0xff20e0ffu, 0xff3030ffu };   // blue, yellow, red
    char buf[16];
    int i, n = 0;

    snprintf(buf, sizeof buf, "%d", p->health > 0 ? p->health : 0);
    Outlined(-0.6f, 0.4f, 0.17f, 0.62f, buf, p->health <= LOW_HEALTH ? ALERT : WARM);
    if (p->armorpoints)
    {
        snprintf(buf, sizeof buf, "+%d", p->armorpoints);
        Outlined(-0.52f, 0.6f, 0.09f, 0.5f, buf, DULL);
    }
    if (ammo != am_noammo)
    {
        snprintf(buf, sizeof buf, "%d", p->ammo[ammo]);
        Outlined(0.6f, 0.4f, 0.17f, 0.62f, buf, WARM);
    }
    for (i = 0; i < 3; i++)                         // keys held
        if (p->cards[i] || p->cards[i + 3])
        {
            Dot(0.42f + n * 0.12f, 0.6f, 0.05f, 0xff000000u);
            Dot(0.42f + n++ * 0.12f, 0.6f, 0.038f, key_colour[i]);
        }
    if (Hud_Message()[0]) DrawHudMessage(Hud_Message());
}

static void Bar(float cx, float cy, float hw, float hh, uint32_t c)
{
    int x, y, x0 = (int)(cv_w / 2.0f + (cx - hw) * cv_r), x1 = (int)(cv_w / 2.0f + (cx + hw) * cv_r);
    int y0 = (int)(cv_h / 2.0f + (cy - hh) * cv_r), y1 = (int)(cv_h / 2.0f + (cy + hh) * cv_r);
    for (y = y0; y <= y1; y++) for (x = x0; x <= x1; x++) Blend(x, y, c, 255);
}

static void PauseIcon(float cx, float cy, float s)
{
    int i;
    for (i = -1; i <= 1; i += 2)
    {
        Bar(cx + i * 0.055f * s, cy, 0.028f * s + 0.014f, 0.071f * s + 0.014f, 0xff000000u);
        Bar(cx + i * 0.055f * s, cy, 0.028f * s, 0.071f * s, CREAM);
    }
}

// A smooth line, clipped to the screen; `wide` is in the same units as the positions.
static void Line(float ax, float ay, float bx, float by, float wide, uint32_t c)
{
    float d[2] = { bx - ax, by - ay }, p[2] = { ax, ay }, t0 = 0, t1 = 1, m, slope, hw;
    int k, i, j, i0, i1, steep;
    for (k = 0; k < 2; k++)
    {
        float lo, hi, t;
        if (fabsf(d[k]) < 1e-6f) { if (fabsf(p[k]) > 1.02f) return; continue; }
        lo = (-1.02f - p[k]) / d[k];
        hi = (1.02f - p[k]) / d[k];
        if (lo > hi) { t = lo; lo = hi; hi = t; }
        t0 = fmaxf(t0, lo);
        t1 = fminf(t1, hi);
    }
    if (t0 >= t1) return;
    bx = cv_w / 2.0f + (ax + d[0] * t1) * cv_r;
    by = cv_h / 2.0f + (ay + d[1] * t1) * cv_r;
    ax = cv_w / 2.0f + (ax + d[0] * t0) * cv_r;
    ay = cv_h / 2.0f + (ay + d[1] * t0) * cv_r;
    steep = fabsf(by - ay) > fabsf(bx - ax);
    if (steep) { m = ax; ax = ay; ay = m; m = bx; bx = by; by = m; }
    if (ax > bx) { m = ax; ax = bx; bx = m; m = ay; ay = by; by = m; }
    slope = bx - ax > 0.01f ? (by - ay) / (bx - ax) : 0;
    hw = wide * cv_r / 2 * sqrtf(1 + slope * slope);
    i0 = (int)floorf(ax + 0.5f);
    i1 = (int)floorf(bx + 0.5f);
    for (i = i0; i <= i1; i++)
    {
        m = ay + (clampf(i, ax, bx) - ax) * slope;
        for (j = (int)floorf(m - hw - 0.5f); j <= m + hw + 1; j++)
        {
            int a = (int)(255 * clampf(hw + 0.5f - fabsf(j - m), 0, 1));
            if (steep) Blend(j, i, c, a);
            else Blend(i, j, c, a);
        }
    }
}

static void MapIcon(float mx, float my, float s)     // a folded map
{
    static const float x[4] = { -0.105f, -0.035f, 0.035f, 0.105f }, y[4] = { -0.03f, 0.01f, -0.03f, 0.01f };
    int pass, i;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i < 4; i++)
        {
            float w = pass ? 0.02f * s : 0.02f * s + 0.035f, cx = mx + x[i] * s, cy = my + y[i] * s, h = 0.065f * s;
            uint32_t c = pass ? CREAM : 0xff000000u;
            Line(cx, cy - h, cx, cy + h, w, c);
            if (i == 3) continue;
            Line(cx, cy - h, mx + x[i + 1] * s, my + y[i + 1] * s - h, w, c);
            Line(cx, cy + h, mx + x[i + 1] * s, my + y[i + 1] * s + h, w, c);
        }
}

static void DrawMap(void)
{
    player_t *p = &players[consoleplayer];
    float s = 1 / map_radius, ox = map_x, oy = map_y, x, y, a;
    int i, pass;
#define MX(v) (((v) / 65536.0f - ox) * s)
#define MY(v) ((oy - (v) / 65536.0f) * s)
    Clear(0xff000000u);
    for (pass = 0; pass < 3; pass++)        // walls go on top
        for (i = 0; i < numlines; i++)
        {
            line_t *l = &lines[i];
            int kind;
            uint32_t c;
            if (l->flags & ML_DONTDRAW) continue;
            if (!(l->flags & ML_MAPPED))
            {
                if (!p->powers[pw_allmap]) continue;
                kind = 0; c = RGB(95, 85, 85);              // known from a computer map only
            }
            else if (!l->backsector || (l->flags & ML_SECRET)) { kind = 2; c = RGB(255, 90, 40); }
            else if (l->special == 39 || l->special == 97) { kind = 2; c = RGB(90, 200, 120); }      // teleporter
            else if (l->backsector->floorheight != l->frontsector->floorheight) { kind = 0; c = RGB(150, 95, 60); }
            else if (l->backsector->ceilingheight != l->frontsector->ceilingheight) { kind = 1; c = RGB(255, 210, 90); }
            else continue;
            if (kind == pass) Line(MX(l->v1->x), MY(l->v1->y), MX(l->v2->x), MY(l->v2->y), kind ? 0.013f : 0.008f, c);
        }
    // you: always the same size, whatever the zoom
    x = MX(p->mo->x);
    y = MY(p->mo->y);
    a = p->mo->angle / 4294967296.0f * 6.2831853f;
    for (pass = 0; pass < 2; pass++)
        for (i = 0; i <= 12; i++)
        {
            float k = -1 + i / 6.0f, dx = cosf(a), dy = -sinf(a), g = pass ? 1 : 1.35f;
            Line(x - (dx * 0.05f + dy * 0.055f * k) * g, y - (dy * 0.05f - dx * 0.055f * k) * g,
                 x + dx * 0.085f * g, y + dy * 0.085f * g, 0.016f, pass ? RGB(255, 255, 255) : 0xff000000u);
        }
    Dot(0, -0.83f, 0.125f, 0xff000000u);
    Dot(0, -0.83f, 0.11f, RGB(60, 20, 12));
    Line(-0.05f, -0.88f, 0.05f, -0.78f, 0.03f, CREAM);
    Line(-0.05f, -0.78f, 0.05f, -0.88f, 0.03f, CREAM);
    for (i = -1; i <= 1; i += 2)            // zoom buttons
    {
        Dot(i * 0.83f, 0, 0.115f, 0xff000000u);
        Dot(i * 0.83f, 0, 0.1f, RGB(60, 20, 12));
        Line(i * 0.83f - 0.05f, 0, i * 0.83f + 0.05f, 0, 0.03f, CREAM);
        if (i > 0) Line(0.83f, -0.05f, 0.83f, 0.05f, 0.03f, CREAM);
    }
    if (!map_touched && DG_GetTicksMs() - map_since < 4000)
    {
        Outlined(0, 0.4f, 0.08f, 1.5f, "PINCH TO ZOOM", WARM);
        Outlined(0, 0.57f, 0.08f, 1.4f, "DRAG TO MOVE", WARM);
    }
    else
    {
        char *t = Hud_MapTitle(), line[2][40];
        float size = fmaxf(0.075f, CapSize(10));
        int n = WrapLine(t, size, 1.15f);
        snprintf(line[0], sizeof line[0], "%.*s", n, t);
        snprintf(line[1], sizeof line[1], "%s", t[n] ? t + n + 1 : "");
        if (line[1][0]) Outlined(0, 0.73f - 1.45f * size, size, 1.4f, line[0], DULL);
        Outlined(0, 0.73f, size, 1.2f, line[line[1][0] != 0], DULL);
    }
}

static void UseIcon(float cx, float cy, float s)
{
    Pill(cx, cy, 0.27f * s, 0.11f * s, 0xff000000u);
    Pill(cx, cy, 0.255f * s, 0.095f * s, RGB(255, 130, 50));
    Pill(cx, cy, 0.24f * s, 0.08f * s, RGB(35, 12, 8));
    Label(cx, cy, 0.09f * s, 0.4f * s, "USE", WARM);
}

// Story text between episodes, rolling up the screen.
static void DrawStory(const char *s, int count)
{
    float size = fmaxf(0.09f, CapSize(12)), pitch = size * 1.7f, y = 0.45f - count / 60.0f * pitch;
    int n;
    for (; *s; s += n, y += pitch)
    {
        while (*s == ' ' || *s == '\n') { if (s[0] == '\n' && s[1] == '\n') y += 0.1f; s++; }
        n = WrapLine(s, size, 1.35f);
        if (y > -0.68f && y < 0.68f) Text(0, y, size, 1.5f, s, n, WARM);
    }
}

static void DrawStats(void)
{
    wbplayerstruct_t *p = &wminfo.plyr[consoleplayer];
    struct { const char *name; int got, max; } row[] = {
        { "KILLS", p->skills, wminfo.maxkills }, { "ITEMS", p->sitems, wminfo.maxitems },
        { "SECRETS", p->ssecret, wminfo.maxsecret } };
    char buf[32];
    int i, sec = p->stime / TICRATE;

    Label(0, -0.68f, 0.14f, 1.2f, "LEVEL DONE", WARM);
    for (i = 0; i < 3; i++)
    {
        snprintf(buf, sizeof buf, "%d%%", row[i].max > 0 ? row[i].got * 100 / row[i].max : 100);
        Label(-0.36f, -0.36f + i * 0.24f, 0.13f, 0.85f, row[i].name, DULL);
        Label(0.45f, -0.36f + i * 0.24f, 0.13f, 0.6f, buf, WARM);
    }
    snprintf(buf, sizeof buf, "%d:%02d", sec / 60, sec % 60);
    Label(-0.36f, 0.36f, 0.13f, 0.85f, "TIME", DULL);
    Label(0.45f, 0.36f, 0.13f, 0.6f, buf, WARM);
    Label(0, 0.7f, 0.1f, 1.1f, "TAP TO GO ON", DULL);
}

static uint32_t Dim(uint32_t c) { return 0xff000000u | ((c >> 2) & 0x3f3f3f); }

// Scale the game picture onto the canvas, 4:3, `height` of the diameter tall.
static void Picture(const uint8_t *src, float height, int dim)
{
    static short xmap[4096];
    float vh = 2 * cv_r * height, vw = vh * 4 / 3;
    int x, y;
    for (x = 0; x < cv_w; x++)
    {
        float sx = (x + 0.5f - cv_w / 2.0f) / vw * SCREENWIDTH + SCREENWIDTH / 2;
        xmap[x] = sx >= 0 && sx < SCREENWIDTH ? (short)sx : -1;
    }
    for (y = 0; y < cv_h; y++)
    {
        float sy = (y + 0.5f - cv_h / 2.0f) / vh * SCREENHEIGHT + SCREENHEIGHT / 2;
        const uint8_t *line = src + (int)sy * SCREENWIDTH;
        uint32_t *row = cv + y * cv_stride;
        if (sy < 0 || sy >= SCREENHEIGHT) continue;
        for (x = 0; x < cv_w; x++)
            if (xmap[x] >= 0) row[x] = dim ? Dim(cv_pal[line[xmap[x]]]) : cv_pal[line[xmap[x]]];
    }
}

static void RedRing(float glow)
{
    int x, y;
    for (y = 0; y < cv_h; y++)
        for (x = 0; x < cv_w; x++)
        {
            float dx = x - cv_w / 2.0f, dy = y - cv_h / 2.0f, r2 = (dx * dx + dy * dy) / (cv_r * cv_r);
            uint32_t *p = &cv[y * cv_stride + x];
            if (r2 > 0.55f && r2 <= 1.02f) *p = Tint(*p, (int)clampf((r2 - 0.55f) * 2.2f * glow * 245, 0, 245));
        }
}

// A filled convex shape with smooth edges.
static void Poly(const float (*p)[2], int n, float cy, float size, uint32_t top, uint32_t bottom)
{
    float q[32][2], x0 = 1e6f, x1 = -1e6f, y0 = 1e6f, y1 = -1e6f, area = 0;
    int i, x, y;
    for (i = 0; i < n; i++)
    {
        q[i][0] = cv_w / 2.0f + p[i][0] * size * cv_r;
        q[i][1] = cv_h / 2.0f + (cy + p[i][1] * size) * cv_r;
        x0 = fminf(x0, q[i][0]); x1 = fmaxf(x1, q[i][0]);
        y0 = fminf(y0, q[i][1]); y1 = fmaxf(y1, q[i][1]);
    }
    for (i = 0; i < n; i++) area += q[i][0] * q[(i + 1) % n][1] - q[(i + 1) % n][0] * q[i][1];
    for (y = (int)y0 - 1; y <= y1 + 1; y++)
    {
        float t = clampf((y - y0) / (y1 - y0 + 1), 0, 1);
        uint32_t c = 0xff000000u;
        for (i = 0; i < 24; i += 8) c |= (uint32_t)((top >> i & 255) * (1 - t) + (bottom >> i & 255) * t) << i;
        for (x = (int)x0 - 1; x <= x1 + 1; x++)
        {
            float d = 1e6f;
            for (i = 0; i < n; i++)
            {
                float *a = q[i], *b = q[(i + 1) % n], ex = b[0] - a[0], ey = b[1] - a[1];
                d = fminf(d, (ex * (y - a[1]) - ey * (x - a[0])) / hypotf(ex, ey) * (area < 0 ? -1 : 1));
            }
            Blend(x, y, c, (int)(255 * clampf(d + 0.5f, 0, 1)));
        }
    }
}

// The title, on black: a clock whose hands, at ten past ten, are the brows of an angry face.
static void DrawTitle(void)
{
    static const float hour[4][2] = { { 0.082f, 0.057f }, { -0.298f, -0.114f }, { -0.511f, -0.351f }, { -0.213f, -0.237f } }, minute[4][2] = { { -0.081f, 0.059f }, { 0.277f, -0.282f }, { 0.631f, -0.459f }, { 0.354f, -0.177f } };
    static const float left[4][2] = { { -0.130f, 0.130f }, { -0.540f, -0.160f }, { -0.470f, 0.120f }, { -0.310f, 0.190f } }, right[4][2] = { { 0.310f, 0.190f }, { 0.470f, 0.120f }, { 0.540f, -0.160f }, { 0.130f, 0.130f } };
    float now = DG_GetTicksMs() / 1000.0f, pulse = 0.8f + 0.2f * sinf(now * 2.2f), cy = -0.2f;
    int x, y, i;

    for (y = 0; y < cv_h; y++)              // embers glowing below, dark above
        for (x = 0; x < cv_w; x++)
        {
            float dx = (x - cv_w / 2.0f) / cv_r, dy = (y - cv_h / 2.0f) / cv_r - 1.15f;
            float g = clampf(1 - (dx * dx * 0.6f + dy * dy) / 2.4f, 0, 1);
            g = clampf((g - 0.35f) / 0.65f, 0, 1);
            g *= g;
            cv[y * cv_stride + x] = RGB((int)(105 * g), (int)(22 * g), (int)(5 * g));
        }
    for (i = 0; i < 60; i++)
    {
        float a = i * 0.10471976f, s = sinf(a), c = cosf(a), in = i % 15 == 0 ? 0.8f : i % 5 == 0 ? 0.85f : 0.91f;
        Line(s * in, c * in, s * 0.95f, c * 0.95f, i % 5 ? 0.008f : 0.024f, i % 5 ? RGB(120, 45, 25) : RGB(230, 95, 40));
    }
    for (i = 0; i < 36; i++)                // sparks
    {
        float k = fmodf(now * (0.07f + i % 7 * 0.012f) + i * 0.618f, 1), f = (1 - k) * 255;
        float sx = sinf(i * 2.4f) * 0.85f + 0.05f * sinf(now * 1.3f + i), sy = 1 - k * 1.7f;
        Dot(sx, sy, 0.006f + i % 3 * 0.003f, RGB((int)(70 + f * 0.72f), (int)(12 + f * 0.45f), 10));
    }
    Poly(left, 4, cy, 1.1f, RGB((int)(255 * pulse), (int)(190 * pulse), 40), RGB(230, 30, 10));
    Poly(right, 4, cy, 1.1f, RGB((int)(255 * pulse), (int)(190 * pulse), 40), RGB(230, 30, 10));
    Poly(hour, 4, cy, 1.1f, RGB(255, 236, 200), RGB(170, 120, 90));
    Poly(minute, 4, cy, 1.1f, RGB(255, 236, 200), RGB(170, 120, 90));
    Dot(0, cy, 0.05f, RGB(60, 16, 10));
    Dot(0, cy, 0.03f, RGB(255, 170, 70));
    if (!menuactive) Outlined(0, 0.3f, 0.26f, 1.72f, "GRIMHOUR", WARM);
}

// ---- how to play: one animated picture and a few words per page

static void Finger(float x, float y, int down)
{
    if (down)
    {
        float k = fmodf(DG_GetTicksMs() / 700.0f, 1);
        Dot(x, y, 0.085f + 0.05f * k, RGB((int)(150 - 110 * k), (int)(75 - 60 * k), 25));
    }
    Dot(x, y, 0.085f, 0xff000000u);
    Dot(x, y, 0.07f, down ? RGB(255, 215, 150) : RGB(150, 125, 100));
}

// A watch seen from the front, turned about its two axes (radians).
static void WatchShape(float cy, float size, float pitch, float roll, uint32_t screen)
{
    float p[24][2], in[24][2], strap[4][2];
    int i, k;
#define PROJECT(out, X, Y, Z) do { float x_ = (X), y_ = (Y), z_ = (Z), a_ = x_ * cosf(roll) + z_ * sinf(roll), b_ = z_ * cosf(roll) - x_ * sinf(roll), \
        c_ = y_ * cosf(pitch) + b_ * sinf(pitch), d_ = b_ * cosf(pitch) - y_ * sinf(pitch), k_ = 1 / (1 + 0.45f * d_); \
        (out)[0] = a_ * k_; (out)[1] = c_ * k_; } while (0)
    for (k = -1; k <= 1; k += 2)
    {
        PROJECT(strap[0], -0.55f, k * 0.7f, 0); PROJECT(strap[1], 0.55f, k * 0.7f, 0);
        PROJECT(strap[2], 0.42f, k * 1.3f, 0.25f); PROJECT(strap[3], -0.42f, k * 1.3f, 0.25f);
        Poly(strap, 4, cy, size, RGB(75, 45, 35), RGB(55, 30, 24));
    }
    for (i = 0; i < 24; i++)
    {
        float a = i * 0.2617994f;
        PROJECT(p[i], cosf(a), sinf(a), 0);
        PROJECT(in[i], cosf(a) * 0.86f, sinf(a) * 0.86f, -0.05f);
    }
    Poly(p, 24, cy, size, RGB(190, 160, 135), RGB(120, 90, 72));
    Poly(in, 24, cy, size, screen, screen);
}

static void DrawHelp(void)
{
    static const struct { const char *title, *text; } page[HELP_PAGES] = {
        { "MOVE", "Tilt forward to run, back to retreat." },
        { "TURN", "Tilt to a side. More tilt, faster turn." },
        { "FIRE", "Hold the screen. Or turn on pinch in Controls." },
        { "WEAPONS", "Circle the edge with a finger." },
        { "DOORS", "Walk into doors. Tap USE on switches." },
        { "MAP", "Tap the map icon. The game waits." },
        { "MAP ZOOM", "Pinch or circle the edge. Drag to move." },
        { "PAUSE & SAVE", "Tap pause to save. Leaving saves too." } };
    int n = help_page, i, len;
    float t = DG_GetTicksMs() / 1000.0f, w = sinf(t * 2.2f), cy = -0.27f, y = 0.17f, a, d, size = fmaxf(0.085f, CapSize(12));
    uint32_t screen = RGB(28, 8, 6), hot = RGB(255, 140, 50), dim = RGB(110, 60, 40);
    const char *s;

    if (n < 1 || n > HELP_PAGES) return;
    Clear(0xff000000u);
    Label(0, -0.73f, 0.11f, 1.2f, page[n - 1].title, WARM);
    switch (n)
    {
      case 1: case 2:
        WatchShape(cy - 0.02f, 0.2f, n == 1 ? w * 0.75f : 0, n == 2 ? -w * 0.75f : 0, screen);
        for (i = -1; i <= 1; i += 2)
        {
            float ax = n == 2 ? i : 0, ay = n == 1 ? -i : 0, r0 = n == 1 ? 0.26f : 0.42f;
            float head[3][2] = { { ax * (r0 + 0.12f), ay * (r0 + 0.12f) }, { ax * r0 - ay * 0.1f, ay * r0 + ax * 0.1f },
                                 { ax * r0 + ay * 0.1f, ay * r0 - ax * 0.1f } };
            uint32_t c = w * i > 0.35f ? hot : dim;
            if (n == 1) for (len = 0; len < 3; len++) head[len][0] += 0.45f;
            Poly(head, 3, cy, n == 1 ? 0.8f : 1, c, c);
        }
        break;
      case 3:
        WatchShape(cy, 0.27f, 0, 0, screen);
        for (i = 0; i < 8; i++)
        {
            a = i * 0.785398f + (int)(t * 8) % 2 * 0.39f;
            if (w > -0.6f) Line(cosf(a) * 0.12f, cy + sinf(a) * 0.12f, cosf(a) * 0.2f, cy + sinf(a) * 0.2f, 0.02f, hot);
        }
        Finger(0, cy, w > -0.6f);
        break;
      case 4:
        WatchShape(cy, 0.29f, 0, 0, screen);
        a = t * 2;
        for (i = 12; i > 0; i--)
            Dot(cosf(a - i * 0.12f) * 0.25f, cy + sinf(a - i * 0.12f) * 0.25f, 0.035f, RGB(255 - i * 17, 140 - i * 10, 50 - i * 3));
        Finger(cosf(a) * 0.25f, cy + sinf(a) * 0.25f, 0);
        Label(0, cy, 0.13f, 0.3f, (int)(a / 3.1415927f) % 2 ? "2" : "3", WARM);
        break;
      case 5:
        d = clampf(0.5f + w * 0.9f, 0, 1);              // a door that slides up, and the button
        Bar(-0.38f, cy, 0.22f, 0.28f, dim);
        Bar(-0.38f, cy, 0.17f, 0.24f, 0xff000000u);
        if (d < 0.97f) Bar(-0.38f, cy - 0.24f * d, 0.17f, 0.24f * (1 - d), RGB(150, 110, 85));
        UseIcon(0.34f, cy - 0.05f, 1);
        Finger(0.4f, cy + 0.13f - (w > 0 ? 0.06f : 0), w > 0);
        break;
      case 6:
        MapIcon(0, cy - 0.05f, 2.2f);
        Finger(0.12f, cy + 0.2f - (w > 0 ? 0.08f : 0), w > 0);
        break;
      case 7:
        d = 0.16f + 0.1f * w;
        for (i = 0; i < 4; i++)                         // rooms that grow as the fingers part
        {
            float k = d * 1.1f, rx = (i % 2 * 2 - 1) * k * 0.75f, ry = (i / 2 * 2 - 1) * k * 0.6f, hw = k * 0.55f, hh = k * 0.42f;
            Line(rx - hw, cy + ry - hh, rx + hw, cy + ry - hh, 0.014f, hot); Line(rx + hw, cy + ry - hh, rx + hw, cy + ry + hh, 0.014f, hot);
            Line(rx + hw, cy + ry + hh, rx - hw, cy + ry + hh, 0.014f, hot); Line(rx - hw, cy + ry + hh, rx - hw, cy + ry - hh, 0.014f, hot);
        }
        Finger(-d - 0.12f, cy + d * 0.7f + 0.05f, 1);
        Finger(d + 0.12f, cy - d * 0.7f - 0.05f, 1);
        break;
      case 8:
        PauseIcon(0, cy - 0.05f, 2.4f);
        Finger(0.1f, cy + 0.2f - (w > 0 ? 0.08f : 0), w > 0);
        break;
    }
    for (s = page[n - 1].text; *s; s += len, y += size * 1.4f)
    {
        while (*s == ' ') s++;
        len = WrapLine(s, size, 2 * sqrtf(1 - (y + size) * (y + size)) - 0.12f);
        Text(0, y, size, 1.9f, s, len, WARM);
    }
    Label(0, 0.8f, 0.09f, 0.8f, n == HELP_PAGES ? help_first_run ? "PLAY" : "DONE" : help_first_run ? "SKIP" : "< BACK", n == HELP_PAGES ? WARM : DULL);
    for (i = -1; i <= 1; i += 2)                        // previous and next
        if (i > 0 || n > 1)
        {
            Line(i * 0.8f, cy - 0.09f, i * 0.88f, cy, 0.03f, CREAM);
            Line(i * 0.88f, cy, i * 0.8f, cy + 0.09f, 0.03f, CREAM);
        }
    for (i = 0; i < HELP_PAGES; i++)
    {
        a = (i - (HELP_PAGES - 1) / 2.0f) * 0.1f;
        Dot(sinf(a) * 0.93f, -cosf(a) * 0.93f, i == n - 1 ? 0.028f : 0.016f, i == n - 1 ? CREAM : 0xff707070u);
    }
}

void Watch_Present(const uint8_t *src, const uint32_t *pal)
{
    int playing = Watch_State() & ST_PLAYING;
    float glow = hurt_glow > beat_glow ? hurt_glow : beat_glow;

    if (!(cv = Platform_LockFrame(&cv_w, &cv_h, &cv_stride))) return;
    if (cv_w > 4096) cv_w = 4096;
    cv_r = (cv_w < cv_h ? cv_w : cv_h) / 2.0f;
    cv_pal = pal;
    dp_radius = cv_r / dp_density;

    if (gamestate == GS_DEMOSCREEN)
    {
        DrawTitle();
        if (!menuactive) Outlined(0, 0.62f, 0.09f, 1.35f, "TAP TO START", WARM);
        else
        {
            int x, y;
            for (y = 0; y < cv_h; y++) for (x = 0; x < cv_w; x++) cv[y * cv_stride + x] = Dim(cv[y * cv_stride + x]);
            DrawMenu();
        }
    }
    else if (menuactive) { Picture(src, 1, 1); DrawMenu(); }
    else if (gamestate == GS_INTERMISSION) { Clear(0xff000000u); DrawStats(); }
    else if (gamestate == GS_FINALE)
    {
        int count;
        char *story = Finale_Text(&count);
        if (story) { Clear(0xff000000u); DrawStory(story, count); }
        else { Picture(src, 1, 1); Picture(src, 0.6f, 0); }         // artwork: show all of it
    }
    else if (Watch_State() & ST_MAP) DrawMap();
    else Picture(src, 1, 0);
    if (playing && glow > 0.02f) RedRing(glow);
    if (playing) { DrawHud(); PauseIcon(-0.2f, -0.83f, 1); MapIcon(0.2f, -0.82f, 1); if (show_use) UseIcon(0, 0.8f, 1); }
    Platform_UnlockFrame();
}

void DG_Init(void) {}
void DG_DrawFrame(void) {}
void DG_SetWindowTitle(const char *t) { (void)t; }

// ---------------------------------------------------------------- sound

#define VOICES 16
static struct { const uint8_t *data; uint32_t len, rate; double pos; int l, r; } voice[VOICES];
static pthread_mutex_t snd_lock = PTHREAD_MUTEX_INITIALIZER;

static boolean SndInit(boolean prefix) { (void)prefix; return true; }
static void SndNothing(void) {}
static int SndLump(sfxinfo_t *s)
{
    char name[16];
    if (s->link) s = s->link;
    snprintf(name, sizeof name, "ds%s", s->name);
    return W_CheckNumForName(name);
}
static void SndParams(int c, int vol, int sep)
{
    if (c < 0 || c >= VOICES) return;
    pthread_mutex_lock(&snd_lock);
    voice[c].l = (254 - sep) * vol / 127;
    voice[c].r = sep * vol / 127;
    pthread_mutex_unlock(&snd_lock);
}
static void SndStop(int c)
{
    if (c < 0 || c >= VOICES) return;
    pthread_mutex_lock(&snd_lock);
    voice[c].data = NULL;
    pthread_mutex_unlock(&snd_lock);
}
static int SndStart(sfxinfo_t *s, int c, int vol, int sep)
{
    const uint8_t *d;
    uint32_t len, lump_len;
    if (c < 0 || c >= VOICES || s->lumpnum < 0) return -1;
    lump_len = W_LumpLength(s->lumpnum);
    d = W_CacheLumpNum(s->lumpnum, PU_STATIC);      // static: the audio thread reads it
    if (lump_len < 8 || d[0] != 3 || d[1] != 0) return -1;
    len = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24;
    if (len > lump_len - 8 || len <= 48) return -1;
    SndStop(c);
    SndParams(c, vol, sep);
    pthread_mutex_lock(&snd_lock);
    voice[c].rate = d[2] | d[3] << 8;
    voice[c].len = len - 32;
    voice[c].pos = 0;
    voice[c].data = d + 24;                         // header + 16 bytes of padding
    pthread_mutex_unlock(&snd_lock);
    return c;
}
static boolean SndPlaying(int c)
{
    boolean r;
    if (c < 0 || c >= VOICES) return false;
    pthread_mutex_lock(&snd_lock);
    r = voice[c].data != NULL;
    pthread_mutex_unlock(&snd_lock);
    return r;
}

void Watch_Mix(int16_t *out, int frames, int rate)
{
    int i, c;
    pthread_mutex_lock(&snd_lock);
    for (i = 0; i < frames; i++)
    {
        int l = 0, r = 0, t = thump_pos;
        for (c = 0; c < VOICES; c++)
        {
            uint32_t p = (uint32_t)voice[c].pos;
            int s;
            if (!voice[c].data) continue;
            if (p >= voice[c].len) { voice[c].data = NULL; continue; }
            s = (voice[c].data[p] - 128) * 128;
            l += s * voice[c].l / 255;
            r += s * voice[c].r / 255;
            voice[c].pos += (double)voice[c].rate / rate;
        }
        if (t >= 0)                                 // synthesised lub-dub
        {
            float s = (float)t / rate, u = s < 0.16f ? s : s - 0.16f;
            float v = sinf(6.2831853f * 75 * u) * expf(-u * 28) * (s < 0.16f ? 1 : 0.7f);
            l += (int)(v * 14000);
            r += (int)(v * 14000);
            atomic_compare_exchange_strong(&thump_pos, &t, s > 0.4f ? -1 : t + 1);
        }
        out[2 * i] = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
        out[2 * i + 1] = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
    }
    pthread_mutex_unlock(&snd_lock);
}

int use_libsamplerate;
float libsamplerate_scale = 0.65f;
void I_InitTimidityConfig(void) {}
static snddevice_t devices[] = { SNDDEVICE_SB };
sound_module_t DG_sound_module = { devices, 1, SndInit, SndNothing, SndLump, SndNothing,
                                   SndParams, SndStart, SndStop, SndPlaying, NULL };
music_module_t DG_music_module;                     // unused: started with -nomusic

// ---------------------------------------------------------------- lifecycle

char *Watch_SaveName(void)
{
    static char name[24];
    if (gamemode == commercial) snprintf(name, sizeof name, "MAP%02d", gamemap);
    else snprintf(name, sizeof name, "E%dM%d", gameepisode, gamemap);
    return name;
}

void Watch_Quit(void) { quit_flag = 1; Platform_Event(EV_QUIT, 0); }
int Watch_HasQuit(void) { return quit_flag; }

void Watch_Start(const char *iwad)
{
    static char *argv[] = { "grimhour", "-iwad", NULL, "-nomusic", "-nogui", "-mb", "48", NULL };
    argv[2] = strdup(iwad);
    doomgeneric_Create(7, argv);
    key_nextweapon = ']';
    key_prevweapon = '[';
    screenblocks = 11;                              // full view: the status bar would be cropped
    R_SetViewSize(screenblocks, detailLevel);
}

static atomic_int exit_wanted;
void Watch_Exit(void) { exit_wanted = 1; }

static atomic_int resume_step;
void Watch_Resume(void) { resume_step = 1; }
int Watch_InGame(void)
{
    return gamestate == GS_LEVEL && usergame && !demoplayback && players[consoleplayer].playerstate == PST_LIVE;
}

static void ResumeFrame(void)
{
    static uint32_t since;
    if (resume_step == 1 && gamestate == GS_DEMOSCREEN)
    {
        char *name = P_SaveGameFile(AUTOSAVE_SLOT);
        FILE *f = fopen(name, "rb");
        resume_step = f ? 2 : 0;
        since = DG_GetTicksMs();
        if (!f) return;
        fclose(f);
        G_LoadGame(name);
    }
    else if (resume_step == 2 && Watch_InGame()) { resume_step = 0; Menu_OpenPause(); }
    else if (resume_step == 2 && DG_GetTicksMs() - since > 5000) resume_step = 0;
}

void Watch_Frame(void)
{
    ResumeFrame();
    if (atomic_exchange(&pause_wanted, 0)) Menu_OpenPause();
    MapFrame();
    HelpFrame();
    if (atomic_exchange(&controls_changed, 0)) Platform_Event(EV_SETTING, 0);
    if (exit_wanted)
    {
        Watch_AutoSave();
        I_Quit();
        return;
    }
    static int frames;
    EffectsFrame();
    DoorsFrame();
    CalFrame();
    if (pin_release && (int)(DG_GetTicksMs() - pin_release) >= 0)
    {
        pin_release = 0;
        if (ptr != P_HOLD) Watch_Key(0, KEY_FIRE);
    }
    if (gamestate == GS_DEMOSCREEN) pagetic = 1000;     // stay on the title: no demos or credits
    if (gamestate != GS_INTERMISSION) skip_stats = 0;
    else if (skip_stats && ++frames % 6 == 0) Watch_TapKey(KEY_USE);
    doomgeneric_Tick();
}

// Watches put apps to sleep without warning, so progress is saved to the last slot.
void Watch_AutoSave(void)
{
    static char name[24];
    uint32_t start;
    if (gamestate != GS_LEVEL || !usergame || demoplayback || netgame
        || players[consoleplayer].playerstate != PST_LIVE) return;
    snprintf(name, sizeof name, "AUTO %s", Watch_SaveName());
    G_SaveGame(AUTOSAVE_SLOT, name);
    for (start = DG_GetTicksMs(); DG_GetTicksMs() - start < 250;) doomgeneric_Tick();
}
