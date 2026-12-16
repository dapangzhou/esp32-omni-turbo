import android.accessibilityservice.AccessibilityServiceInfo;
import android.app.UiAutomation;
import android.content.ClipData;
import android.graphics.Bitmap;
import android.graphics.Point;
import android.graphics.Rect;
import android.hardware.input.InputManager;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityWindowInfo;

import java.io.BufferedInputStream;
import java.io.BufferedOutputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * PhoneTurboServer — L5 手机端常驻极速操控内核（运行于 app_process，shell 权限，零 APK 安装）。
 *
 * <p>协议：仅监听 Linux 抽象命名空间套接字 {@code localabstract:phone_turbo}（由主机端 {@code adb forward} 转发），
 * 不绑定任何局域网端口。支持单连接多请求复用（keep-alive）：
 * <ul>
 *   <li>请求行：{@code CMD arg1 arg2 ...\n}（UTF-8，字段用 TAB 分隔避免空格转义问题）</li>
 *   <li>响应帧：4 字节大端状态/类型标识（{@code JSON} 或 {@code JPEG}）+ 4 字节大端负载长度 + 负载字节</li>
 * </ul>
 */
public class PhoneTurboServer {
    public static final String VERSION = "2.1.0-L5";
    public static final String SOCKET_NAME = "phone_turbo";

    private static final int INJECT_MODE_ASYNC = 0;
    private static final int INJECT_MODE_WAIT_FOR_FINISH = 2;

    private final long startTimeMs = System.currentTimeMillis();
    private final Object uiLock = new Object();

    private HandlerThread uiThread;
    private UiAutomation uiAutomation;
    private Method getRootPrefetchMethod;
    private int prefetchFlags = 0;

    private Object inputManager;
    private Method injectMethod;

    private Object windowManager;
    private Method getBaseDisplaySizeMethod;
    private Method getInitialDisplaySizeMethod;

    private Object powerManager;
    private Method isInteractiveMethod;

    private Object clipboardManager;
    private Method setPrimaryClipMethod;

    private int cachedWidth = 1216;
    private int cachedHeight = 2640;
    private volatile long lastDisplayRefreshMs = 0L;
    private final ThreadLocal<ByteArrayOutputStream> shotBuf = ThreadLocal.withInitial(() -> new ByteArrayOutputStream(131072));

    public static void main(String[] args) {
        try {
            Looper.prepareMainLooper();
            String sockName = (args != null && args.length > 0 && !args[0].isEmpty()) ? args[0] : SOCKET_NAME;
            PhoneTurboServer server = new PhoneTurboServer();
            server.init();
            server.serve(sockName);
        } catch (Throwable t) {
            t.printStackTrace(System.err);
            System.exit(1);
        }
    }

    private void init() throws Exception {
        // 1. 初始化输入注入（优先 Android 14+ InputManagerGlobal，兼容旧版 InputManager）
        try {
            Class<?> img = Class.forName("android.hardware.input.InputManagerGlobal");
            inputManager = img.getMethod("getInstance").invoke(null);
            injectMethod = img.getMethod("injectInputEvent", InputEvent.class, int.class);
        } catch (Throwable e) {
            inputManager = InputManager.class.getMethod("getInstance").invoke(null);
            injectMethod = InputManager.class.getMethod("injectInputEvent", InputEvent.class, int.class);
        }

        // 2. 初始化系统服务（屏幕尺寸 / 亮屏状态 / 剪贴板）
        try {
            Class<?> sm = Class.forName("android.os.ServiceManager");
            Method getSvc = sm.getMethod("getService", String.class);

            IBinder wmBinder = (IBinder) getSvc.invoke(null, "window");
            if (wmBinder != null) {
                Class<?> stub = Class.forName("android.view.IWindowManager$Stub");
                windowManager = stub.getMethod("asInterface", IBinder.class).invoke(null, wmBinder);
                try {
                    getBaseDisplaySizeMethod = windowManager.getClass().getMethod("getBaseDisplaySize", int.class, Point.class);
                } catch (Throwable ignore) {}
                try {
                    getInitialDisplaySizeMethod = windowManager.getClass().getMethod("getInitialDisplaySize", int.class, Point.class);
                } catch (Throwable ignore) {}
                refreshDisplaySize();
            }

            IBinder pmBinder = (IBinder) getSvc.invoke(null, "power");
            if (pmBinder != null) {
                Class<?> stub = Class.forName("android.os.IPowerManager$Stub");
                powerManager = stub.getMethod("asInterface", IBinder.class).invoke(null, pmBinder);
                try {
                    isInteractiveMethod = powerManager.getClass().getMethod("isInteractive");
                } catch (Throwable ignore) {}
            }

            IBinder cbBinder = (IBinder) getSvc.invoke(null, "clipboard");
            if (cbBinder != null) {
                Class<?> stub = Class.forName("android.content.IClipboard$Stub");
                clipboardManager = stub.getMethod("asInterface", IBinder.class).invoke(null, cbBinder);
                for (Method m : clipboardManager.getClass().getMethods()) {
                    if ("setPrimaryClip".equals(m.getName())) {
                        setPrimaryClipMethod = m;
                        break;
                    }
                }
            }
        } catch (Throwable e) {
            System.err.println("[WARN] init system services partial: " + e);
        }

        // 3. 初始化常驻 UiAutomation
        initUiAutomation();
    }

