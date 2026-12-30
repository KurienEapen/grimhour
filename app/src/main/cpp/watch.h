// Watch layer: everything Grimhour adds to the engine. Portable C, no Android here.
#ifndef WATCH_H
#define WATCH_H
#include <stdint.h>

enum { EV_BEAT, EV_HURT, EV_TICK, EV_QUIT, EV_SETTING, EV_ABOUT, EV_BACK };        // Platform_Event types
enum { ST_PLAYING = 1, ST_MENU = 2, ST_TITLE = 4, ST_CONTROLS = 8, ST_CALIBRATING = 16, ST_MAP = 32, ST_PINCH = 64 };
// Controls: levels 1..10 first, then on/off. Java and the menu in m_menu.c use the same order.
enum { CT_MOVE_SENS, CT_TURN_SENS, CT_TURN_SPEED, CT_DEAD_ZONE,
       CT_REV_MOVE, CT_REV_TURN, CT_BODY, CT_AUTO_DOORS, CT_FLICK, CT_PINCH, CT_COUNT, CT_TOGGLES = CT_REV_MOVE,
       // measured by the calibration, in tenths of a degree: the dead zone, then how far past it
       // is full speed when tilting the far edge down, up, the right side down, the left side down
       CT_CAL_DEAD = CT_COUNT, CT_CAL_FAR, CT_CAL_NEAR, CT_CAL_RIGHT, CT_CAL_LEFT,
       CT_CAL_DONE, CT_HELP_DONE,
       CT_PINCH_LEVEL,      // how sharp this player's pinch is, in hundredths of m/s2
       CT_ALL };                         // Watch_State bits

// --- called by the engine
void Watch_Present(const uint8_t *indexed, const uint32_t *palette);
void Watch_AddMovement(int *forward, short *angleturn);
char *Watch_SaveName(void);
void Watch_Quit(void);
int  Watch_MapOpen(void);                                       // the game stands still meanwhile

// --- the engine's menu (end of m_menu.c)
int  Menu_Count(void);
int  Menu_Selected(void);
int  Menu_Status(int i);
char *Menu_Text(int i);
char *Menu_Value(int i);
char *Menu_Title(void);
char *Menu_Message(void);
int  Menu_HasParent(void);
int  Menu_IsControls(void);
void Menu_OpenPause(void);
void Menu_OpenCalibration(void);
void Menu_Close(void);
char *Hud_Message(void);
char *Hud_MapTitle(void);
char *Finale_Text(int *count);
#define AUTOSAVE_SLOT 5

// --- called by the platform, any thread
void Watch_Key(int pressed, int key);
void Watch_TapKey(int key);
// Touch positions are relative to the centre of the screen, 1 = the edge; y points down.
void Watch_PointerDown(float x, float y);
void Watch_PointerMove(float x, float y);
void Watch_PointerUp(float x, float y, int cancelled);
void Watch_Pinch(int first, float x1, float y1, float x2, float y2);     // two fingers; first = they just landed
void Watch_Pause(void);
int  Watch_GetControl(int i);
void Watch_SetControl(int i, int value);
void Watch_ResetControls(void);
void Watch_SetAngles(float pitch, float roll);                  // while ST_CALIBRATING: degrees, > 0 is far edge / right side down
void Watch_Help(void);                                          // show how to play, over the menu; engine thread
void Watch_PinchSetup(void);                                    // engine thread
// Raw accelerometer, while ST_PINCH or playing with CT_PINCH on: m/s2, and seconds since the last reading.
void Watch_Accel(float x, float y, float z, float dt);
void Watch_Calibrate(void);                                     // engine thread
void Watch_Back(void);                                          // leave the map or the current menu page
void Watch_Exit(void);                                          // save progress, then quit
void Watch_Bezel(int direction);
void Watch_Display(float density, float font_scale);            // pixels per dp, and the user's font size setting
int  Watch_InGame(void);                                        // there is progress to come back to
void Watch_Resume(void);                                        // after the start: reopen the automatic save, paused
#ifdef HOSTTEST
extern void (*watch_text_seen)(const char *s, int n, float cap_px, float x0, float y0, float x1, float y1, int minor);
#endif
void Watch_SetMovement(float forward, float turn);              // forward -1..1; turn -2..2, > 0 is right
void Watch_AddYaw(float radians);                               // > 0 is left
int  Watch_State(void);
void Watch_Mix(int16_t *stereo, int frames, int rate);

// --- called by the platform, engine thread only
void Watch_Start(const char *iwad);
void Watch_Frame(void);
void Watch_AutoSave(void);
int  Watch_HasQuit(void);

// --- the platform provides
void Platform_Event(int type, int strength);                    // strength 0..100, engine thread
// Return a w*h RGBA surface to draw on (stride in pixels), or NULL to skip the frame.
uint32_t *Platform_LockFrame(int *w, int *h, int *stride);
void Platform_UnlockFrame(void);
#endif
