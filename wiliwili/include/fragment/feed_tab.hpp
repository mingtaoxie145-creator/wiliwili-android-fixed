//
// 精选 / 刷视频
//
// 左侧栏第二个入口：进入后全屏播放推荐流里的视频，
// 按上/下（手柄十字键或左摇杆）切换上一个/下一个视频。
//

#pragma once

#include <vector>

#include <borealis/core/event.hpp>

#include "api/bilibili/result/home_result.h"
#include "utils/event_helper.hpp"
#include "view/auto_tab_frame.hpp"

class VideoView;
namespace brls {
class Label;
}

class FeedTab : public AttachedView {
public:
    FeedTab();

    ~FeedTab() override;

    static brls::View* create();

    void onCreate() override;

    void onShow() override;

    void onHide() override;

private:
    /// 拉取推荐流（feed_version = CLIENT_SELECTED 即客户端「精选」流）
    void requestList(bool refresh);

    /// 播放列表中的第 i 个视频
    void playIndex(size_t i);

    void playNext();

    void playPrev();

    /// 刷新标题/UP 主/数据 浮层
    void updateOverlay();

    void onError(const std::string& error);

    BRLS_BIND(VideoView, video, "feed/video");
    BRLS_BIND(brls::Label, titleLabel, "feed/title");
    BRLS_BIND(brls::Label, upLabel, "feed/up");
    BRLS_BIND(brls::Label, statLabel, "feed/stat");
    BRLS_BIND(brls::Label, indexLabel, "feed/index");

    std::vector<bilibili::RecommendVideoResult> items;

    size_t index    = 0;
    int page        = 0;
    bool loadingList = false;
    bool loadingUrl  = false;
    /// 列表翻页后是否要跳到新的一页的第一条
    bool playAfterLoad = false;
    bool destroyed     = false;
    bool hasUrl        = false;

    brls::Event<MpvEventEnum>::Subscription mpvSubscription{};
    bool subscribed = false;
};
