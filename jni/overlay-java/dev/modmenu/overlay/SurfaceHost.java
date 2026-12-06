// jni/overlay-java/dev/modmenu/overlay/SurfaceHost.java
package dev.modmenu.overlay;

import android.app.Activity;
import android.app.Application;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.util.Base64;
import android.util.Log;
import android.view.ContextThemeWrapper;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewTreeObserver;
import android.view.Window;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import java.io.ByteArrayOutputStream;
import java.lang.ref.WeakReference;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLDisplay;
import javax.microedition.khronos.opengles.GL10;
import org.json.JSONException;
import org.json.JSONObject;

/** Activity-owned surface: no overlay permission and no hook into game frames. */
public final class SurfaceHost implements Application.ActivityLifecycleCallbacks {
    private static final String TAG = "ModMenuOverlay";
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static GameTouch activeGameTouch;
    private static SurfaceHost instance;
    private static Application storageApp;

    private final ThreadLocal<Boolean> inWindowCallback = new ThreadLocal<>();
    private WeakReference<Activity> owner = new WeakReference<>(null);
    private WeakReference<Activity> resumed = new WeakReference<>(null);
    private boolean renderOverlay;
    private WeakReference<Window> hookedWindow = new WeakReference<>(null);
    private Window.Callback originalCallback;
    private Window.Callback baseCallback;
    private Window.Callback proxyCallback;
    private OverlayView surface;
    private boolean captured;
    private boolean twoFingerScroll;
    private int pointerId = -1;
    private float lastScrollX;
    private float lastScrollY;
    private LinearLayout textBar;
    private View previousTextFocus;
    private ViewTreeObserver.OnGlobalLayoutListener positionTextBar;
    private boolean textOutsideGesture;
    private EditText textEditor;
    private long textRequest;
    private long lastGenericEventNanos = Long.MIN_VALUE;
    private volatile int surfaceWidth;
    private volatile int surfaceHeight;
    private volatile int editorTop = -1;
    private static volatile boolean loggedAttach = false;
    private static volatile boolean loggedSurface = false;
    private static volatile boolean loggedFirstFrame = false;
    private static Method sHostStepMethod = null;
    private static boolean sHostStepLookedUp = false;

    private static void logHostStep(String msg) {
        if (!sHostStepLookedUp) {
            sHostStepLookedUp = true;
            try {
                Class<?> c = Class.forName("com.LunariteStudio.UnityPlayerActivity");
                sHostStepMethod = c.getMethod("logBootStep", String.class);
            } catch (Throwable ignored) {}
        }
        if (sHostStepMethod != null) {
            try { sHostStepMethod.invoke(null, msg); } catch (Throwable ignored) {}
        }
    }

    public static boolean dispatchGameTouch(float x, float y, float endX, float endY,
                                            int durationMs, int moveCount) {
        if (Looper.myLooper() == Looper.getMainLooper()) return false;
        GameTouch touch = new GameTouch(x, y, endX, endY, durationMs, moveCount);
        if (!MAIN.post(touch)) return false;
        try {
            return touch.done.get(durationMs + 1500L, TimeUnit.MILLISECONDS);
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
        } catch (ExecutionException | TimeoutException error) {
            Log.w(TAG, "Game touch did not complete", error);
        }
        touch.done.cancel(false);
        return false;
    }

    private static final class GameTouch implements Runnable {
        final CompletableFuture<Boolean> done = new CompletableFuture<>();
        final float x, y, endX, endY;
        final int durationMs, finalStep;
        Activity activity;
        int originX, originY, step;
        long downTime;
        float lastX, lastY;

        GameTouch(float x, float y, float endX, float endY, int durationMs, int moveCount) {
            this.x = x;
            this.y = y;
            this.endX = endX;
            this.endY = endY;
            this.durationMs = durationMs;
            finalStep = moveCount + 1;
        }