    private void initUiAutomation() throws Exception {
        uiThread = new HandlerThread("phone-turbo-ui");
        uiThread.start();
        Object conn = Class.forName("android.app.UiAutomationConnection").getDeclaredConstructor().newInstance();
        UiAutomation ui = null;
        for (Constructor<?> c : UiAutomation.class.getDeclaredConstructors()) {
            Class<?>[] pt = c.getParameterTypes();
            if (pt.length == 2 && pt[0] == Looper.class) {
                c.setAccessible(true);
                ui = (UiAutomation) c.newInstance(uiThread.getLooper(), conn);
                break;
            }
        }
        if (ui == null) {
            throw new IllegalStateException("无法反射构造 UiAutomation");
        }
        try {
            UiAutomation.class.getMethod("connect", int.class).invoke(ui, 0);
        } catch (Throwable e) {
            UiAutomation.class.getMethod("connect").invoke(ui);
        }
        AccessibilityServiceInfo info = ui.getServiceInfo();
        if (info != null) {
            info.flags = AccessibilityServiceInfo.FLAG_RETRIEVE_INTERACTIVE_WINDOWS
                    | AccessibilityServiceInfo.FLAG_REPORT_VIEW_IDS;
            ui.setServiceInfo(info);
        }
        try {
            getRootPrefetchMethod = UiAutomation.class.getMethod("getRootInActiveWindow", int.class);
            prefetchFlags = AccessibilityNodeInfo.FLAG_PREFETCH_DESCENDANTS_HYBRID;
        } catch (Throwable ignore) {
            getRootPrefetchMethod = null;
            prefetchFlags = 0;
        }
        uiAutomation = ui;
        // 首次连接给系统 60ms 完成 AccessibilityInteractionClient 注册
        Thread.sleep(60);
    }

    private void refreshDisplaySize() {
        if (windowManager == null) return;
        Point p = new Point();
        try {
            if (getBaseDisplaySizeMethod != null) {
                getBaseDisplaySizeMethod.invoke(windowManager, 0, p);
            } else if (getInitialDisplaySizeMethod != null) {
                getInitialDisplaySizeMethod.invoke(windowManager, 0, p);
            }
            if (p.x > 0 && p.y > 0) {
                cachedWidth = p.x;
                cachedHeight = p.y;
            }
        } catch (Throwable ignore) {}
    }

    private void ensureDisplaySizeFresh() {
        long nowMs = SystemClock.uptimeMillis();
        if (cachedWidth <= 0 || cachedHeight <= 0 || nowMs - lastDisplayRefreshMs > 5000L) {
            refreshDisplaySize();
            lastDisplayRefreshMs = nowMs;
        }
    }

    // 原生旋转（横屏/竖屏）下 getBaseDisplaySize 可能仍返回竖屏物理尺寸，允许交换后的横屏坐标范围。
    private boolean inDisplayBounds(float x, float y) {
        if (x < 0 || y < 0) return false;
        boolean portrait = x < cachedWidth && y < cachedHeight;
        boolean landscape = x < cachedHeight && y < cachedWidth;
        return portrait || landscape;
    }

    private boolean isScreenInteractive() {
        if (powerManager != null && isInteractiveMethod != null) {
            try {
                return Boolean.TRUE.equals(isInteractiveMethod.invoke(powerManager));
            } catch (Throwable ignore) {}
        }
        return true;
    }

    private void serve(String sockName) throws IOException {
        LocalServerSocket server = new LocalServerSocket(sockName);
        ExecutorService pool = Executors.newCachedThreadPool();
        System.out.println("PHONE_TURBO_READY version=" + VERSION + " socket=" + sockName
                + " size=" + cachedWidth + "x" + cachedHeight);
        System.out.flush();

        while (true) {
            final LocalSocket client = server.accept();
            pool.execute(() -> handleClient(client));
        }
    }

