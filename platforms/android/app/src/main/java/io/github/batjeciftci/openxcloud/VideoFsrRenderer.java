package io.github.batjeciftci.openxcloud;

import android.graphics.SurfaceTexture;
import android.opengl.EGL14;
import android.opengl.EGLConfig;
import android.opengl.EGLContext;
import android.opengl.EGLDisplay;
import android.opengl.EGLSurface;
import android.opengl.GLES11Ext;
import android.opengl.GLES30;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.view.Surface;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.FloatBuffer;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Pure Android SDK (minSdk 21, zero AndroidX/Play Services) OpenGL ES 3.0 video post-processing
 * pipeline implementing clean-room AMD FidelityFX Super Resolution 1.0 (12-tap edge-adaptive
 * directional EASU + 5-tap contrast-adaptive RCAS with anti-ringing clamp) and standalone RCAS.
 *
 * Receives decoded frames from AMediaCodec via an internal SurfaceTexture (GL_TEXTURE_EXTERNAL_OES)
 * on a dedicated HandlerThread and presents sharpened/upscaled output to the backing SurfaceView.
 */
final class VideoFsrRenderer implements SurfaceTexture.OnFrameAvailableListener {
    private static final String TAG = "OpenXCloud.FSR";

    static final int MODE_OFF = 0;
    static final int MODE_RCAS = 1;
    static final int MODE_FSR1 = 2;

    private static final int EGL_OPENGL_ES3_BIT_KHR = 0x0040;
    private static final int MAX_FBO_DIM = 4096;
    private static final long INIT_TIMEOUT_MS = 1500L;
    private static final long RELEASE_TIMEOUT_MS = 1000L;

    // Full-screen triangle strip: (posX, posY, texU, texV) with GL bottom-left UV origin.
    private static final float[] FULLSCREEN_QUAD = new float[] {
        -1.0f, -1.0f, 0.0f, 0.0f,
         1.0f, -1.0f, 1.0f, 0.0f,
        -1.0f,  1.0f, 0.0f, 1.0f,
         1.0f,  1.0f, 1.0f, 1.0f,
    };

    // Pass 0 (ESSL 3.00): sample Android external OES video texture with SurfaceTexture transform.
    private static final String VERT_OES_300 =
            "#version 300 es\n" +
            "layout(location = 0) in vec2 aPos;\n" +
            "layout(location = 1) in vec2 aUv;\n" +
            "uniform mat4 uStMatrix;\n" +
            "out vec2 vUv;\n" +
            "void main() {\n" +
            "    vUv = (uStMatrix * vec4(aUv, 0.0, 1.0)).xy;\n" +
            "    gl_Position = vec4(aPos, 0.0, 1.0);\n" +
            "}\n";

    private static final String FRAG_OES_300 =
            "#version 300 es\n" +
            "#extension GL_OES_EGL_image_external_essl3 : require\n" +
            "precision mediump float;\n" +
            "uniform samplerExternalOES uExtTex;\n" +
            "in vec2 vUv;\n" +
            "out vec4 fragColor;\n" +
            "void main() {\n" +
            "    fragColor = vec4(texture(uExtTex, vUv).rgb, 1.0);\n" +
            "}\n";

    // Pass 0 fallback (ESSL 1.00) for API 21-23 GLES 3.0 drivers lacking external_essl3.
    private static final String VERT_OES_100 =
            "#version 100\n" +
            "attribute vec2 aPos;\n" +
            "attribute vec2 aUv;\n" +
            "uniform mat4 uStMatrix;\n" +
            "varying vec2 vUv;\n" +
            "void main() {\n" +
            "    vUv = (uStMatrix * vec4(aUv, 0.0, 1.0)).xy;\n" +
            "    gl_Position = vec4(aPos, 0.0, 1.0);\n" +
            "}\n";

    private static final String FRAG_OES_100 =
            "#version 100\n" +
            "#extension GL_OES_EGL_image_external : require\n" +
            "precision mediump float;\n" +
            "uniform samplerExternalOES uExtTex;\n" +
            "varying vec2 vUv;\n" +
            "void main() {\n" +
            "    gl_FragColor = vec4(texture2D(uExtTex, vUv).rgb, 1.0);\n" +
            "}\n";

    // Shared vertex shader for Pass 1 (EASU) and Pass 2 (RCAS).
    private static final String VERT_PASS_300 =
            "#version 300 es\n" +
            "layout(location = 0) in vec2 aPos;\n" +
            "void main() {\n" +
            "    gl_Position = vec4(aPos, 0.0, 1.0);\n" +
            "}\n";

