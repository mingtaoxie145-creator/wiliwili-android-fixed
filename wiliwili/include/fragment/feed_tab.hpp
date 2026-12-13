//
// 精选 / 刷视频
//
// 左侧栏第二个入口：进入后播放推荐流里的视频，
// 上下（手柄十字键 / 左右摇杆）切换上一个/下一个，A 键进入全屏播放。
//

#pragma once

#include <utility>
#include <vector>

#include <borealis/core/animation.hpp>
#include <borealis/core/event.hpp>

#include "api/bilibili/result/home_result.h"
#include "utils/event_helper.hpp"
#include "view/auto_tab_frame.hpp"

class VideoView;
namespace brls {
class Box;
class Label;
}

class FeedTab : public AttachedView {
public:
    FeedTab();

    ~FeedTab() override;

    static brls::View* create();

    brls::View* getDefaultFocus() override;

    void draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
              brls::FrameContext* ctx) override;

    void onCreate() override;

    void onShow() override;

    void onHide() override;

private:
    /// 拉取推荐流（feed_version = CLIENT_SELECTED 即客户端「精选」流）
    void requestList(bool refresh);

    /// 播放列表中的第 i 个视频（startSec > 0 时从该位置开始）
    void playIndex(size_t i, int64_t startSec = 0, bool isRetry = false);

    /// 重新拉流并播放当前视频（用于从播放器页返回 —— 那边退出时会 stop+reset）
    void replayCurrent();

    /// 播放 / 暂停（没有媒体时会重新拉流）
    void togglePlayPause();

    void playNext();

    void playPrev();

    /// 全屏播放当前视频（进真正的播放器页面）
    void openFullscreen();

    /// 纯净模式：隐藏侧栏 / 底部栏 / 所有文字与进度条，视频撑满屏幕，只留弹幕
    void setImmersive(bool on);

    void toggleImmersive();

    /// 刷新标题/UP 主/数据 浮层
    void updateOverlay();

    void onError(const std::string& error);

    /// 上下滑动切换：dir = +1 下一个，-1 上一个（带滑出/滑入动画）
    void switchWithAnimation(int dir);

    /// 刷新弹幕开关按钮上的文字
    void updateDanmakuLabel();

    /// 相对快进/快退（秒，负数回退）；LB/RB 与滑动进度共用
    void seekBy(int64_t seconds);

    /// 显示拖动进度提示（target 秒），hideHint=true 时隐藏
    void updateSeekHint(double target, bool hideHint = false);

    /// 播放迟迟没有开始（取流失败 / 解码失败）时自动跳过
    void scheduleLoadWatchdog(uint64_t seq);

    /// 播放开始后打印一次 mpv 的真实音频状态（排查没声音）
    void scheduleAudioCheck(uint64_t seq, int delayMs);

    /// 播放开始后确认音轨是否真的挂上了，没有则显式 audio-add
    void scheduleAudioAdd(uint64_t seq, int delayMs);

    /// 音轨全部候选都失败时重新拉 playurl 换一批链接
    void retryAudioWithFreshUrl(uint64_t seq);

    /// 内容区右侧会超出屏幕，按可用宽度夹一下
    void clampContentWidth();

    BRLS_BIND(VideoView, video, "feed/video");
    BRLS_BIND(brls::Box, focusBox, "feed/focus");
    /// 描述区容器（滑动切换时做位移/淡出动画）
    BRLS_BIND(brls::Box, infoBox, "feed/info");
    BRLS_BIND(brls::Label, titleLabel, "feed/title");
    BRLS_BIND(brls::Label, upLabel, "feed/up");
    BRLS_BIND(brls::Label, statLabel, "feed/stat");
    BRLS_BIND(brls::Label, indexLabel, "feed/index");
    BRLS_BIND(brls::Box, commentBox, "feed/comment");
    BRLS_BIND(brls::Box, danmakuBox, "feed/danmaku");
    BRLS_BIND(brls::Label, danmakuLabel, "feed/danmaku/label");
    BRLS_BIND(brls::Box, seekBox, "feed/seek/box");
    BRLS_BIND(brls::Label, seekLabel, "feed/seek");

    std::vector<bilibili::RecommendVideoResult> items;

    size_t index = 0;
    int page     = 0;
    bool loadingList = false;
    bool loadingUrl  = false;
    /// 列表翻页后是否要跳到新的一页的第一条
    bool playAfterLoad = false;
    bool destroyed     = false;
    bool hasUrl        = false;
    /// 纯净模式（隐藏所有界面元素，只留视频与弹幕）
    bool immersive     = false;
    /// 进入纯净模式前的布局，退出时还原
    float savedX      = 0;
    float savedWidth  = 0;
    float savedHeight = 0;
    /// 进入纯净模式时被隐藏的外部控件及其原可见性（退出时逐个还原）
    std::vector<std::pair<brls::View*, brls::Visibility>> hiddenViews;
    /// 因为要进播放器页而主动暂停，回来后自动恢复
    bool pausedForPlayer = false;
    /// 返回后到该时间点之前持续确保在播放（播放器退出流程可能再暂停一次）
    int64_t resumeUntilUs = 0;
    /// 进播放器前的播放进度，返回后从这里重新拉流
    int64_t pausedAtProgress = 0;
    /// 本次返回是否已经重新拉过流（避免每帧重复拉流）
    bool replayAfterPlayer = false;
    /// 当前视频的音轨候选地址（base + 各 CDN 备份），用于逐个尝试兜底
    std::vector<std::string> audioCandidates;
    size_t audioTryIndex = 0;
    int audioRetryCount  = 0;
    /// 视频画面加载失败后的重试次数（重试时会换新链接并降低画质）
    int videoRetryAttempts = 0;

    /// 每次 playIndex 递增，用于丢弃过期的异步回调
    uint64_t playSeq = 0;
    /// 本次播放是否真的出画面了
    bool playStarted = false;
    /// 连续跳过次数，避免整页都放不出来时死循环
    int skipCount = 0;
    /// 当前（或正在请求的）视频信息
    std::string currentBvid;
    uint64_t currentCid = 0;

    /// 触摸手势方向（一个识别器里分流，避免互相抢手势）
    enum class GestureMode { NONE, SWITCH, SEEK };
    GestureMode gestureMode = GestureMode::NONE;
    /// 上一次点击的时间（双击暂停用）
    int64_t lastTapUs = 0;
    /// 上次打开播放器页的时间，防止重复压栈
    int64_t lastOpenPlayerUs = 0;
    /// 拖动进度相关状态
    double seekBase  = 0.0;
    double seekSpan  = 120.0;
    int64_t seekHintUntilUs = 0;
    /// 描述区滑动动画的当前位移
    brls::Animatable slideAnim{0.0f};
    /// 防止滑动动画的结束回调递归触发切换
    bool switching = false;

    brls::Event<MpvEventEnum>::Subscription mpvSubscription{};
    bool subscribed = false;
};
