//
// 精选 / 刷视频
//

#include "fragment/feed_tab.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include <borealis.hpp>
#include <borealis/core/touch/pan_gesture.hpp>
#include <borealis/core/touch/tap_gesture.hpp>
#include <borealis/views/applet_frame.hpp>

#include "bilibili.h"
#include "bilibili/result/video_detail_result.h"
#include "utils/activity_helper.hpp"
#include "view/danmaku_core.hpp"
#include "utils/number_helper.hpp"
#include "view/mpv_core.hpp"
#include "view/video_view.hpp"

using namespace brls;

namespace {

// B 站常规 AAC 音轨编号：High → Medium → Low
const int AAC_AUDIO_IDS[] = {30280, 30232, 30216};


// 同一份音轨在多个镜像域名上都有。实测某些节点在特定网络下**连不通**
// （mpv 日志里是 "Failed to open"/"Can not open external file"），换一个镜像域名
// 往往就能取到。这里给候选列表补充"换镜像域名、保留路径与签名参数"的变体，
// 作为最后兜底（签名里的 os/og 与新域名不一致时会被拒，失败了也无副作用）。
const char* AUDIO_MIRROR_HOSTS[] = {
    "upos-sz-mirrorali.bilivideo.com", "upos-sz-mirrorhw.bilivideo.com",
    "upos-sz-mirrorcos.bilivideo.com", "upos-sz-mirror08c.bilivideo.com",
};

// mpv 里的 ffmpeg 用 mbedtls，和部分 B 站 CDN 节点 TLS 握手失败
// （日志：mbedtls_ssl_handshake returned -0x6600 → Failed to open）。
// 这些节点同时支持明文 HTTP，把 scheme 换成 http 就能绕开握手问题。
std::string httpVariant(const std::string& url) {
    if (url.rfind("https://", 0) == 0) return "http://" + url.substr(8);
    return "";
}

void appendMirrorVariants(const std::string& url, std::vector<std::string>& out) {
    auto schemePos = url.find("://");
    if (schemePos == std::string::npos) return;
    auto hostStart = schemePos + 3;
    auto pathPos   = url.find('/', hostStart);
    if (pathPos == std::string::npos) return;
    std::string prefix = url.substr(0, hostStart);
    std::string host   = url.substr(hostStart, pathPos - hostStart);
    std::string rest   = url.substr(pathPos);
    if (host.find("bilivideo") == std::string::npos) return;
    for (auto* h : AUDIO_MIRROR_HOSTS) {
        std::string v = prefix + h + rest;
        if (v == url) continue;
        if (std::find(out.begin(), out.end(), v) == out.end()) out.emplace_back(v);
    }
}

// 从 playurl 结果里挑一条「本项目 libmpv 真能解」的音轨，并把它所有可用 url 收集起来。
// 注意：杜比视频的音频不在 dash.audio 里，而在 dash.dolby_audio；Hi-Res 在 dash.flac_audio。
// 之前只看 dash.audio，遇到这类视频就变成「只放视频、完全没有音轨」，也就是没声音。
//
// 优先级：AAC > 普通杜比(E-AC-3) > FLAC > dash.audio 里其它非 AC-4 的音轨。
// 杜比全景声（dolby_type == 2 / AC-4）直接跳过：libmpv 没有 ac4 解码器，选中必然静音。
void collectAudioUrls(const bilibili::VideoUrlResult& result, std::vector<std::string>& urls,
                      std::string& picked) {
    auto add = [&urls, &picked](const bilibili::DashMedia& m, const char* tag) {
        if (m.base_url.empty()) return false;
        // 第一项作为 --audio-file 直接交给 mpv；其余 CDN 备份留作兜底，
        // 播放起来后如果发现没有音轨（aid=0），再按顺序用 audio-add 逐个重试。
        auto push = [&urls](const std::string& u) {
            if (u.empty()) return;
            if (std::find(urls.begin(), urls.end(), u) == urls.end()) urls.emplace_back(u);
        };
        push(m.base_url);
        // 紧跟着放它的 http 版本：https 握手失败的节点用 http 往往就能取到
        push(httpVariant(m.base_url));
        for (auto& b : m.backup_url) {
            push(b);
            push(httpVariant(b));
        }
        picked = fmt::format("{} id={} bw={} urls={}", tag, m.id, m.bandwidth, urls.size());
        // 追加镜像域名变体（放在最后，只在原始地址都失败时才会被用到）
        appendMirrorVariants(m.base_url, urls);
        return true;
    };

    // 1) 标准 AAC
    for (int id : AAC_AUDIO_IDS) {
        for (auto& a : result.dash.audio) {
            if (a.id == id && add(a, "aac")) return;
        }
    }
    // 2) 普通杜比（E-AC-3，可解）；全景声跳过
    if (result.dash.dolby_type != 2 && !result.dash.dolby_audio.empty()) {
        const bilibili::DashMedia* best = &result.dash.dolby_audio.front();
        for (auto& dm : result.dash.dolby_audio) {
            if (dm.bandwidth > best->bandwidth) best = &dm;
        }
        if (add(*best, "dolby")) return;
    }
    // 3) Hi-Res 无损（FLAC，可解）
    if (result.dash.has_flac && add(result.dash.flac_audio, "flac")) return;
    // 4) dash.audio 里剩下的（跳过 AC-4 30250）
    for (auto& a : result.dash.audio) {
        if (a.id != 30250 && add(a, "other")) return;
    }
    brls::Logger::error("feed: no decodable audio track (audio={} dolby={} type={} flac={})",
                        result.dash.audio.size(), result.dash.dolby_audio.size(), result.dash.dolby_type,
                        result.dash.has_flac);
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

    // 焦点层只是用来接管按键，不能画焦点背景：borealis 默认会在获得焦点的
    // View 上铺一层背景色，整块盖住视频（表现为「标题在、画面全白」）。
    if (this->focusBox) {
        this->focusBox->setHideHighlightBackground(true);
        this->focusBox->setHideHighlight(true);
        this->focusBox->setHideClickAnimation(true);
    }
    // 精选页用普通（非 TV 大按钮）样式，否则底部控件按大屏尺寸排布会被切掉
    if (this->video) {
        this->video->setTvControlMode(false);
        this->video->setHideHighlightBackground(true);
        // 精选页不要播放器那套 OSD：暂停时中央的三角形、底部进度条都在里面
        this->video->setHideOSDAlways(true);
        this->video->hideVideoProgressSlider();
        this->video->hideCenterHint();
        this->video->hideStatusLabel();
        this->video->hideHighlightLineSetting();
        this->video->hideBottomLineSetting();
        VideoView::HIGHLIGHT_PROGRESS_BAR = false;
    }

    // 滑动切换动画：描述区跟着手指位移并淡出，切换后在另一侧滑入
    this->slideAnim.setTickCallback([this]() {
        if (!this->infoBox) return;
        float v = this->slideAnim.getValue();
        this->infoBox->setTranslationY(v);
        float a = 1.0f - std::min(1.0f, std::fabs(v) / 120.0f);
        this->infoBox->setAlpha(a < 0.05f ? 0.05f : a);
    });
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

// 精选页不显示播放器自带的 OSD（它只在聚焦视频时出现，而且底部一排会被屏幕切掉），
// 这里自己在浮层下方画一条进度条 + 时间，保证任何状态下都能看到播放进度。
void FeedTab::draw(NVGcontext* vg, float x, float y, float width, float height, brls::Style style,
                   brls::FrameContext* ctx) {
    // 从播放器页返回时：这里每帧都会执行，正好用来检测「已经回到主界面」并恢复播放。
    // 播放器页退出时会 MPVCore::stop() + reset()，回来时 mpv 已经没有文件和音轨了，
    // 单纯 resume() 是空操作（这也是「按 X 也不播放」的原因）——所以要重新拉流。
    const brls::Time nowUs = brls::getCPUTimeUsec();
    // 持续记录播放进度：进播放器 / 拉流失败重试时都用它作为续播位置
    if (this->hasUrl && MPVCore::instance().duration > 0) {
        int64_t p = (int64_t) MPVCore::instance().video_progress;
        if (p > 0) this->pausedAtProgress = p;
    }
    if (this->pausedForPlayer && brls::Application::getActivitiesStack().size() <= 1) {
        // 播放器页退出时一定会 MPVCore::stop() + reset()（logout 日志里能看到返回瞬间
        // 紧跟 MPV_STOP）。而 mpv 的 duration 属性在 stop 之后仍然保留旧值，
        // 用 duration 判断「文件还在不在」是不可靠的 —— 所以这里直接无条件重新拉流。
        this->pausedForPlayer   = false;
        this->resumeUntilUs     = 0;
        this->replayAfterPlayer = true;
        brls::Logger::info("feed: back from player -> replay from {}", this->pausedAtProgress);
        this->replayCurrent();
    }

    // 纯净模式什么都不额外绘制：mpv 的画面在界面之前画，这里再铺色会把它盖住。
    // 侧栏用 GONE 隐藏（根节点是 grow 布局，隐藏后内容区自动变宽，不需要手改尺寸）。

    AttachedView::draw(vg, x, y, width, height, style, ctx);
}

void FeedTab::seekBy(int64_t seconds) {
    auto& core = MPVCore::instance();
    if (core.duration <= 0 || !this->hasUrl) return;
    int64_t cur = (int64_t) core.video_progress;
    int64_t tgt = cur + seconds;
    if (tgt < 0) tgt = 0;
    if (tgt > (int64_t) core.duration) tgt = (int64_t) core.duration - 1;
    brls::Logger::info("feed: seek {} {} -> {}", seconds > 0 ? "+" : "", seconds, tgt);
    core.seek(tgt);
    this->updateSeekHint((double) tgt);
}

void FeedTab::updateSeekHint(double target, bool hideHint) {
    if (!this->seekBox || !this->seekLabel) return;
    if (hideHint) {
        this->seekBox->setVisibility(brls::Visibility::GONE);
        return;
    }
    auto& core = MPVCore::instance();
    double dur = core.duration;
    this->seekLabel->setText(formatDuration((int) target) + " / " + formatDuration((int) dur));
    this->seekBox->setVisibility(brls::Visibility::VISIBLE);
}

void FeedTab::updateDanmakuLabel() {
    if (!this->danmakuLabel) return;
    this->danmakuLabel->setText(DanmakuCore::DANMAKU_ON ? "弹幕开" : "弹幕关");
}

void FeedTab::switchWithAnimation(int dir) {
    if (items.empty() || this->switching) return;
    this->switching = true;
    // dir > 0：手指上滑 → 旧内容向上滑出，新内容从下方滑入
    const float H = 150.0f;
    this->slideAnim.reset(0.0f);
    this->slideAnim.addStep(-dir * H, 130, brls::EasingFunction::quadraticOut);
    // 注意：必须在回调里换掉 endCallback，否则第二次动画结束又会触发切换，
    // 变成「一直疯狂切视频」的循环。
    this->slideAnim.setEndCallback([this, dir, H](bool finished) {
        if (!finished) {
            this->switching = false;
            return;
        }
        if (dir > 0) {
            this->playNext();
        } else {
            this->playPrev();
        }
        this->slideAnim.reset(dir * H);
        this->slideAnim.addStep(0.0f, 170, brls::EasingFunction::quadraticOut);
        this->slideAnim.setEndCallback([this](bool) { this->switching = false; });
        this->slideAnim.start();
    });
    this->slideAnim.start();
}

void FeedTab::clampContentWidth() {
    // 尺寸完全交给布局：根节点用 grow="1.0" 占满「侧栏之外剩下的宽度」。
    // 不要手动设置绝对宽度——一旦设了绝对宽度，grow 就失效了，
    // 隐藏再恢复侧栏之后内容区会一直停在满屏宽度，把侧栏整个盖住。
    if (this->immersive) return;
    float available = brls::Application::contentWidth - this->getX();
    if (available > 0 && std::fabs(this->getWidth() - available) > 2.0f) {
        brls::Logger::debug("feed: width {} expected {}", this->getWidth(), available);
    }
}

void FeedTab::onCreate() {
    // 按键都挂在透明覆盖层上（视频控件不抢焦点，画面更稳）
    if (this->focusBox) {
        // 点一下覆盖层 / 按 A 也进全屏
        this->focusBox->registerClickAction([this](View* view) {
            this->openFullscreen();
            return true;
        });
        // 上下切换：行为挂在 NAV_UP/NAV_DOWN 上（隐藏提示），
        // 另外用 BUTTON_UP/BUTTON_DOWN 注册同样的行为来提供"提示图标"——
        // borealis 的字形表里没有 NAV_* 的条目，会画成默认方块字形（看起来方向是错的）。
        this->focusBox->registerAction(
            "上一个视频", brls::ControllerButton::BUTTON_NAV_UP,
            [this](View* view) {
                this->playPrev();
                return true;
            },
            true, true);
        this->focusBox->registerAction(
            "下一个视频", brls::ControllerButton::BUTTON_NAV_DOWN,
            [this](View* view) {
                this->playNext();
                return true;
            },
            true, true);
        // BUTTON_UP/DOWN 的字形在底部提示栏的字体里不存在（会画成空框），所以也隐藏掉；
        // 上下切换用滑动/摇杆即可，提示栏只保留 X / Y。
        this->focusBox->registerAction(
            "上一个视频", brls::ControllerButton::BUTTON_UP,
            [this](View* view) {
                this->playPrev();
                return true;
            },
            true, true);
        this->focusBox->registerAction(
            "下一个视频", brls::ControllerButton::BUTTON_DOWN,
            [this](View* view) {
                this->playNext();
                return true;
            },
            true, true);
        // A：全屏（行为保留，提示不显示）
        this->focusBox->registerAction(
            "全屏播放", brls::ControllerButton::BUTTON_A,
            [this](View* view) {
                this->openFullscreen();
                return true;
            },
            true, false);
        // 按左回到左侧栏：焦点一旦回到侧栏项，上下就是正常选择侧栏项目
        this->focusBox->registerAction(
            "左侧栏", brls::ControllerButton::BUTTON_NAV_LEFT,
            [this](View* view) {
                auto* tab = this->getTabBar();
                if (tab) brls::Application::giveFocus(tab);
                return true;
            },
            true, true);
        // Y：纯净模式开关（清空所有 UI，只留视频与弹幕）
        this->focusBox->registerAction(
            "清空界面", brls::ControllerButton::BUTTON_Y,
            [this](View* view) {
                this->toggleImmersive();
                return true;
            },
            false, false);
        // X：播放 / 暂停（精选页没有播放器自带的控制条，这里给一个按键）
        this->focusBox->registerAction(
            "播放/暂停", brls::ControllerButton::BUTTON_X,
            [this](View* view) {
                this->togglePlayPause();
                return true;
            },
            false, false);
        // 纯净模式下 B 先退出纯净模式；非纯净模式交回默认（返回）
        this->focusBox->registerAction(
            "退出纯净模式", brls::ControllerButton::BUTTON_B,
            [this](View* view) {
                if (!this->immersive) return false;
                this->setImmersive(false);
                return true;
            },
            true, false);
    }

    // 注意：上下切换只注册在焦点层上，不要再注册到 Tab（AttachedView::registerTabAction
    // 会同时挂到侧栏图标上），否则焦点在侧栏时按上下会被这里抢走，导致无法选择侧栏项目。
    // X（播放/暂停）和 Y（清空界面）不参与侧栏导航，额外挂到 Tab 项 + AutoTabFrame 上，
    // 这样焦点停在任意侧栏图标、或者刚从播放器页面返回时也能响应。
    auto togglePlay = [this](View* view) {
        this->togglePlayPause();
        return true;
    };
    auto toggleClean = [this](View* view) {
        this->toggleImmersive();
        return true;
    };
    this->registerTabAction("播放/暂停", brls::ControllerButton::BUTTON_X, togglePlay, false, false);
    this->registerTabAction("清空界面", brls::ControllerButton::BUTTON_Y, toggleClean, false, false);

    // 手柄 LB / RB：快退 / 快进 15 秒
    auto seekBack = [this](View* view) {
        this->seekBy(-15);
        return true;
    };
    auto seekFwd = [this](View* view) {
        this->seekBy(15);
        return true;
    };
    if (this->focusBox) {
        // 快退 / 快进：行为保留，底部提示不显示
        this->focusBox->registerAction("快退15秒", brls::ControllerButton::BUTTON_LB, seekBack, true, false);
        this->focusBox->registerAction("快进15秒", brls::ControllerButton::BUTTON_RB, seekFwd, true, false);
        // B：覆盖侧栏注册的那条（它会在底部显示"返回"提示）。行为保持一致：
        // 纯净模式下先退出纯净模式，否则把焦点交回侧栏。
        this->focusBox->registerAction(
            "返回", brls::ControllerButton::BUTTON_B,
            [this](View* view) {
                if (this->immersive) {
                    this->setImmersive(false);
                    return true;
                }
                auto* tab = this->getTabBar();
                if (tab) {
                    brls::Application::giveFocus(tab);
                    return true;
                }
                return false;
            },
            true, false);
    }

    // 侧栏项 / AutoTabFrame 会在本视图上注册 A、B 两个可见提示（"确定""返回"）。
    // borealis 的 registerAction 对同一个按键会替换掉旧的，所以这里再注册一遍隐藏版，
    // 行为保持一致但底部提示栏里不再出现它们。
    this->registerAction(
        "全屏播放", brls::ControllerButton::BUTTON_A,
        [this](View* view) {
            this->openFullscreen();
            return true;
        },
        true, false);
    this->registerAction(
        "返回", brls::ControllerButton::BUTTON_B,
        [this](View* view) {
            if (this->immersive) {
                this->setImmersive(false);
                return true;
            }
            auto* tab = this->getTabBar();
            if (tab) {
                brls::Application::giveFocus(tab);
                return true;
            }
            return false;
        },
        true, false);

    brls::View* frame = this;
    while (frame && !dynamic_cast<AutoTabFrame*>(frame)) frame = frame->getParent();
    if (frame) {
        frame->registerAction("播放/暂停", brls::ControllerButton::BUTTON_X, togglePlay, true, false);
        frame->registerAction("清空界面", brls::ControllerButton::BUTTON_Y, toggleClean, true, false);
    }

    // 触屏手势：一个识别器里按方向分流，避免上下/左右两个识别器互相抢手势。
    //   |dy| > |dx| → 上下滑动切换视频（描述区跟手并淡出）
    //   |dx| > |dy| → 左右滑动拖动进度（松手才 seek）
    this->addGestureRecognizer(new brls::PanGestureRecognizer(
        [this](brls::PanGestureStatus status, brls::Sound* sound) {
            float w   = this->getWidth() > 1.0f ? this->getWidth() : 1280.0f;
            float h   = this->getHeight() > 1.0f ? this->getHeight() : 720.0f;
            auto& core = MPVCore::instance();
            float dx  = status.position.x - status.startPosition.x;
            float dy  = status.position.y - status.startPosition.y;

            switch (status.state) {
                case brls::GestureState::START: {
                    this->gestureMode = GestureMode::NONE;
                    if (core.duration > 0) {
                        this->seekBase = core.video_progress;
                        // 整屏宽度对应的秒数：短视频约等于全长，长视频最多 2 分钟
                        this->seekSpan = std::min(120.0, (double) core.duration);
                    }
                    break;
                }
                case brls::GestureState::STAY: {
                    if (this->gestureMode == GestureMode::NONE) {
                        if (std::fabs(dx) > std::fabs(dy) + 6.0f) {
                            this->gestureMode = GestureMode::SEEK;
                        } else if (std::fabs(dy) > std::fabs(dx) + 6.0f) {
                            this->gestureMode = GestureMode::SWITCH;
                        }
                    }
                    if (this->gestureMode == GestureMode::SEEK) {
                        double dur = core.duration;
                        if (dur > 0) {
                            double target = this->seekBase + (dx / w) * this->seekSpan;
                            if (target < 0) target = 0;
                            if (target > dur) target = dur;
                            this->updateSeekHint(target);
                        }
                    } else if (this->gestureMode == GestureMode::SWITCH && this->infoBox) {
                        this->infoBox->setTranslationY(dy);
                        float a = 1.0f - std::min(1.0f, std::fabs(dy) / (h * 0.45f));
                        this->infoBox->setAlpha(a < 0.15f ? 0.15f : a);
                    }
                    break;
                }
                case brls::GestureState::END: {
                    // 原地点击（几乎没位移）：双击 = 播放/暂停
                    if (this->gestureMode == GestureMode::NONE && std::fabs(dx) < 14.0f &&
                        std::fabs(dy) < 14.0f) {
                        const int64_t nowUs = (int64_t) brls::getCPUTimeUsec();
                        if (this->lastTapUs != 0 && nowUs - this->lastTapUs < 400000) {
                            this->lastTapUs = 0;
                            brls::Logger::info("feed: double tap -> toggle play");
                            this->togglePlayPause();
                        } else {
                            this->lastTapUs = nowUs;
                        }
                        break;
                    }
                    if (this->gestureMode == GestureMode::SEEK) {
                        double dur    = core.duration;
                        double target = this->seekBase + (dx / w) * this->seekSpan;
                        if (target < 0) target = 0;
                        if (dur > 0 && target > dur) target = dur;
                        brls::Logger::info("feed: swipe seek dx={} -> {}s", (int) dx, (int64_t) target);
                        if (dur > 0) core.seek((int64_t) target);
                        std::thread([this]() {
                            std::this_thread::sleep_for(std::chrono::milliseconds(600));
                            brls::sync([this]() {
                                if (!this->destroyed) this->updateSeekHint(0, true);
                            });
                        }).detach();
                    } else if (this->gestureMode == GestureMode::SWITCH) {
                        const float TH = std::max(110.0f, h * 0.12f);
                        if (dy < -TH) {
                            this->switchWithAnimation(1);   // 上滑 → 下一个
                        } else if (dy > TH) {
                            this->switchWithAnimation(-1);  // 下滑 → 上一个
                        } else if (this->infoBox) {
                            this->infoBox->setTranslationY(0.0f);
                            this->infoBox->setAlpha(1.0f);
                        }
                    }
                    this->gestureMode = GestureMode::NONE;
                    break;
                }
                default:
                    break;
            }
        },
        brls::PanAxis::ANY));

    // 左下角信息区 / 右侧评论按钮：点一下就进视频页（评论就在那页）

    // 点击手势必须用 TapGestureRecognizer：PanGestureRecognizer 对"没有位移的点击"
    // 不会进入 START/END，所以之前写在 pan 的 END 里的双击判断永远收不到。
    // 两次点击（间隔 < 400ms）= 播放/暂停。
    this->addGestureRecognizer(new brls::TapGestureRecognizer(this, [this]() {
        const int64_t nowUs = (int64_t) brls::getCPUTimeUsec();
        if (this->lastTapUs != 0 && nowUs - this->lastTapUs < 400000) {
            this->lastTapUs = 0;
            brls::Logger::info("feed: double tap -> toggle play");
            this->togglePlayPause();
        } else {
            this->lastTapUs = nowUs;
        }
    }));
    // 右下角"评论"按钮：单点打开视频页（评论 tab）
    if (this->commentBox) {
        this->commentBox->addGestureRecognizer(
            new brls::TapGestureRecognizer(this->commentBox, [this]() { this->openFullscreen(); }));
    }
    // 右下角"弹幕"开关
    if (this->danmakuBox) {
        this->danmakuBox->addGestureRecognizer(new brls::TapGestureRecognizer(this->danmakuBox, [this]() {
            if (this->video) this->video->toggleDanmaku();
            this->updateDanmakuLabel();
        }));
        this->updateDanmakuLabel();
    }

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
    // 这个界面不要底部按键提示栏（LB/RB/A/B 等提示文案容易误导，操作靠滑动与手柄）
    {
        brls::View* frame = this;
        while (frame && !dynamic_cast<brls::AppletFrame*>(frame)) frame = frame->getParent();
        if (auto* appletFrame = dynamic_cast<brls::AppletFrame*>(frame))
            appletFrame->setFooterVisibility(brls::Visibility::GONE);
    }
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
            if (this->immersive) {
                this->setImmersive(true);  // 重新应用一次，防止布局刷新把侧栏/底栏带回来
            } else {
                this->clampContentWidth();
            }

        });
    }
}

