//
// 精选 / 刷视频
//

#include "fragment/feed_tab.hpp"

#include <string>
#include <vector>

#include <borealis.hpp>

#include "bilibili.h"
#include "bilibili/result/video_detail_result.h"
#include "utils/number_helper.hpp"
#include "view/mpv_core.hpp"
#include "view/video_view.hpp"

using namespace brls;

namespace {

// B 站常规 AAC 音轨编号：High → Medium → Low
const int AAC_AUDIO_IDS[] = {30280, 30232, 30216};

// 从音轨里挑一条能解码的：优先 AAC；杜比全景声(30250, AC-4)本项目 libmpv 解不出来，
// 无损(30251, FLAC) 只作最后兜底。
const bilibili::DashMedia* chooseAudio(const std::vector<bilibili::DashMedia>& audios) {
    if (audios.empty()) return nullptr;
    for (int id : AAC_AUDIO_IDS) {
        for (auto& a : audios) {
            if (a.id == id) return &a;
        }
    }
    for (auto& a : audios) {
        if (a.id != 30250) return &a;
    }
    return &audios.front();
}

std::string formatDuration(int seconds) {
    if (seconds <= 0) return "";
    int m = seconds / 60;
    int s = seconds % 60;
    return (m < 10 ? "0" : "") + std::to_string(m) + ":" + (s < 10 ? "0" : "") + std::to_string(s);
}

}  // namespace

FeedTab::FeedTab() {
    this->inflateFromXMLRes("xml/fragment/feed_tab.xml");
    this->setFocusable(true);
}

FeedTab::~FeedTab() {
    destroyed = true;
    if (subscribed) {
        MPV_E->unsubscribe(mpvSubscription);
        subscribed = false;
    }
}

View* FeedTab::create() { return new FeedTab(); }

void FeedTab::onCreate() {
    // 手柄十字键 / 左右摇杆（borealis 会把摇杆方向映射成 NAV 按钮）
    this->registerTabAction(
        "上一个视频", brls::ControllerButton::BUTTON_NAV_UP,
        [this](View* view) {
            this->playPrev();
            return true;
        },
        false, true);
    this->registerTabAction(
        "下一个视频", brls::ControllerButton::BUTTON_NAV_DOWN,
        [this](View* view) {
            this->playNext();
            return true;
        },
        false, true);

    // 播完自动切下一个
    mpvSubscription = MPV_E->subscribe([this](MpvEventEnum event) {
        if (event != MpvEventEnum::END_OF_FILE || destroyed) return;
        brls::sync([this]() { this->playNext(); });
    });
    subscribed = true;

    this->requestList(true);
}

void FeedTab::onShow() {
    if (hasUrl) this->video->resume();
}

void FeedTab::onHide() {
    if (hasUrl) this->video->pause();
}

void FeedTab::requestList(bool refresh) {
    if (loadingList || destroyed) return;
    loadingList = true;
    page        = refresh ? 1 : page + 1;
    const size_t before = items.size();
    brls::Logger::info("feed: request page {} ({} local items)", page, before);

    bilibili::BilibiliClient::get_recommend(
        page, 10, refresh ? 3 : 4, "CLIENT_SELECTED", 0, 0,
        [this, before](bilibili::RecommendVideoListResultWrapper wrapper) {
            brls::sync([this, wrapper, before]() {
                if (destroyed) return;
                loadingList = false;
                for (auto& item : wrapper.item) {
                    if (item.business_info.is_ad) continue;  // 跳过广告
                    if (item.cid == 0 || item.bvid.empty()) continue;
                    items.push_back(item);
                }
                brls::Logger::info("feed: {} items now", items.size());
                if (items.empty()) {
                    this->onError("推荐列表为空，稍后再试");
                    return;
                }
                if (before == 0) {
                    this->playIndex(0);
                } else if (playAfterLoad) {
                    playAfterLoad = false;
                    this->playIndex(before);
                }
            });
        },
        [this](const std::string& error, int code) {
            brls::Logger::error("feed: list error {} {}", code, error);
            brls::sync([this, error]() {
                if (destroyed) return;
                loadingList = false;
                this->onError(error);
            });
        });
}

void FeedTab::playIndex(size_t i) {
    if (destroyed || items.empty()) return;
    if (i >= items.size()) i = items.size() - 1;
    index = i;
    this->updateOverlay();

    const size_t target = i;
    const std::string bvid = items[i].bvid;
    const uint64_t cid      = items[i].cid;

    loadingUrl = true;
    bilibili::BilibiliClient::get_video_url(
        bvid, cid, 80,
        [this, target, bvid](bilibili::VideoUrlResult result) {
            brls::sync([this, target, bvid, result]() {
                if (destroyed || target != index) return;
                loadingUrl = false;

                // 选码率最高的一路视频流
                std::string url;
                std::vector<std::string> backups;
                int bestId = -1;
                for (auto& stream : result.dash.video) {
                    if (stream.base_url.empty()) continue;
                    if (stream.id > bestId) {
                        bestId = stream.id;
                        url    = stream.base_url;
                        backups = stream.backup_url;
                    }
                }
                if (url.empty() && !result.durl.empty()) {
                    url = result.durl.front().url;
                }
                if (url.empty()) {
                    this->onError("无法获取播放地址");
                    return;
                }

                std::vector<std::string> audios;
                if (auto audio = chooseAudio(result.dash.audio)) {
                    audios.emplace_back(audio->base_url);
                    audios.insert(audios.end(), audio->backup_url.begin(), audio->backup_url.end());
                }

                brls::Logger::info("feed: play {}/{} {} q={}", index + 1, items.size(), bvid, bestId);
                this->video->setUrl(url, 0, -1, audios);
                for (auto& b : backups) {
                    this->video->setBackupUrl(b, 0, -1, audios);
                }
                hasUrl = true;
                this->video->hideOSD();
            });
        },
        [this](const std::string& error, int code) {
            brls::Logger::error("feed: url error {} {}", code, error);
            brls::sync([this, error]() {
                if (destroyed) return;
                loadingUrl = false;
                this->onError(error);
            });
        });
}

void FeedTab::playNext() {
    if (items.empty()) {
        // 首次加载失败时可以按“下”重试
        this->requestList(true);
        return;
    }
    if (index + 1 >= items.size()) {
        // 已经到最后一条，翻页并跳到新的一页
        playAfterLoad = true;
        this->requestList(false);
        return;
    }
    this->playIndex(index + 1);
    // 快到头时预取下一页
    if (index + 2 >= items.size() && !loadingList) {
        this->requestList(false);
    }
}

void FeedTab::playPrev() {
    if (items.empty() || index == 0) return;
    this->playIndex(index - 1);
}

void FeedTab::updateOverlay() {
    if (items.empty() || !titleLabel) return;
    auto& item = items[index];

    this->titleLabel->setText(item.title);

    std::string sub = "@" + item.owner.name;
    std::string dur = formatDuration(item.duration);
    if (!dur.empty()) sub += "  ·  " + dur;
    this->upLabel->setText(sub);

    this->statLabel->setText(wiliwili::num2w((size_t)item.stat.view) + " 播放  ·  " +
                             wiliwili::num2w((size_t)item.stat.danmaku) + " 弹幕");

    this->indexLabel->setText(std::to_string(index + 1) + " / " + std::to_string(items.size()));
}

void FeedTab::onError(const std::string& error) {
    if (!titleLabel) return;
    this->titleLabel->setText(error);
    this->upLabel->setText(items.empty() ? "按“下”重试" : "");
    this->statLabel->setText("");
}