    private void handleClient(LocalSocket client) {
        try (LocalSocket sock = client;
             BufferedInputStream in = new BufferedInputStream(sock.getInputStream(), 8192);
             DataOutputStream out = new DataOutputStream(new BufferedOutputStream(sock.getOutputStream(), 65536))) {
            while (true) {
                String line = readLineUtf8(in);
                if (line == null) break;
                line = line.trim();
                if (line.isEmpty()) continue;

                String[] parts = line.split("\t", -1);
                String cmd = parts[0].toUpperCase();
                long t0 = System.nanoTime();
                try {
                    if ("SHOT".equals(cmd)) {
                        int maxSize = parts.length > 1 ? parseInt(parts[1], 960) : 960;
                        int quality = parts.length > 2 ? parseInt(parts[2], 72) : 72;
                        byte[] jpg = takeScreenshotJpeg(maxSize, quality);
                        writeFrame(out, "JPEG", jpg);
                    } else if ("QUIT".equals(cmd)) {
                        writeJson(out, "{\"ok\":true,\"msg\":\"shutting_down\"}");
                        out.flush();
                        System.exit(0);
                    } else {
                        String json = dispatchJson(cmd, parts, t0);
                        writeJson(out, json);
                    }
                } catch (Throwable e) {
                    String msg = e.getClass().getSimpleName() + ": " + (e.getMessage() == null ? "" : e.getMessage());
                    writeJson(out, "{\"ok\":false,\"error\":" + jsonStr(msg) + "}");
                }
                out.flush();
            }
        } catch (IOException ignore) {
            // 客户端正常断开连接
        }
    }