    // Pass 1 (ESSL 3.00): 12-tap edge-adaptive directional Lanczos-2 upsampling (FSR 1.0 EASU)
    // with inner 2x2 anti-ringing clamp.
    private static final String FRAG_EASU_300 =
            "#version 300 es\n" +
            "precision highp float;\n" +
            "uniform sampler2D uSrcTex;\n" +
            "uniform vec2 uSrcSize;\n" +
            "uniform vec2 uDstSize;\n" +
            "out vec4 fragColor;\n" +
            "\n" +
            "vec3 fetchSrc(ivec2 coord, ivec2 maxCoord) {\n" +
            "    return texelFetch(uSrcTex, clamp(coord, ivec2(0), maxCoord), 0).rgb;\n" +
            "}\n" +
            "\n" +
            "float fastLuma(vec3 c) {\n" +
            "    return 0.5 * c.g + 0.25 * (c.r + c.b);\n" +
            "}\n" +
            "\n" +
            "void accumEdge(inout vec2 dir, inout float len, float w,\n" +
            "               float lC, float lL, float lR, float lU, float lD) {\n" +
            "    float gx = lR - lL;\n" +
            "    float maxX = max(abs(lR - lC), abs(lC - lL));\n" +
            "    float lx = clamp(abs(gx) / max(maxX, 1e-5), 0.0, 1.0);\n" +
            "    lx *= lx;\n" +
            "    float gy = lD - lU;\n" +
            "    float maxY = max(abs(lD - lC), abs(lC - lU));\n" +
            "    float ly = clamp(abs(gy) / max(maxY, 1e-5), 0.0, 1.0);\n" +
            "    ly *= ly;\n" +
            "    dir += vec2(gx, gy) * w;\n" +
            "    len += (lx + ly) * 0.5 * w;\n" +
            "}\n" +
            "\n" +
            "void accumTap(inout vec3 sum, inout float wSum, vec2 off, vec2 frac,\n" +
            "              vec2 dir, vec2 scale, float lobe, float clip, vec3 color) {\n" +
            "    vec2 d = off - frac;\n" +
            "    vec2 r = vec2(d.x * dir.x + d.y * dir.y, -d.x * dir.y + d.y * dir.x) * scale;\n" +
            "    float d2 = min(dot(r, r), clip);\n" +
            "    float t = 0.4 * d2 - 1.0;\n" +
            "    float u = lobe * d2 - 1.0;\n" +
            "    float w = ((25.0 / 16.0) * (t * t) - (9.0 / 16.0)) * (u * u);\n" +
            "    sum += color * w;\n" +
            "    wSum += w;\n" +
            "}\n" +
            "\n" +
            "void main() {\n" +
            "    ivec2 maxCoord = ivec2(uSrcSize) - ivec2(1);\n" +
            "    vec2 pp = gl_FragCoord.xy * (uSrcSize / uDstSize) - vec2(0.5);\n" +
            "    vec2 fp = floor(pp);\n" +
            "    vec2 frac = pp - fp;\n" +
            "    ivec2 base = ivec2(fp);\n" +
            "\n" +
            "    vec3 b = fetchSrc(base + ivec2( 0, -1), maxCoord);\n" +
            "    vec3 c = fetchSrc(base + ivec2( 1, -1), maxCoord);\n" +
            "    vec3 e = fetchSrc(base + ivec2(-1,  0), maxCoord);\n" +
            "    vec3 f = fetchSrc(base + ivec2( 0,  0), maxCoord);\n" +
            "    vec3 g = fetchSrc(base + ivec2( 1,  0), maxCoord);\n" +
            "    vec3 h = fetchSrc(base + ivec2( 2,  0), maxCoord);\n" +
            "    vec3 i = fetchSrc(base + ivec2(-1,  1), maxCoord);\n" +
            "    vec3 j = fetchSrc(base + ivec2( 0,  1), maxCoord);\n" +
            "    vec3 k = fetchSrc(base + ivec2( 1,  1), maxCoord);\n" +
            "    vec3 l = fetchSrc(base + ivec2( 2,  1), maxCoord);\n" +
            "    vec3 n = fetchSrc(base + ivec2( 0,  2), maxCoord);\n" +
            "    vec3 o = fetchSrc(base + ivec2( 1,  2), maxCoord);\n" +
            "\n" +
            "    float lb = fastLuma(b), lc = fastLuma(c);\n" +
            "    float le = fastLuma(e), lf = fastLuma(f), lg = fastLuma(g), lh = fastLuma(h);\n" +
            "    float li = fastLuma(i), lj = fastLuma(j), lk = fastLuma(k), ll = fastLuma(l);\n" +
            "    float ln = fastLuma(n), lo = fastLuma(o);\n" +
            "\n" +
            "    vec2 dir = vec2(0.0);\n" +
            "    float len = 0.0;\n" +
            "    float w0 = (1.0 - frac.x) * (1.0 - frac.y);\n" +
            "    float w1 = frac.x * (1.0 - frac.y);\n" +
            "    float w2 = (1.0 - frac.x) * frac.y;\n" +
            "    float w3 = frac.x * frac.y;\n" +
            "    accumEdge(dir, len, w0, lf, le, lg, lb, lj);\n" +
            "    accumEdge(dir, len, w1, lg, lf, lh, lc, lk);\n" +
            "    accumEdge(dir, len, w2, lj, li, lk, lf, ln);\n" +
            "    accumEdge(dir, len, w3, lk, lj, ll, lg, lo);\n" +
            "\n" +
            "    float dirLenSq = dot(dir, dir);\n" +
            "    if (dirLenSq < 1e-8) {\n" +
            "        dir = vec2(1.0, 0.0);\n" +
            "        len = 0.0;\n" +
            "    } else {\n" +
            "        dir *= inversesqrt(dirLenSq);\n" +
            "    }\n" +
            "    len = clamp(len, 0.0, 1.0);\n" +
            "    len *= len;\n" +
            "\n" +
            "    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));\n" +
            "    vec2 scale = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n" +
            "    float lobe = 0.5 - 0.29 * len;\n" +
            "    float clip = 1.0 / lobe;\n" +
            "\n" +
            "    vec3 sum = vec3(0.0);\n" +
            "    float wSum = 0.0;\n" +
            "    accumTap(sum, wSum, vec2( 0.0, -1.0), frac, dir, scale, lobe, clip, b);\n" +
            "    accumTap(sum, wSum, vec2( 1.0, -1.0), frac, dir, scale, lobe, clip, c);\n" +
            "    accumTap(sum, wSum, vec2(-1.0,  0.0), frac, dir, scale, lobe, clip, e);\n" +
            "    accumTap(sum, wSum, vec2( 0.0,  0.0), frac, dir, scale, lobe, clip, f);\n" +
            "    accumTap(sum, wSum, vec2( 1.0,  0.0), frac, dir, scale, lobe, clip, g);\n" +
            "    accumTap(sum, wSum, vec2( 2.0,  0.0), frac, dir, scale, lobe, clip, h);\n" +
            "    accumTap(sum, wSum, vec2(-1.0,  1.0), frac, dir, scale, lobe, clip, i);\n" +
            "    accumTap(sum, wSum, vec2( 0.0,  1.0), frac, dir, scale, lobe, clip, j);\n" +
            "    accumTap(sum, wSum, vec2( 1.0,  1.0), frac, dir, scale, lobe, clip, k);\n" +
            "    accumTap(sum, wSum, vec2( 2.0,  1.0), frac, dir, scale, lobe, clip, l);\n" +
            "    accumTap(sum, wSum, vec2( 0.0,  2.0), frac, dir, scale, lobe, clip, n);\n" +
            "    accumTap(sum, wSum, vec2( 1.0,  2.0), frac, dir, scale, lobe, clip, o);\n" +
            "\n" +
            "    vec3 min4 = min(min(f, g), min(j, k));\n" +
            "    vec3 max4 = max(max(f, g), max(j, k));\n" +
            "    vec3 outColor = clamp(sum / max(wSum, 1e-5), min4, max4);\n" +
            "    fragColor = vec4(outColor, 1.0);\n" +
            "}\n";

