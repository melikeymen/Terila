// Replicates the glXChooseFBConfig attribute sets SDL builds for the vanilla
// client's OpenGL window (SDL3 defaults + renderpearl's attributes) and prints
// how many FBConfigs each variant matches. Run under xvfb-run on CI to find
// which attribute the headless GLX server cannot satisfy.
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <dlfcn.h>
#include <stdio.h>

#ifndef GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB
#define GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB 0x20B2
#endif

typedef GLXFBConfig *(*ChooseFBConfig)(Display *, int, const int *, int *);
typedef XVisualInfo *(*GetVisualFromFBConfig)(Display *, GLXFBConfig);
typedef int (*GetFBConfigAttrib)(Display *, GLXFBConfig, int, int *);
typedef Bool (*QueryExtension)(Display *, int *, int *);

int main(void) {
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) { puts("cannot open display"); return 1; }
    void *gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!gl) gl = dlopen("libGL.so", RTLD_NOW | RTLD_GLOBAL);
    if (!gl) { puts("cannot load libGL"); return 1; }
    ChooseFBConfig choose = (ChooseFBConfig)dlsym(gl, "glXChooseFBConfig");
    GetVisualFromFBConfig gvfc = (GetVisualFromFBConfig)dlsym(gl, "glXGetVisualFromFBConfig");
    GetFBConfigAttrib gfbca = (GetFBConfigAttrib)dlsym(gl, "glXGetFBConfigAttrib");
    QueryExtension qe = (QueryExtension)dlsym(gl, "glXQueryExtension");
    if (!choose || !gvfc || !qe) { puts("missing GLX entry points"); return 1; }
    int base, ev;
    if (!qe(dpy, &base, &ev)) { puts("GLX not present"); return 1; }

    const int RGBA = GLX_RGBA_BIT;
    const int DB = True;
    struct Case { const char *name; int attribs[40]; } cases[] = {
        {"sdl-exact: rgba8888 + sRGB + db + depth16",
         {GLX_RENDER_TYPE, RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
          GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, GLX_DOUBLEBUFFER, DB,
          GLX_DEPTH_SIZE, 16, GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB, True, None}},
        {"no alpha",
         {GLX_RENDER_TYPE, RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
          GLX_BLUE_SIZE, 8, GLX_DOUBLEBUFFER, DB,
          GLX_DEPTH_SIZE, 16, GLX_FRAMEBUFFER_SRGB_CAPABLE_ARB, True, None}},
        {"no sRGB",
         {GLX_RENDER_TYPE, RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
          GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, GLX_DOUBLEBUFFER, DB,
          GLX_DEPTH_SIZE, 16, None}},
        {"alpha, no sRGB, depth 24",
         {GLX_RENDER_TYPE, RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
          GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, GLX_DOUBLEBUFFER, DB,
          GLX_DEPTH_SIZE, 24, None}},
        {"minimal rgba + db",
         {GLX_RENDER_TYPE, RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8,
          GLX_BLUE_SIZE, 8, GLX_DOUBLEBUFFER, DB, None}},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int n = 0;
        GLXFBConfig *cfgs = choose(dpy, 0, cases[i].attribs, &n);
        printf("%-45s fbconfigs=%d\n", cases[i].name, n);
        if (cfgs && n > 0) {
            XVisualInfo *v = gvfc(dpy, cfgs[0]);
            if (v) {
                int alpha = -1, fdepth = -1, dbuf = -1;
                if (gfbca) {
                    gfbca(dpy, cfgs[0], GLX_ALPHA_SIZE, &alpha);
                    gfbca(dpy, cfgs[0], GLX_DEPTH_SIZE, &fdepth);
                    gfbca(dpy, cfgs[0], GLX_DOUBLEBUFFER, &dbuf);
                }
                printf("    first fbconfig: alpha=%d depth=%d doublebuffer=%d visual_depth=%d\n",
                       alpha, fdepth, dbuf, v->depth);
                XFree(v);
            } else {
                puts("    first fbconfig has NO x visual");
            }
            XFree(cfgs);
        }
    }
    return 0;
}