    private String dispatchJson(String cmd, String[] parts, long t0) throws Exception {
        switch (cmd) {
            case "PING":
                return "{\"ok\":true,\"version\":" + jsonStr(VERSION)
                        + ",\"uptime_ms\":" + (System.currentTimeMillis() - startTimeMs) + "}";

            case "INFO": {
                long nowMs = SystemClock.uptimeMillis();
                if (cachedWidth <= 0 || cachedHeight <= 0 || nowMs - lastDisplayRefreshMs > 10000L) {
                    refreshDisplaySize();
                    lastDisplayRefreshMs = nowMs;
                }
                boolean awake = isScreenInteractive();
                String pkg = getCurrentPackage();
                return "{\"ok\":true,\"version\":" + jsonStr(VERSION)
                        + ",\"width\":" + cachedWidth
                        + ",\"height\":" + cachedHeight
                        + ",\"awake\":" + awake
                        + ",\"package\":" + jsonStr(pkg)
                        + ",\"uptime_ms\":" + (System.currentTimeMillis() - startTimeMs)
                        + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
            }

            case "TAP": {
                float x = Float.parseFloat(parts[1]);
                float y = Float.parseFloat(parts[2]);
                int holdMs = parts.length > 3 ? parseInt(parts[3], 8) : 8;
                int count = parts.length > 4 ? Math.max(1, Math.min(5, parseInt(parts[4], 1))) : 1;
                ensureDisplaySizeFresh();
                if (!inDisplayBounds(x, y)) {
                    return "{\"ok\":false,\"error\":" + jsonStr("坐标越界: (" + Math.round(x) + "," + Math.round(y)
                            + ") 超出屏幕 " + cachedWidth + "x" + cachedHeight) + "}";
                }
                for (int i = 0; i < count; i++) {
                    injectTap(x, y, holdMs);
                    if (i + 1 < count) SystemClock.sleep(80);
                }
                return "{\"ok\":true,\"engine\":\"daemon\",\"x\":" + Math.round(x)
                        + ",\"y\":" + Math.round(y)
                        + ",\"count\":" + count
                        + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
            }

            case "SWIPE": {
                float x1 = Float.parseFloat(parts[1]);
                float y1 = Float.parseFloat(parts[2]);
                float x2 = Float.parseFloat(parts[3]);
                float y2 = Float.parseFloat(parts[4]);
                int durMs = parts.length > 5 ? parseInt(parts[5], 180) : 180;
                boolean natural = parts.length <= 6 || !"0".equals(parts[6]);
                ensureDisplaySizeFresh();
                if (!inDisplayBounds(x1, y1) || !inDisplayBounds(x2, y2)) {
                    return "{\"ok\":false,\"error\":" + jsonStr("滑动坐标越界，屏幕 " + cachedWidth + "x" + cachedHeight) + "}";
                }
                injectSwipe(x1, y1, x2, y2, durMs, natural);
                return "{\"ok\":true,\"engine\":\"daemon\",\"elapsed_ms\":" + elapsedMs(t0) + "}";
            }

            case "KEY": {
                int keycode = parseKeycode(parts[1]);
                injectKey(keycode);
                return "{\"ok\":true,\"engine\":\"daemon\",\"keycode\":" + keycode
                        + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
            }

            case "TEXT": {
                String text = parts.length > 1 ? parts[1] : "";
                String mode = injectText(text);
                return "{\"ok\":true,\"engine\":\"daemon\",\"mode\":" + jsonStr(mode)
                        + ",\"len\":" + text.length()
                        + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
            }

            case "UI": {
                boolean includeEmpty = parts.length > 1 && "1".equals(parts[1]);
                boolean allWindows = parts.length > 2 && "1".equals(parts[2]);
                List<NodeItem> nodes = dumpVisibleNodes(includeEmpty, allWindows);
                return buildNodesJson(nodes, elapsedMs(t0));
            }

            case "FIND": {
                String keyword = parts.length > 1 ? parts[1] : "";
                List<NodeItem> hits = findByTextFast(keyword);
                return buildNodesJson(hits, elapsedMs(t0));
            }

            case "TAP_TEXT": {
                String keyword = parts.length > 1 ? parts[1] : "";
                int index = parts.length > 2 ? parseInt(parts[2], 0) : 0;
                boolean optional = parts.length > 3 && "1".equals(parts[3]);
                int holdMs = parts.length > 4 ? parseInt(parts[4], 8) : 8;
                if (holdMs <= 0) holdMs = 8;
                List<NodeItem> hits = findByTextFast(keyword);
                if (hits.isEmpty() || index >= hits.size()) {
                    if (optional) {
                        return "{\"ok\":true,\"skipped\":true,\"keyword\":" + jsonStr(keyword)
                                + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
                    }
                    return "{\"ok\":false,\"error\":" + jsonStr("未找到包含 '" + keyword + "' 的控件")
                            + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
                }
                NodeItem target = hits.get(index);
                injectTap(target.cx, target.cy, holdMs);
                return "{\"ok\":true,\"engine\":\"daemon\",\"matched\":" + jsonStr(target.label)
                        + ",\"x\":" + target.cx + ",\"y\":" + target.cy
                        + ",\"hold_ms\":" + holdMs
                        + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
            }

            case "WAIT_TEXT": {
                String keyword = parts.length > 1 ? parts[1] : "";
                int timeoutMs = parts.length > 2 ? parseInt(parts[2], 5000) : 5000;
                boolean doTap = parts.length > 3 && "1".equals(parts[3]);
                int index = parts.length > 4 ? parseInt(parts[4], 0) : 0;
                long deadline = SystemClock.uptimeMillis() + timeoutMs;
                int polls = 0;
                while (true) {
                    polls++;
                    // 优先 5ms 级原生 findByText，每 4 轮才做一次 content-desc 全树回退，避免空等抖动
                    List<NodeItem> hits = findByTextFast(keyword, (polls == 1 || polls % 4 == 0));
                    if (hits.size() > index) {
                        NodeItem target = hits.get(index);
                        if (doTap) {
                            injectTap(target.cx, target.cy, 8);
                        }
                        return "{\"ok\":true,\"found\":true,\"tapped\":" + doTap
                                + ",\"matched\":" + jsonStr(target.label)
                                + ",\"x\":" + target.cx + ",\"y\":" + target.cy
                                + ",\"polls\":" + polls
                                + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
                    }
                    if (SystemClock.uptimeMillis() >= deadline) {
                        return "{\"ok\":false,\"found\":false,\"polls\":" + polls
                                + ",\"error\":" + jsonStr("等待控件超时(" + timeoutMs + "ms): " + keyword)
                                + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
                    }
                    Thread.sleep(15);
                }
            }

            case "WAIT_GONE": {
                String keyword = parts.length > 1 ? parts[1] : "";
                int timeoutMs = parts.length > 2 ? parseInt(parts[2], 5000) : 5000;
                long deadline = SystemClock.uptimeMillis() + timeoutMs;
                int polls = 0;
                while (true) {
                    polls++;
                    // 与 WAIT_TEXT 一致：首轮及每 4 轮才做一次全树回退扫描，等待广告/加载框消失时大幅降低 Binder 遍历开销
                    List<NodeItem> hits = findByTextFast(keyword, (polls == 1 || polls % 4 == 0));
                    if (hits.isEmpty()) {
                        return "{\"ok\":true,\"gone\":true,\"polls\":" + polls
                                + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
                    }
                    if (SystemClock.uptimeMillis() >= deadline) {
                        return "{\"ok\":false,\"gone\":false,\"polls\":" + polls
                                + ",\"error\":" + jsonStr("等待控件消失超时(" + timeoutMs + "ms): " + keyword)
                                + ",\"elapsed_ms\":" + elapsedMs(t0) + "}";
                    }
                    Thread.sleep(20);
                }
            }

            default:
                return "{\"ok\":false,\"error\":" + jsonStr("未知指令: " + cmd) + "}";
        }
    }

