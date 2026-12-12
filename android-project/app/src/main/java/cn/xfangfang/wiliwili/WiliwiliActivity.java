package cn.xfangfang.wiliwili;

import android.os.Build;
import android.os.Bundle;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

import org.libsdl.app.BorealisHandler;
import org.libsdl.app.PlatformUtils;
import org.libsdl.app.SDLActivity;

public class WiliwiliActivity extends SDLActivity
{

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // 挖孔模式只能改窗口属性，此时 DecorView 尚未创建，
        // 不能在 super.onCreate() 之前碰 InsetsController。
        applyCutoutMode();

        super.onCreate(savedInstanceState);

        // DecorView 已创建，现在可以取消系统栏占位、隐藏系统栏，
        // 让画面真正铺满到挖孔/导航栏区域。
        applyEdgeToEdge();

        // Receive brightness changes from borealis
        PlatformUtils.borealisHandler = new BorealisHandler();
    }

    /**
     * 允许绘制到屏幕挖孔（摄像头）区域。API 28 起才有该模式。
     * 横屏时系统默认会把挖孔所在的整条短边让出来，表现为一条黑边、UI 没铺满。
     */
    private void applyCutoutMode() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.P) return;
        try {
            WindowManager.LayoutParams attrs = getWindow().getAttributes();
            attrs.layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(attrs);
        } catch (Throwable ignored) {
            // 个别定制 ROM 上属性可能不可用，忽略即可
        }
    }

    /**
     * API 30+ 走 edge-to-edge：窗口不再为系统栏让位，并隐藏系统栏。
     * 必须在 super.onCreate() 之后调用（需要 DecorView 已经存在）。
     */
    private void applyEdgeToEdge() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return;
        try {
            getWindow().setDecorFitsSystemWindows(false);
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.systemBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } catch (Throwable ignored) {
            // 忽略：SDL 自身也会设置沉浸式标志
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();

        // borealis heavily uses static variables, the activity cannot be
        // recreated in place under SDL2, force exit instead (same as the
        // borealis demo project)
        System.exit(0);
    }

    @Override
    protected String[] getLibraries() {
        // Load SDL2, prebuilt libmpv and the wiliwili app (SDL_main)
        return new String[] {
                "SDL2",
                "mpv",
                "wiliwili"
        };
    }

}
