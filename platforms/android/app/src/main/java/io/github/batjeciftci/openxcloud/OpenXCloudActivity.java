package io.github.batjeciftci.openxcloud;

import android.app.ActivityManager;
import android.app.AlertDialog;
import android.app.Presentation;
import android.app.UiModeManager;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ConfigurationInfo;
import android.content.pm.PackageManager;
import android.content.res.AssetManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkInfo;
import android.net.Uri;
import android.net.wifi.WifiManager;
import android.os.Build;
import android.os.Bundle;
import android.os.CombinedVibration;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.os.VibratorManager;
import android.provider.Settings;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.RelativeLayout;
import android.window.OnBackInvokedCallback;
import android.window.OnBackInvokedDispatcher;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.TimeZone;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

public class OpenXCloudActivity extends SDLActivity {
    private static final String TAG = "OpenXCloud";
    // Literal feature string (the PackageManager constant was added in API 23; minSdk is 21).
    private static final String FEATURE_AUTOMOTIVE = "android.hardware.type.automotive";
    private static final String ASSET_STAMP_FILE = ".assets_stamp";
    private static final String LAST_CRASH_FILE = "last_crash.txt";
    private static final int MAX_CRASH_FILE_BYTES = 2048;
    private static final int MAX_CRASH_FRAMES = 5;
    private static final int MAX_EXTERNAL_PRESENTATION_RECOVERIES = 3;
    private static final long EXTERNAL_RECOVERY_WINDOW_MS = 5000L;
    private static final int MAX_FSR_TRANSIENT_RECOVERIES = 2;

