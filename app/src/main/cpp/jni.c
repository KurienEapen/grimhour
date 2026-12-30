#include <aaudio/AAudio.h>
#include <android/log.h>
#include <android/native_window_jni.h>
#include <jni.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include "watch.h"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "Grimhour", __VA_ARGS__)
#define FN(name) JNIEXPORT void JNICALL Java_com_grimhour_Engine_##name

static JavaVM *vm;
static JNIEnv *engine_env;
static jclass engine_class;
static jmethodID on_event;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;
static int want_pause, want_save;       // guarded by lock
static pthread_mutex_t win_lock = PTHREAD_MUTEX_INITIALIZER;
static ANativeWindow *window;           // guarded by win_lock

// ---- clock: stops while paused, so the game does not fast-forward on resume
static uint64_t paused_ms;
static uint64_t RealMs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000ull + t.tv_nsec / 1000000;
}
uint32_t DG_GetTicksMs(void) { return (uint32_t)(RealMs() - paused_ms); }
void DG_SleepMs(uint32_t ms) { usleep(ms * 1000); }

void Platform_Event(int type, int strength)
{
    if (engine_env) (*engine_env)->CallStaticVoidMethod(engine_env, engine_class, on_event, type, strength);
}

// ---- video
uint32_t *Platform_LockFrame(int *w, int *h, int *stride)
{
    ANativeWindow_Buffer b;
    pthread_mutex_lock(&win_lock);
    if (window && ANativeWindow_lock(window, &b, NULL) == 0)
    {
        *w = b.width; *h = b.height; *stride = b.stride;
        return b.bits;                  // win_lock stays held until UnlockFrame
    }
    pthread_mutex_unlock(&win_lock);
    return NULL;
}
void Platform_UnlockFrame(void)
{
    ANativeWindow_unlockAndPost(window);
    pthread_mutex_unlock(&win_lock);
}

// ---- audio
static AAudioStream *stream;
static atomic_int stream_lost;

static aaudio_data_callback_result_t Audio(AAudioStream *s, void *u, void *out, int32_t n)
{
    (void)u;
    Watch_Mix(out, n, AAudioStream_getSampleRate(s));
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
static void AudioError(AAudioStream *s, void *u, aaudio_result_t e)
{
    (void)s; (void)u; (void)e;
    stream_lost = 1;                    // e.g. headphones connected: reopen on the engine thread
}
static void AudioStop(void)
{
    if (stream) AAudioStream_close(stream);
    stream = NULL;
}
static void AudioStart(void)
{
    AAudioStreamBuilder *b;
    AudioStop();
    stream_lost = 0;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return;
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, Audio, NULL);
    AAudioStreamBuilder_setErrorCallback(b, AudioError, NULL);
    if (AAudioStreamBuilder_openStream(b, &stream) != AAUDIO_OK
        || AAudioStream_requestStart(stream) != AAUDIO_OK)
    {
        LOG("no audio output");
        AudioStop();
    }
    AAudioStreamBuilder_delete(b);
}

// ---- engine thread
static void *LogPump(void *arg)
{
    FILE *f = fdopen((int)(intptr_t)arg, "r");
    char line[512];
    while (fgets(line, sizeof line, f)) LOG("%s", line);
    return NULL;
}

static void WaitWhilePaused(void)
{
    int save;
    pthread_mutex_lock(&lock);
    if (want_pause)
    {
        save = want_save;
        want_save = 0;
        pthread_mutex_unlock(&lock);
        if (save) Watch_AutoSave();
        AudioStop();
        uint64_t t = RealMs();
        pthread_mutex_lock(&lock);
        while (want_pause)
        {
            if (want_save)              // left the app from the pause menu
            {
                want_save = 0;
                paused_ms += RealMs() - t;
                pthread_mutex_unlock(&lock);
                Watch_AutoSave();
                pthread_mutex_lock(&lock);
                t = RealMs();
                continue;
            }
            pthread_cond_wait(&wake, &lock);
        }
        paused_ms += RealMs() - t;
        pthread_mutex_unlock(&lock);
        AudioStart();
        return;
    }
    pthread_mutex_unlock(&lock);
}

static void *Main(void *arg)
{
    (*vm)->AttachCurrentThread(vm, &engine_env, NULL);
    Watch_Start(arg);
    AudioStart();
    while (!Watch_HasQuit())
    {
        WaitWhilePaused();
        if (stream_lost) AudioStart();
        Watch_Frame();
    }
    AudioStop();
    engine_env = NULL;
    (*vm)->DetachCurrentThread(vm);
    return NULL;
}