    // Pass 2 (ESSL 3.00): 5-tap Robust Contrast-Adaptive Sharpening (RCAS) with anti-ringing
    // clipping bounds, local noise attenuation, 0% identity short-circuit, and bilinear fallback
    // when output dimensions exceed GL_MAX_TEXTURE_SIZE.
    private static final String FRAG_RCAS_300 =
            "#version 300 es\n" +
            "precision highp float;\n" +
            "uniform sampler2D uTex;\n" +
            "uniform ivec2 uTexSize;\n" +
            "uniform vec2 uDstSize;\n" +
            "uniform float uSharpnessScale;\n" +
            "out vec4 fragColor;\n" +
            "\n" +
            "vec3 fetchPix(ivec2 p, ivec2 maxCoord) {\n" +
            "    return texelFetch(uTex, clamp(p, ivec2(0), maxCoord), 0).rgb;\n" +
            "}\n" +
            "\n" +
            "float fastLuma(vec3 c) {\n" +
            "    return 0.5 * c.g + 0.25 * (c.r + c.b);\n" +
            "}\n" +
            "\n" +
            "void main() {\n" +
            "    vec2 texSizeF = vec2(uTexSize);\n" +
            "    bool scaled = abs(texSizeF.x - uDstSize.x) > 0.5 || abs(texSizeF.y - uDstSize.y) > 0.5;\n" +
            "    ivec2 maxCoord = uTexSize - ivec2(1);\n" +
            "    ivec2 p = ivec2(gl_FragCoord.xy);\n" +
            "    vec2 uv = gl_FragCoord.xy / uDstSize;\n" +
            "    vec3 e = scaled ? texture(uTex, uv).rgb : fetchPix(p, maxCoord);\n" +
            "    if (uSharpnessScale <= 0.0001) {\n" +
            "        fragColor = vec4(e, 1.0);\n" +
            "        return;\n" +
            "    }\n" +
            "    vec3 n, w, r, s;\n" +
            "    if (scaled) {\n" +
            "        vec2 stepUv = 1.0 / texSizeF;\n" +
            "        n = texture(uTex, uv + vec2(0.0, -stepUv.y)).rgb;\n" +
            "        w = texture(uTex, uv + vec2(-stepUv.x, 0.0)).rgb;\n" +
            "        r = texture(uTex, uv + vec2(stepUv.x, 0.0)).rgb;\n" +
            "        s = texture(uTex, uv + vec2(0.0, stepUv.y)).rgb;\n" +
            "    } else {\n" +
            "        n = fetchPix(p + ivec2( 0, -1), maxCoord);\n" +
            "        w = fetchPix(p + ivec2(-1,  0), maxCoord);\n" +
            "        r = fetchPix(p + ivec2( 1,  0), maxCoord);\n" +
            "        s = fetchPix(p + ivec2( 0,  1), maxCoord);\n" +
            "    }\n" +
            "\n" +
            "    vec3 min4 = min(min(n, w), min(r, s));\n" +
            "    vec3 max4 = max(max(n, w), max(r, s));\n" +
            "    vec3 min5 = min(min4, e);\n" +
            "    vec3 max5 = max(max4, e);\n" +
            "\n" +
            "    vec3 hitMin = min5 / max(4.0 * max4, vec3(1e-5));\n" +
            "    vec3 hitMax = (vec3(1.0) - max5) / max(4.0 * (vec3(1.0) - min4), vec3(1e-5));\n" +
            "    vec3 lobeRGB = max(-hitMin, -hitMax);\n" +
            "    float lobe = clamp(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), -0.1875, 0.0);\n" +
            "\n" +
            "    float ln = fastLuma(n), lw = fastLuma(w), le = fastLuma(e),\n" +
            "          lr = fastLuma(r), ls = fastLuma(s);\n" +
            "    float nz = 0.25 * (ln + lw + lr + ls) - le;\n" +
            "    float lRange = max(max(max(ln, lw), max(lr, ls)), le) -\n" +
            "                   min(min(min(ln, lw), min(lr, ls)), le);\n" +
            "    float noiseAtten = 1.0 - 0.5 * clamp(abs(nz) / max(lRange, 1e-5), 0.0, 1.0);\n" +
            "    lobe *= uSharpnessScale * noiseAtten;\n" +
            "\n" +
            "    vec3 sharpened = (e + lobe * (n + w + r + s)) / (1.0 + 4.0 * lobe);\n" +
            "    fragColor = vec4(clamp(sharpened, 0.0, 1.0), 1.0);\n" +
            "}\n";

    private HandlerThread mThread = null;
    private Handler mHandler = null;
    private Runnable mOnFatalError = null;

