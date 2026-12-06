package dev.aino.bridge;

import android.app.Activity;
import android.content.Context;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsAnimation;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

import java.util.List;
import java.util.concurrent.atomic.AtomicLong;

/**
 * aino 的软键盘桥，与应用的 application_id 无关。
 *
 * 默认配置为 `cfg.ime_java_class = "dev.aino.bridge.AinoImeView"`。
 * 新项目无需修改本文件；嵌入已有工程时也可自定义包名并同步配置类名。
 * aino 通过 RegisterNatives 动态绑定下面的 native 方法，因此**类名与包名
 * 都不写死在库里**。不配置这个类时应用照常运行，只是没有软键盘
 * （硬件键盘仍可打字）。
 *
 * 为什么需要它：Android 11+ 只有"能提供 InputConnection 的 View"才允许弹
 * 软键盘 —— NativeActivity 自带的 NativeContentView 没有实现，纯 C 调
 * ANativeActivity_showSoftInput 会被 ImeTracker 在 PHASE_CLIENT_VIEW_SERVED
 * 拒绝。所以往 decor view 挂一个 1x1 的可聚焦 View，由它 serve
 * InputConnection，IME 的提交文字经 JNI 直接回传 C++（拼音组字提交的
 * 中文整串送达）；退格 / 回车退化成按键事件，走 aino 现有的按键管线。
 */
public class AinoImeView extends View {
    private static volatile AinoImeView instance;
    private static volatile boolean imeAnimating;   // 键盘动画进行中（主线程读写）
    private static final AtomicLong currentGeneration = new AtomicLong();
    private long generation; // native Window 代数；异步 detach 前已发出的旧回调也会被拒绝

    static {
        // NativeActivity 已经加载过应用自己的 .so（manifest 的
        // android.app.lib_name 指定），这里再 loadLibrary 一次只为确保
        // 本类的类加载器能找到它 —— 动态注册由 aino 在 attach 时完成。
        try {
            System.loadLibrary("main");
        } catch (UnsatisfiedLinkError ignored) {
            // 已加载过：忽略
        }
    }

    public AinoImeView(Activity activity) {
        super(activity);
        setFocusable(true);
        setFocusableInTouchMode(true);
    }