    private static final Pattern PAT_URL_USERINFO =
            Pattern.compile("((?:https?|wss?)://)[^\\s\"'<>\\)\\]}?/#]+@", Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_URL_QUERY =
            Pattern.compile("((?:https?|wss?)://[^\\s\"'<>\\)\\]}?]+)\\?[^\\s\"'<>\\)\\]}]+",
                    Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_BARE_QUERY =
            Pattern.compile("\\?[A-Za-z0-9_.-]+=[^\\s\"'<>\\)\\]}]+");
    private static final Pattern PAT_AUTH_XBL =
            Pattern.compile("\\b(authorization\\s*[:=]\\s*)XBL3\\.0\\s+x=[^\\s\"',&\\)\\]}]+",
                    Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_XBL =
            Pattern.compile("\\bXBL3\\.0\\s+x=[^\\s\"',&\\)\\]}]+", Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_AUTH_HEADER =
            Pattern.compile("\\b(Bearer|Basic)\\s+[^\\s\"',;&\\)\\]}]+", Pattern.CASE_INSENSITIVE);
    private static final String DIAG_NAME_KEYS =
            "(?:gamertag|console_name|consolename|real_name|realname|display_name|displayname)";
    private static final String DIAG_SINGLE_KEYS =
            "(?:access_token|refresh_token|id_token|user_token|usertoken|xsts_token|xbl_token|" +
            "token|authorization|cookie|secret|password|passwd|otc|user_code|usercode|" +
            "device_code|devicecode|auth_code|code|email|xuid|account_id|accountid|account|" +
            "serial_number|serialnumber|serial|device_id|deviceid|session_id|sessionid|duid)";
    private static final Pattern PAT_NAME_QUOTED = Pattern.compile(
            "\\b(" + DIAG_NAME_KEYS + "\\s*[:=]\\s*)(?:\"[^\"]*\"|'[^']*')", Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_NAME_UNQUOTED = Pattern.compile(
            "\\b(" + DIAG_NAME_KEYS + "\\s*[:=]\\s*)([^,;|&\\)\\]}]+)", Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_KEY_QUOTED = Pattern.compile(
            "\\b(" + DIAG_SINGLE_KEYS + "\\s*[:=]\\s*)(?:\"[^\"]*\"|'[^']*')", Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_KEY_UNQUOTED = Pattern.compile(
            "\\b(" + DIAG_SINGLE_KEYS + "\\s*[:=]\\s*)(?:(?:Bearer|Basic|XBL3\\.0)\\s+)?([^\\s,\"';&\\)\\]}]+)",
            Pattern.CASE_INSENSITIVE);
    private static final Pattern PAT_JWT = Pattern.compile("\\beyJ[A-Za-z0-9._=-]{8,}");
    private static final Pattern PAT_EMAIL = Pattern.compile(
            "[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+(?:\\.[A-Za-z0-9-]+)*\\.[A-Za-z]{2,}" +
            "(?!\\.[A-Za-z0-9@]|[A-Za-z0-9@])");
    private static final Pattern PAT_MAC =
            Pattern.compile("\\b(?:[0-9A-Fa-f]{2}[:\\-]){5}[0-9A-Fa-f]{2}\\b");
    private static final Pattern PAT_IPV4 = Pattern.compile(
            "(?<![0-9A-Za-z.])(?:\\d{1,3}\\.){3}\\d{1,3}(?![0-9A-Za-z]|\\.[0-9A-Za-z.])");
    private static final Pattern PAT_IPV6 = Pattern.compile(
            "\\b(?:[0-9A-Fa-f]{1,4}:){7}[0-9A-Fa-f]{1,4}(?:%[A-Za-z0-9_-]+)?\\b" +
            "|(?:[0-9A-Fa-f]{1,4}:){1,6}:[0-9A-Fa-f:.]{0,20}(?:%[A-Za-z0-9_-]+)?" +
            "|::[0-9A-Fa-f]{1,4}(?::[0-9A-Fa-f]{1,4}){0,5}(?:%[A-Za-z0-9_-]+)?");
    private static final Pattern PAT_LONG_TOKEN = Pattern.compile("[A-Za-z0-9._~+/=-]{32,}");
    private static final Pattern PAT_DOTTED_IDENT =
            Pattern.compile("^[A-Za-z][A-Za-z0-9_$]*(?:\\.[A-Za-z][A-Za-z0-9_$]*)+$");
    private static final Pattern PAT_CTRL = Pattern.compile("[\\x00-\\x1F\\x7F]+");
    private static final Pattern PAT_WS = Pattern.compile("\\s+");

    private static volatile OpenXCloudActivity sInstance = null;
    private static volatile boolean sCrashHandlerInstalled = false;
    private static final boolean ALLOW_PORTRAIT_SHELL = true;

    private SurfaceView mVideoSurface = null;
    private View.OnLayoutChangeListener mLayoutChangeListener = null;
    private int mVideoLogicalX = 0;
    private int mVideoLogicalY = 0;
    private int mVideoLogicalW = 1920;
    private int mVideoLogicalH = 1080;
    private int mVideoCanvasW = 1920;
    private int mVideoCanvasH = 1080;
    private int mVideoAspectMode = 0; // 0 = Fit (16:9), 1 = Stretch
    private int mLastInsetTop = -1;
    private int mLastInsetRight = -1;
    private int mLastInsetBottom = -1;
    private int mLastInsetLeft = -1;
    private volatile boolean mDebugDiagnosticsRequested = false;
    private volatile boolean mShowingStartupFailure = false;
    private AlertDialog mStartupFailureDialog = null;
    private AlertDialog mPreviousCrashDialog = null;
    private WifiManager.WifiLock mWifiLock = null;
    private boolean mStreamingWifiLockWanted = false;
    private boolean mStreamKeepAliveWanted = false;
    private boolean mStreamKeepAliveActive = false;
    private WifiManager.MulticastLock mMulticastLock = null;
    private boolean mCompanionMulticastWanted = false;
    private boolean mCastDiscoveryMulticastWanted = false;
    private volatile boolean mInForeground = false;
    private volatile boolean mIsTv = false;
    private volatile boolean mIsAutomotive = false;
    private static final int MAX_RUMBLE_SLOTS = 4;
    private final Object mRumbleLock = new Object();
    private Vibrator mDeviceVibrator = null;
    private final boolean[] mSlotGamepadRumbleActive = new boolean[MAX_RUMBLE_SLOTS];
    private final int[] mSlotInputDeviceIds = new int[] {-1, -1, -1, -1};
    private boolean mDeviceVibratorActive = false;
    private boolean mLoggedRumbleError = false;
    private DisplayManager mDisplayManager = null;
    private DisplayManager.DisplayListener mDisplayListener = null;
    private Display mExternalDisplay = null;
    private ExternalVideoPresentation mExternalPresentation = null;
    private Surface mPhoneVideoSurface = null;
    private Surface mExternalVideoSurface = null;
    private Surface mActiveNativeSurface = null;
    private int mPhoneSurfaceW = 0;
    private int mPhoneSurfaceH = 0;
    private int mVideoSourceW = 1920;
    private int mVideoSourceH = 1080;
    private int mVideoUpscalingMode = VideoFsrRenderer.MODE_OFF;
    private int mVideoSharpnessPct = 50;
    private volatile boolean mSupportsGles30 = false;
    private boolean mFsrPermanentFailure = false;
    private boolean mFsrTransientSuspended = false;
    private int mFsrTransientFailures = 0;
    private VideoFsrRenderer mFsrRenderer = null;
    private Surface mFsrOutputSurface = null;
    private int mExternalDisplayW = 0;
    private int mExternalDisplayH = 0;
    private boolean mStreamingActive = false;
    private boolean mVideoWantedVisible = false;
    private boolean mLastExternalActive = false;
    private int mLastExternalW = 0;
    private int mLastExternalH = 0;
    private final Handler mMainHandler = new Handler(Looper.getMainLooper());
    private Runnable mPendingExternalRecovery = null;
    private int mExternalRecoveryCount = 0;
    private long mExternalRecoveryWindowStartMs = 0L;

    private static native void nativeSetVideoSurface(Surface surface);
    private static native void nativeSetSafeInsets(int top, int right, int bottom, int left);
    private static native void nativeSetExternalDisplayState(boolean active, int width, int height);

    @Override
    protected String[] getLibraries() {
        // Load libc++_shared explicitly first for Android 5.0-5.1 (API 21-22) linker compatibility.
        return new String[] {
            "c++_shared",
            "SDL2",
            "main"
        };
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) {
        SDLSurface surface = super.createSDLSurface(context);
        // Layer the translucent SDL2 GLES2 UI above the dedicated hardware video SurfaceView.
        surface.setZOrderMediaOverlay(true);
        surface.getHolder().setFormat(PixelFormat.TRANSLUCENT);
        surface.setKeepScreenOn(true);
        return surface;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        sInstance = this;
        mIsTv = isTv();
        mIsAutomotive = isAutomotiveDevice();
        mSupportsGles30 = detectGles30Support();
        installCrashHandler(getApplicationContext());
        updateDebugFlagFromIntent(getIntent());
        if (isTv()) {
            setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED);
        } else if (!isAutomotive()) {
            applyShellOrientation(false);
        }
        extractBundledAssets();
        super.onCreate(savedInstanceState);

        if (mBrokenLibraries || mLayout == null) {
            return;
        }
        showPreviousCrashIfPresent();

        // OLED handhelds and TVs may ignore the window flag alone; also set it on the views.
        applyKeepScreenOn();
        mLayout.setKeepScreenOn(true);
        applyImmersiveMode();
        if (Build.VERSION.SDK_INT >= 33) {
            Api33BackHelper.register(this);
        }

        mLayout.setBackgroundColor(Color.BLACK);

        mVideoSurface = new SurfaceView(this);
        mVideoSurface.setFocusable(false);
        mVideoSurface.setFocusableInTouchMode(false);
        mVideoSurface.setKeepScreenOn(true);
        // Keep the video overlay SurfaceView GONE until a stream starts so boot uses a single SurfaceView.
        mVideoSurface.setVisibility(View.GONE);
        mVideoSurface.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                mPhoneVideoSurface = holder.getSurface();
                Rect frame = holder.getSurfaceFrame();
                if (frame != null && frame.width() > 0 && frame.height() > 0) {
                    mPhoneSurfaceW = frame.width();
                    mPhoneSurfaceH = frame.height();
                }
                if (!mFsrPermanentFailure) {
                    mFsrTransientSuspended = false;
                }
                pushActiveVideoSurface();
            }

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                mPhoneVideoSurface = holder.getSurface();
                if (width > 0 && height > 0) {
                    mPhoneSurfaceW = width;
                    mPhoneSurfaceH = height;
                }
                if (mFsrRenderer != null && mFsrOutputSurface == mPhoneVideoSurface
                        && width > 0 && height > 0) {
                    mFsrRenderer.resize(width, height);
                }
                pushActiveVideoSurface();
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
                mPhoneVideoSurface = null;
                mPhoneSurfaceW = 0;
                mPhoneSurfaceH = 0;
                pushActiveVideoSurface();
            }
        });

        if (!isTv() && !isAutomotive()) {
            registerExternalDisplayListener();
        }

        RelativeLayout.LayoutParams params = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT);
        mLayout.addView(mVideoSurface, 0, params);
        mLayout.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener() {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                WindowInsets result = v.onApplyWindowInsets(insets);
                pushSafeInsets(result != null ? result : insets);
                return result;
            }
        });
        mLayoutChangeListener = new View.OnLayoutChangeListener() {
            @Override
            public void onLayoutChange(View v, int left, int top, int right, int bottom,
                                       int oldLeft, int oldTop, int oldRight, int oldBottom) {
                int newW = right - left;
                int newH = bottom - top;
                int oldW = oldRight - oldLeft;
                int oldH = oldBottom - oldTop;
                if (newW > 0 && newH > 0 && (newW != oldW || newH != oldH)) {
                    applyVideoSurfaceLayout();
                }
                pushSafeInsets(null);
            }
        };
        mLayout.addOnLayoutChangeListener(mLayoutChangeListener);
        applyVideoSurfaceLayout();
        pushSafeInsets(null);
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        updateDebugFlagFromIntent(intent);
    }

    @Override
    protected void onResume() {
        super.onResume();
        mInForeground = true;
        applyKeepScreenOn();
        updateStreamingWifiLock();
        updateStreamKeepAliveService();
        updateCompanionMulticastLock();
        if (!isTv() && !isAutomotive()) {
            mExternalRecoveryCount = 0;
            refreshExternalDisplay();
            updateExternalPresentation();
        }
        pushActiveVideoSurface();
    }

    @Override
    protected void onPause() {
        mInForeground = false;
        cancelGamepadRumbleFallback();
        dismissExternalPresentation();
        releaseStreamingWifiLock();
        mCastDiscoveryMulticastWanted = false;
        releaseCompanionMulticastLock();
        super.onPause();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyKeepScreenOn();
            applyImmersiveMode();
            pushSafeInsets(null);
        }
    }

    private void applyKeepScreenOn() {
        Window window = getWindow();
        if (window == null) return;
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    }

    private void applyImmersiveMode() {
        Window window = getWindow();
        if (window == null) return;
        if (Build.VERSION.SDK_INT >= 30) {
            Api30InsetsHelper.apply(window);
        } else if (Build.VERSION.SDK_INT >= 28) {
            Api28CutoutHelper.apply(window);
            applyLegacyImmersiveMode(window);
        } else {
            applyLegacyImmersiveMode(window);
        }
    }

    private void applyShellOrientation(boolean streaming) {
        if (isTv() || isAutomotive()) return;
        int mode = streaming
                ? ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                : (ALLOW_PORTRAIT_SHELL
                        ? ActivityInfo.SCREEN_ORIENTATION_FULL_USER
                        : ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
        if (getRequestedOrientation() != mode) {
            setRequestedOrientation(mode);
        }
    }

    private void pushSafeInsets(WindowInsets supplied) {
        if (mBrokenLibraries || mLayout == null) return;
        int top = 0;
        int right = 0;
        int bottom = 0;
        int left = 0;
        if (!isTv()) {
            int[] insets;
            if (Build.VERSION.SDK_INT >= 30) {
                insets = Api30InsetsHelper.readSafeInsets(mLayout, supplied);
            } else if (Build.VERSION.SDK_INT >= 28) {
                insets = Api28CutoutHelper.readSafeInsets(mLayout, supplied);
            } else {
                insets = null;
            }
            if (insets != null && insets.length == 4) {
                top = Math.max(0, insets[0]);
                right = Math.max(0, insets[1]);
                bottom = Math.max(0, insets[2]);
                left = Math.max(0, insets[3]);
            }
        }
        if (top == mLastInsetTop && right == mLastInsetRight &&
                bottom == mLastInsetBottom && left == mLastInsetLeft) {
            return;
        }
        mLastInsetTop = top;
        mLastInsetRight = right;
        mLastInsetBottom = bottom;
        mLastInsetLeft = left;
        try {
            nativeSetSafeInsets(top, right, bottom, left);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    @SuppressWarnings("deprecation")
    private static void applyLegacyImmersiveMode(Window window) {
        View decor = window.getDecorView();
        if (decor == null) return;
        decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN);
    }

    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint) {
        // Orientation is managed explicitly by applyShellOrientation() / setStreamingOrientation().
        return;
    }

    @Override
    public void finish() {
        if (mShowingStartupFailure) {
            return;
        }
        super.finish();
    }

    @Override
    protected void onDestroy() {
        mStreamingWifiLockWanted = false;
        mCompanionMulticastWanted = false;
        mCastDiscoveryMulticastWanted = false;
        mStreamingActive = false;
        mVideoWantedVisible = false;
        mInForeground = false;
        cancelGamepadRumbleFallback();
        synchronized (mRumbleLock) {
            mDeviceVibrator = null;
        }
        mStreamKeepAliveWanted = false;
        mStreamKeepAliveActive = false;
        StreamKeepAliveService.stop(getApplicationContext());
        unregisterExternalDisplayListener();
        dismissExternalPresentation();
        releaseStreamingWifiLock();
        releaseCompanionMulticastLock();
        mWifiLock = null;
        mMulticastLock = null;
        mShowingStartupFailure = false;
        if (mStartupFailureDialog != null) {
            try {
                mStartupFailureDialog.dismiss();
            } catch (Exception ignored) {
            }
            mStartupFailureDialog = null;
        }
        if (mPreviousCrashDialog != null) {
            try {
                mPreviousCrashDialog.dismiss();
            } catch (Exception ignored) {
            }
            mPreviousCrashDialog = null;
        }
        if (mLayout != null) {
            mLayout.setOnApplyWindowInsetsListener(null);
            if (mLayoutChangeListener != null) {
                mLayout.removeOnLayoutChangeListener(mLayoutChangeListener);
                mLayoutChangeListener = null;
            }
        }
        if (!mBrokenLibraries) {
            try {
                nativeSetExternalDisplayState(false, 0, 0);
            } catch (UnsatisfiedLinkError ignored) {
            }
            try {
                pushNativeVideoSurface(null);
            } catch (RuntimeException ignored) {
            }
        }
        releaseFsrRenderer();
        if (sInstance == this) {
            sInstance = null;
        }
        super.onDestroy();
    }

    @Override
    public void onBackPressed() {
        // Back navigation is handled inside the SDL TV shell via SDL_SCANCODE_AC_BACK.
        if (mBrokenLibraries) {
            super.onBackPressed();
        }
    }

    private void updateDebugFlagFromIntent(Intent intent) {
        if (!BuildConfig.DEBUG) {
            mDebugDiagnosticsRequested = false;
            return;
        }
        mDebugDiagnosticsRequested = intent != null && intent.getBooleanExtra("xc_debug", false);
    }

    private void extractBundledAssets() {
        File filesDir = getFilesDir();
        if (filesDir == null) return;

        File confDir = new File(filesDir, "conf");
        if (!confDir.exists()) {
            confDir.mkdirs();
        }

        String stamp = BuildConfig.VERSION_NAME + ":" + BuildConfig.VERSION_CODE;
        File stampFile = new File(filesDir, ASSET_STAMP_FILE);
        String[] assets = new String[] {
            "ca-certificates.crt",
            "fonts/DejaVuSans.ttf",
            "fonts/DejaVuSans-Bold.ttf",
            "logo.png"
        };

        boolean needsCopy = !stampMatches(stampFile, stamp);
        if (!needsCopy) {
            for (String rel : assets) {
                if (!new File(filesDir, rel).isFile()) {
                    needsCopy = true;
                    break;
                }
            }
        }
        if (!needsCopy) return;

        AssetManager am = getAssets();
        boolean allOk = true;
        for (String rel : assets) {
            if (!copyAsset(am, rel, new File(filesDir, rel))) {
                allOk = false;
            }
        }
        if (allOk) {
            writeStamp(stampFile, stamp);
        }
    }

    private static boolean stampMatches(File stampFile, String expected) {
        if (!stampFile.isFile()) return false;
        try (InputStream in = new java.io.FileInputStream(stampFile)) {
            byte[] buf = new byte[128];
            int n = in.read(buf);
            if (n <= 0) return false;
            String actual = new String(buf, 0, n, StandardCharsets.UTF_8).trim();
            return expected.equals(actual);
        } catch (IOException ignored) {
            return false;
        }
    }

    private static void writeStamp(File stampFile, String stamp) {
        try (FileOutputStream out = new FileOutputStream(stampFile)) {
            out.write(stamp.getBytes(StandardCharsets.UTF_8));
        } catch (IOException e) {
            Log.w(TAG, "Unable to write asset stamp: " + e.getMessage());
        }
    }

    private static boolean copyAsset(AssetManager am, String assetPath, File dst) {
        File parent = dst.getParentFile();
        if (parent != null && !parent.exists() && !parent.mkdirs() && !parent.isDirectory()) {
            Log.w(TAG, "Unable to create directory for asset " + assetPath);
            return false;
        }
        File tmp = new File(dst.getPath() + ".tmp");
        try (InputStream in = am.open(assetPath);
             FileOutputStream out = new FileOutputStream(tmp)) {
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            out.getFD().sync();
            if (!tmp.renameTo(dst)) {
                dst.delete();
                if (!tmp.renameTo(dst)) {
                    tmp.delete();
                    Log.w(TAG, "Unable to install extracted asset " + assetPath);
                    return false;
                }
            }
            return true;
        } catch (IOException e) {
            tmp.delete();
            Log.w(TAG, "Unable to extract asset " + assetPath + ": " + e.getMessage());
            return false;
        }
    }

    // ---- JNI bridge methods called from native C++ adapters ----

    public static String getFilesDirPath() {
        OpenXCloudActivity act = sInstance;
        if (act == null || act.getFilesDir() == null) return ".";
        return act.getFilesDir().getAbsolutePath();
    }

    public static int getLinkHint() {
        OpenXCloudActivity act = sInstance;
        if (act == null) return 0;
        ConnectivityManager cm = (ConnectivityManager) act.getSystemService(Context.CONNECTIVITY_SERVICE);
        if (cm == null) return 0;
        if (Build.VERSION.SDK_INT >= 23) {
            Network net = cm.getActiveNetwork();
            if (net == null) return 0;
            NetworkCapabilities caps = cm.getNetworkCapabilities(net);
            if (caps == null) return 0;
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)) return 1;
            if (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) return 2;
            return 0;
        }
        @SuppressWarnings("deprecation")
        NetworkInfo info = cm.getActiveNetworkInfo();
        if (info == null || !info.isConnected()) return 0;
        @SuppressWarnings("deprecation")
        int type = info.getType();
        if (type == ConnectivityManager.TYPE_ETHERNET) return 1;
        if (type == ConnectivityManager.TYPE_WIFI) return 2;
        return 0;
    }

    public static boolean isWifi() {
        return getLinkHint() == 2;
    }

    public static String getLocale() {
        Locale locale = Locale.getDefault();
        if (locale == null) return "en-US";
        String tag = locale.toLanguageTag();
        return (tag == null || tag.isEmpty()) ? "en-US" : tag;
    }

    public static int getTzOffsetMinutes() {
        return TimeZone.getDefault().getOffset(System.currentTimeMillis()) / 60000;
    }

    public static boolean openUrl(String url) {
        OpenXCloudActivity act = sInstance;
        if (act == null || url == null) return false;
        if (!url.startsWith("https://") && !url.startsWith("http://")) return false;
        try {
            Intent intent = new Intent(Intent.ACTION_VIEW, Uri.parse(url));
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            act.startActivity(intent);
            return true;
        } catch (Exception e) {
            Log.w(TAG, "openUrl failed: " + e.getMessage());
            return false;
        }
    }

    public static boolean isTv() {
        OpenXCloudActivity act = sInstance;
        if (act == null) return false;
        UiModeManager uiMode = (UiModeManager) act.getSystemService(Context.UI_MODE_SERVICE);
        if (uiMode != null && uiMode.getCurrentModeType() == Configuration.UI_MODE_TYPE_TELEVISION) {
            return true;
        }
        PackageManager pm = act.getPackageManager();
        return pm != null && pm.hasSystemFeature(PackageManager.FEATURE_LEANBACK);
    }

    public boolean isAutomotiveDevice() {
        PackageManager pm = getPackageManager();
        return pm != null && pm.hasSystemFeature(FEATURE_AUTOMOTIVE);
    }

    public static boolean isAutomotive() {
        OpenXCloudActivity act = sInstance;
        return act != null && act.isAutomotiveDevice();
    }

    public static boolean hasTouchscreen() {
        OpenXCloudActivity act = sInstance;
        if (act == null) return false;
        PackageManager pm = act.getPackageManager();
        return pm != null && pm.hasSystemFeature(PackageManager.FEATURE_TOUCHSCREEN);
    }

    public static int getSmallestScreenWidthDp() {
        OpenXCloudActivity act = sInstance;
        if (act == null) return 0;
        try {
            Resources res = act.getResources();
            if (res == null) return 0;
            Configuration cfg = res.getConfiguration();
            if (cfg == null) return 0;
            return Math.max(0, cfg.smallestScreenWidthDp);
        } catch (Exception e) {
            Log.w(TAG, "getSmallestScreenWidthDp failed: " + e.getMessage());
            return 0;
        }
    }

    @SuppressWarnings("deprecation")
    private static boolean readLegacyRealMetrics(OpenXCloudActivity act, DisplayMetrics out) {
        WindowManager wm = (WindowManager) act.getSystemService(Context.WINDOW_SERVICE);
        Display display = (wm != null) ? wm.getDefaultDisplay() : null;
        if (display == null) return false;
        display.getRealMetrics(out);
        return out.widthPixels > 0 && out.heightPixels > 0;
    }

    public static int[] getDisplayMetrics() {
        OpenXCloudActivity act = sInstance;
        if (act == null) return new int[] {0, 0, 0, 0, 0};
        try {
            Resources res = act.getResources();
            DisplayMetrics resDm = (res != null) ? res.getDisplayMetrics() : null;
            int widthPx = 0;
            int heightPx = 0;
            float xdpi = (resDm != null) ? resDm.xdpi : 0f;
            float ydpi = (resDm != null) ? resDm.ydpi : 0f;
            int densityDpi = (resDm != null) ? resDm.densityDpi : 0;

            if (Build.VERSION.SDK_INT >= 30) {
                int[] bounds = Api30InsetsHelper.readMaxWindowSize(act);
                if (bounds != null && bounds.length == 2) {
                    widthPx = bounds[0];
                    heightPx = bounds[1];
                }
            } else {
                DisplayMetrics realDm = new DisplayMetrics();
                if (readLegacyRealMetrics(act, realDm)) {
                    widthPx = realDm.widthPixels;
                    heightPx = realDm.heightPixels;
                    if (realDm.xdpi > 0f) xdpi = realDm.xdpi;
                    if (realDm.ydpi > 0f) ydpi = realDm.ydpi;
                    if (realDm.densityDpi > 0) densityDpi = realDm.densityDpi;
                }
            }
            if ((widthPx <= 0 || heightPx <= 0) && resDm != null) {
                widthPx = resDm.widthPixels;
                heightPx = resDm.heightPixels;
            }
            return new int[] {
                Math.max(0, widthPx),
                Math.max(0, heightPx),
                Math.max(0, Math.round(xdpi)),
                Math.max(0, Math.round(ydpi)),
                Math.max(0, densityDpi)
            };
        } catch (Exception e) {
            Log.w(TAG, "getDisplayMetrics failed: " + e.getMessage());
            return new int[] {0, 0, 0, 0, 0};
        }
    }

    public static boolean copyToClipboard(final String text) {
        final OpenXCloudActivity act = sInstance;
        if (act == null || text == null || text.isEmpty()) return false;
        final AtomicBoolean ok = new AtomicBoolean(false);
        final Runnable task = new Runnable() {
            @Override
            public void run() {
                try {
                    ClipboardManager cm =
                            (ClipboardManager) act.getSystemService(Context.CLIPBOARD_SERVICE);
                    if (cm == null) return;
                    cm.setPrimaryClip(ClipData.newPlainText("OpenXCloud sign-in code", text));
                    ok.set(true);
                } catch (Exception e) {
                    Log.w(TAG, "copyToClipboard failed: " + e.getMessage());
                }
            }
        };
        try {
            if (Looper.myLooper() == Looper.getMainLooper()) {
                task.run();
                return ok.get();
            }
            final CountDownLatch latch = new CountDownLatch(1);
            act.runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    try {
                        task.run();
                    } finally {
                        latch.countDown();
                    }
                }
            });
            latch.await(250, TimeUnit.MILLISECONDS);
            return ok.get();
        } catch (Exception e) {
            Log.w(TAG, "copyToClipboard dispatch failed: " + e.getMessage());
            return false;
        }
    }

    public static int getApiLevel() {
        return Build.VERSION.SDK_INT;
    }

    public static String getDeviceModel() {
        String manufacturer = (Build.MANUFACTURER != null) ? Build.MANUFACTURER.trim() : "";
        String model = (Build.MODEL != null) ? Build.MODEL.trim() : "";
        String combined;
        if (model.isEmpty()) {
            combined = manufacturer;
        } else if (manufacturer.isEmpty() ||
                model.toLowerCase(Locale.US).startsWith(manufacturer.toLowerCase(Locale.US))) {
            combined = model;
        } else {
            combined = manufacturer + " " + model;
        }
        return sanitizeDiagnosticText(combined, 48);
    }

    @SuppressWarnings("deprecation")
    private static String getPrimaryAbi() {
        String abi = "";
        if (Build.VERSION.SDK_INT >= 21 && Build.SUPPORTED_ABIS != null && Build.SUPPORTED_ABIS.length > 0) {
            abi = Build.SUPPORTED_ABIS[0];
        } else if (Build.CPU_ABI != null) {
            abi = Build.CPU_ABI;
        }
        String clean = sanitizeDiagnosticText(abi, 24);
        return clean.isEmpty() ? "unknown" : clean;
    }

    private static String sanitizeDiagnosticText(String raw, int maxLen) {
        if (raw == null || raw.isEmpty()) return "";
        String s = PAT_CTRL.matcher(raw).replaceAll(" ");
        s = PAT_WS.matcher(s).replaceAll(" ").trim();
        s = PAT_URL_USERINFO.matcher(s).replaceAll("$1[redacted]@");
        s = PAT_URL_QUERY.matcher(s).replaceAll("$1?[redacted]");
        s = PAT_BARE_QUERY.matcher(s).replaceAll("?[redacted]");
        s = PAT_AUTH_XBL.matcher(s).replaceAll("$1XBL3.0 [redacted]");
        s = PAT_XBL.matcher(s).replaceAll("XBL3.0 [redacted]");
        s = PAT_AUTH_HEADER.matcher(s).replaceAll("$1 [redacted]");
        s = PAT_NAME_QUOTED.matcher(s).replaceAll("$1\"[redacted]\"");
        s = replaceUnquotedSensitive(s, PAT_NAME_UNQUOTED, false);
        s = PAT_KEY_QUOTED.matcher(s).replaceAll("$1\"[redacted]\"");
        s = replaceUnquotedSensitive(s, PAT_KEY_UNQUOTED, true);
        s = PAT_JWT.matcher(s).replaceAll("[redacted-jwt]");
        s = PAT_EMAIL.matcher(s).replaceAll("[redacted-email]");
        s = PAT_MAC.matcher(s).replaceAll("[redacted-mac]");
        Matcher m4 = PAT_IPV4.matcher(s);
        StringBuffer sb = new StringBuffer();
        while (m4.find()) {
            String ip = m4.group();
            String[] parts = ip.split("\\.");
            boolean valid = parts.length == 4;
            for (int i = 0; valid && i < 4; i++) {
                try {
                    int n = Integer.parseInt(parts[i]);
                    if (n < 0 || n > 255) valid = false;
                } catch (NumberFormatException e) {
                    valid = false;
                }
            }
            m4.appendReplacement(sb, valid ? "[redacted-ip]" : Matcher.quoteReplacement(ip));
        }
        m4.appendTail(sb);
        s = sb.toString();
        s = PAT_IPV6.matcher(s).replaceAll("[redacted-ip]");
        Matcher mt = PAT_LONG_TOKEN.matcher(s);
        StringBuffer sbt = new StringBuffer();
        while (mt.find()) {
            String tok = mt.group();
            boolean keep = PAT_DOTTED_IDENT.matcher(tok).matches();
            mt.appendReplacement(sbt, keep ? Matcher.quoteReplacement(tok) : "[redacted-token]");
        }
        mt.appendTail(sbt);
        s = sbt.toString();
        if (s.length() > maxLen) {
            s = (maxLen >= 3) ? (s.substring(0, maxLen - 3).trim() + "...") : s.substring(0, maxLen);
        }
        return s;
    }

    private static String replaceUnquotedSensitive(String s, Pattern pattern, boolean skipXblPrefix) {
        Matcher m = pattern.matcher(s);
        StringBuffer out = new StringBuffer();
        while (m.find()) {
            String val = m.group(2);
            String trimmed = (val != null) ? val.trim() : "";
            if (trimmed.isEmpty() || "[redacted]".equals(trimmed) ||
                    (skipXblPrefix && trimmed.startsWith("XBL3.0"))) {
                m.appendReplacement(out, Matcher.quoteReplacement(m.group(0)));
            } else {
                m.appendReplacement(out, Matcher.quoteReplacement(m.group(1) + "[redacted]"));
            }
        }
        m.appendTail(out);
        return out.toString();
    }

    private static String buildDiagnosticHeader() {
        String channel = BuildConfig.DEBUG ? "debug" : "release";
        String version = sanitizeDiagnosticText(BuildConfig.VERSION_NAME, 32);
        if (version.isEmpty()) version = "unknown";
        String release = sanitizeDiagnosticText(Build.VERSION.RELEASE, 24);
        String model = getDeviceModel();
        StringBuilder sb = new StringBuilder();
        sb.append("App: ").append(version).append(" (").append(channel).append(")\n");
        sb.append("API: ").append(Build.VERSION.SDK_INT);
        if (!release.isEmpty()) {
            sb.append(" (Android ").append(release).append(")");
        }
        sb.append("\n");
        sb.append("ABI: ").append(getPrimaryAbi()).append("\n");
        if (!model.isEmpty()) {
            sb.append("Model: ").append(model).append("\n");
        }
        return sb.toString();
    }

    private static void installCrashHandler(final Context appContext) {
        if (appContext == null) return;
        synchronized (OpenXCloudActivity.class) {
            if (sCrashHandlerInstalled) return;
            sCrashHandlerInstalled = true;
            final Thread.UncaughtExceptionHandler previous = Thread.getDefaultUncaughtExceptionHandler();
            Thread.setDefaultUncaughtExceptionHandler(new Thread.UncaughtExceptionHandler() {
                @Override
                public void uncaughtException(Thread thread, Throwable throwable) {
                    try {
                        writeCrashReport(appContext.getFilesDir(), throwable);
                    } catch (Throwable ignored) {
                    } finally {
                        if (previous != null) {
                            previous.uncaughtException(thread, throwable);
                        }
                    }
                }
            });
        }
    }

    private static void writeCrashReport(File filesDir, Throwable throwable) {
        if (filesDir == null || throwable == null) return;
        StringBuilder sb = new StringBuilder(512);
        sb.append(buildDiagnosticHeader());
        String cls = sanitizeDiagnosticText(throwable.getClass().getName(), 96);
        sb.append("Exception: ").append(cls.isEmpty() ? "Throwable" : cls).append("\n");
        StackTraceElement[] frames = throwable.getStackTrace();
        if (frames != null) {
            int count = Math.min(frames.length, MAX_CRASH_FRAMES);
            for (int i = 0; i < count; i++) {
                StackTraceElement f = frames[i];
                if (f == null) continue;
                String frame = f.getClassName() + "." + f.getMethodName() +
                        "(" + (f.getFileName() != null ? f.getFileName() : "?") + ":" + f.getLineNumber() + ")";
                sb.append("  ").append(sanitizeDiagnosticText(frame, 140)).append("\n");
            }
        }
        byte[] bytes = sb.toString().getBytes(StandardCharsets.UTF_8);
        if (bytes.length > MAX_CRASH_FILE_BYTES) {
            byte[] trimmed = new byte[MAX_CRASH_FILE_BYTES];
            System.arraycopy(bytes, 0, trimmed, 0, MAX_CRASH_FILE_BYTES);
            bytes = trimmed;
        }
        File dst = new File(filesDir, LAST_CRASH_FILE);
        File tmp = new File(filesDir, LAST_CRASH_FILE + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(bytes);
            out.getFD().sync();
        } catch (IOException e) {
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(dst)) {
            dst.delete();
            if (!tmp.renameTo(dst)) {
                tmp.delete();
            }
        }
    }

    private void showPreviousCrashIfPresent() {
        if (mDebugDiagnosticsRequested || isFinishing() || isDestroyed()) return;
        File filesDir = getFilesDir();
        if (filesDir == null) return;
        final File crashFile = new File(filesDir, LAST_CRASH_FILE);
        if (!crashFile.isFile()) return;
        String text = readBoundedFile(crashFile, MAX_CRASH_FILE_BYTES).trim();
        if (text.isEmpty()) {
            crashFile.delete();
            return;
        }
        StringBuilder clean = new StringBuilder();
        String[] lines = text.split("\\r?\\n");
        int shown = 0;
        for (int i = 0; i < lines.length && shown < 12; i++) {
            String line = sanitizeDiagnosticText(lines[i], 140);
            if (!line.isEmpty()) {
                if (clean.length() > 0) clean.append("\n");
                clean.append(line);
                shown++;
            }
        }
        final String message = clean.toString() + "\n\nNo personal or account data is shown.";
        runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (isFinishing() || isDestroyed()) return;
                try {
                    AlertDialog dialog = new AlertDialog.Builder(OpenXCloudActivity.this)
                            .setTitle("Previous crash diagnostics")
                            .setMessage(message)
                            .setCancelable(true)
                            .setPositiveButton("OK", new DialogInterface.OnClickListener() {
                                @Override
                                public void onClick(DialogInterface d, int which) {
                                    d.dismiss();
                                }
                            })
                            .setOnDismissListener(new DialogInterface.OnDismissListener() {
                                @Override
                                public void onDismiss(DialogInterface d) {
                                    mPreviousCrashDialog = null;
                                    crashFile.delete();
                                }
                            })
                            .create();
                    mPreviousCrashDialog = dialog;
                    dialog.show();
                } catch (Exception e) {
                    Log.w(TAG, "Unable to show previous crash dialog: " + e.getMessage());
                    mPreviousCrashDialog = null;
                    crashFile.delete();
                }
            }
        });
    }

    private static String readBoundedFile(File file, int maxBytes) {
        try (InputStream in = new FileInputStream(file)) {
            byte[] buf = new byte[maxBytes];
            int total = 0;
            while (total < maxBytes) {
                int n = in.read(buf, total, maxBytes - total);
                if (n <= 0) break;
                total += n;
            }
            return new String(buf, 0, total, StandardCharsets.UTF_8);
        } catch (IOException ignored) {
            return "";
        }
    }

    public static boolean isDebugBuild() {
        return BuildConfig.DEBUG;
    }

    public static boolean isDebugDiagnosticsRequested() {
        if (!BuildConfig.DEBUG) return false;
        OpenXCloudActivity act = sInstance;
        return act != null && act.mDebugDiagnosticsRequested;
    }

    public static void setVideoVisible(final boolean visible) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mVideoWantedVisible = visible;
                act.mStreamingActive = visible;
                if (visible) {
                    act.mExternalRecoveryCount = 0;
                }
                if (!isTv() && !isAutomotive()) {
                    act.refreshExternalDisplay();
                    act.updateExternalPresentation();
                }
                act.pushActiveVideoSurface();
            }
        });
    }

    public static void setVideoAspectMode(final int mode) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        final int clamped = (mode == 1) ? 1 : 0;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mVideoAspectMode = clamped;
                act.applyVideoSurfaceLayout();
                if (act.mExternalPresentation != null) {
                    act.mExternalPresentation.updateAspectMode(clamped);
                }
            }
        });
    }

    public static boolean supportsGles30() {
        OpenXCloudActivity act = sInstance;
        return act != null && act.mSupportsGles30;
    }

    private static int normalizeUpscalingMode(int mode) {
        return (mode == VideoFsrRenderer.MODE_RCAS || mode == VideoFsrRenderer.MODE_FSR1)
                ? mode
                : VideoFsrRenderer.MODE_OFF;
    }

    public static void setVideoUpscaling(final int mode, final int sharpnessPct) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        final int normalizedMode = normalizeUpscalingMode(mode);
        final int clampedSharpness = clamp(sharpnessPct, 0, 100);
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mVideoUpscalingMode = normalizedMode;
                act.mVideoSharpnessPct = clampedSharpness;
                if (!act.mFsrPermanentFailure) {
                    act.mFsrTransientSuspended = false;
                }
                if (act.mFsrRenderer != null && act.shouldUseFsrSurface()
                        && !act.mFsrRenderer.hasFailed()) {
                    // Live RCAS <-> FSR 1.0 or sharpness update without touching the decoder surface.
                    act.mFsrRenderer.updateParameters(normalizedMode, clampedSharpness);
                    return;
                }
                act.pushActiveVideoSurface();
            }
        });
    }

    public static void setVideoSourceSize(final int width, final int height) {
        final OpenXCloudActivity act = sInstance;
        if (act == null || width <= 0 || height <= 0) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mVideoSourceW = width;
                act.mVideoSourceH = height;
                if (act.mFsrRenderer != null) {
                    act.mFsrRenderer.setSourceSize(width, height);
                }
            }
        });
    }

    private boolean detectGles30Support() {
        try {
            ActivityManager am = (ActivityManager) getSystemService(Context.ACTIVITY_SERVICE);
            if (am == null) return false;
            ConfigurationInfo info = am.getDeviceConfigurationInfo();
            return info != null && info.reqGlEsVersion >= 0x30000;
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to query OpenGL ES version: " + e.getMessage());
            return false;
        }
    }

    private boolean shouldUseFsrSurface() {
        return mVideoUpscalingMode > VideoFsrRenderer.MODE_OFF
                && mSupportsGles30
                && !mFsrPermanentFailure
                && !mFsrTransientSuspended;
    }

    private void recordFsrTransientFailure(String reason) {
        if (mFsrPermanentFailure) return;
        mFsrTransientFailures++;
        if (mFsrTransientFailures > MAX_FSR_TRANSIENT_RECOVERIES) {
            mFsrPermanentFailure = true;
            mFsrTransientSuspended = false;
            Log.w(TAG, reason + "; transient recovery cap (" + MAX_FSR_TRANSIENT_RECOVERIES
                    + ") exceeded, disabling FSR permanently");
        } else {
            mFsrTransientSuspended = true;
            Log.w(TAG, reason + "; falling back to direct SurfaceView (transient "
                    + mFsrTransientFailures + "/" + MAX_FSR_TRANSIENT_RECOVERIES + ")");
        }
    }

    private void releaseFsrRenderer() {
        VideoFsrRenderer renderer = mFsrRenderer;
        mFsrRenderer = null;
        mFsrOutputSurface = null;
        if (renderer != null) {
            renderer.release();
        }
    }

    private void pushNativeVideoSurface(Surface surface) {
        mActiveNativeSurface = surface;
        try {
            nativeSetVideoSurface(surface);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    public static boolean openSystemCastSettings() {
        OpenXCloudActivity act = sInstance;
        if (act == null) return false;
        try {
            Intent intent = new Intent(Settings.ACTION_CAST_SETTINGS);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            act.startActivity(intent);
            return true;
        } catch (RuntimeException e) {
            // ActivityNotFoundException (subclass of RuntimeException) or OEM restriction: fall back to Display settings.
            try {
                Intent fallback = new Intent(Settings.ACTION_DISPLAY_SETTINGS);
                fallback.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
                act.startActivity(fallback);
                return true;
            } catch (RuntimeException e2) {
                Log.w(TAG, "openSystemCastSettings failed: " + e2.getMessage());
                return false;
            }
        }
    }

    private void registerExternalDisplayListener() {
        if (mDisplayListener != null) return;
        DisplayManager dm = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
        if (dm == null) return;
        mDisplayManager = dm;
        mDisplayListener = new DisplayManager.DisplayListener() {
            @Override
            public void onDisplayAdded(int displayId) {
                mExternalRecoveryCount = 0;
                refreshExternalDisplay();
                updateExternalPresentation();
            }

            @Override
            public void onDisplayChanged(int displayId) {
                refreshExternalDisplay();
                if (mExternalPresentation != null && mExternalDisplay != null
                        && mExternalDisplay.getDisplayId() == displayId) {
                    mExternalPresentation.applySurfaceLayout();
                }
                updateExternalPresentation();
            }

            @Override
            public void onDisplayRemoved(int displayId) {
                mExternalRecoveryCount = 0;
                refreshExternalDisplay();
                updateExternalPresentation();
            }
        };
        try {
            dm.registerDisplayListener(mDisplayListener, mMainHandler);
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to register DisplayListener: " + e.getMessage());
            mDisplayListener = null;
        }
        refreshExternalDisplay();
    }

    private void unregisterExternalDisplayListener() {
        if (mDisplayManager != null && mDisplayListener != null) {
            try {
                mDisplayManager.unregisterDisplayListener(mDisplayListener);
            } catch (RuntimeException ignored) {
            }
        }
        mDisplayListener = null;
        mDisplayManager = null;
        mExternalDisplay = null;
    }

    private void refreshExternalDisplay() {
        if (isTv() || isAutomotive()) {
            mExternalDisplay = null;
            return;
        }
        DisplayManager dm = mDisplayManager;
        if (dm == null) {
            dm = (DisplayManager) getSystemService(Context.DISPLAY_SERVICE);
            mDisplayManager = dm;
        }
        if (dm == null) {
            mExternalDisplay = null;
            return;
        }
        Display selected = null;
        try {
            Display[] displays = dm.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION);
            if (displays != null) {
                for (Display d : displays) {
                    if (d != null && d.isValid() && d.getDisplayId() != Display.DEFAULT_DISPLAY) {
                        selected = d;
                        break;
                    }
                }
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "getDisplays(PRESENTATION) failed: " + e.getMessage());
        }
        mExternalDisplay = selected;
    }

    private void updateExternalPresentation() {
        if (isTv() || isAutomotive() || !mInForeground || !mStreamingActive || isFinishing() || isDestroyed()
                || mExternalDisplay == null || !mExternalDisplay.isValid()) {
            dismissExternalPresentation();
            return;
        }
        if (mExternalPresentation != null) {
            Display current = mExternalPresentation.getDisplay();
            if (current != null && current.isValid()
                    && current.getDisplayId() == mExternalDisplay.getDisplayId()
                    && mExternalPresentation.isShowing()) {
                mExternalPresentation.updateAspectMode(mVideoAspectMode);
                return;
            }
            dismissExternalPresentation();
        }
        cancelPendingExternalRecovery();
        final ExternalVideoPresentation pres =
                new ExternalVideoPresentation(this, mExternalDisplay, mVideoAspectMode);
        pres.setOnDismissListener(new DialogInterface.OnDismissListener() {
            @Override
            public void onDismiss(DialogInterface dialog) {
                if (mExternalPresentation != pres) return;
                mExternalPresentation = null;
                mExternalVideoSurface = null;
                mExternalDisplayW = 0;
                mExternalDisplayH = 0;
                pushActiveVideoSurface();
                if (!isTv() && !isAutomotive() && mStreamingActive && mInForeground && !isFinishing() && !isDestroyed()) {
                    scheduleExternalPresentationRecovery();
                }
            }
        });
        // Assign before show() so callbacks triggered during show() observe mExternalPresentation.
        mExternalPresentation = pres;
        try {
            pres.show();
            Log.i(TAG, "ExternalVideoPresentation shown on displayId=" + mExternalDisplay.getDisplayId());
        } catch (RuntimeException e) {
            // Includes WindowManager.InvalidDisplayException if the external display disconnects mid-show.
            Log.w(TAG, "ExternalVideoPresentation failed to show; falling back to phone surface: "
                    + e.getMessage());
            mExternalPresentation = null;
            mExternalVideoSurface = null;
            mExternalDisplayW = 0;
            mExternalDisplayH = 0;
            pushActiveVideoSurface();
        }
    }

    private void cancelPendingExternalRecovery() {
        if (mPendingExternalRecovery != null) {
            mMainHandler.removeCallbacks(mPendingExternalRecovery);
            mPendingExternalRecovery = null;
        }
    }

    private void scheduleExternalPresentationRecovery() {
        long now = SystemClock.uptimeMillis();
        if (mExternalRecoveryWindowStartMs == 0L
                || (now - mExternalRecoveryWindowStartMs) > EXTERNAL_RECOVERY_WINDOW_MS) {
            mExternalRecoveryWindowStartMs = now;
            mExternalRecoveryCount = 0;
        }
        if (mExternalRecoveryCount >= MAX_EXTERNAL_PRESENTATION_RECOVERIES) {
            Log.w(TAG, "ExternalVideoPresentation recovery limit reached; staying on phone surface");
            return;
        }
        mExternalRecoveryCount++;
        cancelPendingExternalRecovery();
        Log.i(TAG, "ExternalVideoPresentation dismissed by framework; scheduling recovery ("
                + mExternalRecoveryCount + "/" + MAX_EXTERNAL_PRESENTATION_RECOVERIES + ")");
        mPendingExternalRecovery = new Runnable() {
            @Override
            public void run() {
                mPendingExternalRecovery = null;
                if (isTv() || isAutomotive() || !mStreamingActive || !mInForeground || isFinishing() || isDestroyed()) {
                    return;
                }
                refreshExternalDisplay();
                updateExternalPresentation();
            }
        };
        mMainHandler.post(mPendingExternalRecovery);
    }

    private void dismissExternalPresentation() {
        cancelPendingExternalRecovery();
        ExternalVideoPresentation pres = mExternalPresentation;
        mExternalPresentation = null;
        mExternalVideoSurface = null;
        mExternalDisplayW = 0;
        mExternalDisplayH = 0;
        if (pres != null) {
            try {
                if (pres.isShowing()) {
                    pres.dismiss();
                }
            } catch (RuntimeException e) {
                Log.w(TAG, "ExternalVideoPresentation dismiss failed: " + e.getMessage());
            }
        }
        pushActiveVideoSurface();
    }

    private void notifyExternalDisplayState(boolean active, int width, int height) {
        if (mBrokenLibraries) return;
        int w = (active && width > 0) ? width : 0;
        int h = (active && height > 0) ? height : 0;
        if (active == mLastExternalActive && w == mLastExternalW && h == mLastExternalH) {
            return;
        }
        mLastExternalActive = active;
        mLastExternalW = w;
        mLastExternalH = h;
        try {
            nativeSetExternalDisplayState(active, w, h);
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    private void pushActiveVideoSurface() {
        if (mBrokenLibraries) return;
        boolean extReady = mStreamingActive
                && mInForeground
                && mExternalPresentation != null
                && mExternalPresentation.isShowing()
                && mExternalVideoSurface != null
                && mExternalVideoSurface.isValid();
        if (extReady) {
            // External Presentation display always uses direct zero-copy SurfaceView.
            pushNativeVideoSurface(mExternalVideoSurface);
            releaseFsrRenderer();
            notifyExternalDisplayState(true, mExternalDisplayW, mExternalDisplayH);
            if (mVideoSurface != null && mVideoSurface.getVisibility() != View.GONE) {
                mVideoSurface.setVisibility(View.GONE);
            }
            return;
        }
        notifyExternalDisplayState(false, 0, 0);
        if (!mInForeground) {
            // Do not promote phone mVideoSurface from GONE to VISIBLE while paused (avoids
            // bouncing video onto the phone behind translucent dialogs or before onStop).
            if (mVideoSurface != null && !mVideoWantedVisible
                    && mVideoSurface.getVisibility() != View.GONE) {
                mVideoSurface.setVisibility(View.GONE);
            }
            pushNativeVideoSurface(null);
            releaseFsrRenderer();
            return;
        }
        if (mVideoSurface != null) {
            int targetVis = mVideoWantedVisible ? View.VISIBLE : View.GONE;
            if (mVideoSurface.getVisibility() != targetVis) {
                mVideoSurface.setVisibility(targetVis);
            }
            if (mVideoWantedVisible) {
                applyVideoSurfaceLayout();
            }
        }
        boolean phoneReady = mVideoWantedVisible && mPhoneVideoSurface != null
                && mPhoneVideoSurface.isValid();
        if (!phoneReady) {
            pushNativeVideoSurface(null);
            releaseFsrRenderer();
            return;
        }
        if (shouldUseFsrSurface()) {
            if (mFsrRenderer != null && (mFsrOutputSurface != mPhoneVideoSurface
                    || mFsrRenderer.hasFailed())) {
                boolean rendererFailed = mFsrRenderer.hasFailed();
                boolean permanent = mFsrRenderer.isPermanentFailure();
                if (mActiveNativeSurface == mFsrRenderer.getInputSurface()) {
                    pushNativeVideoSurface(null);
                }
                releaseFsrRenderer();
                if (rendererFailed) {
                    if (permanent) {
                        mFsrPermanentFailure = true;
                        mFsrTransientSuspended = false;
                    } else {
                        recordFsrTransientFailure("VideoFsrRenderer failed");
                    }
                }
            }
            if (shouldUseFsrSurface() && mFsrRenderer == null) {
                // Detach AMediaCodec from mPhoneVideoSurface before EGL connects to its BufferQueue.
                if (mActiveNativeSurface == mPhoneVideoSurface) {
                    pushNativeVideoSurface(null);
                }
                int outW = mPhoneSurfaceW > 0 ? mPhoneSurfaceW : mVideoSurface.getWidth();
                int outH = mPhoneSurfaceH > 0 ? mPhoneSurfaceH : mVideoSurface.getHeight();
                final VideoFsrRenderer renderer = new VideoFsrRenderer();
                Runnable onFatal = new Runnable() {
                    @Override
                    public void run() {
                        mMainHandler.post(new Runnable() {
                            @Override
                            public void run() {
                                if (mFsrRenderer == renderer) {
                                    recordFsrTransientFailure("VideoFsrRenderer runtime EGL failure");
                                    pushActiveVideoSurface();
                                }
                            }
                        });
                    }
                };
                if (renderer.start(mPhoneVideoSurface, outW, outH, mVideoSourceW, mVideoSourceH,
                        mVideoUpscalingMode, mVideoSharpnessPct, onFatal)) {
                    mFsrRenderer = renderer;
                    mFsrOutputSurface = mPhoneVideoSurface;
                    Log.i(TAG, "VideoFsrRenderer active (mode=" + mVideoUpscalingMode
                            + ", sharpness=" + mVideoSharpnessPct + "%, out="
                            + outW + "x" + outH + ")");
                } else {
                    boolean permanent = renderer.isPermanentFailure();
                    renderer.release();
                    if (permanent) {
                        mFsrPermanentFailure = true;
                        mFsrTransientSuspended = false;
                        Log.w(TAG, "VideoFsrRenderer permanent init failure; falling back to direct SurfaceView");
                    } else {
                        recordFsrTransientFailure("VideoFsrRenderer transient init failure");
                    }
                }
            }
            if (mFsrRenderer != null && !mFsrRenderer.hasFailed()) {
                Surface fsrInput = mFsrRenderer.getInputSurface();
                if (fsrInput != null && fsrInput.isValid()) {
                    pushNativeVideoSurface(fsrInput);
                    return;
                }
                recordFsrTransientFailure("VideoFsrRenderer input surface became invalid");
                if (mActiveNativeSurface == fsrInput) {
                    pushNativeVideoSurface(null);
                }
                releaseFsrRenderer();
            }
        } else if (mFsrRenderer != null) {
            if (mActiveNativeSurface == mFsrRenderer.getInputSurface()) {
                pushNativeVideoSurface(null);
            }
            releaseFsrRenderer();
        }
        pushNativeVideoSurface(mPhoneVideoSurface);
    }

    private final class ExternalVideoPresentation extends Presentation {
        private FrameLayout mRoot = null;
        private SurfaceView mSurfaceView = null;
        private int mAspectMode;

        ExternalVideoPresentation(Context outerContext, Display display, int aspectMode) {
            super(outerContext, display);
            mAspectMode = aspectMode;
        }

        @Override
        protected void onCreate(Bundle savedInstanceState) {
            super.onCreate(savedInstanceState);
            Window window = getWindow();
            if (window != null) {
                window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON
                        | WindowManager.LayoutParams.FLAG_FULLSCREEN
                        | WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE);
            }
            mRoot = new FrameLayout(getContext());
            mRoot.setBackgroundColor(Color.BLACK);
            mRoot.setKeepScreenOn(true);

            mSurfaceView = new SurfaceView(getContext());
            mSurfaceView.setFocusable(false);
            mSurfaceView.setFocusableInTouchMode(false);
            mSurfaceView.setKeepScreenOn(true);
            mSurfaceView.getHolder().addCallback(new SurfaceHolder.Callback() {
                @Override
                public void surfaceCreated(SurfaceHolder holder) {
                    if (mExternalPresentation != ExternalVideoPresentation.this) return;
                    mExternalVideoSurface = holder.getSurface();
                    updateExternalDimensions(0, 0);
                    pushActiveVideoSurface();
                }

                @Override
                public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                    if (mExternalPresentation != ExternalVideoPresentation.this) return;
                    mExternalVideoSurface = holder.getSurface();
                    updateExternalDimensions(width, height);
                    pushActiveVideoSurface();
                }

                @Override
                public void surfaceDestroyed(SurfaceHolder holder) {
                    if (mExternalPresentation != ExternalVideoPresentation.this) return;
                    mExternalVideoSurface = null;
                    mExternalDisplayW = 0;
                    mExternalDisplayH = 0;
                    pushActiveVideoSurface();
                }
            });

            FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    Gravity.CENTER);
            mRoot.addView(mSurfaceView, lp);
            mRoot.addOnLayoutChangeListener(new View.OnLayoutChangeListener() {
                @Override
                public void onLayoutChange(View v, int left, int top, int right, int bottom,
                                           int oldLeft, int oldTop, int oldRight, int oldBottom) {
                    if ((right - left) != (oldRight - oldLeft)
                            || (bottom - top) != (oldBottom - oldTop)) {
                        applySurfaceLayout();
                    }
                }
            });
            setContentView(mRoot);
            applySurfaceLayout();
        }

        void updateAspectMode(int mode) {
            int clamped = (mode == 1) ? 1 : 0;
            if (mAspectMode == clamped) return;
            mAspectMode = clamped;
            applySurfaceLayout();
        }

        @SuppressWarnings("deprecation")
        private void readDisplayBounds(int[] out) {
            int w = (mRoot != null) ? mRoot.getWidth() : 0;
            int h = (mRoot != null) ? mRoot.getHeight() : 0;
            if (w <= 0 || h <= 0) {
                Display d = getDisplay();
                if (d != null) {
                    DisplayMetrics dm = new DisplayMetrics();
                    d.getRealMetrics(dm);
                    w = dm.widthPixels;
                    h = dm.heightPixels;
                }
            }
            out[0] = Math.max(0, w);
            out[1] = Math.max(0, h);
        }

        private void updateExternalDimensions(int surfW, int surfH) {
            int[] bounds = new int[2];
            readDisplayBounds(bounds);
            mExternalDisplayW = bounds[0] > 0 ? bounds[0] : Math.max(0, surfW);
            mExternalDisplayH = bounds[1] > 0 ? bounds[1] : Math.max(0, surfH);
        }

        void applySurfaceLayout() {
            if (mSurfaceView == null) return;
            int[] bounds = new int[2];
            readDisplayBounds(bounds);
            int containerW = bounds[0];
            int containerH = bounds[1];
            if (containerW <= 0 || containerH <= 0) return;

            int targetW;
            int targetH;
            if (mAspectMode == 1) {
                targetW = ViewGroup.LayoutParams.MATCH_PARENT;
                targetH = ViewGroup.LayoutParams.MATCH_PARENT;
            } else {
                double scale = Math.min((double) containerW / 1920.0, (double) containerH / 1080.0);
                targetW = clamp((int) Math.round(1920.0 * scale), 1, containerW);
                targetH = clamp((int) Math.round(1080.0 * scale), 1, containerH);
            }

            ViewGroup.LayoutParams existing = mSurfaceView.getLayoutParams();
            if (existing instanceof FrameLayout.LayoutParams) {
                FrameLayout.LayoutParams cur = (FrameLayout.LayoutParams) existing;
                if (cur.width == targetW && cur.height == targetH && cur.gravity == Gravity.CENTER) {
                    return;
                }
            }
            mSurfaceView.setLayoutParams(new FrameLayout.LayoutParams(targetW, targetH, Gravity.CENTER));
        }
    }

    public static void setVideoRect(final int logicalX, final int logicalY,
                                    final int logicalW, final int logicalH) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mVideoLogicalX = logicalX;
                act.mVideoLogicalY = logicalY;
                act.mVideoLogicalW = logicalW;
                act.mVideoLogicalH = logicalH;
                act.applyVideoSurfaceLayout();
            }
        });
    }

    public static void setVideoCanvasSize(final int canvasW, final int canvasH) {
        final OpenXCloudActivity act = sInstance;
        if (act == null || canvasW <= 0 || canvasH <= 0) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (act.mVideoCanvasW == canvasW && act.mVideoCanvasH == canvasH) return;
                act.mVideoCanvasW = canvasW;
                act.mVideoCanvasH = canvasH;
                act.applyVideoSurfaceLayout();
            }
        });
    }

    public static void setStreamingOrientation(final boolean streaming) {
        final OpenXCloudActivity act = sInstance;
        if (act == null || isTv() || isAutomotive()) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.applyShellOrientation(streaming);
            }
        });
    }

    public static void setStreamingWifiLock(final boolean active) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mStreamingWifiLockWanted = active;
                act.updateStreamingWifiLock();
            }
        });
    }

    public static void setStreamKeepAlive(final boolean active) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mStreamKeepAliveWanted = active;
                act.updateStreamKeepAliveService();
            }
        });
    }

    private void updateStreamKeepAliveService() {
        if (!mStreamKeepAliveWanted || isAutomotiveDevice() || isFinishing() || isDestroyed()) {
            stopStreamKeepAliveService();
            return;
        }
        if (mInForeground && !mStreamKeepAliveActive) {
            if (StreamKeepAliveService.start(getApplicationContext())) {
                mStreamKeepAliveActive = true;
            }
        }
    }

    private void stopStreamKeepAliveService() {
        if (!mStreamKeepAliveActive) return;
        mStreamKeepAliveActive = false;
        StreamKeepAliveService.stop(getApplicationContext());
    }

    @SuppressWarnings("deprecation")
    private static int streamingWifiLockMode() {
        return Build.VERSION.SDK_INT >= 29
                ? WifiManager.WIFI_MODE_FULL_LOW_LATENCY
                : WifiManager.WIFI_MODE_FULL_HIGH_PERF;
    }

    private void updateStreamingWifiLock() {
        if (mStreamingWifiLockWanted && mInForeground && !isFinishing() && !isDestroyed()) {
            acquireStreamingWifiLock();
        } else {
            releaseStreamingWifiLock();
        }
    }

    private void acquireStreamingWifiLock() {
        try {
            if (mWifiLock == null) {
                Context appCtx = getApplicationContext();
                if (appCtx == null) return;
                WifiManager wm = (WifiManager) appCtx.getSystemService(Context.WIFI_SERVICE);
                if (wm == null) return;
                mWifiLock = wm.createWifiLock(streamingWifiLockMode(), "OpenXCloud:Streaming");
                if (mWifiLock != null) {
                    mWifiLock.setReferenceCounted(false);
                }
            }
            if (mWifiLock != null && !mWifiLock.isHeld()) {
                mWifiLock.acquire();
                Log.i(TAG, "Acquired streaming WifiLock (mode=" + streamingWifiLockMode() + ")");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to acquire streaming WifiLock: " + e.getMessage());
        }
    }

    private void releaseStreamingWifiLock() {
        try {
            if (mWifiLock != null && mWifiLock.isHeld()) {
                mWifiLock.release();
                Log.i(TAG, "Released streaming WifiLock");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to release streaming WifiLock: " + e.getMessage());
        }
    }

    public static void setCompanionMulticastLock(final boolean active) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        if (active && !isTv()) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mCompanionMulticastWanted = active && isTv();
                act.updateCompanionMulticastLock();
            }
        });
    }

    public static void setCastDiscoveryMulticastLock(final boolean active) {
        final OpenXCloudActivity act = sInstance;
        if (act == null) return;
        if (active && (isTv() || isAutomotive())) return;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                act.mCastDiscoveryMulticastWanted = active && !isTv() && !isAutomotive();
                act.updateCompanionMulticastLock();
            }
        });
    }

    private void updateCompanionMulticastLock() {
        final boolean wanted = mCompanionMulticastWanted || mCastDiscoveryMulticastWanted;
        if (wanted && mInForeground && !isFinishing() && !isDestroyed()) {
            acquireCompanionMulticastLock();
        } else {
            releaseCompanionMulticastLock();
        }
    }

    private void acquireCompanionMulticastLock() {
        try {
            if (mMulticastLock == null) {
                Context appCtx = getApplicationContext();
                if (appCtx == null) return;
                WifiManager wm = (WifiManager) appCtx.getSystemService(Context.WIFI_SERVICE);
                if (wm == null) return;
                mMulticastLock = wm.createMulticastLock("OpenXCloud:Companion");
                if (mMulticastLock != null) {
                    mMulticastLock.setReferenceCounted(false);
                }
            }
            if (mMulticastLock != null && !mMulticastLock.isHeld()) {
                mMulticastLock.acquire();
                Log.i(TAG, "Acquired companion MulticastLock");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to acquire companion MulticastLock: " + e.getMessage());
        }
    }

    private void releaseCompanionMulticastLock() {
        try {
            if (mMulticastLock != null && mMulticastLock.isHeld()) {
                mMulticastLock.release();
                Log.i(TAG, "Released companion MulticastLock");
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Unable to release companion MulticastLock: " + e.getMessage());
        }
    }

    public static void setGamepadRumbleFallback(int slot, String deviceName, int vendorId,
                                                int productId, int descriptorCrc16,
                                                int lowPct, int highPct, int durationMs,
                                                boolean allowDeviceVibrator) {
        OpenXCloudActivity act = sInstance;
        if (act == null) return;
        act.applyGamepadRumbleFallback(slot, deviceName, vendorId, productId, descriptorCrc16,
                lowPct, highPct, durationMs, allowDeviceVibrator);
    }

    private void applyGamepadRumbleFallback(int slot, String deviceName, int vendorId,
                                            int productId, int descriptorCrc16,
                                            int lowPct, int highPct, int durationMs,
                                            boolean allowDeviceVibrator) {
        synchronized (mRumbleLock) {
            if (!mInForeground || isFinishing() || isDestroyed() || slot < 0) {
                cancelAllRumbleLocked();
                return;
            }
            if (slot >= MAX_RUMBLE_SLOTS) {
                return;
            }
            int clampedLow = clamp(lowPct, 0, 100);
            int clampedHigh = clamp(highPct, 0, 100);
            if (clampedLow == 0 && clampedHigh == 0) {
                cancelSlotRumbleLocked(slot);
                return;
            }
            int lowAmp = rumblePercentToAmplitude(clampedLow);
            int highAmp = rumblePercentToAmplitude(clampedHigh);
            int combinedAmp = Math.max(lowAmp, highAmp);
            int clampedDuration = clamp(durationMs > 0 ? durationMs : 250, 1, 5000);
            if (combinedAmp <= 0) {
                cancelSlotRumbleLocked(slot);
                return;
            }

            boolean handledByGamepad = false;
            try {
                InputDevice target = findTargetGamepadDeviceLocked(
                        slot, deviceName, vendorId, productId, descriptorCrc16);
                if (target != null) {
                    int targetId = target.getId();
                    int prevId = mSlotInputDeviceIds[slot];
                    if (mSlotGamepadRumbleActive[slot] && prevId >= 0 && prevId != targetId
                            && !isDeviceClaimedByOtherSlotLocked(slot, prevId)) {
                        cancelGamepadDeviceById(prevId);
                    }
                    if (Build.VERSION.SDK_INT >= 31) {
                        handledByGamepad = Api31RumbleHelper.vibrateDevice(
                                target, lowAmp, highAmp, combinedAmp, clampedDuration);
                    } else {
                        handledByGamepad = vibrateLegacyGamepadDevice(target, combinedAmp, clampedDuration);
                    }
                    if (handledByGamepad) {
                        mSlotInputDeviceIds[slot] = targetId;
                        mSlotGamepadRumbleActive[slot] = true;
                        if (slot == 0) {
                            cancelDeviceVibratorLocked();
                        }
                        return;
                    }
                }
            } catch (SecurityException e) {
                logRumbleErrorOnce("Gamepad rumble denied", e);
            } catch (RuntimeException e) {
                logRumbleErrorOnce("Gamepad rumble failed", e);
            }

            cancelSlotGamepadOnlyLocked(slot);
            if (slot != 0) {
                return;
            }
            try {
                if (!allowDeviceVibrator || mIsTv || mIsAutomotive) {
                    return;
                }
                Vibrator vib = getOrResolveDeviceVibratorLocked();
                if (vib == null || !vib.hasVibrator()) return;
                if (Build.VERSION.SDK_INT >= 26) {
                    Api26VibratorHelper.vibrate(vib, clampedDuration, combinedAmp);
                } else {
                    vibrateLegacy(vib, clampedDuration);
                }
                mDeviceVibratorActive = true;
            } catch (SecurityException e) {
                logRumbleErrorOnce("Device vibrator denied", e);
            } catch (RuntimeException e) {
                logRumbleErrorOnce("Device vibrator failed", e);
            }
        }
    }

    private void cancelGamepadRumbleFallback() {
        synchronized (mRumbleLock) {
            cancelAllRumbleLocked();
        }
    }

    private void cancelAllRumbleLocked() {
        boolean anySlotActive = false;
        for (int s = 0; s < MAX_RUMBLE_SLOTS; s++) {
            int devId = mSlotInputDeviceIds[s];
            boolean wasActive = mSlotGamepadRumbleActive[s];
            mSlotGamepadRumbleActive[s] = false;
            mSlotInputDeviceIds[s] = -1;
            if (wasActive) {
                anySlotActive = true;
                if (devId >= 0) {
                    cancelGamepadDeviceById(devId);
                }
            }
        }
        if (anySlotActive) {
            try {
                if (Build.VERSION.SDK_INT >= 31) {
                    Api31RumbleHelper.cancelAllGamepads();
                } else {
                    cancelAllLegacyGamepads();
                }
            } catch (SecurityException e) {
                logRumbleErrorOnce("Cancel gamepad rumble denied", e);
            } catch (RuntimeException e) {
                logRumbleErrorOnce("Cancel gamepad rumble failed", e);
            }
        }
        cancelDeviceVibratorLocked();
    }

    private void cancelSlotRumbleLocked(int slot) {
        if (slot < 0 || slot >= MAX_RUMBLE_SLOTS) return;
        cancelSlotGamepadOnlyLocked(slot);
        if (slot == 0) {
            cancelDeviceVibratorLocked();
        }
    }

    private void cancelSlotGamepadOnlyLocked(int slot) {
        if (slot < 0 || slot >= MAX_RUMBLE_SLOTS) return;
        int devId = mSlotInputDeviceIds[slot];
        boolean wasActive = mSlotGamepadRumbleActive[slot];
        mSlotGamepadRumbleActive[slot] = false;
        mSlotInputDeviceIds[slot] = -1;
        if (!wasActive || devId < 0) return;
        if (isDeviceClaimedByOtherSlotLocked(slot, devId)) return;
        cancelGamepadDeviceById(devId);
    }

    private boolean isDeviceClaimedByOtherSlotLocked(int slot, int deviceId) {
        if (deviceId < 0) return false;
        for (int s = 0; s < MAX_RUMBLE_SLOTS; s++) {
            if (s != slot && mSlotInputDeviceIds[s] == deviceId) {
                return true;
            }
        }
        return false;
    }

    private void cancelGamepadDeviceById(int deviceId) {
        if (deviceId < 0) return;
        try {
            if (Build.VERSION.SDK_INT >= 31) {
                Api31RumbleHelper.cancelDevice(deviceId);
            } else {
                cancelLegacyGamepadDevice(deviceId);
            }
        } catch (SecurityException e) {
            logRumbleErrorOnce("Cancel gamepad rumble denied", e);
        } catch (RuntimeException e) {
            logRumbleErrorOnce("Cancel gamepad rumble failed", e);
        }
    }

    private InputDevice findTargetGamepadDeviceLocked(int slot, String deviceName, int vendorId,
                                                      int productId, int descriptorCrc16) {
        int[] deviceIds = InputDevice.getDeviceIds();
        if (deviceIds == null || deviceIds.length == 0) {
            for (int s = 0; s < MAX_RUMBLE_SLOTS; s++) {
                mSlotInputDeviceIds[s] = -1;
                mSlotGamepadRumbleActive[s] = false;
            }
            return null;
        }
        // Prune stale slot bindings for disconnected InputDevices before matching.
        for (int s = 0; s < MAX_RUMBLE_SLOTS; s++) {
            int boundId = mSlotInputDeviceIds[s];
            if (boundId < 0) continue;
            boolean stillPresent = false;
            for (int id : deviceIds) {
                if (id == boundId) {
                    stillPresent = true;
                    break;
                }
            }
            if (!stillPresent) {
                mSlotInputDeviceIds[s] = -1;
                mSlotGamepadRumbleActive[s] = false;
            }
        }

        int targetVid = vendorId & 0xFFFF;
        int targetPid = productId & 0xFFFF;
        int targetCrc = descriptorCrc16 & 0xFFFF;
        boolean hasName = deviceName != null && !deviceName.isEmpty();
        boolean hasIdentity = (targetCrc != 0) || (targetVid != 0 && targetPid != 0) || hasName;

        InputDevice bestDevice = null;
        int bestScore = 0;
        for (int id : deviceIds) {
            if (id < 0) continue;
            InputDevice dev = InputDevice.getDevice(id);
            if (!isGamepadInputDevice(dev) || !hasGamepadVibrator(dev)) continue;

            boolean claimedByOther = isDeviceClaimedByOtherSlotLocked(slot, id);
            boolean boundToSelf = (mSlotInputDeviceIds[slot] == id);
            int devCrc = sdlCrc16(getInputDeviceDescriptor(dev));
            int devVid = dev.getVendorId() & 0xFFFF;
            int devPid = dev.getProductId() & 0xFFFF;
            String devName = dev.getName();

            boolean crcMatch = (targetCrc != 0) && (devCrc == targetCrc);
            boolean vidPidMatch = (targetVid != 0 && targetPid != 0)
                    && (devVid == targetVid) && (devPid == targetPid);
            boolean nameMatch = hasName && devName != null && devName.equalsIgnoreCase(deviceName);

            int score = 0;
            if (crcMatch && (vidPidMatch || targetVid == 0 || targetPid == 0)) {
                score = claimedByOther ? 450 : 500;
            } else if (!claimedByOther && vidPidMatch && nameMatch) {
                score = 400;
            } else if (!claimedByOther && nameMatch) {
                score = 300;
            } else if (!claimedByOther && vidPidMatch) {
                score = 200;
            } else if (!claimedByOther && !hasIdentity) {
                score = 100;
            }
            if (score > 0 && boundToSelf) {
                score += 10;
            }
            if (score > bestScore) {
                bestScore = score;
                bestDevice = dev;
            }
        }
        if (bestDevice != null) {
            int chosenId = bestDevice.getId();
            for (int s = 0; s < MAX_RUMBLE_SLOTS; s++) {
                if (s != slot && mSlotInputDeviceIds[s] == chosenId) {
                    mSlotInputDeviceIds[s] = -1;
                    mSlotGamepadRumbleActive[s] = false;
                }
            }
        }
        return bestDevice;
    }

    private static boolean hasGamepadVibrator(InputDevice dev) {
        if (dev == null) return false;
        if (Build.VERSION.SDK_INT >= 31) {
            return Api31RumbleHelper.hasVibrator(dev);
        }
        return hasLegacyGamepadVibrator(dev);
    }

    @SuppressWarnings("deprecation")
    private static boolean hasLegacyGamepadVibrator(InputDevice dev) {
        Vibrator vib = dev.getVibrator();
        return vib != null && vib.hasVibrator();
    }

    private static String getInputDeviceDescriptor(InputDevice dev) {
        String desc = dev.getDescriptor();
        if (desc != null && !desc.isEmpty()) return desc;
        String name = dev.getName();
        return name != null ? name : "";
    }

    private static int sdlCrc16(String text) {
        if (text == null || text.isEmpty()) return 0;
        byte[] bytes = text.getBytes(StandardCharsets.UTF_8);
        int crc = 0;
        for (byte b : bytes) {
            int r = (crc ^ (b & 0xFF)) & 0xFF;
            int entry = 0;
            for (int bit = 0; bit < 8; bit++) {
                entry = (((entry ^ r) & 1) != 0 ? 0xA001 : 0) ^ (entry >>> 1);
                r >>>= 1;
            }
            crc = entry ^ (crc >>> 8);
        }
        return crc & 0xFFFF;
    }

    private void cancelDeviceVibratorLocked() {
        if (!mDeviceVibratorActive) return;
        mDeviceVibratorActive = false;
        if (mDeviceVibrator == null) return;
        try {
            mDeviceVibrator.cancel();
        } catch (SecurityException e) {
            logRumbleErrorOnce("Cancel device vibrator denied", e);
        } catch (RuntimeException e) {
            logRumbleErrorOnce("Cancel device vibrator failed", e);
        }
    }

    private Vibrator getOrResolveDeviceVibratorLocked() {
        if (mDeviceVibrator != null) return mDeviceVibrator;
        Context appCtx = getApplicationContext();
        if (appCtx == null) return null;
        if (Build.VERSION.SDK_INT >= 31) {
            mDeviceVibrator = Api31RumbleHelper.getDefaultVibrator(appCtx);
        } else {
            mDeviceVibrator = getLegacyDefaultVibrator(appCtx);
        }
        return mDeviceVibrator;
    }

    @SuppressWarnings("deprecation")
    private static Vibrator getLegacyDefaultVibrator(Context appCtx) {
        return (Vibrator) appCtx.getSystemService(Context.VIBRATOR_SERVICE);
    }

    @SuppressWarnings("deprecation")
    private static void vibrateLegacy(Vibrator vibrator, int durationMs) {
        vibrator.vibrate(durationMs);
    }

    @SuppressWarnings("deprecation")
    private static boolean vibrateLegacyGamepadDevice(InputDevice dev, int combinedAmp, int durationMs) {
        if (dev == null) return false;
        Vibrator vib = dev.getVibrator();
        if (vib == null || !vib.hasVibrator()) return false;
        if (Build.VERSION.SDK_INT >= 26) {
            Api26VibratorHelper.vibrate(vib, durationMs, combinedAmp);
        } else {
            vibrateLegacy(vib, durationMs);
        }
        return true;
    }

    @SuppressWarnings("deprecation")
    private static void cancelLegacyGamepadDevice(int deviceId) {
        InputDevice dev = InputDevice.getDevice(deviceId);
        if (dev == null) return;
        Vibrator vib = dev.getVibrator();
        if (vib == null || !vib.hasVibrator()) return;
        vib.cancel();
    }

    @SuppressWarnings("deprecation")
    private static void cancelAllLegacyGamepads() {
        int[] deviceIds = InputDevice.getDeviceIds();
        if (deviceIds == null) return;
        for (int id : deviceIds) {
            if (id < 0) continue;
            InputDevice dev = InputDevice.getDevice(id);
            if (!isGamepadInputDevice(dev)) continue;
            Vibrator vib = dev.getVibrator();
            if (vib == null || !vib.hasVibrator()) continue;
            try {
                vib.cancel();
            } catch (RuntimeException ignored) {
            }
        }
    }

    private static boolean isGamepadInputDevice(InputDevice device) {
        if (device == null || device.isVirtual()) return false;
        int sources = device.getSources();
        boolean isGamepad = (sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD;
        boolean isJoystick = (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        return isGamepad || isJoystick;
    }

    private static int rumblePercentToAmplitude(int pct) {
        int clamped = clamp(pct, 0, 100);
        if (clamped == 0) return 0;
        int amp = (int) Math.round((clamped / 100.0) * 255.0);
        return clamp(amp, 1, 255);
    }

    private void logRumbleErrorOnce(String prefix, Exception e) {
        if (!mLoggedRumbleError) {
            mLoggedRumbleError = true;
            Log.w(TAG, prefix + ": " + e.getMessage());
        }
    }

    public static void reportStartupFailure(final String reason) {
        final String cleanReason = sanitizeDiagnosticText(reason, 240);
        final String summary = !cleanReason.isEmpty()
                ? cleanReason
                : "Startup initialization failed.";
        final String message = buildDiagnosticHeader() + "Error: " + summary +
                "\n\nNo personal or account data is shown.";
        Log.e(TAG, "Fatal startup failure: " + summary);
        final OpenXCloudActivity act = sInstance;
        if (act == null || act.mDebugDiagnosticsRequested || act.isFinishing() || act.isDestroyed()) {
            return;
        }
        act.mShowingStartupFailure = true;
        act.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (act.isFinishing() || act.isDestroyed()) {
                    act.mShowingStartupFailure = false;
                    return;
                }
                try {
                    AlertDialog dialog = new AlertDialog.Builder(act)
                            .setTitle("OpenXCloud could not start")
                            .setMessage(message)
                            .setCancelable(true)
                            .setPositiveButton("OK", new DialogInterface.OnClickListener() {
                                @Override
                                public void onClick(DialogInterface d, int which) {
                                    d.dismiss();
                                }
                            })
                            .setOnDismissListener(new DialogInterface.OnDismissListener() {
                                @Override
                                public void onDismiss(DialogInterface d) {
                                    act.mStartupFailureDialog = null;
                                    act.mShowingStartupFailure = false;
                                    if (!act.isFinishing()) {
                                        act.finish();
                                    }
                                }
                            })
                            .create();
                    act.mStartupFailureDialog = dialog;
                    dialog.show();
                } catch (Exception e) {
                    Log.e(TAG, "Unable to show startup failure dialog: " + e.getMessage());
                    act.mStartupFailureDialog = null;
                    act.mShowingStartupFailure = false;
                    if (!act.isFinishing()) {
                        act.finish();
                    }
                }
            }
        });
    }

    private void applyVideoSurfaceLayout() {
        if (mVideoSurface == null || mLayout == null) return;
        int containerW = mLayout.getWidth();
        int containerH = mLayout.getHeight();
        if (containerW <= 0 || containerH <= 0) return;

        int cwI = mVideoCanvasW > 0 ? mVideoCanvasW : 1920;
        int chI = mVideoCanvasH > 0 ? mVideoCanvasH : 1080;
        double cw = (double) cwI;
        double ch = (double) chI;

        boolean isFullscreen = (mVideoLogicalW <= 0 || mVideoLogicalH <= 0 ||
                (mVideoLogicalX <= 0 && mVideoLogicalY <= 0 &&
                        mVideoLogicalW >= cwI && mVideoLogicalH >= chI));

        int targetW;
        int targetH;
        int targetLeft;
        int targetTop;

        if (isFullscreen) {
            if (mVideoAspectMode == 1) {
                targetW = ViewGroup.LayoutParams.MATCH_PARENT;
                targetH = ViewGroup.LayoutParams.MATCH_PARENT;
                targetLeft = 0;
                targetTop = 0;
            } else {
                double scale = Math.min((double) containerW / 1920.0, (double) containerH / 1080.0);
                targetW = clamp((int) Math.round(1920.0 * scale), 1, containerW);
                targetH = clamp((int) Math.round(1080.0 * scale), 1, containerH);
                targetLeft = (containerW - targetW) / 2;
                targetTop = (containerH - targetH) / 2;
            }
        } else {
            double scaleX = (double) containerW / cw;
            double scaleY = (double) containerH / ch;
            double scale = Math.min(scaleX, scaleY);
            double offX = ((double) containerW - cw * scale) * 0.5;
            double offY = ((double) containerH - ch * scale) * 0.5;

            int x0 = clamp((int) Math.round(offX + mVideoLogicalX * scale), 0, containerW);
            int y0 = clamp((int) Math.round(offY + mVideoLogicalY * scale), 0, containerH);
            int x1 = clamp((int) Math.round(offX + (mVideoLogicalX + mVideoLogicalW) * scale), x0, containerW);
            int y1 = clamp((int) Math.round(offY + (mVideoLogicalY + mVideoLogicalH) * scale), y0, containerH);
            targetW = Math.max(1, x1 - x0);
            targetH = Math.max(1, y1 - y0);
            if (x0 + targetW > containerW) x0 = Math.max(0, containerW - targetW);
            if (y0 + targetH > containerH) y0 = Math.max(0, containerH - targetH);
            targetLeft = x0;
            targetTop = y0;
        }

        ViewGroup.LayoutParams existing = mVideoSurface.getLayoutParams();
        if (existing instanceof RelativeLayout.LayoutParams) {
            RelativeLayout.LayoutParams cur = (RelativeLayout.LayoutParams) existing;
            if (cur.width == targetW && cur.height == targetH &&
                    cur.leftMargin == targetLeft && cur.topMargin == targetTop) {
                return;
            }
        }

        RelativeLayout.LayoutParams next = new RelativeLayout.LayoutParams(targetW, targetH);
        next.leftMargin = targetLeft;
        next.topMargin = targetTop;
        mVideoSurface.setLayoutParams(next);
    }

    private static int clamp(int value, int lo, int hi) {
        return Math.max(lo, Math.min(hi, value));
    }

    // Isolated class so API 21-25 ART/Dalvik never loads API 26 VibrationEffect symbols.
    private static final class Api26VibratorHelper {
        static void vibrate(Vibrator vibrator, int durationMs, int amplitude) {
            vibrator.vibrate(VibrationEffect.createOneShot(durationMs, clamp(amplitude, 1, 255)));
        }
    }

    // Isolated class so API 21-30 ART/Dalvik never loads API 31 VibratorManager/CombinedVibration symbols.
    private static final class Api31RumbleHelper {
        static Vibrator getDefaultVibrator(Context appContext) {
            VibratorManager vm =
                    (VibratorManager) appContext.getSystemService(Context.VIBRATOR_MANAGER_SERVICE);
            return vm != null ? vm.getDefaultVibrator() : null;
        }

        static boolean hasVibrator(InputDevice dev) {
            if (dev == null) return false;
            VibratorManager vm = dev.getVibratorManager();
            if (vm == null) return false;
            int[] vibIds = vm.getVibratorIds();
            return vibIds != null && vibIds.length > 0;
        }

        static boolean vibrateDevice(InputDevice dev, int lowAmp, int highAmp, int combinedAmp,
                                     int durationMs) {
            if (dev == null) return false;
            VibratorManager vm = dev.getVibratorManager();
            if (vm == null) return false;
            int[] vibIds = vm.getVibratorIds();
            if (vibIds == null || vibIds.length == 0) return false;
            if (vibIds.length >= 2) {
                CombinedVibration.ParallelCombination combo = CombinedVibration.startParallel();
                boolean added = false;
                if (lowAmp > 0) {
                    combo.addVibrator(vibIds[0], VibrationEffect.createOneShot(durationMs, lowAmp));
                    added = true;
                }
                if (highAmp > 0) {
                    combo.addVibrator(vibIds[1], VibrationEffect.createOneShot(durationMs, highAmp));
                    added = true;
                }
                if (added) {
                    vm.vibrate(combo.combine());
                } else {
                    vm.cancel();
                }
            } else {
                vm.vibrate(CombinedVibration.createParallel(
                        VibrationEffect.createOneShot(durationMs, combinedAmp)));
            }
            return true;
        }

        static void cancelDevice(int deviceId) {
            InputDevice dev = InputDevice.getDevice(deviceId);
            if (dev == null) return;
            VibratorManager vm = dev.getVibratorManager();
            if (vm == null) return;
            int[] vibIds = vm.getVibratorIds();
            if (vibIds == null || vibIds.length == 0) return;
            vm.cancel();
        }

        static void cancelAllGamepads() {
            int[] deviceIds = InputDevice.getDeviceIds();
            if (deviceIds == null) return;
            for (int id : deviceIds) {
                if (id < 0) continue;
                InputDevice dev = InputDevice.getDevice(id);
                if (!isGamepadInputDevice(dev)) continue;
                VibratorManager vm = dev.getVibratorManager();
                if (vm == null) continue;
                int[] vibIds = vm.getVibratorIds();
                if (vibIds == null || vibIds.length == 0) continue;
                try {
                    vm.cancel();
                } catch (RuntimeException ignored) {
                }
            }
        }
    }

    // Isolated class so API 21-27 ART/Dalvik never loads API 28 DisplayCutout symbols.
    private static final class Api28CutoutHelper {
        static void apply(Window window) {
            WindowManager.LayoutParams lp = window.getAttributes();
            if (lp == null) return;
            if (lp.layoutInDisplayCutoutMode !=
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES) {
                lp.layoutInDisplayCutoutMode =
                        WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
                window.setAttributes(lp);
            }
        }

        static int[] readSafeInsets(View view, WindowInsets supplied) {
            WindowInsets wi = supplied != null ? supplied : view.getRootWindowInsets();
            if (wi == null) return null;
            DisplayCutout dc = wi.getDisplayCutout();
            if (dc == null) return new int[] {0, 0, 0, 0};
            return new int[] {
                dc.getSafeInsetTop(),
                dc.getSafeInsetRight(),
                dc.getSafeInsetBottom(),
                dc.getSafeInsetLeft()
            };
        }
    }

    // Isolated class so API 21-29 ART/Dalvik never loads API 30 WindowInsetsController symbols.
    private static final class Api30InsetsHelper {
        static void apply(Window window) {
            WindowManager.LayoutParams lp = window.getAttributes();
            if (lp != null && lp.layoutInDisplayCutoutMode !=
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS) {
                lp.layoutInDisplayCutoutMode =
                        WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
                window.setAttributes(lp);
            }
            window.getDecorView();
            WindowInsetsController controller = window.getInsetsController();
            if (controller == null) return;
            controller.setSystemBarsBehavior(
                    WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            controller.hide(WindowInsets.Type.statusBars() | WindowInsets.Type.navigationBars());
        }

        static int[] readSafeInsets(View view, WindowInsets supplied) {
            WindowInsets wi = supplied != null ? supplied : view.getRootWindowInsets();
            if (wi == null) return null;
            Insets cutout = wi.getInsetsIgnoringVisibility(WindowInsets.Type.displayCutout());
            Insets bars = wi.getInsets(WindowInsets.Type.systemBars());
            return new int[] {
                Math.max(cutout.top, bars.top),
                Math.max(cutout.right, bars.right),
                Math.max(cutout.bottom, bars.bottom),
                Math.max(cutout.left, bars.left)
            };
        }

        static int[] readMaxWindowSize(OpenXCloudActivity activity) {
            WindowManager wm = (WindowManager) activity.getSystemService(Context.WINDOW_SERVICE);
            if (wm == null) return null;
            Rect bounds = wm.getMaximumWindowMetrics().getBounds();
            return new int[] {bounds.width(), bounds.height()};
        }
    }

    // Isolated class so API 21-32 ART/Dalvik never loads API 33 OnBackInvokedDispatcher symbols.
    private static final class Api33BackHelper {
        static void register(OpenXCloudActivity activity) {
            activity.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                    new OnBackInvokedCallback() {
                        @Override
                        public void onBackInvoked() {
                            SDLActivity.onNativeKeyDown(KeyEvent.KEYCODE_BACK);
                            SDLActivity.onNativeKeyUp(KeyEvent.KEYCODE_BACK);
                        }
                    });
        }
    }
}
