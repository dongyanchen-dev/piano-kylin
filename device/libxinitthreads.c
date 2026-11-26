/*
 * libxinitthreads - force XInitThreads() before any library uses Xlib.
 *
 * Mesa 24+ requires the application to have called XInitThreads(), otherwise
 * its GLX vendor code refuses to run in the multithreaded paths and can
 * SIGSEGV inside libGLX_mesa (observed at libGLX_mesa.so.0 +0x4dc8c on aarch64).
 *
 * Qt 5.12 talks to the server through libxcb and never initialises Xlib, so
 * _XInitTFlag stays clear and Mesa 26 aborts the Qt widgets that touch GLX.
 *
 * Building and installing:
 *   gcc -shared -fPIC -o /usr/local/lib/libxinitthreads.so libxinitthreads.c -lX11
 *
 * Then export LD_PRELOAD=/usr/local/lib/libxinitthreads.so for the session
 * (see device/10-piano-gpu). Keep it session-scoped: a global setting in
 * /etc/environment also hits Xorg itself and the whole desktop goes down.
 */
#include <X11/Xlib.h>

__attribute__((constructor))
static void force_xinitthreads(void)
{
    XInitThreads();
}
