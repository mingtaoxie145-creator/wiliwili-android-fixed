//
// 精选 / 刷视频
//

#include "fragment/feed_tab.hpp"

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <borealis.hpp>

#include "bilibili.h"
#include "bilibili/result/video_detail_result.h"
#include "utils/activity_helper.hpp"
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

View* FeedTab::getDefaultFocus() { return this->focusBox ? this->focusBox : this; }

void FeedTab::onCreate() {
    // 按键都挂在透明覆盖层上（视频控件不抢焦点，画面更稳）
    if (this->focusBox) {
        // 点一下覆盖层 / 按 A 也进全屏
        this->focusBox->registerClickAction([this](View* view) {
            this->openFullscreen();
            return true;
        });
        this->focusBox->registerAction(
            "上一个视频", brls::ControllerButton::BUTTON_NAV_UP,
            [this](View* view) {
                this->playPrev();
                return true;
            },
            false, true);
        this->focusBox->registerAction(
            "下一个视频", brls::ControllerButton::BUTTON_NAV_DOWN,
            [this](View* view) {
                this->playNext();
                return true;
            },
            false, true);
        this->focusBox->registerAction(
            "全屏播放", brls::ControllerButton::BUTTON_A,
            [this](View* view) {
                this->openFullscreen();
                return true;
            },
            false, false);
    }

    // 同一套动作也挂在 Tab 上：焦点在页面内任何位置（含自动恢复焦点的情况）都能响应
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
    this->registerTabAction(
        "全屏播放", brls::ControllerButton::BUTTON_A,
        [this](View* view) {
            this->openFullscreen();
            return true;
        },
        false, false);

    // 播完自动切下一个；出画面后重置跳过计数
    mpvSubscription = MPV_E->subscribe([this](MpvEventEnum event) {
        if (destroyed) return;
        switch (event) {
            case MpvEventEnum::START_FILE:
            case MpvEventEnum::UPDATE_PROGRESS:
                this->playStarted = true;
                this->skipCount   = 0;
                break;
            case MpvEventEnum::END_OF_FILE:
                brls::sync([this]() { this->playNext(); });
                break;
            default:
                break;
        }
    });
    subscribed = true;

    this->requestList(true);
}

void FeedTab::onShow() {
    if (hasUrl && pausedForPlayer) {
        pausedForPlayer = false;
        this->video->resume();
    } else if (hasUrl) {
        this->video->resume();
    }
    // 视频控件不可聚焦，把焦点固定在覆盖层上，保证上下切换的按键能落到本页。
    // 需要在下一帧再给一次：切换 Tab 时 AutoTabFrame 会把焦点还给侧栏图标。
    if (this->focusBox) {
        brls::sync([this]() {
            if (this->destroyed || !this->focusBox) return;
            brls::Application::giveFocus(this->focusBox);
        });
    }
}

void FeedTab::onHide() {
    if (hasUrl) this->video->pause();
}

void FeedTab::openFullscreen() {
    if (items.empty() || currentBvid.empty()) return;
    int64_t progress = (int64_t) MPVCore::instance().video_progress;
    brls::Logger::info("feed: open fullscreen player {} cid {} at {}", currentBvid, currentCid, progress);
    this->video->pause();
    pausedForPlayer = true;
    Intent::openBV(currentBvid, currentCid, (int)progress);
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
                    this->onError("推荐列表为空，按“下”重试");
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

    const uint64_t seq     = ++playSeq;
    const size_t target    = i;
    const std::string bvid = items[i].bvid;
    const uint64_t cid     = items[i].cid;
    currentBvid            = bvid;
    currentCid             = cid;
    playStarted            = false;
    loadingUrl             = true;

    brls::Logger::info("feed: request url {}/{} {}", index + 1, items.size(), bvid);

    bilibili::BilibiliClient::get_video_url(
        bvid, cid, 80,
        [this, target, seq, bvid](bilibili::VideoUrlResult result) {
            brls::sync([this, target, seq, bvid, result]() {
                if (destroyed || seq != playSeq) return;
                loadingUrl = false;

                // 选码率最高的一路视频流
                std::string url;
                std::vector<std::string> backups;
                int bestId = -1;
                for (auto& stream : result.dash.video) {
                    if (stream.base_url.empty()) continue;
                    if (stream.id > bestId) {
                        bestId  = stream.id;
                        url     = stream.base_url;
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
                this->scheduleLoadWatchdog(seq);
            });
        },
        [this, seq](const std::string& error, int code) {
            brls::Logger::error("feed: url error {} {}", code, error);
            brls::sync([this, seq, error]() {
                if (destroyed || seq != playSeq) return;
                loadingUrl = false;
                this->onError(error);
            });
        });
}

void FeedTab::scheduleLoadWatchdog(uint64_t seq) {
    // 取流成功但 mpv 迟迟没有画面（CDN 403 / 解码失败 / 网络中断）时自动跳过，
    // 避免出现「有标题、有进度，但画面全白」的状态。
    std::thread([this, seq]() {
        std::this_thread::sleep_for(std::chrono::seconds(8));
        brls::sync([this, seq]() {
            if (destroyed || seq != playSeq) return;
            if (playStarted) return;
            brls::Logger::error("feed: no picture after 8s, skip");
            ++skipCount;
            if (skipCount <= 3) {
                this->playNext();
            } else {
                this->onError("连续多个视频无法播放，按“下”重试");
            }
        });
    }).detach();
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
