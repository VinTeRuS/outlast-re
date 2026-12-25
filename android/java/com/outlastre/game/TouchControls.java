package com.outlastre.game;

import android.app.Activity;
import android.app.AlarmManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.hardware.input.InputManager;
import android.view.Surface;
import android.view.HapticFeedbackConstants;
import android.os.Build;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * On-screen controls drawn over the game in cream on black (cream rings on black, red when pressed, bracket corners).
 * Everything goes into SDL as real keyboard and mouse input, so the engine sees it both as window messages and
 * through DirectInput. The layout follows the game's DefaultInput.ini bindings.
 *
 * Situations (nativeGameState): menu (a touch is a left click at that point, plus Back), on foot (a stick on the
 * left = WASD, dragging on the right turns the camera, the action buttons around the right thumb), a movie (only
 * Skip). The pill in the top-left corner overrides menu/game by hand.
 * The gear opens the settings panel; from there the layout editor lets the player drag every control to where
 * their thumbs rest. The performance overlay shows FPS, frame time and memory.
 */
public class TouchControls extends View implements InputManager.InputDeviceListener, SensorEventListener {
    // Performance counters and the frame limiter of the native host (main.cpp).
    static native float nativeFps();
    static native float nativeFrameMs();
    static native int nativeMemoryMiB();
    static native void nativeSetFpsLimit(int fps);
    static native void nativeSetCameraMode(boolean camera);  // input.cpp: camera drags reach the game whole
    // game_imports.cpp: 1 on foot in the game, 4 a movie plays, 8 the state is known, 16 the menu background plays
    static native int nativeGameState();
    static native void nativeMouseWheel(int dir);  // input.cpp: +1 / -1 notch (camcorder zoom)

    private static final int MOUSE_LEFT = 1, MOUSE_RIGHT = 2, MOUSE_MIDDLE = 4;
    private static final int CREAM = 0xffe8e4da, REC = 0xffd4202a, RED_DIM = 0xff6e6658, INK = 0xff0b0b0b;

    /**
     * A button: a key (Android keycode) or a mouse button. Its default place is a dp offset from a corner
     * (right/bottom when the flags say so), scaled with the buttons so a cluster stays tight; the layout editor
     * replaces it with a position in fractions of the view.
     */
    private static final class Button {
        final String label;
        final int keycode, mouseButton;
        final boolean fromRight, fromBottom;
        final float dx, dy, sizeDp;
        final String icon;  // drawIcon name
        final int ctx;      // the situations it shows in: FOOT, MOVIE, MENU
        float customX = -1, customY = -1;
        float size = 1;  // the layout editor's per-button size factor
        float fx, fy;
        float cx, cy, r;
        int pointer = -1;
        long downAt;  // uptime ms of the last press, for the minimum hold

        Button(String label, String icon, int keycode, int mouseButton, boolean fromRight, float dx, boolean fromBottom,
                float dy, float sizeDp, int ctx) {
            this.label = label;
            this.icon = icon;
            this.keycode = keycode;
            this.mouseButton = mouseButton;
            this.fromRight = fromRight;
            this.dx = dx;
            this.fromBottom = fromBottom;
            this.dy = dy;
            this.sizeDp = sizeDp;
            this.ctx = ctx;
        }

        boolean hit(float x, float y) {
            float dx = x - cx, dy = y - cy;
            return dx * dx + dy * dy <= r * r * 1.25f;
        }
    }

    // Which buttons show depends on the situation (nativeGameState). Keys are the game's own (DefaultInput.ini): LMB use,
    // RMB camcorder, F night vision, Q/E lean, R batteries, Space jump, LCtrl crouch, LShift run, wheel camcorder zoom,
    // Tab / N / J the journal, recordings and evidence menus, Esc the pause menu.
    private static final int FOOT = 1, MOVIE = 2, MENU = 4;
    private static final int WHEEL_IN = 1, WHEEL_OUT = -1;  // keycode field of the zoom buttons: wheel notches
    private final Button[] buttons = {
        new Button("ПАУЗА", "pause", KeyEvent.KEYCODE_ESCAPE, 0, true, 92, false, 34, 17, FOOT),
        new Button("ЖУРНАЛ", "txt", KeyEvent.KEYCODE_TAB, 0, true, 136, false, 34, 17, FOOT),
        new Button("ЗАПИСИ", "txt", KeyEvent.KEYCODE_N, 0, true, 180, false, 34, 17, FOOT),
        new Button("УЛИКИ", "txt", KeyEvent.KEYCODE_J, 0, true, 224, false, 34, 17, FOOT),
        // Menus: UE3's menus take the keyboard (arrows, Enter, Esc) — mouse clicks there do not reach them
        new Button("НАЗАД", "txt", KeyEvent.KEYCODE_ESCAPE, 0, true, 92, false, 34, 19, MENU),
        new Button("ВВЕРХ", "up", KeyEvent.KEYCODE_DPAD_UP, 0, false, 120, true, 230, 26, MENU),
        new Button("ВНИЗ", "down", KeyEvent.KEYCODE_DPAD_DOWN, 0, false, 120, true, 90, 26, MENU),
        new Button("ВЛЕВО", "left", KeyEvent.KEYCODE_DPAD_LEFT, 0, false, 50, true, 160, 26, MENU),
        new Button("ВПРАВО", "right", KeyEvent.KEYCODE_DPAD_RIGHT, 0, false, 190, true, 160, 26, MENU),
        new Button("OK", "ok", KeyEvent.KEYCODE_ENTER, 0, true, 90, true, 100, 36, MENU),
        new Button("ПРОПУСТИТЬ", "ok", KeyEvent.KEYCODE_ENTER, 0, false, 0, false, 0, 26, MOVIE),
        new Button("ДЕЙСТВИЕ", "hand", 0, MOUSE_LEFT, true, 66, true, 66, 34, FOOT),
        new Button("КАМКОРДЕР", "cam", 0, MOUSE_RIGHT, true, 164, true, 60, 24, FOOT),
        new Button("ПРЫЖОК", "jump", KeyEvent.KEYCODE_SPACE, 0, true, 62, true, 162, 22, FOOT),
        new Button("ПРИСЕД", "crouch", KeyEvent.KEYCODE_CTRL_LEFT, 0, true, 136, true, 136, 22, FOOT),
        new Button("БЕГ", "run", KeyEvent.KEYCODE_SHIFT_LEFT, 0, true, 182, true, 200, 19, FOOT),
        new Button("НОЧЬ", "eye", KeyEvent.KEYCODE_F, 0, true, 240, true, 104, 19, FOOT),
        new Button("ЗУМ +", "plus", 0, 0, true, 240, true, 164, 17, FOOT),
        new Button("ЗУМ −", "minus", 0, 0, true, 240, true, 214, 17, FOOT),
        new Button("БАТАРЕЯ", "reload", KeyEvent.KEYCODE_R, 0, true, 96, true, 236, 17, FOOT),
        new Button("НАКЛ. Л", "txt", KeyEvent.KEYCODE_Q, 0, false, 172, true, 206, 17, FOOT),
        new Button("НАКЛ. П", "txt", KeyEvent.KEYCODE_E, 0, false, 278, true, 206, 17, FOOT),
    };

    // ---- settings ----
    private final SharedPreferences prefs;
    private float opacity, scale;
    private boolean vibrate, showFps, hideWithPad, autoRun, invertY, stickFixed;
    // the situation, from the game: a movie plays, the player is on foot
    private boolean stateKnown, lastPlayer, movie;
    private float camGain;
    private boolean padConnected;

    private static final class Setting {
        final String label, key;     // key: preference name; engine settings also go to outlastre.ini
        final String[] names;
        final int[] values;
        final boolean engine;        // read by the engine at start: needs a restart
        int index;

        Setting(String label, String key, String[] names, int[] values, boolean engine) {
            this.label = label;
            this.key = key;
            this.names = names;
            this.values = values;
            this.engine = engine;
        }

        int value() {
            return values[index];
        }
    }