void FeedTab::onHide() {
    // 离开该界面时恢复底部提示栏
    {
        brls::View* frame = this;
        while (frame && !dynamic_cast<brls::AppletFrame*>(frame)) frame = frame->getParent();
        if (auto* appletFrame = dynamic_cast<brls::AppletFrame*>(frame))
            appletFrame->setFooterVisibility(brls::Visibility::VISIBLE);
    }
    if (hasUrl) this->video->pause();
    // 离开本页时恢复界面，避免侧栏被藏起来后回不去
    if (this->immersive) this->setImmersive(false);
}

void FeedTab::toggleImmersive() { this->setImmersive(!this->immersive); }

void FeedTab::setImmersive(bool on) {
    if (this->immersive == on) return;
    this->immersive = on;

    // 1) 本页浮层文字 / 序号 / 自绘进度条（进度条在 draw() 里按 immersive 跳过）
    brls::View* overlays[] = {(brls::View*)this->titleLabel, (brls::View*)this->upLabel,
                              (brls::View*)this->statLabel, (brls::View*)this->indexLabel};
    for (auto* v : overlays) {
        if (v) v->setVisibility(on ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
    }

    // 2) 页面整体盖到侧栏上：记住进入前的左边距/宽度，用「负左边距 + 整屏宽」把它
    //    移到屏幕原点。侧栏本身不做任何可见性改动 —— 一旦改动 AutoTabFrame 就会重排，
    //    退出时又不会正确还原（实测会把底部提示栏挤成两行、侧栏图标挤成一列）。
    //    这里全部用记录下来的数值还原，不依赖任何重新计算。
    if (on) {
        this->savedX      = this->getX();
        this->savedWidth  = this->getWidth();
        this->savedHeight = this->getHeight();
        this->setMarginLeft(-this->savedX);
        this->setWidth(this->savedWidth + this->savedX);
    } else {
        this->setMarginLeft(0);
        if (this->savedWidth > 0) this->setWidth(this->savedWidth);
        if (this->savedHeight > 0) this->setHeight(this->savedHeight);
    }

    // 2b) 与 AutoTabFrame 同级的浮动按钮（收件箱 / 设置）是绝对定位，隐藏不影响布局
    brls::View* p = this;
    while (p && !dynamic_cast<AutoTabFrame*>(p)) p = p->getParent();
    if (auto* tabFrame = dynamic_cast<AutoTabFrame*>(p)) {
        if (auto* parent = dynamic_cast<brls::Box*>(tabFrame->getParent())) {
            if (on) {
                this->hiddenViews.clear();
                for (auto* child : parent->getChildren()) {
                    if (child == tabFrame || !child) continue;
                    if (child->getVisibility() != brls::Visibility::VISIBLE) continue;
                    this->hiddenViews.emplace_back(child, child->getVisibility());
                    child->setVisibility(brls::Visibility::GONE);
                }
            } else {
                for (auto& e : this->hiddenViews) e.first->setVisibility(e.second);
                this->hiddenViews.clear();
            }
        }
    }

    // 3) 底部提示栏（电量/时间/FPS + 按键提示）
    brls::View* q = this;
    while (q && !dynamic_cast<brls::AppletFrame*>(q)) q = q->getParent();
    if (auto* frame = dynamic_cast<brls::AppletFrame*>(q)) {
        frame->setFooterVisibility(on ? brls::Visibility::GONE : brls::Visibility::VISIBLE);
    }

    brls::Logger::info("feed: immersive {}", on ? "on" : "off");
}

void FeedTab::openFullscreen() {
    // 防止重复触发（触摸的 click action + tap 识别器、连点等）导致压入两个播放器页面，
    // 那样返回时活动栈永远大于 1，精选页就不会重新拉流，看起来就是"进详情页后视频停了"。
    const int64_t nowUs = (int64_t) brls::getCPUTimeUsec();
    if (this->lastOpenPlayerUs != 0 && nowUs - this->lastOpenPlayerUs < 1500000) {
        brls::Logger::info("feed: open fullscreen ignored (too soon)");
        return;
    }
    this->lastOpenPlayerUs = nowUs;
    if (items.empty() || currentBvid.empty()) return;
    this->pausedAtProgress = (int64_t) MPVCore::instance().video_progress;
    brls::Logger::info("feed: open fullscreen player {} cid {} at {}", currentBvid, currentCid,
                       this->pausedAtProgress);
    this->video->pause();
    pausedForPlayer = true;
    Intent::openBV(currentBvid, currentCid, (int)this->pausedAtProgress);
}

void FeedTab::togglePlayPause() {
    this->pausedForPlayer = false;  // 手动干预后不再自动接管
    this->resumeUntilUs   = 0;
    auto& core            = MPVCore::instance();
    if (core.duration <= 0) {
        // mpv 已经没有文件了（多半是刚从播放器页返回，那边退出时 stop+reset 过）
        brls::Logger::info("feed: play/pause but no media, replay from {}", this->pausedAtProgress);
        this->replayCurrent();
        return;
    }
    if (core.isPlaying()) {
        this->video->pause();
    } else {
        this->video->resume();
    }
}

void FeedTab::replayCurrent() {
    if (items.empty() || index >= items.size()) return;
    // 播放器页退出时把 mpv stop+reset 了，这里按返回前的进度重新拉流播放
    this->playIndex(index, this->pausedAtProgress > 0 ? this->pausedAtProgress : 0);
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

void FeedTab::playIndex(size_t i, int64_t startSec, bool isRetry) {
    if (destroyed || items.empty()) return;
    if (i >= items.size()) i = items.size() - 1;
    index = i;
    this->updateOverlay();

    if (!isRetry) this->videoRetryAttempts = 0;
    // 重试时降低画质要求：某些视频的高码率流 CDN 会 403，降到 720P 往往就能播
    const int requestQn = (this->videoRetryAttempts == 0) ? 80 : 64;

    const uint64_t seq     = ++playSeq;
    const size_t target    = i;
    const std::string bvid = items[i].bvid;
    const uint64_t cid     = items[i].cid;
    currentBvid            = bvid;
    currentCid             = cid;
    playStarted            = false;
    loadingUrl             = true;

    brls::Logger::info("feed: request url {}/{} {} start={} qn={} retry={}", index + 1, items.size(), bvid,
                       startSec, requestQn, this->videoRetryAttempts);

    bilibili::BilibiliClient::get_video_url(
        bvid, cid, requestQn,
        [this, target, seq, bvid, startSec, requestQn](bilibili::VideoUrlResult result) {
            brls::sync([this, target, seq, bvid, startSec, requestQn, result]() {
                if (destroyed || seq != playSeq) return;
                loadingUrl = false;

                // 选不超过请求画质的最高一路视频流（拿不到就退回最高的一路）
                std::string url;
                std::vector<std::string> backups;
                int bestId = -1, fallbackId = -1;
                std::string fallbackUrl;
                std::vector<std::string> fallbackBackups;
                for (auto& stream : result.dash.video) {
                    if (stream.base_url.empty()) continue;
                    if (stream.id <= requestQn && stream.id > bestId) {
                        bestId  = stream.id;
                        url     = stream.base_url;
                        backups = stream.backup_url;
                    }
                    if (stream.id > fallbackId) {
                        fallbackId      = stream.id;
                        fallbackUrl     = stream.base_url;
                        fallbackBackups = stream.backup_url;
                    }
                }
                if (url.empty() && !fallbackUrl.empty()) {
                    bestId  = fallbackId;
                    url     = fallbackUrl;
                    backups = fallbackBackups;
                }
                if (url.empty() && !result.durl.empty()) {
                    url = result.durl.front().url;
                }
                if (url.empty()) {
                    this->onError("无法获取播放地址");
                    return;
                }

                // 音轨：AAC → 普通杜比 → FLAC → 其它（跳过 AC-4）
                std::vector<std::string> audioUrls;
                std::string pickedAudio;
                collectAudioUrls(result, audioUrls, pickedAudio);

                this->audioCandidates = audioUrls;
                this->audioTryIndex   = audioUrls.empty() ? 0 : 1;
                this->audioRetryCount = 0;

                // 视频候选：主地址 → 它的 http 版本（绕开 TLS 握手失败）→ 各备份及其 http 版本
                std::vector<std::string> videoCandidates;
                auto pushVideo = [&videoCandidates](const std::string& u) {
                    if (u.empty()) return;
                    if (std::find(videoCandidates.begin(), videoCandidates.end(), u) == videoCandidates.end())
                        videoCandidates.emplace_back(u);
                };
                pushVideo(url);
                pushVideo(httpVariant(url));
                for (auto& b : backups) {
                    pushVideo(b);
                    pushVideo(httpVariant(b));
                }
                if (!fallbackUrl.empty()) {
                    pushVideo(fallbackUrl);
                    pushVideo(httpVariant(fallbackUrl));
                }

                std::vector<std::string> audios;
                if (!audioUrls.empty()) audios.emplace_back(audioUrls.front());

                brls::Logger::info("feed: play {}/{} {} q={} start={} audio=[{}] audio-cand={} video-cand={}",
                                   index + 1, items.size(), bvid, bestId, startSec, pickedAudio,
                                   audioUrls.size(), videoCandidates.size());
                this->video->setUrl(videoCandidates.front(), (int)startSec, -1, audios);
                for (size_t vi = 1; vi < videoCandidates.size(); ++vi) {
                    this->video->setBackupUrl(videoCandidates[vi], (int)startSec, -1, audios);
                }
                hasUrl = true;
                this->scheduleLoadWatchdog(seq);
                this->scheduleAudioAdd(seq, 1200);
                this->scheduleAudioCheck(seq, 6000);
            });
        },
        [this, seq](const std::string& error, int code) {
            brls::Logger::error("feed: url error {} {}", code, error);
            brls::sync([this, seq, error]() {
                if (destroyed || seq != playSeq) return;
                loadingUrl = false;
                // 连取流接口都失败（风控 / 网络）时也要重试或跳过，否则会一直停在这里
                if (this->videoRetryAttempts < 2) {
                    ++this->videoRetryAttempts;
                    brls::Logger::warning("feed: url error, retry {} in 2s", this->videoRetryAttempts);
                    std::thread([this]() {
                        std::this_thread::sleep_for(std::chrono::seconds(2));
                        brls::sync([this]() {
                            if (!this->destroyed) this->playIndex(this->index, 0, true);
                        });
                    }).detach();
                    return;
                }
                this->onError(error);
                brls::sync([this]() {
                    std::thread([this]() {
                        std::this_thread::sleep_for(std::chrono::seconds(2));
                        brls::sync([this]() {
                            if (!this->destroyed) this->playNext();
                        });
                    }).detach();
                });
            });
        });
}

void FeedTab::scheduleAudioAdd(uint64_t seq, int delayMs) {
    // 音轨兜底：B 站给的同一条音轨会有多个 CDN 地址（base + backup），其中部分节点
    // 实测是坏的（upos-sz-mirror* 会 4xx），而 mcdn 之类的节点正常 —— 这就是
    // 「有时有声音有时没声音」的原因。这里在播放开始后检查一次：没有音轨就按顺序
    // 换下一个候选地址重挂，直到挂上为止。
    std::thread([this, seq, delayMs]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        brls::sync([this, seq]() {
            if (destroyed || seq != playSeq) return;
            auto& core = MPVCore::instance();
            int64_t aid = core.getInt("aid");
            // 注意：aid>0 只代表"有一条音轨对象"，并不代表能出声。实测有视频
            // aid=1 但 audio-codec-name 一直为空（这条音轨的数据流打不开），
            // 表现就是没声音。所以要同时确认解码器已经起来了。
            std::string codec = core.getString("audio-codec-name");
            if (aid > 0 && !codec.empty()) {
                brls::Logger::info("feed: audio ok (aid={} codec={})", aid, codec);
                return;
            }
            if (this->audioTryIndex >= this->audioCandidates.size()) {
                // 全部候选都放不出声音：B 站给这批 URL 可能整体失效（CDN 节点 403），
                // 重新拉一次 playurl 换一批链接再试，最多两次。
                if (this->audioRetryCount < 2) {
                    ++this->audioRetryCount;
                    brls::Logger::warning("feed: audio candidates exhausted, refetch playurl (retry {})",
                                          this->audioRetryCount);
                    this->retryAudioWithFreshUrl(seq);
                    return;
                }
                brls::Logger::error("feed: audio failed after {} refetches", this->audioRetryCount);
                return;
            }
            const std::string& url = this->audioCandidates[this->audioTryIndex++];
            brls::Logger::warning("feed: no audio (aid={} codec=[{}]), try candidate {}/{}", aid, codec,
                                  this->audioTryIndex,
                                  this->audioCandidates.size());
            core.addAudioFile(url);
            this->scheduleAudioAdd(seq, 1200);       // 再检查一次
            this->scheduleAudioCheck(seq, 2400);
        });
    }).detach();
}

void FeedTab::retryAudioWithFreshUrl(uint64_t seq) {
    const std::string bvid = this->currentBvid;
    const uint64_t cid     = this->currentCid;
    if (bvid.empty()) return;
    bilibili::BilibiliClient::get_video_url(
        bvid, cid, 80,
        [this, seq](bilibili::VideoUrlResult result) {
            brls::sync([this, seq, result]() {
                if (destroyed || seq != playSeq) return;
                std::vector<std::string> urls;
                std::string picked;
                collectAudioUrls(result, urls, picked);
                if (urls.empty()) {
                    brls::Logger::error("feed: refetch gave no audio url");
                    return;
                }
                brls::Logger::info("feed: refetched audio [{}] candidates={}", picked, urls.size());
                this->audioCandidates = urls;
                this->audioTryIndex   = 1;
                MPVCore::instance().addAudioFile(urls.front());
                this->scheduleAudioAdd(seq, 1400);
                this->scheduleAudioCheck(seq, 2600);
            });
        },
        [this, seq](const std::string& error, int code) {
            brls::Logger::error("feed: audio refetch failed {} {}", code, error);
        });
}

void FeedTab::scheduleAudioCheck(uint64_t seq, int delayMs) {
    // 播放开始几秒后把 mpv 的真实音频状态打出来，用来判断「没声音」到底是
    // 没有音轨(aid<=0)、音轨解码失败(codec 为空)、还是音频输出没起来(ao/out 为空)。
    std::thread([this, seq, delayMs]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(delayMs));
        brls::sync([this, seq]() {
            if (destroyed || seq != playSeq) return;
            auto& core = MPVCore::instance();
            brls::Logger::info("feed: audio-state aid={} codec=[{}] ch={} ao=[{}] out=[{}] mute={} vol={}",
                               core.getInt("aid"), core.getString("audio-codec-name"),
                               core.getInt("audio-params/channel-count"), core.getString("ao"),
                               core.getString("audio-out-params/format"), core.getInt("mute"),
                               core.getDouble("volume"));
        });
    }).detach();
}

void FeedTab::scheduleLoadWatchdog(uint64_t seq) {
    // 取流成功但 mpv 迟迟没有画面（CDN 403 / 链接失效 / 解码失败 / 网络中断）时：
    // 先重新拉一次 playurl 换一批链接重试（第二次顺带降低画质要求），
    // 仍然不行才跳到下一个视频。避免出现「有标题、有进度，但画面全白/一直转圈」。
    std::thread([this, seq]() {
        std::this_thread::sleep_for(std::chrono::seconds(8));
        brls::sync([this, seq]() {
            if (destroyed || seq != playSeq) return;
            if (playStarted) return;
            if (this->videoRetryAttempts < 2) {
                ++this->videoRetryAttempts;
                int64_t resumeFrom = (int64_t) MPVCore::instance().video_progress;
                if (resumeFrom < 0) resumeFrom = 0;
                brls::Logger::warning("feed: no picture after 8s, refetch playurl (retry {}) from {}",
                                      this->videoRetryAttempts, resumeFrom);
                this->playIndex(this->index, resumeFrom, true);
                return;
            }
            brls::Logger::error("feed: still no picture after retries, skip");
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
