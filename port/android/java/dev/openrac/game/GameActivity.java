// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

package dev.openrac.game;

import android.Manifest;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.graphics.Insets;
import android.media.AudioDeviceInfo;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import dev.openrac.launcher.FilesProvider;
import dev.openrac.launcher.GamePrompt;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

/**
 * The game on Android: SDL's activity around libopenrac-&lt;id&gt;.so, whose SDL_main is the
 * game's main (port/game/common/main.cpp). The launcher starts it with the library to load, the
 * command line it would give the program on a desktop and the environment to run it in
 * (docs/port/ANDROID.md); it runs in a process of its own (":game" in the manifest), which ends
 * with the game.
 */
public class GameActivity extends SDLActivity {
    /** The game's library, without lib and .so: "openrac-rac1-pal". */
    public static final String EXTRA_LIBRARY = "dev.openrac.game.LIBRARY";
    /** The program's arguments, as on a desktop: --data, --window, --levels... */
    public static final String EXTRA_ARGUMENTS = "dev.openrac.game.ARGUMENTS";
    /** NAME=VALUE pairs set before the game starts: HOME, the GPU driver's (platform/gpu_driver.h). */
    public static final String EXTRA_ENVIRONMENT = "dev.openrac.game.ENVIRONMENT";

    private static final String TAG = "OpenRAC";
    /** How long a game asked to quit has to end its process (onDestroy). */
    private static final long QUIT_WAIT_MS = 3000;

    /** A debuggable build's folder in the app's files, for a start driven over adb (debugLaunch). */
    private static final String DEBUG_DIR = "debug";

    private String library = "openrac-rac1-pal";
    private String[] arguments = new String[0];
    /** A debuggable build: the game's library to load in place of the APK's, or null. */
    private String debugLibrary;
    /** The activity's thread, where SDL's commands run (coverScreen after a style change). */
    private final Handler uiThread = new Handler(Looper.getMainLooper());

    private static final int VOICE_PERMISSION = 701;
    private volatile boolean voicePaused = true;
    private volatile boolean voicePending;
    private volatile boolean voiceDenied;

    /** The audio worker polls even while SDL has paused the game thread. */
    @Override
    protected void onPause() {
        voicePaused = true;
        super.onPause();
    }

    @Override
    protected void onResume() {
        super.onResume();
        voicePaused = false;
    }

    /**
     * AAudio exposes only the default route to miniaudio. Return the built-in mic ID
     * followed by ID and display name pairs for explicit device choices. Do not put
     * Bluetooth headphones into call mode merely because they are connected.
     */
    public String[] voiceDevices(boolean input) {
        AudioManager manager = getSystemService(AudioManager.class);
        AudioDeviceInfo[] list = manager.getDevices(input
                ? AudioManager.GET_DEVICES_INPUTS : AudioManager.GET_DEVICES_OUTPUTS);
        String[] result = new String[1 + list.length * 2];
        result[0] = "0";
        int at = 1;
        for (AudioDeviceInfo device : list) {
            String id = Integer.toString(device.getId());
            int type = device.getType();
            if (input && type == AudioDeviceInfo.TYPE_BUILTIN_MIC && result[0].equals("0")) {
                result[0] = id;
            }
            String name = switch (type) {
                case AudioDeviceInfo.TYPE_BUILTIN_MIC -> "Built-in mic";
                case AudioDeviceInfo.TYPE_BUILTIN_SPEAKER -> "Speaker";
                case AudioDeviceInfo.TYPE_BUILTIN_EARPIECE -> "Earpiece";
                case AudioDeviceInfo.TYPE_BLUETOOTH_SCO -> "Bluetooth headset";
                case AudioDeviceInfo.TYPE_BLUETOOTH_A2DP -> "Bluetooth stereo";
                default -> "Audio " + type;
            };
            result[at++] = id;
            result[at++] = name + " (" + device.getProductName() + ")";
        }
        return result;
    }