        @Override public void run() {
            try {
                Activity owner = instance == null ? null : instance.resumed.get();
                if (done.isCancelled() || owner == null || owner.isFinishing() ||
                    !owner.hasWindowFocus() || (activity != null && owner != activity)) {
                    if (activity != null) send(MotionEvent.ACTION_CANCEL, lastX, lastY);
                    done.complete(false);
                    return;
                }
                if (activity == null) {
                    if (activeGameTouch != null) {
                        done.complete(false);
                        return;
                    }
                    View decor = owner.getWindow().getDecorView();
                    int[] origin = new int[2];
                    decor.getLocationOnScreen(origin);
                    originX = origin[0];
                    originY = origin[1];
                    if (!inside(x, y, decor) || !inside(endX, endY, decor)) {
                        done.complete(false);
                        return;
                    }
                    activity = owner;
                    downTime = SystemClock.uptimeMillis();
                    activeGameTouch = this;
                }
                float fraction = (float) step / finalStep;
                lastX = x + (endX - x) * fraction;
                lastY = y + (endY - y) * fraction;
                int action = step == 0 ? MotionEvent.ACTION_DOWN :
                    step == finalStep ? MotionEvent.ACTION_UP : MotionEvent.ACTION_MOVE;
                send(action, lastX, lastY);
                if (step == finalStep) {
                    done.complete(true);
                } else {
                    ++step;
                    if (!MAIN.postAtTime(this, downTime + (long) durationMs * step / finalStep))
                        done.complete(false);
                }
            } catch (RuntimeException error) {
                Log.w(TAG, "Game touch dispatch failed", error);
                done.complete(false);
            } finally {
                if (done.isDone() && activeGameTouch == this) activeGameTouch = null;
            }
        }

        private boolean inside(float x, float y, View decor) {
            return x >= originX && y >= originY &&
                x < originX + decor.getWidth() && y < originY + decor.getHeight();
        }

        private void send(int action, float screenX, float screenY) {
            MotionEvent.PointerProperties pointer = new MotionEvent.PointerProperties();
            pointer.id = 0;
            pointer.toolType = MotionEvent.TOOL_TYPE_FINGER;
            MotionEvent.PointerCoords coords = new MotionEvent.PointerCoords();
            coords.x = screenX - originX;
            coords.y = screenY - originY;
            coords.pressure = action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL ? 0f : 1f;
            coords.size = 1f;
            MotionEvent event = MotionEvent.obtain(downTime, SystemClock.uptimeMillis(), action, 1,
                new MotionEvent.PointerProperties[]{pointer}, new MotionEvent.PointerCoords[]{coords},
                0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_TOUCHSCREEN, 0);
            try {
                activity.dispatchTouchEvent(event);
            } finally {
                event.recycle();
            }
        }
    }

    public static String captureGameScreen() {
        if (Looper.myLooper() == Looper.getMainLooper()) return null;
        CompletableFuture<ScreenFrame> result = new CompletableFuture<>();
        if (!MAIN.post(() -> requestGameScreen(result))) return null;
        try {
            ScreenFrame frame = result.get(4, TimeUnit.SECONDS);
            if (frame == null) return null;
            try {
                ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                if (!frame.bitmap.compress(Bitmap.CompressFormat.JPEG, 75, bytes)) return null;
                return new JSONObject()
                    .put("data", Base64.encodeToString(bytes.toByteArray(), Base64.NO_WRAP))
                    .put("mime_type", "image/jpeg")
                    .put("image_width", frame.bitmap.getWidth())
                    .put("image_height", frame.bitmap.getHeight())
                    .put("x", frame.x).put("y", frame.y)
                    .put("width", frame.width).put("height", frame.height)
                    .put("coordinate_space", "device_px_top_left")
                    .put("source", frame.source)
                    .toString();
            } finally {
                frame.bitmap.recycle();
            }
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
        } catch (ExecutionException | TimeoutException | JSONException error) {
            Log.w(TAG, "Game screen capture did not complete", error);
        }
        result.thenAccept(frame -> { if (frame != null && !frame.bitmap.isRecycled()) frame.bitmap.recycle(); });
        return null;
    }

    private static final class ScreenFrame {
        final Bitmap bitmap;
        final int x, y, width, height;
        final String source;

        ScreenFrame(View view, String source) {
            int[] location = new int[2];
            view.getLocationOnScreen(location);
            x = location[0];
            y = location[1];
            width = view.getWidth();
            height = view.getHeight();
            this.source = source;
            float scale = Math.min(1f, 1024f / Math.max(width, height));
            bitmap = Bitmap.createBitmap(Math.max(1, Math.round(width * scale)),
                Math.max(1, Math.round(height * scale)), Bitmap.Config.ARGB_8888);
        }
    }