    /** 创建并挂到 decor view 上；幂等，应用生命周期只挂一次。
     *  注意这里**不能** requestFocus：本 View 声明了 onCheckIsTextEditor，
     *  一旦聚焦，系统会在窗口获得焦点时自动弹键盘（打开应用即弹）。
     *  焦点改由 showIme() 在用户点输入框时再抢。 */
    public static void attach(final Activity activity, final long generation) {
        currentGeneration.set(generation);
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                if (currentGeneration.get() != generation || activity.isFinishing() || activity.isDestroyed()) return;
                if (instance != null) {
                    if (instance.getContext() == activity && instance.generation == generation) return;
                    release(instance);
                }
                AinoImeView view = new AinoImeView(activity);
                view.generation = generation;
                ViewGroup decor = (ViewGroup) activity.getWindow().getDecorView();
                // 窗口获得焦点时不自动弹键盘（双保险）
                activity.getWindow().setSoftInputMode(
                    android.view.WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_HIDDEN);
                // 键盘高度（ime insets）实时回传 C++：UI 视口随之收缩并上移。
                // API 30+ 注册动画回调：onProgress 在键盘弹收动画的**每一帧**
                // 推送当前高度 —— C++ 端界面得以逐帧跟随键盘平滑移动；
                // 普通监听器只在动画开始就收到终值，会造成界面瞬移。
                if (android.os.Build.VERSION.SDK_INT >= 30) {
                    view.setWindowInsetsAnimationCallback(
                        new WindowInsetsAnimation.Callback(
                            WindowInsetsAnimation.Callback.DISPATCH_MODE_STOP) {
                            @Override public void onPrepare(WindowInsetsAnimation animation) {
                                if (instance == view) imeAnimating = true;
                            }
                            @Override public WindowInsets onProgress(WindowInsets insets,
                                    List<WindowInsetsAnimation> animations) {
                                if (instance == view)
                                    imeInsets(insets.getInsets(WindowInsets.Type.ime()).bottom, view.generation);
                                return insets;
                            }
                            @Override public void onEnd(WindowInsetsAnimation animation) {
                                if (instance != view) return;
                                imeAnimating = false;
                                WindowInsets insets = view.getRootWindowInsets();
                                if (insets != null)
                                    imeInsets(insets.getInsets(WindowInsets.Type.ime()).bottom, view.generation);
                            }
                        });
                }
                view.setOnApplyWindowInsetsListener((v, insets) -> {
                    if (instance == view && !imeAnimating) {
                        imeInsets(android.os.Build.VERSION.SDK_INT >= 30
                            ? insets.getInsets(WindowInsets.Type.ime()).bottom
                            : 0, view.generation);
                    }
                    return insets;
                });
                decor.addView(view, new ViewGroup.LayoutParams(1, 1));
                instance = view;
            }
        });
    }

    public static void showIme(Activity activity, long generation) {
        final AinoImeView view = instance;
        if (view == null || view.getContext() != activity || view.generation != generation ||
                currentGeneration.get() != generation) return;
        // C++ 从胶水线程调这里；View/IMM 操作必须 post 到主线程
        view.post(() -> {
            if (instance != view || currentGeneration.get() != generation || activity.isFinishing() || activity.isDestroyed()) return;
            // 此时才聚焦：IMM 只 serve 焦点 View，弹键盘前必须先抢到焦点
            view.requestFocus();
            InputMethodManager imm = (InputMethodManager)
                activity.getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.showSoftInput(view, 0);
        });
    }

    public static void hideIme(Activity activity, long generation) {
        final AinoImeView view = instance;
        if (view == null || view.getContext() != activity || view.generation != generation) return;
        view.post(() -> {
            if (instance != view || currentGeneration.get() != generation) return;
            view.clearFocus();
            InputMethodManager imm = (InputMethodManager)
                activity.getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.hideSoftInputFromWindow(view.getWindowToken(), 0);
        });
    }

    /** 释放本 Activity 的编辑桥；旧视图的回调不能继续向新窗口提交内容。 */
    public static void detach(Activity activity, long generation) {
        currentGeneration.compareAndSet(generation, 0); // 同步封闭本代数，包括尚未运行的 attach
        // attach 可能已通过代数检查、仍在 UI 线程创建而尚未发布 instance。
        // 无条件排入同一个 UI 队列，在执行时查找本代视图，不能在此处漏掉清理。
        activity.runOnUiThread(() -> {
            final AinoImeView view = instance;
            if (view != null && view.getContext() == activity && view.generation == generation)
                release(view);
        });
    }

    private static void release(AinoImeView view) {
        if (instance == view) {
            instance = null;
            imeAnimating = false;
        }
        view.clearFocus();
        InputMethodManager imm = (InputMethodManager)
            view.getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null) imm.hideSoftInputFromWindow(view.getWindowToken(), 0);
        if (view.getParent() instanceof ViewGroup)
            ((ViewGroup) view.getParent()).removeView(view);
    }

    @Override protected void onDetachedFromWindow() {
        if (instance == this) {
            instance = null;
            imeAnimating = false;
        }
        super.onDetachedFromWindow();
    }

    @Override public boolean onCheckIsTextEditor() { return true; }

    @Override public InputConnection onCreateInputConnection(EditorInfo outAttrs) {
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT;
        outAttrs.imeOptions = EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_ACTION_DONE;
        return new ImeConnection(this, false);
    }

    /** IME 的提交文字回传 C++，由 RegisterNatives 绑定。 */
    public static native void imeCommitText(String text, long generation);

    /** 退格 / 回车等作为按键注入（对应 AKEYCODE_DEL / AKEYCODE_ENTER）。 */
    public static native void imeKey(int keycode, long generation);

    /** 删除选区两侧的实际长度；false 使用 UTF-16 单元，true 使用 Unicode 码点。 */
    public static native void imeDeleteSurrounding(int beforeLength, int afterLength, boolean codePoints, long generation);

    /** 键盘可见高度（ime insets 的 bottom）回传，C++ 据此收缩视口。 */
    public static native void imeInsets(int bottom, long generation);

    /** 不带按键翻译的 InputConnection：文本与按键直接转发，组字串吞掉
     *  （P1 不画组字预览，只取 IME 的最终提交结果）。 */
    private static final class ImeConnection extends BaseInputConnection {
        private final AinoImeView owner;

        ImeConnection(AinoImeView view, boolean fullEditor) {
            super(view, fullEditor);
            owner = view;
        }

        private boolean active() {
            Activity activity = (Activity) owner.getContext();
            return instance == owner && currentGeneration.get() == owner.generation &&
                    !activity.isFinishing() && !activity.isDestroyed();
        }

        @Override public boolean commitText(CharSequence text, int newCursorPosition) {
            if (!active()) return false;
            imeCommitText(text.toString(), owner.generation);
            return true;
        }

        @Override public boolean setComposingText(CharSequence text, int newCursorPosition) {
            return true;   // 组字过程不显示，只取最终提交
        }

        @Override public boolean setComposingRegion(int start, int end) {
            return true;
        }

        @Override public boolean deleteSurroundingText(int beforeLength, int afterLength) {
            if (!active() || beforeLength < 0 || afterLength < 0) return false;
            if (beforeLength != 0 || afterLength != 0)
                imeDeleteSurrounding(beforeLength, afterLength, false, owner.generation);
            return true;
        }

        @Override public boolean deleteSurroundingTextInCodePoints(int beforeLength, int afterLength) {
            if (!active() || beforeLength < 0 || afterLength < 0) return false;
            if (beforeLength != 0 || afterLength != 0)
                imeDeleteSurrounding(beforeLength, afterLength, true, owner.generation);
            return true;
        }

        @Override public boolean performEditorAction(int actionCode) {
            if (!active()) return false;
            imeKey(KeyEvent.KEYCODE_ENTER, owner.generation);
            return true;
        }
    }
}
