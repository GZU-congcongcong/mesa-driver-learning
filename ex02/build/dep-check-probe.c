#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdio.h>
int main(void) {
	EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
	if (d == EGL_NO_DISPLAY) { printf("NO_DISPLAY\n"); return 1;}
	EGLint a = 0, b = 0;
	if(!eglInitialize(d, &a, &b)) {printf("INT_FAILED\n"); return 2;}
	printf("EGL %d.%d | %s | %s\n", a, b, eglQueryString(d, EGL_VENDOR),
						eglQueryString(d, EGL_CLIENT_APIS));
	eglTerminate(d);
	return 0;
}