    /** Called through JNI. A denial leaves playback active and never loops the prompt. */
    public int voicePermission(boolean request) {
        if (voicePaused) return 3;
        if (checkSelfPermission(Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED) return 1;
        if (voiceDenied) return 2;
        if (request && !voicePending) {
            voicePending = true;
            uiThread.post(() -> {
                if (voicePaused || isFinishing()) {
                    voicePending = false;
                    return;
                }
                requestPermissions(new String[] {Manifest.permission.RECORD_AUDIO}, VOICE_PERMISSION);
            });
        }
        return 0;
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] names, int[] results) {
        if (code == VOICE_PERMISSION) {
            voiceDenied = results.length == 0 || results[0] != PackageManager.PERMISSION_GRANTED;
            voicePending = false;
            return;
        }
        super.onRequestPermissionsResult(code, names, results);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        Intent intent = getIntent();
        String named = intent.getStringExtra(EXTRA_LIBRARY);
        if (named != null && named.matches("openrac-[a-z0-9-]+")) {
            library = named;
        }
        String[] given = intent.getStringArrayExtra(EXTRA_ARGUMENTS);
        if (given != null) {
            arguments = given;
        }
        String[] passed = intent.getStringArrayExtra(EXTRA_ENVIRONMENT);
        List<String> environment = new ArrayList<>();
        if (passed != null) {
            environment.addAll(Arrays.asList(passed));
        }
        if ((getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            debugLaunch(named != null, environment);
        }
        for (String pair : environment) {
            int at = pair.indexOf('=');
            if (at <= 0) {
                continue;
            }
            try {
                Os.setenv(pair.substring(0, at), pair.substring(at + 1), true);
            } catch (ErrnoException e) {
                Log.w(TAG, "cannot set " + pair.substring(0, at) + ": " + e);
            }
        }
        Log.i(TAG, "starting lib" + library + ".so with " + String.join(" ", arguments));
        coverCutout();
        super.onCreate(savedInstanceState);
        GamePrompt.attach(this);
        preferFastestRefresh();
        coverScreen();
        // The game fades out to the launcher as it faded in (OpenracPlugin.launchGame).
        if (Build.VERSION.SDK_INT >= 34) {
            overrideActivityTransition(
                    OVERRIDE_TRANSITION_CLOSE, android.R.anim.fade_in, android.R.anim.fade_out);
        }
    }

    @Override
    @SuppressWarnings("deprecation")
    public void finish() {
        super.finish();
        // Before Android 14 the fade out is asked for at the finish.
        if (Build.VERSION.SDK_INT < 34) {
            overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out);
        }
    }

    /**
     * A debuggable build's start can be driven over adb (tools/android_device.py,
     * port/android/README.md). A start by the launcher is written to files/debug/last_launch, and
     * a start without one (the debug build's exported alias, "am start") repeats it. Then
     * files/debug/extra, which adb's run-as writes, adds to either. Both hold lines: "library
     * NAME", "arg TEXT", "env NAME=VALUE", and in extra "load PATH" for a library file to load in
     * place of the APK's.
     */
    private void debugLaunch(boolean fromLauncher, List<String> environment) {
        File dir = new File(getFilesDir(), DEBUG_DIR);
        File last = new File(dir, "last_launch");
        File extra = new File(dir, "extra");
        List<String> given = new ArrayList<>(Arrays.asList(arguments));
        try {
            if (fromLauncher) {
                List<String> lines = new ArrayList<>();
                lines.add("library " + library);
                for (String argument : given) {
                    lines.add("arg " + argument);
                }
                for (String pair : environment) {
                    lines.add("env " + pair);
                }
                if (dir.isDirectory() || dir.mkdirs()) {
                    Files.write(last.toPath(), lines, StandardCharsets.UTF_8);
                }
            } else if (last.isFile()) {
                debugLines(Files.readAllLines(last.toPath(), StandardCharsets.UTF_8), given, environment);
            } else {
                Log.w(TAG, "debug start: no launch to repeat, play once from the launcher first");
            }
            if (extra.isFile()) {
                debugLines(Files.readAllLines(extra.toPath(), StandardCharsets.UTF_8), given, environment);
                Log.i(TAG, "debug start: with " + extra);
            }
        } catch (IOException e) {
            Log.w(TAG, "debug start: " + e);
        }
        arguments = given.toArray(new String[0]);
    }