    // ======================== 输入注入层 ========================

    private void injectEvent(InputEvent event, int mode) throws Exception {
        injectMethod.invoke(inputManager, event, mode);
    }

    private void injectTap(float x, float y, int holdMs) throws Exception {
        long downTime = SystemClock.uptimeMillis();
        MotionEvent down = MotionEvent.obtain(downTime, downTime, MotionEvent.ACTION_DOWN, x, y, 0);
        down.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        injectEvent(down, INJECT_MODE_ASYNC);
        down.recycle();

        if (holdMs > 0) {
            SystemClock.sleep(holdMs);
        }

        long upTime = SystemClock.uptimeMillis();
        MotionEvent up = MotionEvent.obtain(downTime, upTime, MotionEvent.ACTION_UP, x, y, 0);
        up.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        injectEvent(up, INJECT_MODE_WAIT_FOR_FINISH);
        up.recycle();
    }

    private void injectSwipe(float x1, float y1, float x2, float y2, int durMs, boolean natural) throws Exception {
        if (durMs < 20) durMs = 20;
        long downTime = SystemClock.uptimeMillis();
        MotionEvent down = MotionEvent.obtain(downTime, downTime, MotionEvent.ACTION_DOWN, x1, y1, 0);
        down.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        injectEvent(down, INJECT_MODE_ASYNC);
        down.recycle();

        // 120Hz 流畅插值（每 8ms 一帧），可选 smoothstep 拟人缓动（起手/收尾减速，避免短时快滑峰值速度过高）
        int steps = Math.max(4, Math.min(48, durMs / 8));
        long start = SystemClock.uptimeMillis();
        for (int i = 1; i <= steps; i++) {
            float rawT = (float) i / steps;
            float t = natural ? (rawT * rawT * (3.0f - 2.0f * rawT)) : rawT;
            float cx = x1 + (x2 - x1) * t;
            float cy = y1 + (y2 - y1) * t;
            long targetTime = start + (long) (durMs * rawT);
            long sleep = targetTime - SystemClock.uptimeMillis();
            if (sleep > 1) {
                SystemClock.sleep(sleep);
            }
            long now = SystemClock.uptimeMillis();
            MotionEvent move = MotionEvent.obtain(downTime, now, MotionEvent.ACTION_MOVE, cx, cy, 0);
            move.setSource(InputDevice.SOURCE_TOUCHSCREEN);
            injectEvent(move, INJECT_MODE_ASYNC);
            move.recycle();
        }

        long upTime = SystemClock.uptimeMillis();
        MotionEvent up = MotionEvent.obtain(downTime, upTime, MotionEvent.ACTION_UP, x2, y2, 0);
        up.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        injectEvent(up, INJECT_MODE_WAIT_FOR_FINISH);
        up.recycle();
    }

    private void injectKey(int keycode) throws Exception {
        long now = SystemClock.uptimeMillis();
        KeyEvent down = new KeyEvent(now, now, KeyEvent.ACTION_DOWN, keycode, 0, 0,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD);
        KeyEvent up = new KeyEvent(now, now + 6, KeyEvent.ACTION_UP, keycode, 0, 0,
                KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD);
        injectEvent(down, INJECT_MODE_ASYNC);
        injectEvent(up, INJECT_MODE_WAIT_FOR_FINISH);
    }