    private final Setting[] settings = {
        new Setting("Разрешение", "render_height", new String[] {"Авто", "540p", "720p", "900p", "1080p"},
                new int[] {-1, 540, 720, 900, 1080}, true),  // Авто: by the phone's SoC class (user32.cpp)
        new Setting("Текстуры", "texture_skip_mips", new String[] {"Полные", "Средние", "Низкие"},
                new int[] {0, 1, 2}, true),
        new Setting("Лимит FPS", "fps_limit", new String[] {"Нет", "30", "45", "60"}, new int[] {0, 30, 45, 60},
                true),
        new Setting("Экономия батареи", "battery_saver", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, true),
        new Setting("Прозрачность", "ui_opacity", new String[] {"40%", "60%", "80%", "100%"},
                new int[] {40, 60, 80, 100}, false),
        new Setting("Размер кнопок", "ui_scale", new String[] {"80%", "100%", "120%", "140%"},
                new int[] {80, 100, 120, 140}, false),
        new Setting("Вибрация", "ui_vibrate", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        new Setting("Показывать FPS", "ui_fps", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        new Setting("Скрывать с геймпадом", "ui_pad_hide", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        new Setting("Бег от края стика", "ui_stick_run", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        new Setting("Скорость камеры", "ui_cam", new String[] {"50%", "75%", "100%", "150%", "200%"},
                new int[] {50, 75, 100, 150, 200}, false),
        new Setting("Инверсия Y", "ui_invert", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        // 0: by RAM (ue3_config.cpp patches the game's ini); -1: the ini is left as the game wrote it
        new Setting("Графика игры", "ue3_quality", new String[] {"Авто", "Низкая", "Средняя", "Высокая", "Из меню игры"},
                new int[] {0, 1, 2, 3, -1}, true),
        new Setting("Язык", "ui_lang", new String[] {"Русский", "English"}, new int[] {0, 1}, false),
        new Setting("Язык игры", "game_lang", new String[] {"Русский", "English"}, new int[] {0, 1}, true),
        new Setting("Гироскоп", "ui_gyro", new String[] {"Выкл", "Вкл"}, new int[] {0, 2}, false),
        new Setting("Подписи кнопок", "ui_labels", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        new Setting("Экран", "screen_fill", new String[] {"16:9", "Растянуть"}, new int[] {0, 1}, true),
        new Setting("Анизотропия", "max_aniso", new String[] {"Как в игре", "1x", "2x", "4x"}, new int[] {16, 1, 2, 4}, true),
        new Setting("Захват мыши", "mouse_capture", new String[] {"Выкл", "Вкл"}, new int[] {0, 1}, false),
        // GameActivity.dxvkLibrary reads it from outlastre.ini at start (0 auto, 110 = DXVK 1.10.3, 19 = DXVK 1.9.2, 2 = DXVK 2.x)
        new Setting("Рендер", "dxvk_version", new String[] {"Авто", "Для старых GPU (1.10)", "Для старых GPU (1.9)", "Стандартный"}, new int[] {0, 110, 19, 2}, true),
        // shows the user's driver file (GameActivity.customDriver / pickDriver); stored 0 = built-in although there is one
        new Setting("GPU-драйвер", "gpu_driver", new String[] {"Встроенный", "Свой"}, new int[] {0, 1}, false),
        // fixed: the stick stays where the layout puts it and is taken by a touch on or near it
        new Setting("Стик", "ui_stick_fixed", new String[] {"Плавающий", "Фиксированный"}, new int[] {0, 1}, false),
    };
    private static final int[] DEFAULTS = {0, 2, 0, 0, 2, 1, 1, 0, 0, 1, 2, 0, 0, -1, 1, 0, 1, 0, 0, 0, 0, 0, 0};  // -1: from the phone's language
    private static final int LANG = 13, GYRO = 15, LABELS = 16, MOUSE_CAPTURE = 19, GPU_DRIVER = 21, STICK_FIXED = 22;
    // The panel's tabs and the settings (indices above) each shows, in order.
    private static final String[] TAB_NAMES = {"Графика", "Управление", "Интерфейс", "Система"};
    private static final int[][] TABS = {
        {12, 0, 1, 18, 17, 2, 3},
        {15, 10, 11, 22, 9, 6, 19},
        {13, 14, 4, 5, 16, 7, 8},
        {21, 20},
    };
    private int panelTab = 0;
    private final RectF[] tabRects = new RectF[TABS.length];
    // Gyro aim (setting "Гироскоп"): the phone's turn rate moves the camera like a drag,
    // through the same camera speed and invert Y. The sensor runs only while the controls are on screen and it is on.
    // Mouse capture (#40): a USB/Bluetooth mouse turns the camera freely instead of stopping at the screen edge, with
    // Android's own cursor hidden. Pointer capture ends when the window loses focus, so it is asked again on focus.
    private boolean mouseCapture;
    private void updateMouseCapture(boolean focus) {
        org.libsdl.app.SDLActivity.setRelativeMouseEnabled(mouseCapture && focus);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        updateMouseCapture(hasFocus);
    }

    private int gyroMode;
    private boolean showLabels = true;  // button names under the icons (setting LABELS)
    private boolean gyroOn;
    private long gyroLast;

    private void updateGyro() {
        SensorManager sm = (SensorManager) getContext().getSystemService(Context.SENSOR_SERVICE);
        Sensor gyro = sm == null ? null : sm.getDefaultSensor(Sensor.TYPE_GYROSCOPE);
        boolean want = gyro != null && gyroMode != 0 && getWindowVisibility() == VISIBLE;
        if (want == gyroOn) return;
        gyroOn = want;
        gyroLast = 0;
        if (want) sm.registerListener(this, gyro, SensorManager.SENSOR_DELAY_GAME);
        else sm.unregisterListener(this);
    }

    @Override
    protected void onWindowVisibilityChanged(int visibility) {
        super.onWindowVisibilityChanged(visibility);
        updateGyro();
    }

    @Override
    public void onSensorChanged(SensorEvent e) {
        long last = gyroLast;
        gyroLast = e.timestamp;
        if (last == 0 || !gameMode || panelOpen) return;
        float dt = Math.min((e.timestamp - last) * 1e-9f, 0.1f);
        // device axes to the landscape screen's: rotation 90 has the device's top on the left, 270 on the right
        boolean r270 = getDisplay() != null && getDisplay().getRotation() == Surface.ROTATION_270;
        float aroundRight = r270 ? -e.values[1] : e.values[1], aroundUp = r270 ? e.values[0] : -e.values[0];
        float g = 800f * camGain * dt;  // pixels a radian, like a fast drag
        noteSource(true, -aroundUp * g, -aroundRight * g);
        mouseMoveBy(-aroundUp * g, -aroundRight * g * (invertY ? -1 : 1));
    }

    @Override
    public void onAccuracyChanged(Sensor sensor, int accuracy) {}

    // ---- interface language: strings are written in Russian and looked up here for English ----
    private static boolean english;
    private static final java.util.Map<String, String> EN = new java.util.HashMap<>();
    static {
        String[] pairs = {
            "Разрешение", "Resolution", "Текстуры", "Textures", "Полные", "Full", "Средние", "Medium",
            "Низкие", "Low", "Лимит FPS", "FPS limit", "Нет", "None", "Экономия батареи", "Battery saver",
            "Выкл", "Off", "Вкл", "On", "Прозрачность", "Opacity", "Размер кнопок", "Button size",
            "Вибрация", "Vibration", "Показывать FPS", "Show FPS", "Скрывать с геймпадом", "Hide with a gamepad",
            "Бег от края стика", "Run at the stick's edge", "Стик", "Stick", "Плавающий", "Floating", "Фиксированный", "Fixed", "Скорость камеры", "Camera speed",
            "Инверсия Y", "Invert Y", "Графика игры", "Game graphics", "Низкая", "Low", "Средняя", "Medium",
            "Высокая", "High", "Язык", "Language", "Гироскоп", "Gyro aim", "Подписи кнопок", "Button labels", "Захват мыши", "Mouse capture", "Экран", "Screen", "Растянуть", "Stretch", "Анизотропия", "Anisotropy", "Как в игре", "As in the game", "Авто", "Auto", "Высокая", "High", "Всегда", "Always", "Озвучка", "Voice", "Язык игры", "Game language", "Русская", "Russian", "Английская", "English",
            "НАСТРОЙКИ", "SETTINGS", "РАСКЛАДКА", "LAYOUT", "ЗАКРЫТЬ", "CLOSE", "ПЕРЕЗАПУСК", "RESTART",
            "* после перезапуска", "* applies after restart", "СБРОС", "RESET", "ГОТОВО", "DONE", "СТИК", "STICK",
            "Перетаскивайте кнопки и стик, нажмите на кнопку, чтобы изменить её размер",
            "Drag the buttons and the stick, tap one to resize it",
            "Telegram-канал", "Telegram channel", "Отправить логи", "Send logs", "Из меню игры", "From the game's menu", 
            "Графика", "Graphics", "Управление", "Controls", "Интерфейс", "Interface", "Система", "System",
            "GPU-драйвер", "GPU driver", "Встроенный", "Built-in", "Свой", "Custom",
            "Свой драйвер: файл .so или .zip (PanVK для Mali, Turnip для Adreno)", "Custom driver: a .so or .zip file (PanVK for Mali, Turnip for Adreno)",
            "Рендер «Для старых GPU»: если игра не запускается или картинка с мусором; Авто выбирает сам", "Renderer \"For old GPUs\": if the game does not start or shows garbage; Auto picks by itself",
            "Рендер", "Renderer", "Для старых GPU", "For old GPUs", "Стандартный", "Standard", "ИГРА", "GAME", "МЕНЮ", "MENU",
            "ПАУЗА", "PAUSE", "НАЗАД", "BACK", "ПРОПУСТИТЬ", "SKIP", "КАМКОРДЕР", "CAMCORDER", "ЖУРНАЛ", "JOURNAL",
            "ЗАПИСИ", "RECORDINGS", "УЛИКИ", "EVIDENCE", "НОЧЬ", "NIGHT", "БАТАРЕЯ", "BATTERY", "НАКЛ. Л", "LEAN L",
            "НАКЛ. П", "LEAN R", "ПРИСЕД", "CROUCH", "БЕГ", "RUN", "ДЕЙСТВИЕ", "ACTION", "ПРЫЖОК", "JUMP",
            "ЗУМ +", "ZOOM +", "ЗУМ −", "ZOOM −",
        };
        for (int i = 0; i + 1 < pairs.length; i += 2) EN.put(pairs[i], pairs[i + 1]);
    }
    private static String tr(String ru) {
        if (!english) return ru;
        String en = EN.get(ru);
        return en != null ? en : ru;
    }
    private boolean panelOpen = false, restartNeeded = false;
    private final RectF panel = new RectF(), restartRect = new RectF(), closeRect = new RectF(),
            layoutRect = new RectF();

    // ---- layout editor ----
    private boolean editing = false;
    private final RectF doneRect = new RectF(), resetRect = new RectF();
    private final RectF smallerRect = new RectF(), biggerRect = new RectF();
    private final RectF supportRect = new RectF();
    private final RectF logsRect = new RectF();  // "Send logs" in the settings panel header  // the "Support on Patreon" link in the settings panel
    private Button selected;          // the button (or stick) the size buttons act on
    private boolean selectedStick;
    private float stickSize = 1;
    private Button dragButton;
    private boolean dragStick;
    private int dragPointer = -1;
    private float dragDx, dragDy;
    private float stickCustomX = -1, stickCustomY = -1;
    private final List<RectF> leftArrows = new ArrayList<>(), rightArrows = new ArrayList<>();

    // ---- drawing ----
    private final float density;
    private final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG), edge = new Paint(Paint.ANTI_ALIAS_FLAG),
            text = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();
    private boolean gameMode = false, sentCameraMode = false;
    private final RectF modeRect = new RectF(), gearRect = new RectF();
    private int modePointer = -1, gearPointer = -1;

    // stick
    private float stickHomeX, stickHomeY, stickX, stickY, stickR, knobX, knobY;
    private int stickPointer = -1;
    private float drawnKnobX, drawnKnobY;  // the knob as it was last drawn
    private final boolean[] dirDown = new boolean[4];  // W A S D
    private boolean stickRun, runButtonHeld, shiftDown;  // Shift comes from the rim of the stick or SPRINT
    private static final int[] DIR_KEYS = {KeyEvent.KEYCODE_W, KeyEvent.KEYCODE_A, KeyEvent.KEYCODE_S, KeyEvent.KEYCODE_D};

    // camera / menu pointer
    private int lookPointer = -1;
    private float lookX, lookY, lastMouseX, lastMouseY;
    private int mouseState = 0;
    private final Map<Integer, Button> pointerButton = new HashMap<>();

    public TouchControls(Context context) {
        super(context);
        density = context.getResources().getDisplayMetrics().density;
        prefs = context.getSharedPreferences("controls", Context.MODE_PRIVATE);
        for (int i = 0; i < settings.length; i++) {
            Setting s = settings[i];
            int def = DEFAULTS[i];
            if (i == LANG) {
                String l = java.util.Locale.getDefault().getLanguage();
                def = l.equals("ru") || l.equals("uk") || l.equals("be") ? 0 : 1;
            }
            s.index = Math.max(0, Math.min(s.values.length - 1, prefs.getInt(s.key, def)));
        }
        loadLayout();
        applyUiSettings();
        Typeface face = Typeface.create(Typeface.MONOSPACE, Typeface.BOLD);
        text.setTypeface(face);
        text.setTextAlign(Paint.Align.CENTER);
        text.setLetterSpacing(0.08f);
        edge.setStyle(Paint.Style.STROKE);
        setHapticFeedbackEnabled(true);
        InputManager im = (InputManager) context.getSystemService(Context.INPUT_SERVICE);
        if (im != null) {
            im.registerInputDeviceListener(this, null);
            padConnected = findGamepad(im);
        }
        // Follow the game's situation four times a second; refresh the performance overlay with it.
        postDelayed(new Runnable() {
            @Override
            public void run() {
                if (pollState() || showFps) invalidate();
                postDelayed(this, 250);
            }
        }, 250);
    }

    private int context() {
        if (movie && !editing && !panelOpen) return MOVIE;
        return gameMode ? FOOT : MENU;
    }

    // Reads nativeGameState; returns true when what is shown changes.
    private boolean pollState() {
        int s;
        try {
            s = nativeGameState();
        } catch (UnsatisfiedLinkError e) {
            s = 0;
        }
        int before = context();
        stateKnown = (s & 8) != 0;
        boolean player = (s & 1) != 0;
        if (stateKnown && player != lastPlayer) {
            lastPlayer = player;
            if (!editing && !panelOpen) gameMode = player;  // into a mission: game controls; back to the menus: menu
        }
        if (gameMode != sentCameraMode) {
            sentCameraMode = gameMode;
            try {
                nativeSetCameraMode(gameMode);
            } catch (UnsatisfiedLinkError ignored) {
                // older libmain: drags keep arriving in steps
            }
        }
        movie = (s & 4) != 0;
        if (context() != before) {
            // let go of what the new situation does not show; the stick and the camera stay held
            for (Button b : buttons) if (b.pointer >= 0 && !visible(b)) release(b);
            if (context() != FOOT && stickPointer >= 0) releaseStick();
        }
        return context() != before;
    }

    // Shapes are rendered once into bitmaps and then only blitted.
    private final Map<String, Bitmap> cache = new HashMap<>();
    private final Paint blit = new Paint(Paint.FILTER_BITMAP_FLAG);

    private interface Painter {
        void paint(Canvas c, float cx, float cy);
    }

    private Bitmap cached(String key, float halfSize, Painter painter) {
        Bitmap b = cache.get(key);
        if (b == null) {
            int n = (int) Math.ceil(halfSize * 2);
            b = Bitmap.createBitmap(n, n, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(b);
            float saved = opacity;
            opacity = 1f;  // opacity is applied when blitting
            painter.paint(c, n / 2f, n / 2f);
            opacity = saved;
            cache.put(key, b);
        }
        return b;
    }

    private void blitCentered(Canvas c, Bitmap b, float cx, float cy) {
        blit.setAlpha(Math.round(255 * opacity));
        c.drawBitmap(b, cx - b.getWidth() / 2f, cy - b.getHeight() / 2f, blit);
    }

    private void applyUiSettings() {
        cache.clear();
        opacity = settings[4].value() / 100f;
        scale = settings[5].value() / 100f;
        vibrate = settings[6].value() != 0;
        showFps = settings[7].value() != 0;
        hideWithPad = settings[8].value() != 0;
        autoRun = settings[9].value() != 0;
        camGain = settings[10].value() / 100f;
        invertY = settings[11].value() != 0;
        stickFixed = settings[STICK_FIXED].value() != 0;
        english = settings[LANG].value() == 1;
        gyroMode = settings[GYRO].value();
        showLabels = settings[LABELS].value() == 1;
        mouseCapture = settings[MOUSE_CAPTURE].value() == 1;
        updateMouseCapture(hasWindowFocus());
        updateGyro();
        layoutButtons(getWidth(), getHeight());
    }

    private void loadLayout() {
        for (int i = 0; i < buttons.length; i++) {
            buttons[i].customX = prefs.getFloat("m3pos" + buttons[i].label + "x", -1);
            buttons[i].customY = prefs.getFloat("m3pos" + buttons[i].label + "y", -1);
            buttons[i].size = prefs.getFloat("m3size" + buttons[i].label, 1);
        }
        stickCustomX = prefs.getFloat("stick_x", -1);
        stickCustomY = prefs.getFloat("stick_y", -1);
        stickSize = prefs.getFloat("stick_size", 1);
    }

    private void saveLayout() {
        int w = Math.max(1, getWidth()), h = Math.max(1, getHeight());
        SharedPreferences.Editor ed = prefs.edit();
        for (int i = 0; i < buttons.length; i++) {
            Button b = buttons[i];
            ed.putFloat("m3size" + buttons[i].label, b.size);
            if (b.customX < 0) continue;
            ed.putFloat("m3pos" + buttons[i].label + "x", b.cx / w).putFloat("m3pos" + buttons[i].label + "y", b.cy / h);
        }
        ed.putFloat("stick_size", stickSize);
        if (stickCustomX >= 0) ed.putFloat("stick_x", stickHomeX / w).putFloat("stick_y", stickHomeY / h);
        ed.apply();
    }

    private void resetLayout() {
        SharedPreferences.Editor ed = prefs.edit();
        for (int i = 0; i < buttons.length; i++) {
            buttons[i].customX = buttons[i].customY = -1;
            buttons[i].size = 1;
            ed.remove("m3pos" + buttons[i].label + "x").remove("m3pos" + buttons[i].label + "y").remove("m3size" + buttons[i].label);
        }
        stickCustomX = stickCustomY = -1;
        stickSize = 1;
        selected = null;
        selectedStick = false;
        ed.remove("stick_x").remove("stick_y").remove("stick_size").apply();
        layoutButtons(getWidth(), getHeight());
    }

    // ---- gamepads ----
    // A real controller has gamepad buttons and a stick (joystick axes). Phones list built-in devices that claim
    // SOURCE_GAMEPAD too (Xiaomi: fingerprint sensor, side keys), which used to hide the touch controls with no
    // controller anywhere; those have no joystick axes, and on Android 10+ they are not external.
    private static boolean findGamepad(InputManager im) {
        for (int id : im.getInputDeviceIds()) {
            InputDevice d = im.getInputDevice(id);
            if (d == null || d.isVirtual()) continue;
            int sources = d.getSources();
            if ((sources & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD
                    || (sources & InputDevice.SOURCE_JOYSTICK) != InputDevice.SOURCE_JOYSTICK) continue;
            if (d.getMotionRange(MotionEvent.AXIS_X, InputDevice.SOURCE_JOYSTICK) == null
                    || d.getMotionRange(MotionEvent.AXIS_Y, InputDevice.SOURCE_JOYSTICK) == null) continue;
            if (Build.VERSION.SDK_INT >= 29 && !d.isExternal()) continue;
            return true;
        }
        return false;
    }

    private void updatePads() {
        InputManager im = (InputManager) getContext().getSystemService(Context.INPUT_SERVICE);
        if (im != null) padConnected = findGamepad(im);
        invalidate();
    }

    @Override public void onInputDeviceAdded(int id) { updatePads(); }
    @Override public void onInputDeviceRemoved(int id) { updatePads(); }
    @Override public void onInputDeviceChanged(int id) { updatePads(); }

    private boolean controlsHidden() {
        return hideWithPad && padConnected;
    }

    // ---- layout ----
    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        layoutButtons(w, h);
        lastMouseX = w / 2f;
        lastMouseY = h / 2f;
    }

    private void layoutButtons(int w, int h) {
        final float u = density * scale;
        for (Button b : buttons) {
            b.r = b.sizeDp * u * b.size;
            if (b.customX >= 0) {
                b.cx = b.customX * w;
                b.cy = b.customY * h;
            } else {
                b.cx = b.ctx == MOVIE ? w / 2f : b.fromRight ? w - b.dx * u : b.dx * u;  // Skip: bottom centre
                b.cy = b.ctx == MOVIE ? h - 70 * u : b.fromBottom ? h - b.dy * u : b.dy * u;
            }
        }
        stickR = 62 * u * stickSize;
        if (stickCustomX >= 0) {
            stickHomeX = stickCustomX * w;
            stickHomeY = stickCustomY * h;
        } else {
            stickHomeX = 225 * u;  // right of the minimap
            stickHomeY = h - 112 * u;
        }
        stickX = knobX = stickHomeX;
        stickY = knobY = stickHomeY;
        modeRect.set(14 * density, 14 * density, 110 * density, 52 * density);
        gearRect.set(w - 58 * density, 12 * density, w - 14 * density, 56 * density);
        float pw = Math.min(w * 0.92f, 860 * density), ph = Math.min(h * 0.94f, 500 * density);
        panel.set((w - pw) / 2, (h - ph) / 2, (w + pw) / 2, (h + ph) / 2);
    }

    // ---- input to SDL ----
    private void key(int keycode, boolean down) {
        if (down) SDLActivity.onNativeKeyDown(keycode);
        else SDLActivity.onNativeKeyUp(keycode);
    }

    private void mouseButton(int bit, boolean down, float x, float y) {
        if (down) mouseState |= bit;
        else mouseState &= ~bit;
        int action = down ? MotionEvent.ACTION_DOWN : MotionEvent.ACTION_UP;
        if (gameMode) {
            // SDL sends a motion with every button: in game mode a zero relative one, as an absolute position would
            // jerk the camera (the cursor is wherever the relative camera drags left it)
            SDLActivity.onNativeMouse(mouseState, action, 0, 0, true);
            return;
        }
        lastMouseX = x;
        lastMouseY = y;
        SDLActivity.onNativeMouse(mouseState, action, x * surfaceScaleX, y * surfaceScaleY, false);
    }

    private void mouseMoveTo(float x, float y) {
        lastMouseX = x;
        lastMouseY = y;
        SDLActivity.onNativeMouse(mouseState, MotionEvent.ACTION_MOVE, x * surfaceScaleX, y * surfaceScaleY, false);
    }

    // The game's surface can be smaller than this view (none now: scale 1): absolute positions go to SDL in
    // surface pixels.
    static float surfaceScaleX = 1f, surfaceScaleY = 1f;

    private float moveRestX, moveRestY;  // SDL takes whole pixels: carry the fractions

    // Where camera motion came from, summed per second into logcat (tag outlastre): finger drags vs the gyro (#34 #52)
    private float srcDragY, srcGyroY, srcDragX, srcGyroX;
    private long srcSince;

    private void noteSource(boolean gyro, float dx, float dy) {
        if (gyro) { srcGyroX += dx; srcGyroY += dy; } else { srcDragX += dx; srcDragY += dy; }
        long now = android.os.SystemClock.uptimeMillis();
        if (now - srcSince < 1000) return;
        android.util.Log.i("outlastre", String.format(java.util.Locale.ROOT,
                "camera in 1 s: drag %.0f,%.0f gyro %.0f,%.0f", srcDragX, srcDragY, srcGyroX, srcGyroY));
        srcDragX = srcDragY = srcGyroX = srcGyroY = 0;
        srcSince = now;
    }

    private void mouseMoveBy(float dx, float dy) {
        dx += moveRestX;
        dy += moveRestY;
        int ix = (int) dx, iy = (int) dy;
        moveRestX = dx - ix;
        moveRestY = dy - iy;
        if (ix != 0 || iy != 0) SDLActivity.onNativeMouse(mouseState, MotionEvent.ACTION_MOVE, ix, iy, true);
    }

    private void buzz() {
        if (vibrate) performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
    }

    private void press(Button b, int pointer) {
        b.pointer = pointer;
        b.downAt = android.os.SystemClock.uptimeMillis();
        pointerButton.put(pointer, b);
        buzz();
        if (b.keycode == 0 && b.mouseButton == 0) {  // zoom: a wheel notch now and every ZOOM_REPEAT_MS while held
            final int dir = "plus".equals(b.icon) ? WHEEL_IN : WHEEL_OUT;
            final int held = pointer;
            nativeMouseWheel(dir);
            postDelayed(new Runnable() {
                @Override public void run() {
                    if (b.pointer != held) return;
                    nativeMouseWheel(dir);
                    postDelayed(this, ZOOM_REPEAT_MS);
                }
            }, ZOOM_REPEAT_MS);
            return;
        }
        if ("crouch".equals(b.icon)) {  // a toggle: tap to crouch, tap to stand (the key stays down meanwhile)
            crouchOn = !crouchOn;
            key(b.keycode, crouchOn);
            return;
        }
        if (b.mouseButton != 0) mouseButton(b.mouseButton, true, lastMouseX, lastMouseY);
        else if (b.keycode == KeyEvent.KEYCODE_SHIFT_LEFT) setRun(stickRun, true);
        else key(b.keycode, true);
    }

    private void release(Button b) {
        pointerButton.remove(b.pointer);
        b.pointer = -1;
        if (b.keycode == 0 && b.mouseButton == 0) return;
        if ("crouch".equals(b.icon)) return;  // toggle: stays down until the next tap
        // The game reads keys and buttons once a frame: a tap shorter than a frame was pressed and let go between two
        // reads and never seen (#51, a phone with a fast touch screen). Hold at least MIN_HOLD_MS; if the button is
        // pressed again meanwhile, that press keeps it down.
        long left = b.downAt + MIN_HOLD_MS - android.os.SystemClock.uptimeMillis();
        if (left > 0) {
            postDelayed(() -> { if (b.pointer < 0) releaseInput(b); }, left);
            return;
        }
        releaseInput(b);
    }

    private long panelOpenedAt;  // the panel's timecode starts here
    private boolean crouchOn;  // crouch toggle
    private static final long MIN_HOLD_MS = 100;
    private static final long ZOOM_REPEAT_MS = 90;

    private void releaseInput(Button b) {
        if (b.mouseButton != 0) mouseButton(b.mouseButton, false, lastMouseX, lastMouseY);
        else if (b.keycode == KeyEvent.KEYCODE_SHIFT_LEFT) setRun(stickRun, false);
        else key(b.keycode, false);
    }

    private void setRun(boolean fromStick, boolean fromButton) {
        stickRun = fromStick;
        runButtonHeld = fromButton;
        boolean want = stickRun || runButtonHeld;
        if (want != shiftDown) {
            shiftDown = want;
            key(KeyEvent.KEYCODE_SHIFT_LEFT, want);
        }
    }

    private void updateStick(float x, float y) {
        float dx = x - stickX, dy = y - stickY;
        float len = (float) Math.sqrt(dx * dx + dy * dy);
        if (len > stickR) {
            dx *= stickR / len;
            dy *= stickR / len;
        }
        knobX = stickX + dx;
        knobY = stickY + dy;
        float dead = stickR * 0.3f;
        boolean[] want = {dy < -dead, dx < -dead, dy > dead, dx > dead};
        for (int i = 0; i < 4; i++) {
            if (want[i] != dirDown[i]) {
                dirDown[i] = want[i];
                key(DIR_KEYS[i], want[i]);
            }
        }
        // Pushed to the rim (with hysteresis): sprint, as with Shift held.
        boolean run = autoRun && stickPointer >= 0 && len > stickR * (stickRun ? 0.85f : 0.95f);
        if (run != stickRun) setRun(run, runButtonHeld);
    }

    private void releaseStick() {
        stickPointer = -1;
        updateStick(stickX, stickY);
        stickX = knobX = stickHomeX;
        stickY = knobY = stickHomeY;
    }

    private void releaseAll() {
        for (Button b : buttons) if (b.pointer >= 0) release(b);
        if (stickPointer >= 0) releaseStick();
        setRun(false, false);
        if (lookPointer >= 0 && !gameMode) mouseButton(MOUSE_LEFT, false, lookX, lookY);
        lookPointer = -1;
    }

    private boolean visible(Button b) {
        boolean here = (b.ctx & context()) != 0;
        if (editing) return here || b.ctx == MOVIE;
        return here && !controlsHidden();
    }

    // ---- layout editor ----
    private void startEditing() {
        releaseAll();
        panelOpen = false;
        editing = true;
    }

    private void editTouch(MotionEvent e, int action, int id, float x, float y) {
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                if (dragPointer >= 0) break;
                if (doneRect.contains(x, y)) {
                    saveLayout();
                    editing = false;
                    buzz();
                    break;
                }
                if (resetRect.contains(x, y)) {
                    resetLayout();
                    buzz();
                    break;
                }
                if ((selected != null || selectedStick) && (smallerRect.contains(x, y) || biggerRect.contains(x, y))) {
                    float step = biggerRect.contains(x, y) ? 0.1f : -0.1f;
                    if (selected != null) {
                        selected.size = Math.max(0.6f, Math.min(2f, selected.size + step));
                    } else {
                        stickSize = Math.max(0.6f, Math.min(2f, stickSize + step));
                    }
                    float sx = stickHomeX, sy = stickHomeY;
                    layoutButtons(getWidth(), getHeight());
                    if (stickCustomX < 0) {  // keep a stick that was not moved where it is drawn
                        stickHomeX = stickX = knobX = sx;
                        stickHomeY = stickY = knobY = sy;
                    }
                    buzz();
                    break;
                }
                for (Button b : buttons) {
                    if (visible(b) && b.hit(x, y)) {
                        dragButton = b;
                        dragDx = b.cx - x;
                        dragDy = b.cy - y;
                        break;
                    }
                }
                if (dragButton == null) {
                    float dx = x - stickHomeX, dy = y - stickHomeY;
                    if (dx * dx + dy * dy <= stickR * stickR) {
                        dragStick = true;
                        dragDx = stickHomeX - x;
                        dragDy = stickHomeY - y;
                    }
                }
                if (dragButton != null || dragStick) {
                    dragPointer = id;
                    selected = dragButton;
                    selectedStick = dragStick;
                    buzz();
                }
                break;
            case MotionEvent.ACTION_MOVE: {
                int i = e.findPointerIndex(dragPointer);
                if (i < 0) break;
                float w = getWidth(), h = getHeight();
                float nx = Math.max(0, Math.min(w, e.getX(i) + dragDx));
                float ny = Math.max(0, Math.min(h, e.getY(i) + dragDy));
                if (dragButton != null) {
                    dragButton.cx = nx;
                    dragButton.cy = ny;
                    dragButton.customX = nx / w;
                    dragButton.customY = ny / h;
                } else if (dragStick) {
                    stickHomeX = stickX = knobX = nx;
                    stickHomeY = stickY = knobY = ny;
                    stickCustomX = nx / w;
                    stickCustomY = ny / h;
                }
                break;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL:
                if (action == MotionEvent.ACTION_CANCEL || id == dragPointer) {
                    dragPointer = -1;
                    dragButton = null;
                    dragStick = false;
                }
                break;
            default:
                break;
        }
    }

    // ---- touch ----
    @Override
    public boolean onTouchEvent(MotionEvent e) {
        int action = e.getActionMasked();
        int index = e.getActionIndex();
        int id = e.getPointerId(index);
        float x = e.getX(index), y = e.getY(index);
        if (panelOpen) {
            if (action == MotionEvent.ACTION_UP) {  // nothing in the panel follows a moving finger
                panelTap(x, y);
                invalidate();
            }
            return true;
        }
        if (editing) {
            editTouch(e, action, id, x, y);
            invalidate();
            return true;
        }
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                if (gearRect.contains(x, y)) {
                    gearPointer = id;
                    break;
                }
                if (!controlsHidden() && context() != MOVIE && modeRect.contains(x, y)) {
                    modePointer = id;
                    break;
                }
                Button hit = null;
                for (Button b : buttons) {
                    if (visible(b) && b.pointer < 0 && b.hit(x, y)) {
                        hit = b;
                        break;
                    }
                }
                if (hit != null) {
                    hit.fx = x;
                    hit.fy = y;
                    press(hit, id);
                } else if (context() == MOVIE) {
                    // a missed Skip: nothing
                } else if (gameMode && !controlsHidden() && stickPointer < 0 && (stickFixed
                        ? Math.hypot(x - stickHomeX, y - stickHomeY) < stickR * 1.8f
                        : x < getWidth() * 0.4f && y > getHeight() * 0.35f)) {
                    stickPointer = id;
                    if (!stickFixed) {  // a floating stick centres where the thumb lands
                        stickX = x;
                        stickY = y;
                    }
                    updateStick(x, y);
                } else if (lookPointer < 0) {
                    lookPointer = id;
                    lookX = x;
                    lookY = y;
                    if (!gameMode) {
                        mouseMoveTo(x, y);
                        mouseButton(MOUSE_LEFT, true, x, y);
                    }
                }
                break;
            }
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < e.getPointerCount(); i++) {
                    int pid = e.getPointerId(i);
                    float px = e.getX(i), py = e.getY(i);
                    Button held = pointerButton.get(pid);
                    if (held != null) {
                        held.fx = px;
                        held.fy = py;
                    } else if (pid == stickPointer) {
                        updateStick(px, py);
                    } else if (pid == lookPointer) {
                        float g = 1.5f * camGain;
                        if (gameMode) {
                            noteSource(false, (px - lookX) * g, (py - lookY) * g);
                            mouseMoveBy((px - lookX) * g, (py - lookY) * g * (invertY ? -1 : 1));
                        }
                        else mouseMoveTo(px, py);
                        lookX = px;
                        lookY = py;
                    }
                }
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                if (id == gearPointer) {
                    gearPointer = -1;
                    if (gearRect.contains(x, y)) {
                        releaseAll();
                        panelOpen = true;
                        panelOpenedAt = android.os.SystemClock.uptimeMillis();
                        buzz();
                    }
                } else if (id == modePointer) {
                    modePointer = -1;
                    if (modeRect.contains(x, y)) {
                        releaseAll();
                        gameMode = !gameMode;
                        buzz();
                    }
                } else if (pointerButton.containsKey(id)) {
                    release(pointerButton.get(id));
                } else if (id == stickPointer) {
                    releaseStick();
                } else if (id == lookPointer) {
                    lookPointer = -1;
                    if (!gameMode) mouseButton(MOUSE_LEFT, false, x, y);
                }
                break;
            case MotionEvent.ACTION_CANCEL:
                releaseAll();
                modePointer = gearPointer = -1;
                break;
            default:
                break;
        }
        // A redraw costs the UI and render threads milliseconds of CPU. A moving finger changes nothing visible but
        // the stick's knob: not for camera drags or a thumb's tremble.
        if (action != MotionEvent.ACTION_MOVE || Math.abs(knobX - drawnKnobX) >= 1 || Math.abs(knobY - drawnKnobY) >= 1) {
            invalidate();
        }
        return true;
    }

    /** GameActivity: a driver file was picked; it is used after a restart. */
    void driverChanged() {
        prefs.edit().putInt("gpu_driver", 1).apply();  // a picked file is the one to use
        restartNeeded = true;
        invalidate();
    }

    // ---- settings panel ----
    private void panelTap(float x, float y) {
        if (closeRect.contains(x, y) || !panel.contains(x, y)) {
            panelOpen = false;
            return;
        }
        if (restartNeeded && restartRect.contains(x, y)) {
            restartApp();
            return;
        }
        if (layoutRect.contains(x, y)) {
            startEditing();
            return;
        }
        if (logsRect.contains(x, y)) {
            LogSender.send(getContext());
            return;
        }
        if (supportRect.contains(x, y)) {
            SetupActivity.openSupport(getContext());
            return;
        }
        for (int t = 0; t < tabRects.length; t++) {
            if (tabRects[t] != null && tabRects[t].contains(x, y)) {
                panelTab = t;
                buzz();
                return;
            }
        }
        for (int i = 0; i < settings.length; i++) {
            int delta = leftArrows.get(i).contains(x, y) ? -1 : rightArrows.get(i).contains(x, y) ? 1 : 0;
            if (delta == 0) continue;
            Setting s = settings[i];
            // no driver file: either arrow loads one; Built-in: either arrow back to the user's; Own: left arrow to
            // Built-in (the file stays), right arrow loads another file
            if (i == GPU_DRIVER) {
                buzz();
                if (!(getContext() instanceof GameActivity)) return;
                GameActivity a = (GameActivity) getContext();
                boolean own = s.index == 1;  // set by the drawing code
                if (a.customDriver() == null || (own && delta > 0)) {
                    a.pickDriver();
                } else {
                    prefs.edit().putInt(s.key, own ? 0 : 1).apply();  // SetupActivity reads it at start
                    restartNeeded = true;
                }
                return;
            }
            s.index = (s.index + delta + s.values.length) % s.values.length;
            prefs.edit().putInt(s.key, s.index).apply();
            buzz();
            if (s.key.equals("fps_limit")) nativeSetFpsLimit(s.value());  // applies right away
            else if (s.engine) restartNeeded = true;
            if (s.engine) writeEngineSettings();
            applyUiSettings();
            return;
        }
    }

    /** Rewrites the engine keys in outlastre.ini (next to game/), keeping every other line. */
    private void writeEngineSettings() {
        File dir = getContext().getExternalFilesDir(null);
        if (dir == null) return;
        File ini = new File(dir, "outlastre.ini");
        StringBuilder out = new StringBuilder();
        try {
            if (ini.exists()) {
                for (String line : new String(Files.readAllBytes(ini.toPath()), StandardCharsets.UTF_8).split("\n")) {
                    String k = line.split("=", 2)[0].trim();
                    boolean ours = false;
                    for (Setting s : settings) ours |= s.engine && s.key.equals(k);
                    if (!ours && !line.trim().isEmpty()) out.append(line).append('\n');
                }
            }
            for (Setting s : settings) {
                if (s.engine) out.append(s.key).append(" = ").append(s.value()).append('\n');
            }
            try (FileWriter w = new FileWriter(ini)) {
                w.write(out.toString());
            }
        } catch (Exception ignored) {
            // settings stay in effect for the UI; the engine keeps its previous values
        }
    }

    private void restartApp() {
        Context ctx = getContext();
        Intent intent = new Intent(ctx, SetupActivity.class);  // it sets the game folder and driver env, then starts the game
        PendingIntent pi = PendingIntent.getActivity(ctx, 0, intent,
                PendingIntent.FLAG_CANCEL_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        AlarmManager am = (AlarmManager) ctx.getSystemService(Context.ALARM_SERVICE);
        if (am != null) am.set(AlarmManager.RTC, System.currentTimeMillis() + 400, pi);
        if (ctx instanceof Activity) ((Activity) ctx).finishAffinity();
        android.os.Process.killProcess(android.os.Process.myPid());  // exit(0) runs static destructors under live audio threads
    }

    // ---- drawing ----
    private int alpha(int color, float a) {
        return Color.argb(Math.round(Color.alpha(color) * a * opacity), Color.red(color), Color.green(color),
                Color.blue(color));
    }

    /** Bracket corners around a rectangle. */
    private void brackets(Canvas c, RectF r, float len, Paint p) {
        c.drawLine(r.left, r.top, r.left + len, r.top, p);
        c.drawLine(r.left, r.top, r.left, r.top + len, p);
        c.drawLine(r.right, r.top, r.right - len, r.top, p);
        c.drawLine(r.right, r.top, r.right, r.top + len, p);
        c.drawLine(r.left, r.bottom, r.left + len, r.bottom, p);
        c.drawLine(r.left, r.bottom, r.left, r.bottom - len, p);
        c.drawLine(r.right, r.bottom, r.right - len, r.bottom, p);
        c.drawLine(r.right, r.bottom, r.right, r.bottom - len, p);
    }

    private void drawButton(Canvas c, Button b) {
        final boolean down = b.pointer >= 0 || (crouchOn && "crouch".equals(b.icon));
        Bitmap bmp = cached(b.label + (down ? ":1:" : ":0:") + b.r, b.r + 12 * density,
                (cc, x, y) -> paintButton(cc, b, x, y, down));
        blitCentered(c, bmp, b.cx, b.cy);
    }

    private void paintButton(Canvas c, Button b, float bx, float by, boolean down) {
        // Minimal, like the game's own HUD: no frame or fill, just the icon in translucent white with a soft shadow
        // (readable on dark and bright scenes); pressed = fully opaque.
        final int ink = down ? 0xffffffff : 0xbfffffff;
        final float shadow = 3 * density;
        edge.setShadowLayer(shadow, 0, density, 0xd0000000);
        fill.setShadowLayer(shadow, 0, density, 0xd0000000);
        text.setShadowLayer(shadow, 0, density, 0xd0000000);
        if ("cam".equals(b.icon)) {  // the REC light, the only colour
            fill.setStyle(Paint.Style.FILL);
            fill.setColor(down ? REC : alpha(REC, 0.85f));
            c.drawCircle(bx + b.r * 0.55f, by - b.r * 0.45f, 3.5f * density, fill);
        }
        if ("txt".equals(b.icon)) {  // a word instead of a picture
            float old = text.getTextSize();
            int oldColor = text.getColor();
            Paint.Align oldAlign = text.getTextAlign();
            text.setTextAlign(Paint.Align.CENTER);
            text.setTextSize(b.r * 0.46f);
            text.setColor(ink);
            c.drawText(tr(b.label), bx, by + b.r * 0.16f, text);
            text.setTextSize(old);
            text.setColor(oldColor);
            text.setTextAlign(oldAlign);
        } else {
            drawIcon(c, b.icon, bx, by, b.r * 0.6f, ink);
            if (showLabels) {  // the button's name under it, for players who don't know the icons yet (issue #20)
                float old = text.getTextSize();
                int oldColor = text.getColor();
                Paint.Align oldAlign = text.getTextAlign();
                text.setTextAlign(Paint.Align.CENTER);
                text.setTextSize(Math.max(8 * density, b.r * 0.34f));
                text.setColor(alpha(CREAM, 0.9f));
                text.setShadowLayer(2 * density, 0, 0, 0xff000000);
                c.drawText(tr(b.label), bx, by + b.r + text.getTextSize(), text);
                text.clearShadowLayer();
                text.setTextSize(old);
                text.setColor(oldColor);
                text.setTextAlign(oldAlign);
            }
        }
        edge.clearShadowLayer();
        fill.clearShadowLayer();
        text.clearShadowLayer();
    }

    private final Path ip = new Path();
    private final RectF ir = new RectF();

    // Line icons in a box of +-s around (x, y).
    private void drawIcon(Canvas c, String icon, float x, float y, float s, int color) {
        Paint p = edge;
        p.setColor(alpha(color, 1f));
        p.setStrokeWidth(Math.max(1.5f * density, s * 0.16f));
        p.setStrokeCap(Paint.Cap.ROUND);
        p.setStrokeJoin(Paint.Join.ROUND);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(alpha(color, 1f));
        ip.reset();
        switch (icon) {
            case "pause":
                c.drawRect(x - s * 0.6f, y - s * 0.7f, x - s * 0.2f, y + s * 0.7f, fill);
                c.drawRect(x + s * 0.2f, y - s * 0.7f, x + s * 0.6f, y + s * 0.7f, fill);
                break;
            case "ok":
                ip.moveTo(x - s * 0.7f, y);
                ip.lineTo(x - s * 0.2f, y + s * 0.55f);
                ip.lineTo(x + s * 0.75f, y - s * 0.6f);
                c.drawPath(ip, p);
                break;
            case "crouch":
            case "jump": {
                float d = icon.equals("jump") ? -1 : 1;  // arrow up for jump, down for crouch
                ip.moveTo(x - s * 0.6f, y - d * s * 0.05f);
                ip.lineTo(x, y + d * s * 0.6f);
                ip.lineTo(x + s * 0.6f, y - d * s * 0.05f);
                c.drawPath(ip, p);
                c.drawLine(x, y + d * s * 0.6f, x, y - d * s * 0.6f, p);
                c.drawLine(x - s * 0.7f, y - d * s * 0.85f, x + s * 0.7f, y - d * s * 0.85f, p);
                break;
            }
            case "run":
                for (int i = 0; i < 2; i++) {
                    float o = (i - 0.5f) * s * 0.7f;
                    ip.moveTo(x + o - s * 0.3f, y - s * 0.6f);
                    ip.lineTo(x + o + s * 0.3f, y);
                    ip.lineTo(x + o - s * 0.3f, y + s * 0.6f);
                }
                c.drawPath(ip, p);
                break;
            case "cam":  // a camcorder: body, lens, viewfinder
                ir.set(x - s * 0.95f, y - s * 0.55f, x + s * 0.35f, y + s * 0.6f);
                c.drawRoundRect(ir, s * 0.15f, s * 0.15f, p);
                ip.moveTo(x + s * 0.35f, y - s * 0.15f);
                ip.lineTo(x + s * 0.95f, y - s * 0.45f);
                ip.lineTo(x + s * 0.95f, y + s * 0.45f);
                ip.lineTo(x + s * 0.35f, y + s * 0.15f);
                c.drawPath(ip, p);
                c.drawCircle(x - s * 0.5f, y - s * 0.95f, s * 0.2f, p);
                break;
            case "eye":  // night vision
                ir.set(x - s, y - s * 0.55f, x + s, y + s * 0.55f);
                c.drawArc(ir, 180, 180, false, p);
                c.drawArc(ir, 0, 180, false, p);
                c.drawCircle(x, y, s * 0.28f, fill);
                break;
            case "plus":
                c.drawLine(x, y - s * 0.7f, x, y + s * 0.7f, p);
                c.drawLine(x - s * 0.7f, y, x + s * 0.7f, y, p);
                break;
            case "minus":
                c.drawLine(x - s * 0.7f, y, x + s * 0.7f, y, p);
                break;
            case "hand":
                ir.set(x - s * 0.6f, y - s * 0.1f, x + s * 0.55f, y + s * 0.9f);
                c.drawRoundRect(ir, s * 0.3f, s * 0.3f, p);
                for (int i = 0; i < 4; i++) {
                    float fx = x - s * 0.45f + i * s * 0.3f;
                    c.drawLine(fx, y - s * 0.1f, fx, y - s * (i == 0 || i == 3 ? 0.6f : 0.9f), p);
                }
                break;
            case "reload": {
                ir.set(x - s * 0.7f, y - s * 0.7f, x + s * 0.7f, y + s * 0.7f);
                ip.addArc(ir, -60, 290);
                c.drawPath(ip, p);
                ip.reset();
                float ax = x + s * 0.35f, ay = y - s * 0.6f;
                ip.moveTo(ax + s * 0.45f, ay - s * 0.25f);
                ip.lineTo(ax, ay);
                ip.lineTo(ax + s * 0.3f, ay + s * 0.42f);
                c.drawPath(ip, p);
                break;
            }
            case "up": case "down": case "left": case "right": {  // a chevron pointing that way
                float dx = icon.equals("left") ? -1 : icon.equals("right") ? 1 : 0, dy = icon.equals("up") ? -1 : icon.equals("down") ? 1 : 0;
                float tx = x + dx * s * 0.45f, ty = y + dy * s * 0.45f;
                c.drawLine(tx, ty, tx - dx * s * 0.6f - dy * s * 0.6f, ty - dy * s * 0.6f - dx * s * 0.6f, p);
                c.drawLine(tx, ty, tx - dx * s * 0.6f + dy * s * 0.6f, ty - dy * s * 0.6f + dx * s * 0.6f, p);
                break;
            }
            default:
                break;
        }
        p.setStrokeCap(Paint.Cap.BUTT);
        p.setStrokeJoin(Paint.Join.MITER);
    }

    private void drawStick(Canvas c) {
        drawnKnobX = knobX;
        drawnKnobY = knobY;
        blitCentered(c, cached("stick:" + stickR, stickR + 12 * density, this::paintStickBase), stickX, stickY);
        final boolean held = stickPointer >= 0;
        blitCentered(c, cached("knob:" + held + stickR, stickR * 0.5f + 4 * density,
                (cc, x, y) -> paintKnob(cc, x, y, held)), knobX, knobY);
    }

    private void paintKnob(Canvas c, float x, float y, boolean held) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(held ? 0xa0d4202a : 0x73000000);
        c.drawCircle(x, y, stickR * 0.4f, fill);
        edge.setStrokeWidth(2 * density);
        edge.setColor(held ? REC : CREAM);
        c.drawCircle(x, y, stickR * 0.4f, edge);
    }

    private void paintStickBase(Canvas c, float stickX, float stickY) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(0x73000000);
        c.drawCircle(stickX, stickY, stickR, fill);
        edge.setStrokeWidth(1.5f * density);
        edge.setColor(CREAM);
        c.drawCircle(stickX, stickY, stickR, edge);
        // crosshair centre, with a gap so the knob sits on it cleanly
        float g = 4 * density, l = 12 * density;
        edge.setStrokeWidth(1.2f * density);
        edge.setColor(0xaae8e4da);
        c.drawLine(stickX - l, stickY, stickX - g, stickY, edge);
        c.drawLine(stickX + g, stickY, stickX + l, stickY, edge);
        c.drawLine(stickX, stickY - l, stickX, stickY - g, edge);
        c.drawLine(stickX, stickY + g, stickX, stickY + l, edge);
    }

    private void drawPill(Canvas c, RectF r, String label, boolean active) {
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(0x8c000000);
        c.drawRoundRect(r, 3 * density, 3 * density, fill);
        edge.setStrokeWidth(2 * density);
        edge.setColor(CREAM);
        brackets(c, r, 8 * density, edge);
        if (active) {  // REC lamp while playing
            fill.setColor(REC);
            c.drawCircle(r.left + 16 * density, r.centerY(), 4 * density, fill);
        }
        text.setTextSize(13 * density);
        text.setColor(CREAM);
        c.drawText(label, r.centerX() + (active ? 8 : 0) * density, r.centerY() + 4.5f * density, text);
    }

    private void drawGear(Canvas c) {
        // same look as the buttons: translucent white, soft shadow, six rounded teeth
        float cx = gearRect.centerX(), cy = gearRect.centerY(), r = gearRect.width() * 0.26f;
        edge.setShadowLayer(3 * density, 0, density, 0xd0000000);
        edge.setColor(0xbfffffff);
        edge.setStrokeCap(Paint.Cap.ROUND);
        edge.setStrokeWidth(3.2f * density);
        for (int i = 0; i < 6; i++) {
            double a = Math.PI / 3 * i + Math.PI / 6;
            c.drawLine(cx + (float) Math.cos(a) * r * 1.15f, cy + (float) Math.sin(a) * r * 1.15f,
                    cx + (float) Math.cos(a) * r * 1.45f, cy + (float) Math.sin(a) * r * 1.45f, edge);
        }
        edge.setStrokeWidth(2.4f * density);
        c.drawCircle(cx, cy, r, edge);
        c.drawCircle(cx, cy, r * 0.38f, edge);
        edge.clearShadowLayer();
    }

    private void drawPerf(Canvas c) {
        float fps, ms;
        int mem;
        try {
            fps = nativeFps();
            ms = nativeFrameMs();
            mem = nativeMemoryMiB();
        } catch (UnsatisfiedLinkError e) {
            return;
        }
        String line = String.format("%.0f FPS  %.1f MS  %d MB", fps, ms, mem);
        text.setTextSize(13 * density);
        text.setTextAlign(Paint.Align.LEFT);
        text.setColor(fps >= 50 ? 0xff7dff7a : fps >= 28 ? 0xffffd060 : 0xffff5a4a);
        c.drawText(line, 16 * density, 74 * density, text);
        text.setTextAlign(Paint.Align.CENTER);
    }

    private void drawPanel(Canvas c) {
        // Outlast's camcorder viewfinder: dark veil, scan lines, cream bracket corners, a blinking REC light, a
        // timecode and the battery, in the HUD's cream on black.
        c.drawColor(0xcc000000);
        fill.setStyle(Paint.Style.FILL);
        fill.setColor(0xe6050505);
        c.drawRect(panel, fill);
        fill.setColor(0x0effffff);
        for (float y = panel.top; y < panel.bottom; y += 3 * density) c.drawRect(panel.left, y, panel.right, y + density, fill);
        edge.setStyle(Paint.Style.STROKE);
        edge.setStrokeWidth(2 * density);
        edge.setColor(CREAM);
        brackets(c, new RectF(panel.left + 8 * density, panel.top + 8 * density, panel.right - 8 * density,
                panel.bottom - 8 * density), 22 * density, edge);
        final long now = android.os.SystemClock.uptimeMillis();
        if ((now / 600) % 2 == 0) {
            fill.setColor(REC);
            c.drawCircle(panel.left + 30 * density, panel.bottom - 26 * density, 5 * density, fill);
        }
        text.setTextAlign(Paint.Align.LEFT);
        text.setTextSize(12 * density);
        text.setColor(CREAM);
        c.drawText("REC", panel.left + 40 * density, panel.bottom - 22 * density, text);
        long secs = (now - panelOpenedAt) / 1000;
        text.setTextAlign(Paint.Align.RIGHT);
        c.drawText(String.format(java.util.Locale.ROOT, "%02d:%02d:%02d", secs / 3600, secs / 60 % 60, secs % 60),
                panel.right - 64 * density, panel.bottom - 22 * density, text);
        // battery: outline, tip and four cells
        float batX = panel.right - 56 * density, batY = panel.bottom - 32 * density, batW = 26 * density, batH = 12 * density;
        edge.setStrokeWidth(1.5f * density);
        c.drawRect(batX, batY, batX + batW, batY + batH, edge);
        fill.setColor(CREAM);
        c.drawRect(batX + batW, batY + batH * 0.3f, batX + batW + 3 * density, batY + batH * 0.7f, fill);
        for (int i = 0; i < 4; i++)
            c.drawRect(batX + 2 * density + i * 6 * density, batY + 2 * density, batX + 6.5f * density + i * 6 * density,
                    batY + batH - 2 * density, fill);
        postInvalidateDelayed(600);  // the REC light and the timecode tick
        text.setTextAlign(Paint.Align.CENTER);
        float pad = 22 * density;
        text.setTextSize(20 * density);
        text.setColor(CREAM);
        c.drawText(tr("НАСТРОЙКИ"), panel.centerX(), panel.top + 36 * density, text);
        // Credit, in the corners beside the title.
        text.setTextSize(11 * density);
        text.setColor(alpha(CREAM, 0.6f));
        text.setTextAlign(Paint.Align.LEFT);
        c.drawText(SetupActivity.CREDIT, panel.left + pad, panel.top + 34 * density, text);
        text.setTextAlign(Paint.Align.RIGHT);
        text.setColor(alpha(CREAM, 0.8f));
        String support = tr("Telegram-канал");
        c.drawText(support, panel.right - pad, panel.top + 34 * density, text);
        float sw = text.measureText(support);
        supportRect.set(panel.right - pad - sw - 8 * density, panel.top + 14 * density, panel.right - pad + 8 * density,
                panel.top + 44 * density);
        String logs = tr("Отправить логи");
        float lx = panel.right - pad - sw - 28 * density;
        c.drawText(logs, lx, panel.top + 34 * density, text);
        logsRect.set(lx - text.measureText(logs) - 8 * density, panel.top + 14 * density, lx + 8 * density,
                panel.top + 44 * density);
        // tabs
        text.setTextAlign(Paint.Align.CENTER);
        text.setTextSize(14 * density);
        float tabTop = panel.top + 50 * density, tabH = 32 * density;
        float tabW = (panel.width() - pad * 2) / TABS.length;
        for (int t = 0; t < TABS.length; t++) {
            RectF r = new RectF(panel.left + pad + t * tabW, tabTop, panel.left + pad + (t + 1) * tabW, tabTop + tabH);
            tabRects[t] = r;
            boolean on = t == panelTab;
            text.setColor(on ? CREAM : alpha(CREAM, 0.5f));
            c.drawText(tr(TAB_NAMES[t]), r.centerX(), r.centerY() + 5 * density, text);
            edge.setStrokeWidth((on ? 2f : 0.6f) * density);
            edge.setColor(on ? CREAM : alpha(CREAM, 0.2f));
            c.drawLine(r.left + 4 * density, r.bottom, r.right - 4 * density, r.bottom, edge);
        }
        // the tab's settings in two columns
        int[] shown = TABS[panelTab];
        int rows = Math.max(2, (shown.length + 1) / 2);
        float top = tabTop + tabH + 8 * density;
        float rowH = Math.min(52 * density, (panel.bottom - 70 * density - top) / rows);
        float colW = (panel.width() - pad * 3) / 2;
        leftArrows.clear();
        rightArrows.clear();
        for (int i = 0; i < settings.length; i++) {
            leftArrows.add(new RectF());
            rightArrows.add(new RectF());
        }
        java.io.File driver = getContext() instanceof GameActivity ? ((GameActivity) getContext()).customDriver() : null;
        settings[GPU_DRIVER].index = driver == null || prefs.getInt("gpu_driver", 1) == 0 ? 0 : 1;
        text.setTextSize(Math.min(16 * density, rowH * 0.42f));
        for (int k = 0; k < shown.length; k++) {
            int i = shown[k];
            Setting s = settings[i];
            float colLeft = panel.left + pad + (k / rows) * (colW + pad), colRight = colLeft + colW;
            float y = top + rowH * (k % rows) + rowH / 2;
            text.setTextAlign(Paint.Align.LEFT);
            text.setColor(0xfff0e4c8);
            c.drawText(tr(s.label) + (s.engine && !s.key.equals("fps_limit") ? " *" : ""), colLeft, y + 5 * density,
                    text);
            float vx = colRight - 62 * density;
            RectF l = new RectF(vx - 64 * density, y - rowH / 2, vx - 32 * density, y + rowH / 2);
            RectF r = new RectF(vx + 32 * density, y - rowH / 2, vx + 64 * density, y + rowH / 2);
            leftArrows.set(i, l);
            rightArrows.set(i, r);
            text.setTextAlign(Paint.Align.CENTER);
            text.setColor(CREAM);
            c.drawText("‹", l.centerX(), y + 6 * density, text);
            c.drawText("›", r.centerX(), y + 6 * density, text);
            text.setColor(CREAM);
            String shownValue = tr(s.names[s.index]);
            float size = text.getTextSize(), room = 60 * density;  // between the arrows
            float w = text.measureText(shownValue);
            if (w > room) text.setTextSize(size * room / w);
            c.drawText(shownValue, vx, y + 5 * density, text);
            text.setTextSize(size);
            edge.setStrokeWidth(0.6f * density);
            edge.setColor(0x40e8e4da);
            c.drawLine(colLeft, y + rowH / 2, colRight, y + rowH / 2, edge);
        }
        if (panelTab == 3) {  // what the system rows do
            text.setTextAlign(Paint.Align.LEFT);
            text.setTextSize(12 * density);
            text.setColor(0xffa09880);
            float hy = top + rowH * rows + 18 * density;
            c.drawText(tr("Свой драйвер: файл .so или .zip (PanVK для Mali, Turnip для Adreno)"), panel.left + pad, hy, text);
            c.drawText(tr("Рендер «Для старых GPU»: если игра не запускается или картинка с мусором; Авто выбирает сам"),
                    panel.left + pad, hy + 18 * density, text);
        }
        text.setTextAlign(Paint.Align.CENTER);
        float by = panel.bottom - 36 * density, pillW = 150 * density, gap = 12 * density;
        float cx = panel.centerX();
        layoutRect.set(cx - pillW * 1.5f - gap, by - 18 * density, cx - pillW * 0.5f - gap, by + 18 * density);
        drawPill(c, layoutRect, tr("РАСКЛАДКА"), false);
        closeRect.set(cx + pillW * 0.5f + gap, by - 18 * density, cx + pillW * 1.5f + gap, by + 18 * density);
        drawPill(c, closeRect, tr("ЗАКРЫТЬ"), false);
        restartRect.set(cx - pillW * 0.5f, by - 18 * density, cx + pillW * 0.5f, by + 18 * density);
        if (restartNeeded) {
            drawPill(c, restartRect, tr("ПЕРЕЗАПУСК"), true);
        } else {
            text.setTextSize(11 * density);
            text.setColor(0xffa09880);
            c.drawText(tr("* после перезапуска"), restartRect.centerX(), by + 4 * density, text);
        }
    }

    private void drawEditor(Canvas c) {
        c.drawColor(0x66000000);
        drawStick(c);
        for (Button b : buttons) {
            if (visible(b)) drawButton(c, b);
        }
        float cx = getWidth() * 0.38f, top = 16 * density;  // left of centre: clear of the buttons on the top right
        text.setTextSize(15 * density);
        text.setColor(CREAM);
        c.drawText(tr("Перетаскивайте кнопки и стик, нажмите на кнопку, чтобы изменить её размер"), cx, top + 70 * density, text);
        resetRect.set(cx - 162 * density, top, cx - 12 * density, top + 38 * density);
        doneRect.set(cx + 12 * density, top, cx + 162 * density, top + 38 * density);
        drawPill(c, resetRect, tr("СБРОС"), false);
        drawPill(c, doneRect, tr("ГОТОВО"), true);
        if (selected != null || selectedStick) {
            float sx = selected != null ? selected.cx : stickHomeX, sy = selected != null ? selected.cy : stickHomeY;
            float sr = selected != null ? selected.r : stickR;
            edge.setStrokeWidth(2.5f * density);
            edge.setColor(0xffffffff);
            c.drawCircle(sx, sy, sr + 6 * density, edge);
            float y = top + 96 * density, size = selected != null ? selected.size : stickSize;
            smallerRect.set(cx - 150 * density, y, cx - 60 * density, y + 38 * density);
            biggerRect.set(cx + 60 * density, y, cx + 150 * density, y + 38 * density);
            drawPill(c, smallerRect, "\u2212", false);
            drawPill(c, biggerRect, "+", false);
            text.setTextSize(15 * density);
            text.setColor(CREAM);
            c.drawText((selected != null ? tr(selected.label) : tr("СТИК")) + "  " + Math.round(size * 100) + "%", cx,
                    y + 25 * density, text);
        } else {
            smallerRect.setEmpty();
            biggerRect.setEmpty();
        }
    }

    // Screenshot of this layer for testing (the game's own shot_now trigger only has the game frame): a file named
    // ui_shot_now in the app's files folder makes the controls draw themselves into ui_shot.png there.
    private final Runnable uiShotPoll = new Runnable() {
        @Override public void run() {
            File dir = getContext().getExternalFilesDir(null);
            File trigger = dir == null ? null : new File(dir, "ui_shot_now");
            if (trigger != null && trigger.delete() && getWidth() > 0) {
                Bitmap bmp = Bitmap.createBitmap(getWidth(), getHeight(), Bitmap.Config.ARGB_8888);
                draw(new Canvas(bmp));
                try (java.io.FileOutputStream out = new java.io.FileOutputStream(new File(dir, "ui_shot.png"))) {
                    bmp.compress(Bitmap.CompressFormat.PNG, 100, out);
                } catch (java.io.IOException ignored) {
                    // a test aid only
                }
                bmp.recycle();
            }
            postDelayed(this, 1000);
        }
    };

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        postDelayed(uiShotPoll, 1000);
    }

    @Override
    protected void onDetachedFromWindow() {
        removeCallbacks(uiShotPoll);
        super.onDetachedFromWindow();
    }

    @Override
    protected void onDraw(Canvas canvas) {
        if (editing) {
            drawEditor(canvas);
            return;
        }
        boolean shown = !controlsHidden() && context() != MOVIE;
        if (shown) drawPill(canvas, modeRect, tr(gameMode ? "ИГРА" : "МЕНЮ"), gameMode);
        drawGear(canvas);
        if (showFps) drawPerf(canvas);
        if (gameMode && shown) drawStick(canvas);
        for (Button b : buttons) {
            if (visible(b)) drawButton(canvas, b);
        }
        if (panelOpen) drawPanel(canvas);
    }
}