    /** Takes the lines of a debug launch file (debugLaunch) into the start. */
    private void debugLines(List<String> lines, List<String> given, List<String> environment) {
        for (String line : lines) {
            int at = line.indexOf(' ');
            if (at <= 0) {
                continue;
            }
            String value = line.substring(at + 1);
            switch (line.substring(0, at)) {
                case "library":
                    if (value.matches("openrac-[a-z0-9-]+")) {
                        library = value;
                    }
                    break;
                case "arg":
                    given.add(value);
                    break;
                case "env":
                    environment.add(value);
                    break;
                case "load":
                    if (new File(value).isFile()) {
                        debugLibrary = value;
                    } else {
                        Log.w(TAG, "debug start: no library at " + value);
                    }
                    break;
                default:
                    break;
            }
        }
    }

    /**
     * The game across the camera's notch or hole as well, the safe area keeping the on-screen pad
     * and the drawer out of it (SDL_GetWindowSafeArea). SDL sets the mode in the window's
     * attributes without handing them back to the window, so it only took when something else
     * changed them later, and a phone could start with a black band where the camera is.
     */
    private void coverCutout() {
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.layoutInDisplayCutoutMode = Build.VERSION.SDK_INT >= Build.VERSION_CODES.R
                ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(attributes);
    }

    /**
     * SDL's surface, with a safe area of only what covers the picture: the camera's notch or hole
     * and any bar on screen. SDL also counts the edges kept for the system's swipe gestures, which
     * every phone and handheld with gesture navigation has, so the drawer and the on-screen pad
     * kept an empty band at the side even without a camera there.
     */
    @Override
    protected SDLSurface createSDLSurface(Context context) {
        return new SDLSurface(context) {
            @Override
            public WindowInsets onApplyWindowInsets(View v, WindowInsets insets) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    Insets covered = insets.getInsets(WindowInsets.Type.systemBars()
                            | WindowInsets.Type.tappableElement() | WindowInsets.Type.displayCutout());
                    SDLActivity.onNativeInsetsChanged(covered.left, covered.right, covered.top, covered.bottom);
                }
                return insets;
            }
        };
    }

    /**
     * The game over the whole screen, without the status and navigation bars (a swipe from the edge
     * shows them for a moment). SDL shows the bars when its activity starts and hides them only
     * once the game's fullscreen window exists, with the old system UI flags, which the system
     * drops when the window is not in front at that moment (the launcher's still closing, a
     * dialog): some phones then kept the status bar, a black band over the top of the game and its
     * frame counter. Applied again whenever SDL changes the style and the game comes back to the
     * front; the game has no windowed mode on Android (window.cpp, set_display_mode).
     */
    @SuppressWarnings("deprecation")
    private void coverScreen() {
        Window window = getWindow();
        window.clearFlags(WindowManager.LayoutParams.FLAG_FORCE_NOT_FULLSCREEN);
        window.addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        View decor = window.getDecorView();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false);
            WindowInsetsController controller = decor.getWindowInsetsController();
            if (controller != null) {
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                controller.hide(WindowInsets.Type.systemBars());
            }
        } else {
            decor.setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        }
        // SDL's own re-hiding after a swipe (onSystemUiVisibilityChange) follows this.
        mFullscreenModeActive = true;
        // SDL clears the safe area on a style change: the notch's insets again (createSDLSurface).
        decor.requestApplyInsets();
    }

    @Override
    protected boolean sendCommand(int command, Object data) {
        boolean sent = super.sendCommand(command, data);
        if (command == COMMAND_CHANGE_WINDOW_STYLE) {
            // After SDL's own handling of it, which runs on the same thread's queue.
            uiThread.post(this::coverScreen);
        }
        return sent;
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            coverScreen();
        }
    }

    /**
     * Landscape only, either way up. The manifest says so (sensorLandscape), but SDL asks again
     * when it opens the window and, for a resizable one, asked for any orientation the player's
     * auto-rotate allows: a phone turned upright turned the game with it, and nothing in the game
     * is laid out for a portrait screen.
     */
    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint) {
        setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE);
    }

    /**
     * The display's fastest refresh, asked for while the game is in front. Without it a display
     * that changes its rate (Odin's 120 Hz panel) follows what the game draws: a while at a cap of
     * 60 frames a second sets it to 60 Hz, and then the display's rate (the "Display" frame rate,
     * the swap's wait) is 60 for good. The game's own frame cap paces it below the display's rate.
     */
    private void preferFastestRefresh() {
        Display display = gameDisplay();
        if (display == null) {
            return;
        }
        Display.Mode current = display.getMode();
        Display.Mode fastest = current;
        for (Display.Mode mode : display.getSupportedModes()) {
            if (mode.getPhysicalWidth() == current.getPhysicalWidth()
                    && mode.getPhysicalHeight() == current.getPhysicalHeight()
                    && mode.getRefreshRate() > fastest.getRefreshRate()) {
                fastest = mode;
            }
        }
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.preferredDisplayModeId = fastest.getModeId();
        getWindow().setAttributes(attributes);
        Log.i(TAG, "display mode " + fastest.getPhysicalWidth() + "x" + fastest.getPhysicalHeight() + " at "
                + fastest.getRefreshRate() + " Hz");
    }

    /** The display the game is on (the default one before Android 11). */
    @SuppressWarnings("deprecation")
    private Display gameDisplay() {
        return Build.VERSION.SDK_INT >= Build.VERSION_CODES.R ? getDisplay() : getWindowManager().getDefaultDisplay();
    }

    /**
     * HDR output (docs/port/HDR.md), asked by the game's thread (port/android/display_hdr.cpp):
     * {1 when the game can show HDR on the display, else 0; the peak in nits, 0 unknown; the SDR
     * white in nits, 0 unknown; 1 when HDR is relative to the system's SDR white (the display's
     * HDR/SDR headroom, Android 14 and later), else 0; the most headroom the display gives over
     * SDR white, 0 unknown}. SDL does not say this on Android.
     *
     * Android 14 shows HDR on a display by its headroom: the system raises the panel's brightness
     * and dims what is SDR, and a window that asks for it (COLOR_MODE_HDR) is given values above
     * SDR white in extended sRGB. That is the game's way where the display reports a headroom; else
     * HDR10 where the display shows it.
     */
    public static float[] displayHdr() {
        float[] none = new float[] {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        if (!(mSingleton instanceof GameActivity)) {
            return none;
        }
        Display display = ((GameActivity) mSingleton).gameDisplay();
        if (display == null) {
            return none;
        }
        boolean hdr10 = false;
        float peak = 0.0f;
        if (display.isHdr()) {
            Display.HdrCapabilities caps = display.getHdrCapabilities();
            if (caps != null) {
                for (int type : caps.getSupportedHdrTypes()) {
                    hdr10 |= type == Display.HdrCapabilities.HDR_TYPE_HDR10
                            || type == Display.HdrCapabilities.HDR_TYPE_HDR10_PLUS;
                }
                peak = Math.max(caps.getDesiredMaxLuminance(), 0.0f);
            }
        }
        // The most the display gives (Android 16); before, the ratio now, which is 1 while nothing
        // on the screen is HDR: then 4 is asked, and the system gives what it has.
        float headroom = 0.0f;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE && display.isHdrSdrRatioAvailable()) {
            headroom = Build.VERSION.SDK_INT >= Build.VERSION_CODES.BAKLAVA
                    ? display.getHighestHdrSdrRatio()
                    : Math.max(display.getHdrSdrRatio(), 4.0f);
        }
        Log.i(TAG, "display HDR: isHdr " + display.isHdr() + ", HDR10 " + hdr10 + ", desired peak " + peak
                + " nits, HDR/SDR ratio " + (headroom > 0.0f ? "up to " + headroom : "not reported"));
        // Relative: SDR white is scRGB's 1.0 (80 "nits" in the game's arithmetic), the peak that
        // times the headroom.
        if (headroom > 1.01f) {
            return new float[] {1.0f, 80.0f * headroom, 80.0f, 1.0f, headroom};
        }
        return new float[] {hdr10 ? 1.0f : 0.0f, peak, 0.0f, 0.0f, headroom};
    }

    /**
     * While the game sends HDR, its window asks for the display's HDR headroom (Android 14 and
     * later), so the system does not hold it at SDR brightness, and for `headroom` times SDR white
     * at most (Android 15 and later; 0: the system's choice); off again with SDR.
     */
    public static void windowHdr(final boolean on, final float headroom) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.UPSIDE_DOWN_CAKE || !(mSingleton instanceof GameActivity)) {
            return;
        }
        final GameActivity activity = (GameActivity) mSingleton;
        activity.uiThread.post(() -> {
            activity.getWindow().setColorMode(on ? ActivityInfo.COLOR_MODE_HDR : ActivityInfo.COLOR_MODE_DEFAULT);
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.VANILLA_ICE_CREAM) {
                activity.getWindow().setDesiredHdrHeadroom(on && headroom >= 1.0f ? Math.min(headroom, 10000.0f) : 0.0f);
            }
            Log.i(TAG, "window colour mode " + (on ? "HDR, headroom " + headroom : "default"));
        });
    }

    /**
     * Opens the Files app at `path`, one of the app's folders the launcher shows there (a
     * screenshot's, a recording's), else at OpenRAC's own place; false when no Files app takes it.
     */
    public static boolean showFiles(final String path) {
        if (mSingleton == null) {
            return false;
        }
        return FilesProvider.Companion.show(mSingleton, new File(path));
    }

    @Override
    protected String[] getLibraries() {
        return debugLibrary != null ? new String[] {"SDL3"} : new String[] {"SDL3", library};
    }

    @Override
    public void loadLibraries() {
        super.loadLibraries();
        if (debugLibrary != null) {
            System.load(debugLibrary);
            Log.i(TAG, "debug start: " + debugLibrary + " in place of the APK's lib" + library + ".so");
        }
    }

    @Override
    protected String getMainSharedObject() {
        return debugLibrary != null ? debugLibrary : super.getMainSharedObject();
    }

    @Override
    protected String[] getArguments() {
        return arguments;
    }

    /**
     * A handheld's or a controller's Back key (Odin's, a Shield's) as the system's Back, which opens
     * the game's drawer (debug_overlay.h). SDL counts Back from a gamepad as the pad's Select, the
     * same button as KEYCODE_BUTTON_SELECT, and the game then opened its map; the pad's own Select
     * stays Select.
     */
    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        final int source = event.getSource();
        final boolean pad = (source & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (source & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK && pad) {
            if (event.getAction() == KeyEvent.ACTION_DOWN && event.getRepeatCount() == 0) {
                onNativeKeyDown(KeyEvent.KEYCODE_BACK);
            } else if (event.getAction() == KeyEvent.ACTION_UP) {
                onNativeKeyUp(KeyEvent.KEYCODE_BACK);
            }
            return true;
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    protected void onDestroy() {
        // Closed from Recents or with the launcher's Stop: the game is asked to quit and ends its
        // process itself (main.cpp, leave). SDL's own onDestroy waits a second for that and then
        // frees the state the game's thread may still be using, and the exit below ran the
        // library's destructors beside the game's: a close that came out as a crash report. The
        // game gets longer here, and one that has not ended by then is ended without either.
        if (isFinishing() && mSDLThread != null && mSDLThread.isAlive()) {
            nativeSendQuit();
            try {
                mSDLThread.join(QUIT_WAIT_MS);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (mSDLThread != null && mSDLThread.isAlive()) {
                Log.w(TAG, "the game did not quit within " + QUIT_WAIT_MS + " ms: ending its process");
                Process.killProcess(Process.myPid());
            }
        }
        super.onDestroy();
        // The game's state lives in its library's globals: a second play in the same process
        // would start from the first's. The process is the game's alone, so it ends with it.
        if (isFinishing()) {
            System.exit(0);
        }
    }
}