    private static void requestGameScreen(CompletableFuture<ScreenFrame> result) {
        Activity activity = instance == null ? null : instance.resumed.get();
        if (activity == null || activity.isFinishing() || !activity.hasWindowFocus() ||
            (activity.getWindow().getAttributes().flags & WindowManager.LayoutParams.FLAG_SECURE) != 0) {
            result.complete(null);
            return;
        }
        View decor = activity.getWindow().getDecorView();
        SurfaceView gameSurface = findGameSurface(decor, null);
        View source = gameSurface != null ? gameSurface : decor;
        if (source.getWidth() <= 0 || source.getHeight() <= 0) {
            result.complete(null);
            return;
        }
        ScreenFrame frame = new ScreenFrame(source, gameSurface != null ? "game_surface" : "activity_window");
        PixelCopy.OnPixelCopyFinishedListener onCopy = status -> {
            if (status == PixelCopy.SUCCESS) result.complete(frame);
            else {
                frame.bitmap.recycle();
                result.complete(null);
            }
        };
        try {
            if (gameSurface != null) PixelCopy.request(gameSurface, frame.bitmap, onCopy, MAIN);
            else PixelCopy.request(activity.getWindow(), frame.bitmap, onCopy, MAIN);
        } catch (IllegalArgumentException error) {
            frame.bitmap.recycle();
            result.complete(null);
        }
    }