    private final AtomicBoolean mReleased = new AtomicBoolean(false);
    private final AtomicBoolean mFailed = new AtomicBoolean(false);
    private final AtomicBoolean mPermanentFailure = new AtomicBoolean(false);
    private final AtomicInteger mMode = new AtomicInteger(MODE_RCAS);
    private final AtomicInteger mSharpnessPct = new AtomicInteger(50);
    private final AtomicInteger mSrcWidth = new AtomicInteger(1920);
    private final AtomicInteger mSrcHeight = new AtomicInteger(1080);
    private final AtomicInteger mDstWidth = new AtomicInteger(0);
    private final AtomicInteger mDstHeight = new AtomicInteger(0);

    // Render-thread owned EGL / GLES 3.0 / SurfaceTexture state.
    private EGLDisplay mEglDisplay = EGL14.EGL_NO_DISPLAY;
    private boolean mEglInitialized = false;
    private EGLContext mEglContext = EGL14.EGL_NO_CONTEXT;
    private EGLSurface mEglSurface = EGL14.EGL_NO_SURFACE;
    private int mMaxTextureSize = 2048;

    private int mOesProgram = 0;
    private int mOesPosLoc = 0;
    private int mOesUvLoc = 1;
    private int mOesMatrixLoc = -1;
    private int mOesTexLoc = -1;

    private int mEasuProgram = 0;
    private int mEasuSrcTexLoc = -1;
    private int mEasuSrcSizeLoc = -1;
    private int mEasuDstSizeLoc = -1;

    private int mRcasProgram = 0;
    private int mRcasTexLoc = -1;
    private int mRcasTexSizeLoc = -1;
    private int mRcasDstSizeLoc = -1;
    private int mRcasSharpnessLoc = -1;

    private int mOesTexId = 0;
    private int mStage0Fbo = 0;
    private int mStage0Tex = 0;
    private int mStage0W = 0;
    private int mStage0H = 0;
    private int mStage1Fbo = 0;
    private int mStage1Tex = 0;
    private int mStage1W = 0;
    private int mStage1H = 0;

    private FloatBuffer mQuadBuffer = null;
    private final float[] mStMatrix = new float[16];
    private boolean mHasFrame = false;

    private volatile SurfaceTexture mSurfaceTexture = null;
    private volatile Surface mInputSurface = null;