FN(start)(JNIEnv *env, jclass c, jstring dir, jstring iwad)
{
    pthread_t t;
    int fd[2];
    static char path[1024];
    const char *d = (*env)->GetStringUTFChars(env, dir, NULL), *w = (*env)->GetStringUTFChars(env, iwad, NULL);
    (*env)->GetJavaVM(env, &vm);
    engine_class = (*env)->NewGlobalRef(env, c);
    on_event = (*env)->GetStaticMethodID(env, c, "onEvent", "(II)V");
    if (chdir(d)) LOG("cannot enter %s", d);
    snprintf(path, sizeof path, "%s", w);
    (*env)->ReleaseStringUTFChars(env, dir, d);
    (*env)->ReleaseStringUTFChars(env, iwad, w);
    if (pipe(fd) == 0)                  // engine messages go to logcat
    {
        setvbuf(stdout, NULL, _IOLBF, 0);
        dup2(fd[1], 1);
        dup2(fd[1], 2);
        pthread_create(&t, NULL, LogPump, (void *)(intptr_t)fd[0]);
    }
    pthread_create(&t, NULL, Main, path);
}

FN(setSurface)(JNIEnv *env, jclass c, jobject surface)
{
    (void)c;
    pthread_mutex_lock(&win_lock);      // once this returns the old surface is unused
    if (window) ANativeWindow_release(window);
    window = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (window) ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBA_8888);
    pthread_mutex_unlock(&win_lock);
}

FN(setPaused)(JNIEnv *env, jclass c, jboolean paused, jboolean save)
{
    (void)env; (void)c;
    pthread_mutex_lock(&lock);
    want_pause = paused;
    want_save = save;
    pthread_cond_broadcast(&wake);
    pthread_mutex_unlock(&lock);
}

FN(pointerDown)(JNIEnv *e, jclass c, jfloat x, jfloat y) { (void)e; (void)c; Watch_PointerDown(x, y); }
FN(pointerMove)(JNIEnv *e, jclass c, jfloat x, jfloat y) { (void)e; (void)c; Watch_PointerMove(x, y); }
FN(pointerUp)(JNIEnv *e, jclass c, jfloat x, jfloat y, jboolean cancelled) { (void)e; (void)c; Watch_PointerUp(x, y, cancelled); }
FN(setAngles)(JNIEnv *e, jclass c, jfloat p, jfloat r) { (void)e; (void)c; Watch_SetAngles(p, r); }
FN(accel)(JNIEnv *e, jclass c, jfloat x, jfloat y, jfloat z, jfloat dt) { (void)e; (void)c; Watch_Accel(x, y, z, dt); }
FN(display)(JNIEnv *e, jclass c, jfloat density, jfloat font) { (void)e; (void)c; Watch_Display(density, font); }
FN(resume)(JNIEnv *e, jclass c) { (void)e; (void)c; Watch_Resume(); }
JNIEXPORT jboolean JNICALL Java_com_grimhour_Engine_inGame(JNIEnv *e, jclass c) { (void)e; (void)c; return Watch_InGame(); }
FN(pinch)(JNIEnv *e, jclass c, jboolean first, jfloat x1, jfloat y1, jfloat x2, jfloat y2) { (void)e; (void)c; Watch_Pinch(first, x1, y1, x2, y2); }
FN(pause)(JNIEnv *e, jclass c) { (void)e; (void)c; Watch_Pause(); }
FN(setControl)(JNIEnv *e, jclass c, jint i, jint v) { (void)e; (void)c; Watch_SetControl(i, v); }
JNIEXPORT jint JNICALL Java_com_grimhour_Engine_control(JNIEnv *e, jclass c, jint i) { (void)e; (void)c; return Watch_GetControl(i); }
FN(back)(JNIEnv *e, jclass c) { (void)e; (void)c; Watch_Back(); }
FN(bezel)(JNIEnv *e, jclass c, jint dir) { (void)e; (void)c; Watch_Bezel(dir); }
FN(tapKey)(JNIEnv *e, jclass c, jint key) { (void)e; (void)c; Watch_TapKey(key); }
FN(setMovement)(JNIEnv *e, jclass c, jfloat f, jfloat t) { (void)e; (void)c; Watch_SetMovement(f, t); }
FN(addYaw)(JNIEnv *e, jclass c, jfloat r) { (void)e; (void)c; Watch_AddYaw(r); }
JNIEXPORT jint JNICALL Java_com_grimhour_Engine_state(JNIEnv *e, jclass c) { (void)e; (void)c; return Watch_State(); }