    private String injectText(String text) throws Exception {
        if (text.isEmpty()) return "noop";
        // 1. 纯 ASCII 时直接用 KeyCharacterMap 高速注入（零剪贴板污染）
        boolean ascii = true;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if (c < 0x20 || c > 0x7E) {
                ascii = false;
                break;
            }
        }
        if (ascii) {
            KeyCharacterMap kcm = KeyCharacterMap.load(KeyCharacterMap.VIRTUAL_KEYBOARD);
            KeyEvent[] events = kcm.getEvents(text.toCharArray());
            if (events != null) {
                for (int i = 0; i < events.length; i++) {
                    int mode = (i == events.length - 1) ? INJECT_MODE_WAIT_FOR_FINISH : INJECT_MODE_ASYNC;
                    injectEvent(events[i], mode);
                }
                return "keychar";
            }
        }
        // 2. 含中文/Unicode 时优先尝试向当前聚焦输入框执行 ACTION_SET_TEXT，失败再走剪贴板粘贴
        synchronized (uiLock) {
            AccessibilityNodeInfo root = getRootFast();
            if (root != null) {
                try {
                    AccessibilityNodeInfo focused = root.findFocus(AccessibilityNodeInfo.FOCUS_INPUT);
                    if (focused != null) {
                        try {
                            android.os.Bundle args = new android.os.Bundle();
                            args.putCharSequence(AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, text);
                            if (focused.performAction(AccessibilityNodeInfo.ACTION_SET_TEXT, args)) {
                                return "a11y_set_text";
                            }
                        } finally {
                            focused.recycle();
                        }
                    }
                } finally {
                    root.recycle();
                }
            }
        }
        if (setClipboardText(text)) {
            injectKey(KeyEvent.KEYCODE_PASTE);
            return "clipboard_paste";
        }
        throw new IllegalStateException("未找到聚焦输入框且剪贴板写入不可用，无法输入非 ASCII 文本");
    }

    private boolean setClipboardText(String text) {
        if (clipboardManager == null || setPrimaryClipMethod == null) return false;
        try {
            ClipData clip = ClipData.newPlainText("phone-turbo", text);
            Class<?>[] pt = setPrimaryClipMethod.getParameterTypes();
            if (pt.length == 2) {
                setPrimaryClipMethod.invoke(clipboardManager, clip, "com.android.shell");
            } else if (pt.length == 3) {
                setPrimaryClipMethod.invoke(clipboardManager, clip, "com.android.shell", 0);
            } else if (pt.length == 4) {
                setPrimaryClipMethod.invoke(clipboardManager, clip, "com.android.shell", null, 0);
            } else if (pt.length == 5) {
                setPrimaryClipMethod.invoke(clipboardManager, clip, "com.android.shell", null, 0, 0);
            } else {
                return false;
            }
            return true;
        } catch (Throwable e) {
            return false;
        }
    }

    private static int parseKeycode(String raw) {
        String k = raw.trim().toLowerCase();
        switch (k) {
            case "home": return KeyEvent.KEYCODE_HOME;
            case "back":
            case "esc": return KeyEvent.KEYCODE_BACK;
            case "enter": return KeyEvent.KEYCODE_ENTER;
            case "recent":
            case "app_switch": return KeyEvent.KEYCODE_APP_SWITCH;
            case "power": return KeyEvent.KEYCODE_POWER;
            case "wakeup":
            case "wake": return KeyEvent.KEYCODE_WAKEUP;
            case "sleep": return KeyEvent.KEYCODE_SLEEP;
            case "vol_up": return KeyEvent.KEYCODE_VOLUME_UP;
            case "vol_down": return KeyEvent.KEYCODE_VOLUME_DOWN;
            case "del":
            case "backspace": return KeyEvent.KEYCODE_DEL;
            case "paste": return KeyEvent.KEYCODE_PASTE;
            default:
                if (k.startsWith("keycode_")) {
                    try {
                        return KeyEvent.class.getField(k.toUpperCase()).getInt(null);
                    } catch (Throwable ignore) {}
                }
                return Integer.parseInt(k);
        }
    }

    // ======================== UI 控件树与硬件截屏层 ========================

    private AccessibilityNodeInfo getRootFast() {
        try {
            if (getRootPrefetchMethod != null) {
                return (AccessibilityNodeInfo) getRootPrefetchMethod.invoke(uiAutomation, prefetchFlags);
            }
        } catch (Throwable ignore) {}
        return uiAutomation.getRootInActiveWindow();
    }

    private String getCurrentPackage() {
        synchronized (uiLock) {
            AccessibilityNodeInfo root = getRootFast();
            if (root == null) return "";
            try {
                CharSequence pkg = root.getPackageName();
                return pkg == null ? "" : pkg.toString();
            } finally {
                root.recycle();
            }
        }
    }

    /**
     * 5ms 级极速文本定位：先走系统原生 findAccessibilityNodeInfosByText（在目标 App 进程内直筛），
     * 若未命中（例如仅写在 content-desc 上）再回退可见子树剪枝扫描。
     */
    private List<NodeItem> findByTextFast(String keyword) {
        return findByTextFast(keyword, true);
    }

    private List<NodeItem> findByTextFast(String keyword, boolean allowFallbackDump) {
        List<NodeItem> result = new ArrayList<>();
        if (keyword == null || keyword.isEmpty()) return result;
        String kwLower = keyword.toLowerCase();

        synchronized (uiLock) {
            AccessibilityNodeInfo root = uiAutomation.getRootInActiveWindow();
            if (root != null) {
                try {
                    List<AccessibilityNodeInfo> found = root.findAccessibilityNodeInfosByText(keyword);
                    if (found != null && !found.isEmpty()) {
                        Rect rect = new Rect();
                        for (AccessibilityNodeInfo n : found) {
                            try {
                                if (!n.isVisibleToUser()) continue;
                                n.getBoundsInScreen(rect);
                                if (rect.width() <= 0 || rect.height() <= 0) continue;
                                if (rect.right <= 0 || rect.bottom <= 0 || rect.left >= cachedWidth || rect.top >= cachedHeight) {
                                    continue;
                                }
                                result.add(NodeItem.from(n, rect));
                            } finally {
                                n.recycle();
                            }
                        }
                        if (!result.isEmpty()) {
                            return result;
                        }
                    }
                } finally {
                    root.recycle();
                }
            }
        }

        if (!allowFallbackDump) {
            return result;
        }
        // 回退：匹配 content-desc 或大小写子串
        List<NodeItem> all = dumpVisibleNodes(false, false);
        for (NodeItem item : all) {
            if (item.text.toLowerCase().contains(kwLower) || item.desc.toLowerCase().contains(kwLower)) {
                result.add(item);
            }
        }
        return result;
    }

    private List<NodeItem> dumpVisibleNodes(boolean includeEmpty, boolean allWindows) {
        List<NodeItem> out = new ArrayList<>(64);
        Rect rect = new Rect();
        synchronized (uiLock) {
            if (allWindows) {
                List<AccessibilityWindowInfo> wins = uiAutomation.getWindows();
                if (wins != null) {
                    for (AccessibilityWindowInfo w : wins) {
                        if (w.getType() != AccessibilityWindowInfo.TYPE_APPLICATION
                                && w.getType() != AccessibilityWindowInfo.TYPE_SYSTEM) {
                            continue;
                        }
                        AccessibilityNodeInfo root = w.getRoot();
                        if (root != null) {
                            try {
                                collectNodes(root, out, rect, includeEmpty, 0);
                            } finally {
                                root.recycle();
                            }
                        }
                    }
                }
            } else {
                AccessibilityNodeInfo root = getRootFast();
                if (root != null) {
                    try {
                        collectNodes(root, out, rect, includeEmpty, 0);
                    } finally {
                        root.recycle();
                    }
                }
            }
        }
        return out;
    }

    private void collectNodes(AccessibilityNodeInfo node, List<NodeItem> out, Rect rect,
                              boolean includeEmpty, int depth) {
        if (node == null || depth > 40) return;
        // 剪枝不可见子树（跳过桌面其他分页或屏幕外离屏节点，大幅减少 Binder IPC）
        if (!node.isVisibleToUser()) return;

        node.getBoundsInScreen(rect);
        if (rect.width() <= 0 || rect.height() <= 0) return;
        if (rect.right <= 0 || rect.bottom <= 0 || rect.left >= cachedWidth || rect.top >= cachedHeight) {
            return;
        }

        CharSequence t = node.getText();
        CharSequence d = node.getContentDescription();
        String text = t == null ? "" : t.toString().trim();
        String desc = d == null ? "" : d.toString().trim();
        boolean clickable = node.isClickable();

        if (includeEmpty || !text.isEmpty() || !desc.isEmpty() || clickable) {
            out.add(NodeItem.from(node, rect, text, desc, clickable));
        }

        int childCount = node.getChildCount();
        for (int i = 0; i < childCount; i++) {
            AccessibilityNodeInfo child = prefetchFlags != 0
                    ? node.getChild(i, prefetchFlags)
                    : node.getChild(i);
            if (child != null) {
                try {
                    collectNodes(child, out, rect, includeEmpty, depth + 1);
                } finally {
                    child.recycle();
                }
            }
        }
    }

    private byte[] takeScreenshotJpeg(int maxSize, int quality) {
        Bitmap bmp;
        synchronized (uiLock) {
            bmp = uiAutomation.takeScreenshot();
        }
        if (bmp == null) {
            throw new IllegalStateException("UiAutomation.takeScreenshot() 返回空（可能当前页面开启了防录屏/FLAG_SECURE）");
        }
        try {
            int w = bmp.getWidth();
            int h = bmp.getHeight();
            Bitmap target = bmp;
            if (maxSize > 0 && Math.max(w, h) > maxSize) {
                float scale = (float) maxSize / Math.max(w, h);
                int nw = Math.max(1, Math.round(w * scale));
                int nh = Math.max(1, Math.round(h * scale));
                target = Bitmap.createScaledBitmap(bmp, nw, nh, true);
            }
            try {
                ByteArrayOutputStream bos = shotBuf.get();
                bos.reset();
                target.compress(Bitmap.CompressFormat.JPEG, Math.max(10, Math.min(100, quality)), bos);
                return bos.toByteArray();
            } finally {
                if (target != bmp) target.recycle();
            }
        } finally {
            bmp.recycle();
        }
    }

    // ======================== 序列化与协议工具 ========================

    private static final class NodeItem {
        final String text;
        final String desc;
        final String label;
        final boolean clickable;
        final int cx;
        final int cy;
        final int x1, y1, x2, y2;
        final String res;

        NodeItem(String text, String desc, boolean clickable, Rect r, String res) {
            this.text = text;
            this.desc = desc;
            this.label = !text.isEmpty() ? text : desc;
            this.clickable = clickable;
            this.x1 = r.left;
            this.y1 = r.top;
            this.x2 = r.right;
            this.y2 = r.bottom;
            this.cx = (r.left + r.right) / 2;
            this.cy = (r.top + r.bottom) / 2;
            this.res = res;
        }

        static NodeItem from(AccessibilityNodeInfo n, Rect r) {
            CharSequence t = n.getText();
            CharSequence d = n.getContentDescription();
            return from(n, r, t == null ? "" : t.toString().trim(),
                    d == null ? "" : d.toString().trim(), n.isClickable());
        }

        static NodeItem from(AccessibilityNodeInfo n, Rect r, String text, String desc, boolean clickable) {
            String rid = n.getViewIdResourceName();
            String res = "";
            if (rid != null) {
                int slash = rid.lastIndexOf('/');
                res = slash >= 0 ? rid.substring(slash + 1) : rid;
            }
            return new NodeItem(text, desc, clickable, r, res);
        }
    }

    private static String buildNodesJson(List<NodeItem> nodes, long elapsedMs) {
        StringBuilder sb = new StringBuilder(nodes.size() * 96 + 64);
        sb.append("{\"ok\":true,\"elapsed_ms\":").append(elapsedMs)
                .append(",\"count\":").append(nodes.size())
                .append(",\"nodes\":[");
        for (int i = 0; i < nodes.size(); i++) {
            if (i > 0) sb.append(',');
            NodeItem n = nodes.get(i);
            sb.append("{\"text\":").append(jsonStr(n.text))
                    .append(",\"desc\":").append(jsonStr(n.desc))
                    .append(",\"label\":").append(jsonStr(n.label))
                    .append(",\"clickable\":").append(n.clickable)
                    .append(",\"x\":").append(n.cx)
                    .append(",\"y\":").append(n.cy)
                    .append(",\"bounds\":[").append(n.x1).append(',').append(n.y1).append(',')
                    .append(n.x2).append(',').append(n.y2).append(']')
                    .append(",\"res\":").append(jsonStr(n.res))
                    .append('}');
        }
        sb.append("]}");
        return sb.toString();
    }

    private static void writeJson(DataOutputStream out, String json) throws IOException {
        writeFrame(out, "JSON", json.getBytes(StandardCharsets.UTF_8));
    }

    private static void writeFrame(DataOutputStream out, String magic4, byte[] payload) throws IOException {
        out.write(magic4.getBytes(StandardCharsets.US_ASCII), 0, 4);
        out.writeInt(payload.length);
        out.write(payload);
    }

    private static String readLineUtf8(InputStream in) throws IOException {
        ByteArrayOutputStream bos = new ByteArrayOutputStream(128);
        int b;
        while ((b = in.read()) != -1) {
            if (b == '\n') break;
            if (b != '\r') bos.write(b);
        }
        if (b == -1 && bos.size() == 0) return null;
        return new String(bos.toByteArray(), StandardCharsets.UTF_8);
    }

    private static long elapsedMs(long t0Nano) {
        return (System.nanoTime() - t0Nano) / 1_000_000L;
    }

    private static int parseInt(String s, int def) {
        try {
            return Integer.parseInt(s.trim());
        } catch (Throwable e) {
            return def;
        }
    }

    private static String jsonStr(String s) {
        if (s == null) return "\"\"";
        StringBuilder sb = new StringBuilder(s.length() + 8);
        sb.append('"');
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '"': sb.append("\\\""); break;
                case '\\': sb.append("\\\\"); break;
                case '\b': sb.append("\\b"); break;
                case '\f': sb.append("\\f"); break;
                case '\n': sb.append("\\n"); break;
                case '\r': sb.append("\\r"); break;
                case '\t': sb.append("\\t"); break;
                default:
                    if (c < 0x20) {
                        sb.append(String.format("\\u%04x", (int) c));
                    } else {
                        sb.append(c);
                    }
            }
        }
        sb.append('"');
        return sb.toString();
    }
}
