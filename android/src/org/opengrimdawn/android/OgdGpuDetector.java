package org.opengrimdawn.android;

import android.content.Intent;
import android.opengl.GLES20;

import java.util.Locale;

import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLContext;
import javax.microedition.khronos.egl.EGLDisplay;
import javax.microedition.khronos.egl.EGLSurface;

/**
 * Lightweight GPU vendor/renderer detector via EGL10 pbuffer, with an optional
 * "simulate_gpu" intent extra ("mali" / "adreno") for device-independent UI testing.
 */
final class OgdGpuDetector {
    private static final int EGL_CONTEXT_CLIENT_VERSION = 0x3098;
    private static final int EGL_OPENGL_ES2_BIT = 4;

    static final class GpuInfo {
        final String vendor;
        final String renderer;
        final boolean isAdreno;
        final boolean isMali;
        final boolean simulated;

        GpuInfo(String vendor, String renderer, boolean isAdreno, boolean isMali, boolean simulated) {
            this.vendor = vendor != null ? vendor : "";
            this.renderer = renderer != null ? renderer : "";
            this.isAdreno = isAdreno;
            this.isMali = isMali;
            this.simulated = simulated;
        }

        String displaySummary() {
            if (!renderer.isEmpty()) return renderer;
            if (!vendor.isEmpty()) return vendor;
            return "Unknown GPU";
        }
    }

    private OgdGpuDetector() {}

    static GpuInfo detect(Intent launchIntent) {
        if (launchIntent != null) {
            String sim = launchIntent.getStringExtra("simulate_gpu");
            if ("mali".equalsIgnoreCase(sim)) {
                return new GpuInfo("ARM", "Mali-G715 (Simulated)", false, true, true);
            }
            if ("adreno".equalsIgnoreCase(sim)) {
                return new GpuInfo("Qualcomm", "Adreno 830 (Simulated)", true, false, true);
            }
        }

        String vendor = "";
        String renderer = "";
        EGL10 egl = null;
        EGLDisplay dpy = EGL10.EGL_NO_DISPLAY;
        EGLSurface surf = EGL10.EGL_NO_SURFACE;
        EGLContext ctx = EGL10.EGL_NO_CONTEXT;
        try {
            egl = (EGL10) EGLContext.getEGL();
            dpy = egl.eglGetDisplay(EGL10.EGL_DEFAULT_DISPLAY);
            if (dpy != EGL10.EGL_NO_DISPLAY && egl.eglInitialize(dpy, new int[2])) {
                int[] cfgSpec = {
                        EGL10.EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                        EGL10.EGL_SURFACE_TYPE, EGL10.EGL_PBUFFER_BIT,
                        EGL10.EGL_RED_SIZE, 8,
                        EGL10.EGL_GREEN_SIZE, 8,
                        EGL10.EGL_BLUE_SIZE, 8,
                        EGL10.EGL_NONE
                };
                EGLConfig[] cfgs = new EGLConfig[1];
                int[] num = new int[1];
                if (egl.eglChooseConfig(dpy, cfgSpec, cfgs, 1, num) && num[0] > 0) {
                    int[] surfAttr = {EGL10.EGL_WIDTH, 1, EGL10.EGL_HEIGHT, 1, EGL10.EGL_NONE};
                    int[] ctxAttr = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL10.EGL_NONE};
                    surf = egl.eglCreatePbufferSurface(dpy, cfgs[0], surfAttr);
                    ctx = egl.eglCreateContext(dpy, cfgs[0], EGL10.EGL_NO_CONTEXT, ctxAttr);
                    if (surf != EGL10.EGL_NO_SURFACE && ctx != EGL10.EGL_NO_CONTEXT
                            && egl.eglMakeCurrent(dpy, surf, surf, ctx)) {
                        String v = GLES20.glGetString(GLES20.GL_VENDOR);
                        String r = GLES20.glGetString(GLES20.GL_RENDERER);
                        if (v != null) vendor = v.trim();
                        if (r != null) renderer = r.trim();
                    }
                }
            }
        } catch (Throwable ignored) {
        } finally {
            if (egl != null && dpy != null && dpy != EGL10.EGL_NO_DISPLAY) {
                try {
                    egl.eglMakeCurrent(dpy, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_SURFACE, EGL10.EGL_NO_CONTEXT);
                    if (surf != null && surf != EGL10.EGL_NO_SURFACE) egl.eglDestroySurface(dpy, surf);
                    if (ctx != null && ctx != EGL10.EGL_NO_CONTEXT) egl.eglDestroyContext(dpy, ctx);
                    egl.eglTerminate(dpy);
                } catch (Throwable ignored) {
                }
            }
        }

        String low = (vendor + " " + renderer).toLowerCase(Locale.ROOT);
        boolean isAdreno = low.contains("adreno") || low.contains("qualcomm");
        boolean isMali = !isAdreno && (low.contains("mali") || low.contains("immortalis") || low.contains("arm"));
        return new GpuInfo(vendor, renderer, isAdreno, isMali, false);
    }
}