    private static SurfaceView findGameSurface(View view, SurfaceView largest) {
        if (!view.isShown()) return largest;
        if (view instanceof SurfaceView && !(view instanceof OverlayView)) {
            SurfaceView candidate = (SurfaceView) view;
            long area = (long) candidate.getWidth() * candidate.getHeight();
            long largestArea = largest == null ? 0 : (long) largest.getWidth() * largest.getHeight();
            if (area > largestArea && candidate.getHolder().getSurface().isValid()) largest = candidate;
        }
        if (view instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); ++i)
                largest = findGameSurface(group.getChildAt(i), largest);
        }
        return largest;
    }

    private static native void nativeCreate();
    private static native void nativeFrame(int width, int height, int editorTop);
    private static native void nativeTouch(int action, float x, float y);
    private static native boolean nativeHit(float x, float y);
    private static native void nativeMotion(int action, int toolType, float x, float y,
                                            int buttonState, float hScroll, float vScroll);
    private static native void nativeText(long request, byte[] text, int state);
    private static native boolean nativeMenuOpen();

    public static boolean showTextInput(long request, byte[] initial, boolean multiline, boolean secret) {
        return MAIN.post(() -> {
            SurfaceHost overlay = instance;
            Activity activity = overlay != null ? overlay.owner.get() : null;
            if (activity == null || activity.isFinishing() || activity.isDestroyed()) {
                nativeText(request, initial, 2);
                return;
            }
            try {
                overlay.openEditor(activity, request, new String(initial, StandardCharsets.UTF_8), multiline, secret);
            } catch (RuntimeException error) {
                Log.e(TAG, "Could not open Android text editor", error);
                if (overlay.textRequest == request) overlay.finishEditor(false);
                else nativeText(request, initial, 2);
            }
        });
    }

    public static boolean editTextInput(long request, byte[] value, int action) {
        return MAIN.post(() -> {
            SurfaceHost overlay = instance;
            if (overlay == null || overlay.textRequest != request || overlay.textEditor == null) return;
            if (action != 0) {
                overlay.finishEditor(action == 1);
                return;
            }
            overlay.textEditor.setText(new String(value, StandardCharsets.UTF_8));
            overlay.textEditor.setSelection(overlay.textEditor.length());
        });
    }

    private void finishEditor(boolean accept) {
        if (textBar == null) return;
        LinearLayout bar = textBar;
        EditText edit = textEditor;
        long request = textRequest;
        textBar = null;
        editorTop = -1;
        textEditor = null;
        textRequest = 0;
        byte[] result = edit.getText().toString().getBytes(StandardCharsets.UTF_8);
        InputMethodManager ime = (InputMethodManager) edit.getContext()
            .getSystemService(Context.INPUT_METHOD_SERVICE);
        if (ime != null && edit.getWindowToken() != null) {
            ime.hideSoftInputFromWindow(edit.getWindowToken(), 0);
        }
        if (bar.getParent() instanceof ViewGroup) {
            ViewGroup root = (ViewGroup) bar.getParent();
            if (positionTextBar != null && root.getViewTreeObserver().isAlive()) {
                root.getViewTreeObserver().removeOnGlobalLayoutListener(positionTextBar);
            }
            root.removeView(bar);
        }
        positionTextBar = null;
        View previous = previousTextFocus;
        previousTextFocus = null;
        if (previous != null && previous.isAttachedToWindow()) previous.requestFocus();
        nativeText(request, result, accept ? 1 : 2);
    }

    private void openEditor(Activity activity, long request, String initial, boolean multiline, boolean secret) {
        finishEditor(false);
        View content = activity.findViewById(android.R.id.content);
        if (!(content instanceof FrameLayout)) {
            throw new IllegalStateException("Activity content unavailable for the editor");
        }
        FrameLayout root = (FrameLayout) content;
        Context context = new ContextThemeWrapper(activity, android.R.style.Theme_Material_Light);
        EditText edit = new EditText(context);
        edit.setFocusableInTouchMode(true);
        edit.setSingleLine(!multiline || secret);
        if (multiline && !secret) edit.setMaxLines(4);
        edit.setInputType(InputType.TYPE_CLASS_TEXT | (secret ? InputType.TYPE_TEXT_VARIATION_PASSWORD :
                         multiline ? InputType.TYPE_TEXT_FLAG_MULTI_LINE : 0));
        edit.setImeOptions(EditorInfo.IME_FLAG_NO_EXTRACT_UI | (multiline && !secret ?
                           EditorInfo.IME_ACTION_NONE : EditorInfo.IME_ACTION_DONE));
        edit.setText(initial);
        edit.setSelection(edit.length());
        edit.setBackgroundColor(Color.TRANSPARENT);
        float density = activity.getResources().getDisplayMetrics().density;
        edit.setMinHeight(Math.round(48 * density));
        edit.setPadding(Math.round(8 * density), 0, Math.round(8 * density), 0);

        LinearLayout bar = new LinearLayout(context);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(Color.WHITE);
        bar.addView(edit, new LinearLayout.LayoutParams(0, -2, 1));
        Button done = new Button(context, null, android.R.attr.borderlessButtonStyle);
        done.setText("OK");
        done.setOnClickListener(v -> finishEditor(true));
        bar.addView(done, new LinearLayout.LayoutParams(-2, -2));

        textRequest = request;
        textBar = bar;
        textEditor = edit;
        previousTextFocus = activity.getCurrentFocus();
        edit.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) {
                if (textRequest == request) nativeText(request, s.toString().getBytes(StandardCharsets.UTF_8), 0);
            }
            public void afterTextChanged(Editable s) {}
        });
        edit.setOnEditorActionListener((view, action, event) -> {
            boolean enter = event != null && event.getKeyCode() == KeyEvent.KEYCODE_ENTER;
            if (action != EditorInfo.IME_ACTION_DONE && (!enter || (multiline && !secret))) return false;
            if (!enter || event.getAction() == KeyEvent.ACTION_UP) finishEditor(true);
            return true;
        });
        root.addView(bar, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM));
        Rect visible = new Rect();
        int[] rootLocation = new int[2];
        positionTextBar = () -> {
            root.getWindowVisibleDisplayFrame(visible);
            root.getLocationOnScreen(rootLocation);
            int overlap = rootLocation[1] + root.getHeight() - visible.bottom;
            int offset = Math.max(0, overlap);
            bar.setTranslationY(-offset);
            editorTop = Math.max(0, bar.getTop() - offset);
        };
        root.getViewTreeObserver().addOnGlobalLayoutListener(positionTextBar);
        edit.requestFocus();
        edit.post(() -> {
            if (textBar != bar) return;
            InputMethodManager ime = (InputMethodManager) activity.getSystemService(Context.INPUT_METHOD_SERVICE);
            if (ime != null) ime.showSoftInput(edit, InputMethodManager.SHOW_IMPLICIT);
        });
    }

    private boolean consumeEditorTouch(MotionEvent event) {
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) {
            textOutsideGesture = false;
            if (textBar != null) {
                Rect bounds = new Rect();
                if (!textBar.getGlobalVisibleRect(bounds)
                        || !bounds.contains((int) event.getRawX(), (int) event.getRawY())) {
                    textOutsideGesture = true;
                    finishEditor(false);
                }
            }
        }
        boolean consumed = textOutsideGesture;
        if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
            textOutsideGesture = false;
        }
        return consumed;
    }

    public static void initializeStorage(final Application application) {
        storageApp = application;
    }

    public static void install(final Application application, final Activity current) {
        install(application, current, true);
    }

    public static void install(final Application application, final Activity current, final boolean render) {
        storageApp = application;
        MAIN.post(() -> {
            try {
                if (instance == null) {
                    instance = new SurfaceHost();
                    application.registerActivityLifecycleCallbacks(instance);
                }
                instance.renderOverlay = render;
                if (current != null) instance.onActivityResumed(current);
                else if (render) Log.i(TAG, "SurfaceView: waiting for an activity resume");
            } catch (Throwable error) {
                Log.e(TAG, "SurfaceView installation failed", error);
            }
        });
    }

    private boolean dispatchGenericToNative(MotionEvent event, boolean fromWindow) {
        if (surface == null) return false;
        long eventTimeNs = event.getEventTime();
        int masked = event.getActionMasked();
        if (eventTimeNs != 0 && eventTimeNs == lastGenericEventNanos && masked == MotionEvent.ACTION_SCROLL) {
            return nativeMenuOpen();
        }
        int ptrIdx = event.getActionIndex();
        int toolType = event.getToolType(ptrIdx);
        float x = event.getX(ptrIdx);
        float y = event.getY(ptrIdx);
        if (fromWindow) {
            Activity act = owner.get();
            if (act != null && act.getWindow() != null) {
                View decor = act.getWindow().getDecorView();
                int[] decorLoc = new int[2];
                int[] surfLoc = new int[2];
                decor.getLocationOnScreen(decorLoc);
                surface.getLocationOnScreen(surfLoc);
                x += (decorLoc[0] - surfLoc[0]);
                y += (decorLoc[1] - surfLoc[1]);
            }
        }
        int viewW = surface.getWidth();
        int viewH = surface.getHeight();
        int glW = surfaceWidth;
        int glH = surfaceHeight;
        if (viewW > 0 && viewH > 0 && glW > 0 && glH > 0 && (viewW != glW || viewH != glH)) {
            x = x * ((float) glW / (float) viewW);
            y = y * ((float) glH / (float) viewH);
        }

        float hScroll = event.getAxisValue(MotionEvent.AXIS_HSCROLL, ptrIdx);
        float vScroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL, ptrIdx);
        int buttonState = event.getButtonState();
        if (masked == MotionEvent.ACTION_SCROLL) {
            boolean hit = (x > 0f || y > 0f) ? nativeHit(x, y) : nativeMenuOpen();
            if (hit) {
                lastGenericEventNanos = eventTimeNs;
                nativeMotion(masked, toolType, x, y, buttonState, hScroll, vScroll);
                return true;
            }
            return false;
        }
        if (nativeHit(x, y)) {
            lastGenericEventNanos = eventTimeNs;
            nativeMotion(masked, toolType, x, y, buttonState, hScroll, vScroll);
            return true;
        }
        if (masked == MotionEvent.ACTION_HOVER_EXIT) {
            nativeMotion(masked, toolType, -Float.MAX_VALUE, -Float.MAX_VALUE, 0, 0f, 0f);
        }
        return false;
    }

    private final class OverlayView extends GLSurfaceView {
        OverlayView(Context context) { super(context); }

        @Override
        public boolean onGenericMotionEvent(MotionEvent event) {
            if (dispatchGenericToNative(event, false)) {
                return true;
            }
            return super.onGenericMotionEvent(event);
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            int action = event.getActionMasked();
            int ptrIdx = event.getActionIndex();
            int toolType = event.getToolType(ptrIdx);
            int buttonState = event.getButtonState();

            if (action == MotionEvent.ACTION_DOWN) {
                captured = nativeHit(event.getX(), event.getY());
                twoFingerScroll = false;
                pointerId = captured ? event.getPointerId(0) : -1;
                if (captured) {
                    if (toolType == MotionEvent.TOOL_TYPE_MOUSE) {
                        nativeMotion(action, toolType, event.getX(), event.getY(),
                                     buttonState, 0f, 0f);
                    } else {
                        nativeTouch(0, event.getX(), event.getY());
                    }
                }
                return captured;
            }
            if (!captured) return false;

            if (action == MotionEvent.ACTION_POINTER_DOWN && event.getPointerCount() >= 2) {
                if (!twoFingerScroll) {
                    nativeTouch(1, event.getX(0), event.getY(0));
                    twoFingerScroll = true;
                }
                lastScrollX = (event.getX(0) + event.getX(1)) * 0.5f;
                lastScrollY = (event.getY(0) + event.getY(1)) * 0.5f;
                return true;
            }

            if (twoFingerScroll && event.getPointerCount() >= 2) {
                float mx = (event.getX(0) + event.getX(1)) * 0.5f;
                float my = (event.getY(0) + event.getY(1)) * 0.5f;
                if (action == MotionEvent.ACTION_MOVE) {
                    float dx = (mx - lastScrollX) / 35.0f;
                    float dy = (my - lastScrollY) / 35.0f;
                    if (dx != 0f || dy != 0f) {
                        nativeMotion(MotionEvent.ACTION_SCROLL, toolType, mx, my, 0, dx, dy);
                        lastScrollX = mx;
                        lastScrollY = my;
                    }
                }
                return true;
            }

            if (action == MotionEvent.ACTION_POINTER_UP && twoFingerScroll) {
                if (event.getPointerCount() <= 2) {
                    twoFingerScroll = false;
                    int remainIdx = (event.getActionIndex() == 0) ? 1 : 0;
                    pointerId = event.getPointerId(remainIdx);
                }
                return true;
            }

            int index = event.findPointerIndex(pointerId);
            if (action == MotionEvent.ACTION_CANCEL || index < 0) {
                if (toolType == MotionEvent.TOOL_TYPE_MOUSE) {
                    nativeMotion(MotionEvent.ACTION_CANCEL, toolType, 0f, 0f, 0, 0f, 0f);
                } else {
                    nativeTouch(3, 0f, 0f);
                }
                captured = false;
                twoFingerScroll = false;
                pointerId = -1;
                return true;
            }

            float x = event.getX(index), y = event.getY(index);
            if (action == MotionEvent.ACTION_MOVE) {
                if (toolType == MotionEvent.TOOL_TYPE_MOUSE) {
                    nativeMotion(action, toolType, x, y, buttonState, 0f, 0f);
                } else {
                    nativeTouch(2, x, y);
                }
            }
            if (action == MotionEvent.ACTION_UP ||
                (action == MotionEvent.ACTION_POINTER_UP &&
                 event.getPointerId(event.getActionIndex()) == pointerId)) {
                if (toolType == MotionEvent.TOOL_TYPE_MOUSE) {
                    nativeMotion(MotionEvent.ACTION_UP, toolType, x, y, buttonState, 0f, 0f);
                } else {
                    nativeTouch(1, x, y);
                }
                captured = false;
                twoFingerScroll = false;
                pointerId = -1;
            }
            return true;
        }
    }

    private static Object invokeTarget(Window.Callback target, Method method, Object[] args) throws Throwable {
        try {
            return method.invoke(target, args);
        } catch (InvocationTargetException ex) {
            Throwable cause = ex.getTargetException();
            if (cause != null) throw cause;
            throw ex;
        }
    }

    private static Object defaultReturnValue(Class<?> ret) {
        if (ret == boolean.class) return Boolean.FALSE;
        if (ret == int.class) return 0;
        if (ret == long.class) return 0L;
        if (ret == float.class) return 0f;
        if (ret == double.class) return 0d;
        if (ret == byte.class) return (byte) 0;
        if (ret == short.class) return (short) 0;
        if (ret == char.class) return (char) 0;
        return null;
    }

    private void installWindowCallback(Activity activity) {
        Window window = activity.getWindow();
        if (window == null) return;
        Window.Callback current = window.getCallback();
        if (current == null || current == proxyCallback) return;
        // Once our proxy is installed, never overwrite originalCallback with another dynamic Proxy.
        if (proxyCallback != null && Proxy.isProxyClass(current.getClass())) return;
        originalCallback = current;
        if (!Proxy.isProxyClass(current.getClass())) {
            baseCallback = current;
        } else {
            baseCallback = activity;
        }
        hookedWindow = new WeakReference<>(window);
        proxyCallback = (Window.Callback) Proxy.newProxyInstance(
            Window.Callback.class.getClassLoader(),
            new Class<?>[]{Window.Callback.class},
            (proxy, method, args) -> {
                if (Boolean.TRUE.equals(inWindowCallback.get())) {
                    Window.Callback fallback = baseCallback;
                    if (fallback != null && fallback != proxy && fallback != originalCallback
                            && !Proxy.isProxyClass(fallback.getClass())) {
                        return invokeTarget(fallback, method, args);
                    }
                    return defaultReturnValue(method.getReturnType());
                }
                inWindowCallback.set(Boolean.TRUE);
                try {
                    String eventMethod = method.getName();
                    if (textEditor != null && "dispatchKeyEvent".equals(eventMethod)) {
                        KeyEvent event = (KeyEvent) args[0];
                        if (event.getKeyCode() == KeyEvent.KEYCODE_BACK) {
                            if (event.getAction() == KeyEvent.ACTION_UP) finishEditor(false);
                            return Boolean.TRUE;
                        }
                        return window.superDispatchKeyEvent(event);
                    }
                    if ("dispatchTouchEvent".equals(eventMethod)
                            && consumeEditorTouch((MotionEvent) args[0])) {
                        return Boolean.TRUE;
                    }
                    if (textEditor == null && "dispatchGenericMotionEvent".equals(eventMethod)
                            && dispatchGenericToNative((MotionEvent) args[0], true)) {
                        return Boolean.TRUE;
                    }
                    return invokeTarget(originalCallback, method, args);
                } finally {
                    inWindowCallback.remove();
                }
            });
        window.setCallback(proxyCallback);
    }

    private void unwrapWindowCallback() {
        Window w = hookedWindow != null ? hookedWindow.get() : null;
        if (w != null && proxyCallback != null && w.getCallback() == proxyCallback && originalCallback != null) {
            w.setCallback(originalCallback);
        }
        hookedWindow = new WeakReference<>(null);
        originalCallback = null;
        baseCallback = null;
        proxyCallback = null;
    }

    private void detach() {
        unwrapWindowCallback();
        finishEditor(false);
        surfaceWidth = 0;
        surfaceHeight = 0;
        if (surface == null) return;
        surface.onPause();
        if (surface.getParent() instanceof ViewGroup)
            ((ViewGroup) surface.getParent()).removeView(surface);
        surface = null;
        captured = false;
        twoFingerScroll = false;
        pointerId = -1;
    }

    private void attach(Activity activity) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        if (owner.get() == activity && surface != null) {
            installWindowCallback(activity);
            surface.onResume();
            return;
        }
        detach();
        owner = new WeakReference<>(activity);
        final OverlayView next = new OverlayView(activity);
        next.setEGLContextClientVersion(3);
        next.setEGLConfigChooser(new GLSurfaceView.EGLConfigChooser() {
            private EGLConfig pick(EGL10 egl, EGLDisplay dpy, int renderableType) {
                int[] spec = new int[]{
                        EGL10.EGL_RED_SIZE, 8,
                        EGL10.EGL_GREEN_SIZE, 8,
                        EGL10.EGL_BLUE_SIZE, 8,
                        EGL10.EGL_ALPHA_SIZE, 8,
                        EGL10.EGL_DEPTH_SIZE, 0,
                        EGL10.EGL_STENCIL_SIZE, 0,
                        EGL10.EGL_RENDERABLE_TYPE, renderableType,
                        EGL10.EGL_NONE
                };
                int[] cnt = new int[1];
                if (!egl.eglChooseConfig(dpy, spec, null, 0, cnt) || cnt[0] <= 0) return null;
                EGLConfig[] cfgs = new EGLConfig[cnt[0]];
                if (!egl.eglChooseConfig(dpy, spec, cfgs, cfgs.length, cnt) || cnt[0] <= 0) return null;
                return cfgs[0];
            }

            @Override
            public EGLConfig chooseConfig(EGL10 egl, EGLDisplay dpy) {
                EGLConfig c = pick(egl, dpy, 0x40); // EGL_OPENGL_ES3_BIT_KHR
                if (c == null) c = pick(egl, dpy, 4); // EGL_OPENGL_ES2_BIT
                if (c == null) {
                    int[] fallback = new int[]{
                            EGL10.EGL_RED_SIZE, 8,
                            EGL10.EGL_GREEN_SIZE, 8,
                            EGL10.EGL_BLUE_SIZE, 8,
                            EGL10.EGL_ALPHA_SIZE, 8,
                            EGL10.EGL_NONE
                    };
                    int[] cnt = new int[1];
                    if (egl.eglChooseConfig(dpy, fallback, null, 0, cnt) && cnt[0] > 0) {
                        EGLConfig[] cfgs = new EGLConfig[cnt[0]];
                        if (egl.eglChooseConfig(dpy, fallback, cfgs, cfgs.length, cnt) && cnt[0] > 0) c = cfgs[0];
                    }
                }
                if (c == null) throw new IllegalArgumentException("No RGBA8888 EGLConfig available");
                return c;
            }
        });
        next.getHolder().setFormat(PixelFormat.TRANSLUCENT);
        next.setZOrderOnTop(true);
        next.setPreserveEGLContextOnPause(true);
        next.setFocusable(false);
        next.setFocusableInTouchMode(false);
        next.setRenderer(new GLSurfaceView.Renderer() {
            private int width, height;
            public void onSurfaceCreated(GL10 gl, EGLConfig config) {
                try {
                    nativeCreate();
                    Log.i(TAG, "SurfaceView: GL context created");
                    if (!loggedSurface) {
                        loggedSurface = true;
                        logHostStep("[STEP 09C] Java Overlay: EGL surface created");
                    }
                } catch (Throwable t) {
                    Log.e(TAG, "GL callback error (onSurfaceCreated)", t);
                }
            }
            public void onSurfaceChanged(GL10 gl, int w, int h) {
                try {
                    width = w;
                    height = h;
                    surfaceWidth = w;
                    surfaceHeight = h;
                } catch (Throwable t) {
                    Log.e(TAG, "GL callback error (onSurfaceChanged)", t);
                }
            }
            public void onDrawFrame(GL10 gl) {
                try {
                    nativeFrame(width, height, editorTop);
                    if (!loggedFirstFrame) {
                        loggedFirstFrame = true;
                        logHostStep("[STEP 09D] Java Overlay: First overlay frame rendered");
                    }
                } catch (Throwable t) {
                    Log.e(TAG, "GL callback error (onDrawFrame)", t);
                }
            }
        });
        next.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
        activity.addContentView(next, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        surface = next;
        installWindowCallback(activity);
        Log.i(TAG, "SurfaceView attached to " + activity.getClass().getName());
        if (!loggedAttach) {
            loggedAttach = true;
            logHostStep("[STEP 09B] Java Overlay: GLSurfaceView attached to Activity");
        }
    }

    @Override
    public void onActivityResumed(Activity activity) {
        resumed = new WeakReference<>(activity);
        if (renderOverlay) {
            try { attach(activity); } catch (Throwable error) { Log.e(TAG, "SurfaceView resume failed", error); }
        }
    }

    @Override
    public void onActivityPaused(Activity activity) {
        if (resumed.get() == activity) resumed.clear();
        if (owner.get() == activity && surface != null) {
            finishEditor(false);
            surface.onPause();
        }
    }

    @Override
    public void onActivityDestroyed(Activity activity) {
        if (resumed.get() == activity) resumed.clear();
        if (owner.get() == activity) { detach(); owner.clear(); }
    }

    @Override public void onActivityCreated(Activity a, Bundle b) {}
    @Override public void onActivityStarted(Activity a) {}
    @Override public void onActivityStopped(Activity a) {}
    @Override public void onActivitySaveInstanceState(Activity a, Bundle b) {}
}