    boolean start(final Surface outputSurface, int outputWidth, int outputHeight,
                  int sourceWidth, int sourceHeight, int mode, int sharpnessPct,
                  Runnable onFatalError) {
        if (outputSurface == null || !outputSurface.isValid() || mReleased.get()) {
            return false;
        }
        mOnFatalError = onFatalError;
        mMode.set(clamp(mode, MODE_RCAS, MODE_FSR1));
        mSharpnessPct.set(clamp(sharpnessPct, 0, 100));
        if (sourceWidth > 0 && sourceHeight > 0) {
            mSrcWidth.set(sourceWidth);
            mSrcHeight.set(sourceHeight);
        }
        if (outputWidth > 0 && outputHeight > 0) {
            mDstWidth.set(outputWidth);
            mDstHeight.set(outputHeight);
        }

        mThread = new HandlerThread("xc-video-fsr");
        mThread.start();
        mHandler = new Handler(mThread.getLooper());

        final CountDownLatch latch = new CountDownLatch(1);
        final AtomicBoolean ok = new AtomicBoolean(false);
        mHandler.post(new Runnable() {
            @Override
            public void run() {
                try {
                    ok.set(initOnRenderThread(outputSurface));
                } catch (RuntimeException e) {
                    Log.w(TAG, "FSR renderer init threw: " + e.getMessage());
                    ok.set(false);
                } finally {
                    if (!ok.get()) {
                        cleanupOnRenderThread();
                    }
                    latch.countDown();
                }
            }
        });

        boolean completed = false;
        try {
            completed = latch.await(INIT_TIMEOUT_MS, TimeUnit.MILLISECONDS);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        if (!completed || !ok.get() || mInputSurface == null || !mInputSurface.isValid()) {
            mFailed.set(true);
            release();
            return false;
        }
        return true;
    }

    Surface getInputSurface() {
        return mReleased.get() ? null : mInputSurface;
    }

    boolean hasFailed() {
        return mFailed.get();
    }

    boolean isPermanentFailure() {
        return mPermanentFailure.get();
    }

    void updateParameters(int mode, int sharpnessPct) {
        int clampedMode = clamp(mode, MODE_RCAS, MODE_FSR1);
        int clampedSharpness = clamp(sharpnessPct, 0, 100);
        int prevMode = mMode.getAndSet(clampedMode);
        int prevSharp = mSharpnessPct.getAndSet(clampedSharpness);
        if (prevMode != clampedMode || prevSharp != clampedSharpness) {
            requestRedraw();
        }
    }

    void setSourceSize(int width, int height) {
        if (width <= 0 || height <= 0) return;
        mSrcWidth.set(width);
        mSrcHeight.set(height);
    }

    void resize(int width, int height) {
        if (width <= 0 || height <= 0) return;
        int prevW = mDstWidth.getAndSet(width);
        int prevH = mDstHeight.getAndSet(height);
        if (prevW != width || prevH != height) {
            requestRedraw();
        }
    }

    void release() {
        if (!mReleased.compareAndSet(false, true)) return;
        final Handler handler = mHandler;
        final HandlerThread thread = mThread;
        if (handler != null && thread != null && thread.isAlive()) {
            final CountDownLatch latch = new CountDownLatch(1);
            boolean posted = handler.post(new Runnable() {
                @Override
                public void run() {
                    try {
                        cleanupOnRenderThread();
                    } finally {
                        latch.countDown();
                    }
                }
            });
            if (posted) {
                try {
                    if (!latch.await(RELEASE_TIMEOUT_MS, TimeUnit.MILLISECONDS)) {
                        Log.w(TAG, "Timed out after " + RELEASE_TIMEOUT_MS
                                + " ms waiting for FSR renderer cleanup on render thread");
                    }
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                }
            }
            thread.quitSafely();
            try {
                thread.join(RELEASE_TIMEOUT_MS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }
        mHandler = null;
        mThread = null;
    }

    @Override
    public void onFrameAvailable(SurfaceTexture surfaceTexture) {
        if (mReleased.get() || mFailed.get() || mSurfaceTexture == null) return;
        try {
            mSurfaceTexture.updateTexImage();
            mSurfaceTexture.getTransformMatrix(mStMatrix);
            mHasFrame = true;
            renderFrameOnRenderThread();
        } catch (RuntimeException e) {
            Log.w(TAG, "FSR frame render failed: " + e.getMessage());
            markFatalOnRenderThread();
        }
    }

    private void requestRedraw() {
        Handler handler = mHandler;
        if (handler == null || mReleased.get() || mFailed.get()) return;
        handler.post(new Runnable() {
            @Override
            public void run() {
                if (mReleased.get() || mFailed.get() || !mHasFrame) return;
                try {
                    renderFrameOnRenderThread();
                } catch (RuntimeException e) {
                    Log.w(TAG, "FSR redraw failed: " + e.getMessage());
                    markFatalOnRenderThread();
                }
            }
        });
    }

    private void markFatalOnRenderThread() {
        if (!mFailed.compareAndSet(false, true)) return;
        Runnable cb = mOnFatalError;
        if (cb != null) {
            cb.run();
        }
    }

    private boolean initOnRenderThread(Surface outputSurface) {
        mEglDisplay = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY);
        if (mEglDisplay == EGL14.EGL_NO_DISPLAY) {
            Log.w(TAG, "eglGetDisplay failed");
            mPermanentFailure.set(true);
            return false;
        }
        int[] version = new int[2];
        if (!EGL14.eglInitialize(mEglDisplay, version, 0, version, 1)) {
            Log.w(TAG, "eglInitialize failed: 0x" + Integer.toHexString(EGL14.eglGetError()));
            mPermanentFailure.set(true);
            return false;
        }
        mEglInitialized = true;

        EGLConfig config = chooseEglConfig(mEglDisplay, EGL_OPENGL_ES3_BIT_KHR);
        if (config == null) {
            config = chooseEglConfig(mEglDisplay, EGL14.EGL_OPENGL_ES2_BIT);
        }
        if (config == null) {
            Log.w(TAG, "No suitable EGLConfig for GLES 3.0");
            mPermanentFailure.set(true);
            return false;
        }

        int[] ctxAttribs = new int[] {
            EGL14.EGL_CONTEXT_CLIENT_VERSION, 3,
            EGL14.EGL_NONE
        };
        mEglContext = EGL14.eglCreateContext(mEglDisplay, config, EGL14.EGL_NO_CONTEXT, ctxAttribs, 0);
        if (mEglContext == EGL14.EGL_NO_CONTEXT) {
            Log.w(TAG, "eglCreateContext(GLES 3.0) failed: 0x" + Integer.toHexString(EGL14.eglGetError()));
            mPermanentFailure.set(true);
            return false;
        }

        // Surface attachment failures can be transient (e.g. SurfaceView teardown race).
        int[] surfAttribs = new int[] { EGL14.EGL_NONE };
        mEglSurface = EGL14.eglCreateWindowSurface(mEglDisplay, config, outputSurface, surfAttribs, 0);
        if (mEglSurface == EGL14.EGL_NO_SURFACE) {
            Log.w(TAG, "eglCreateWindowSurface failed: 0x" + Integer.toHexString(EGL14.eglGetError()));
            return false;
        }

        if (!EGL14.eglMakeCurrent(mEglDisplay, mEglSurface, mEglSurface, mEglContext)) {
            Log.w(TAG, "eglMakeCurrent failed: 0x" + Integer.toHexString(EGL14.eglGetError()));
            return false;
        }
        // Let AMediaCodec frame cadence pace presentation without blocking an extra vsync.
        EGL14.eglSwapInterval(mEglDisplay, 0);

        int[] glMajor = new int[1];
        GLES30.glGetIntegerv(GLES30.GL_MAJOR_VERSION, glMajor, 0);
        if (glMajor[0] < 3) {
            Log.w(TAG, "EGL context reported GL major version " + glMajor[0] + " (< 3)");
            mPermanentFailure.set(true);
            return false;
        }

        int[] maxTex = new int[1];
        GLES30.glGetIntegerv(GLES30.GL_MAX_TEXTURE_SIZE, maxTex, 0);
        if (maxTex[0] > 0) {
            mMaxTextureSize = Math.min(maxTex[0], MAX_FBO_DIM);
        }

        mOesProgram = buildProgram(VERT_OES_300, FRAG_OES_300);
        if (mOesProgram == 0) {
            Log.i(TAG, "GL_OES_EGL_image_external_essl3 unavailable; using ESSL 1.00 OES blit pass");
            mOesProgram = buildProgram(VERT_OES_100, FRAG_OES_100);
        }
        mEasuProgram = buildProgram(VERT_PASS_300, FRAG_EASU_300);
        mRcasProgram = buildProgram(VERT_PASS_300, FRAG_RCAS_300);
        if (mOesProgram == 0 || mEasuProgram == 0 || mRcasProgram == 0) {
            Log.w(TAG, "FSR GLSL ES 3.00 shader program link failed");
            mPermanentFailure.set(true);
            return false;
        }

        mOesPosLoc = GLES30.glGetAttribLocation(mOesProgram, "aPos");
        mOesUvLoc = GLES30.glGetAttribLocation(mOesProgram, "aUv");
        mOesMatrixLoc = GLES30.glGetUniformLocation(mOesProgram, "uStMatrix");
        mOesTexLoc = GLES30.glGetUniformLocation(mOesProgram, "uExtTex");
        if (mOesPosLoc < 0 || mOesUvLoc < 0 || mOesMatrixLoc < 0 || mOesTexLoc < 0) {
            Log.w(TAG, "OES blit shader missing required attribute/uniform locations");
            mPermanentFailure.set(true);
            return false;
        }

        mEasuSrcTexLoc = GLES30.glGetUniformLocation(mEasuProgram, "uSrcTex");
        mEasuSrcSizeLoc = GLES30.glGetUniformLocation(mEasuProgram, "uSrcSize");
        mEasuDstSizeLoc = GLES30.glGetUniformLocation(mEasuProgram, "uDstSize");

        mRcasTexLoc = GLES30.glGetUniformLocation(mRcasProgram, "uTex");
        mRcasTexSizeLoc = GLES30.glGetUniformLocation(mRcasProgram, "uTexSize");
        mRcasDstSizeLoc = GLES30.glGetUniformLocation(mRcasProgram, "uDstSize");
        mRcasSharpnessLoc = GLES30.glGetUniformLocation(mRcasProgram, "uSharpnessScale");

        mQuadBuffer = ByteBuffer.allocateDirect(FULLSCREEN_QUAD.length * 4)
                .order(ByteOrder.nativeOrder())
                .asFloatBuffer();
        mQuadBuffer.put(FULLSCREEN_QUAD).position(0);

        int[] tex = new int[1];
        GLES30.glGenTextures(1, tex, 0);
        mOesTexId = tex[0];
        if (mOesTexId == 0) return false;
        GLES30.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, mOesTexId);
        GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_MIN_FILTER, GLES30.GL_LINEAR);
        GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_MAG_FILTER, GLES30.GL_LINEAR);
        GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_WRAP_S, GLES30.GL_CLAMP_TO_EDGE);
        GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_WRAP_T, GLES30.GL_CLAMP_TO_EDGE);
        GLES30.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, 0);

        GLES30.glDisable(GLES30.GL_DEPTH_TEST);
        GLES30.glDisable(GLES30.GL_STENCIL_TEST);
        GLES30.glDisable(GLES30.GL_BLEND);
        GLES30.glDisable(GLES30.GL_CULL_FACE);

        mSurfaceTexture = new SurfaceTexture(mOesTexId);
        mSurfaceTexture.setOnFrameAvailableListener(this, mHandler);
        mInputSurface = new Surface(mSurfaceTexture);
        return mInputSurface.isValid();
    }

    private void renderFrameOnRenderThread() {
        int dstW = mDstWidth.get();
        int dstH = mDstHeight.get();
        if (dstW <= 0 || dstH <= 0) {
            int[] q = new int[1];
            EGL14.eglQuerySurface(mEglDisplay, mEglSurface, EGL14.EGL_WIDTH, q, 0);
            dstW = q[0];
            EGL14.eglQuerySurface(mEglDisplay, mEglSurface, EGL14.EGL_HEIGHT, q, 0);
            dstH = q[0];
        }
        if (dstW <= 0 || dstH <= 0) return;

        int srcW = clamp(mSrcWidth.get(), 1, mMaxTextureSize);
        int srcH = clamp(mSrcHeight.get(), 1, mMaxTextureSize);
        int fboDstW = clamp(dstW, 1, mMaxTextureSize);
        int fboDstH = clamp(dstH, 1, mMaxTextureSize);

        int mode = mMode.get();
        int sharpnessPct = clamp(mSharpnessPct.get(), 0, 100);
        float rcasScale = computeRcasSharpnessScale(sharpnessPct);
        boolean runEasu = (mode == MODE_FSR1) && (fboDstW > srcW || fboDstH > srcH);

        int stage0TargetW = runEasu ? srcW : fboDstW;
        int stage0TargetH = runEasu ? srcH : fboDstH;
        if (!ensureStage0Fbo(stage0TargetW, stage0TargetH)) {
            markFatalOnRenderThread();
            return;
        }

        // Pass 0: decode external OES texture with SurfaceTexture transform into RGBA8 FBO.
        GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, mStage0Fbo);
        GLES30.glViewport(0, 0, mStage0W, mStage0H);
        GLES30.glUseProgram(mOesProgram);
        GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
        GLES30.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, mOesTexId);
        GLES30.glUniform1i(mOesTexLoc, 0);
        GLES30.glUniformMatrix4fv(mOesMatrixLoc, 1, false, mStMatrix, 0);
        drawFullscreenQuad(mOesPosLoc, mOesUvLoc);
        GLES30.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, 0);

        int rcasInputTex = mStage0Tex;
        int rcasInputW = mStage0W;
        int rcasInputH = mStage0H;

        if (runEasu) {
            if (!ensureStage1Fbo(fboDstW, fboDstH)) {
                markFatalOnRenderThread();
                return;
            }
            // Pass 1: 12-tap edge-adaptive directional EASU upscaling.
            GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, mStage1Fbo);
            GLES30.glViewport(0, 0, mStage1W, mStage1H);
            GLES30.glUseProgram(mEasuProgram);
            GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
            GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, mStage0Tex);
            GLES30.glUniform1i(mEasuSrcTexLoc, 0);
            GLES30.glUniform2f(mEasuSrcSizeLoc, (float) mStage0W, (float) mStage0H);
            GLES30.glUniform2f(mEasuDstSizeLoc, (float) mStage1W, (float) mStage1H);
            drawFullscreenQuad(0, -1);
            rcasInputTex = mStage1Tex;
            rcasInputW = mStage1W;
            rcasInputH = mStage1H;
        } else if (mStage1Fbo != 0 || mStage1Tex != 0) {
            deleteFbo(mStage1Fbo, mStage1Tex);
            mStage1Fbo = 0;
            mStage1Tex = 0;
            mStage1W = 0;
            mStage1H = 0;
        }

        // Pass 2: 5-tap RCAS contrast-adaptive sharpening directly to the backing SurfaceView.
        GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
        GLES30.glViewport(0, 0, dstW, dstH);
        GLES30.glUseProgram(mRcasProgram);
        GLES30.glActiveTexture(GLES30.GL_TEXTURE0);
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, rcasInputTex);
        GLES30.glUniform1i(mRcasTexLoc, 0);
        GLES30.glUniform2i(mRcasTexSizeLoc, rcasInputW, rcasInputH);
        GLES30.glUniform2f(mRcasDstSizeLoc, (float) dstW, (float) dstH);
        GLES30.glUniform1f(mRcasSharpnessLoc, rcasScale);
        drawFullscreenQuad(0, -1);
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);

        if (!EGL14.eglSwapBuffers(mEglDisplay, mEglSurface)) {
            // Treat any non-EGL_SUCCESS swap failure (including EGL_BAD_NATIVE_WINDOW,
            // EGL_BAD_ALLOC, EGL_CONTEXT_LOST, EGL_BAD_SURFACE) as fatal for this EGL instance.
            int err = EGL14.eglGetError();
            if (err != EGL14.EGL_SUCCESS) {
                Log.w(TAG, "eglSwapBuffers failed: 0x" + Integer.toHexString(err));
                markFatalOnRenderThread();
            }
        }
    }

    private void drawFullscreenQuad(int posLoc, int uvLoc) {
        mQuadBuffer.position(0);
        GLES30.glEnableVertexAttribArray(posLoc);
        GLES30.glVertexAttribPointer(posLoc, 2, GLES30.GL_FLOAT, false, 16, mQuadBuffer);
        if (uvLoc >= 0) {
            mQuadBuffer.position(2);
            GLES30.glEnableVertexAttribArray(uvLoc);
            GLES30.glVertexAttribPointer(uvLoc, 2, GLES30.GL_FLOAT, false, 16, mQuadBuffer);
        }
        GLES30.glDrawArrays(GLES30.GL_TRIANGLE_STRIP, 0, 4);
        GLES30.glDisableVertexAttribArray(posLoc);
        if (uvLoc >= 0) {
            GLES30.glDisableVertexAttribArray(uvLoc);
        }
    }

    private boolean ensureStage0Fbo(int w, int h) {
        if (mStage0Fbo != 0 && mStage0Tex != 0 && mStage0W == w && mStage0H == h) {
            return true;
        }
        deleteFbo(mStage0Fbo, mStage0Tex);
        mStage0Fbo = 0;
        mStage0Tex = 0;
        mStage0W = 0;
        mStage0H = 0;
        int[] out = createFbo(w, h);
        if (out == null) return false;
        mStage0Fbo = out[0];
        mStage0Tex = out[1];
        mStage0W = w;
        mStage0H = h;
        return true;
    }

    private boolean ensureStage1Fbo(int w, int h) {
        if (mStage1Fbo != 0 && mStage1Tex != 0 && mStage1W == w && mStage1H == h) {
            return true;
        }
        deleteFbo(mStage1Fbo, mStage1Tex);
        mStage1Fbo = 0;
        mStage1Tex = 0;
        mStage1W = 0;
        mStage1H = 0;
        int[] out = createFbo(w, h);
        if (out == null) return false;
        mStage1Fbo = out[0];
        mStage1Tex = out[1];
        mStage1W = w;
        mStage1H = h;
        return true;
    }

    private static int[] createFbo(int w, int h) {
        int[] tex = new int[1];
        int[] fbo = new int[1];
        GLES30.glGenTextures(1, tex, 0);
        GLES30.glGenFramebuffers(1, fbo, 0);
        if (tex[0] == 0 || fbo[0] == 0) {
            deleteFbo(fbo[0], tex[0]);
            return null;
        }
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, tex[0]);
        GLES30.glTexImage2D(GLES30.GL_TEXTURE_2D, 0, GLES30.GL_RGBA8, w, h, 0,
                GLES30.GL_RGBA, GLES30.GL_UNSIGNED_BYTE, null);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER, GLES30.GL_LINEAR);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER, GLES30.GL_LINEAR);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_S, GLES30.GL_CLAMP_TO_EDGE);
        GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_T, GLES30.GL_CLAMP_TO_EDGE);
        GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, 0);

        GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, fbo[0]);
        GLES30.glFramebufferTexture2D(GLES30.GL_FRAMEBUFFER, GLES30.GL_COLOR_ATTACHMENT0,
                GLES30.GL_TEXTURE_2D, tex[0], 0);
        int status = GLES30.glCheckFramebufferStatus(GLES30.GL_FRAMEBUFFER);
        GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, 0);
        if (status != GLES30.GL_FRAMEBUFFER_COMPLETE) {
            Log.w(TAG, "FBO incomplete (" + w + "x" + h + "): 0x" + Integer.toHexString(status));
            deleteFbo(fbo[0], tex[0]);
            return null;
        }
        return new int[] { fbo[0], tex[0] };
    }

    private static void deleteFbo(int fbo, int tex) {
        if (fbo != 0) {
            GLES30.glDeleteFramebuffers(1, new int[] { fbo }, 0);
        }
        if (tex != 0) {
            GLES30.glDeleteTextures(1, new int[] { tex }, 0);
        }
    }

    private void cleanupOnRenderThread() {
        SurfaceTexture st = mSurfaceTexture;
        mSurfaceTexture = null;
        if (st != null) {
            try {
                st.setOnFrameAvailableListener(null);
            } catch (RuntimeException ignored) {
            }
        }
        Surface inSurf = mInputSurface;
        mInputSurface = null;

        // Detach and destroy the EGL window surface before releasing SurfaceTexture so the
        // backing SurfaceView BufferQueue disconnects its EGL producer as early as possible.
        if (mEglDisplay != EGL14.EGL_NO_DISPLAY && mEglContext != EGL14.EGL_NO_CONTEXT) {
            boolean hasCurrent = mEglSurface != EGL14.EGL_NO_SURFACE
                    && EGL14.eglMakeCurrent(mEglDisplay, mEglSurface, mEglSurface, mEglContext);
            if (hasCurrent) {
                deleteFbo(mStage0Fbo, mStage0Tex);
                deleteFbo(mStage1Fbo, mStage1Tex);
                if (mOesTexId != 0) {
                    GLES30.glDeleteTextures(1, new int[] { mOesTexId }, 0);
                }
                if (mOesProgram != 0) {
                    GLES30.glDeleteProgram(mOesProgram);
                }
                if (mEasuProgram != 0) {
                    GLES30.glDeleteProgram(mEasuProgram);
                }
                if (mRcasProgram != 0) {
                    GLES30.glDeleteProgram(mRcasProgram);
                }
            }
            mStage0Fbo = 0;
            mStage0Tex = 0;
            mStage0W = 0;
            mStage0H = 0;
            mStage1Fbo = 0;
            mStage1Tex = 0;
            mStage1W = 0;
            mStage1H = 0;
            mOesTexId = 0;
            mOesProgram = 0;
            mEasuProgram = 0;
            mRcasProgram = 0;
            EGL14.eglMakeCurrent(mEglDisplay, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE,
                    EGL14.EGL_NO_CONTEXT);
        }
        if (mEglDisplay != EGL14.EGL_NO_DISPLAY && mEglSurface != EGL14.EGL_NO_SURFACE) {
            EGL14.eglDestroySurface(mEglDisplay, mEglSurface);
            mEglSurface = EGL14.EGL_NO_SURFACE;
        }
        if (mEglDisplay != EGL14.EGL_NO_DISPLAY && mEglContext != EGL14.EGL_NO_CONTEXT) {
            EGL14.eglDestroyContext(mEglDisplay, mEglContext);
            mEglContext = EGL14.EGL_NO_CONTEXT;
        }
        if (mEglDisplay != EGL14.EGL_NO_DISPLAY && mEglInitialized) {
            EGL14.eglTerminate(mEglDisplay);
            mEglInitialized = false;
        }
        mEglDisplay = EGL14.EGL_NO_DISPLAY;
        EGL14.eglReleaseThread();

        if (inSurf != null) {
            try {
                inSurf.release();
            } catch (RuntimeException ignored) {
            }
        }
        if (st != null) {
            try {
                st.release();
            } catch (RuntimeException ignored) {
            }
        }
    }

    private static EGLConfig chooseEglConfig(EGLDisplay display, int renderableType) {
        int[] attribs = new int[] {
            EGL14.EGL_RED_SIZE, 8,
            EGL14.EGL_GREEN_SIZE, 8,
            EGL14.EGL_BLUE_SIZE, 8,
            EGL14.EGL_ALPHA_SIZE, 8,
            EGL14.EGL_SURFACE_TYPE, EGL14.EGL_WINDOW_BIT,
            EGL14.EGL_RENDERABLE_TYPE, renderableType,
            EGL14.EGL_NONE
        };
        EGLConfig[] configs = new EGLConfig[1];
        int[] num = new int[1];
        if (!EGL14.eglChooseConfig(display, attribs, 0, configs, 0, 1, num, 0) || num[0] <= 0) {
            return null;
        }
        return configs[0];
    }

    private static int buildProgram(String vertSrc, String fragSrc) {
        int vs = compileShader(GLES30.GL_VERTEX_SHADER, vertSrc);
        if (vs == 0) return 0;
        int fs = compileShader(GLES30.GL_FRAGMENT_SHADER, fragSrc);
        if (fs == 0) {
            GLES30.glDeleteShader(vs);
            return 0;
        }
        int prog = GLES30.glCreateProgram();
        if (prog == 0) {
            GLES30.glDeleteShader(vs);
            GLES30.glDeleteShader(fs);
            return 0;
        }
        GLES30.glAttachShader(prog, vs);
        GLES30.glAttachShader(prog, fs);
        GLES30.glLinkProgram(prog);
        GLES30.glDeleteShader(vs);
        GLES30.glDeleteShader(fs);
        int[] linked = new int[1];
        GLES30.glGetProgramiv(prog, GLES30.GL_LINK_STATUS, linked, 0);
        if (linked[0] == 0) {
            Log.w(TAG, "Program link error: " + GLES30.glGetProgramInfoLog(prog));
            GLES30.glDeleteProgram(prog);
            return 0;
        }
        return prog;
    }

    private static int compileShader(int type, String src) {
        int shader = GLES30.glCreateShader(type);
        if (shader == 0) return 0;
        GLES30.glShaderSource(shader, src);
        GLES30.glCompileShader(shader);
        int[] compiled = new int[1];
        GLES30.glGetShaderiv(shader, GLES30.GL_COMPILE_STATUS, compiled, 0);
        if (compiled[0] == 0) {
            Log.w(TAG, "Shader compile error: " + GLES30.glGetShaderInfoLog(shader));
            GLES30.glDeleteShader(shader);
            return 0;
        }
        return shader;
    }

    static float computeRcasSharpnessScale(int sharpnessPct) {
        int clamped = clamp(sharpnessPct, 0, 100);
        if (clamped <= 0) return 0.0f;
        double stops = 2.0 * (1.0 - clamped / 100.0);
        return (float) Math.pow(2.0, -stops);
    }

    private static int clamp(int value, int lo, int hi) {
        return Math.max(lo, Math.min(hi, value));
    }
}
