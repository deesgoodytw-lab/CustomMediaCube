#include <Geode/Geode.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <fcntl.h>
#include <unistd.h>
#include <filesystem>
#include <sstream>
#include <algorithm>
#include <vector>
#include <cmath>

using namespace geode::prelude;
namespace fs = std::filesystem;

struct RgbFrame {
    int w, h;
    std::vector<uint8_t> rgb;
};

static std::string rgbToGdHsv(uint8_t r, uint8_t g, uint8_t b) {
    float rf = r / 255.f, gf = g / 255.f, bf = b / 255.f;
    float mx = std::max({rf, gf, bf}), mn = std::min({rf, gf, bf});
    float d = mx - mn, h = 0.f;
    if (d > 0.0001f) {
        if (mx == rf) h = 60.f * std::fmod((gf - bf) / d, 6.f);
        else if (mx == gf) h = 60.f * (((bf - rf) / d) + 2.f);
        else h = 60.f * (((rf - gf) / d) + 4.f);
    }
    if (h < 0.f) h += 360.f;
    if (h > 180.f) h -= 360.f;
    float s = (mx <= 0.0001f) ? 0.f : (d / mx);
    return fmt::format("{:.0f}a{:.2f}a{:.2f}a0a0", h, s, mx);
}

static std::vector<RgbFrame> decodeVideoAndroid(const fs::path& videoPath, int targetW, float targetFps, int maxFrames) {
    std::vector<RgbFrame> out;
    int fd = open(videoPath.string().c_str(), O_RDONLY);
    if (fd < 0) return out;

    auto size = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);

    AMediaExtractor* ex = AMediaExtractor_new();
    if (AMediaExtractor_setDataSourceFd(ex, fd, 0, size) != AMEDIA_OK) {
        AMediaExtractor_delete(ex);
        close(fd);
        return out;
    }

    int numTracks = AMediaExtractor_getTrackCount(ex);
    AMediaFormat* fmt = nullptr;
    const char* mime = nullptr;
    int trackIdx = -1;
    for (int i = 0; i < numTracks; ++i) {
        AMediaFormat* f = AMediaExtractor_getTrackFormat(ex, i);
        const char* m = nullptr;
        if (AMediaFormat_getString(f, AMEDIAFORMAT_KEY_MIME, &m) && strncmp(m, "video/", 6) == 0) {
            fmt = f; mime = m; trackIdx = i; break;
        }
        AMediaFormat_delete(f);
    }
    if (trackIdx < 0 || !fmt) {
        AMediaExtractor_delete(ex);
        close(fd);
        return out;
    }

    AMediaExtractor_selectTrack(ex, trackIdx);
    AMediaCodec* codec = AMediaCodec_createDecoderByType(mime);
    AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, 21);
    AMediaCodec_configure(codec, fmt, nullptr, nullptr, 0);
    AMediaCodec_start(codec);

    bool inputEOF = false, outputEOF = false;
    int64_t stepUs = static_cast<int64_t>(1000000.0 / std::max(0.5f, targetFps));
    int64_t nextCaptureUs = 0;
    int vidW = 0, vidH = 0, stride = 0, sliceH = 0, colorFmt = 0;

    while (!outputEOF && static_cast<int>(out.size()) < maxFrames) {
        if (!inputEOF) {
            ssize_t inIdx = AMediaCodec_dequeueInputBuffer(codec, 5000);
            if (inIdx >= 0) {
                size_t bufSize = 0;
                uint8_t* buf = AMediaCodec_getInputBuffer(codec, inIdx, &bufSize);
                ssize_t sampleSize = AMediaExtractor_readSampleData(ex, buf, bufSize);
                if (sampleSize < 0) {
                    AMediaCodec_queueInputBuffer(codec, inIdx, 0, 0, 0, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
                    inputEOF = true;
                } else {
                    int64_t pts = AMediaExtractor_getSampleTime(ex);
                    AMediaCodec_queueInputBuffer(codec, inIdx, 0, sampleSize, pts, 0);
                    AMediaExtractor_advance(ex);
                }
            }
        }

        AMediaCodecBufferInfo info;
        ssize_t outIdx = AMediaCodec_dequeueOutputBuffer(codec, &info, 5000);
        if (outIdx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
            auto* ofmt = AMediaCodec_getOutputFormat(codec);
            AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_WIDTH, &vidW);
            AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_HEIGHT, &vidH);
            if (!AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_STRIDE, &stride)) stride = vidW;
            if (!AMediaFormat_getInt32(ofmt, "slice-height", &sliceH)) sliceH = vidH;
            AMediaFormat_getInt32(ofmt, AMEDIAFORMAT_KEY_COLOR_FORMAT, &colorFmt);
            AMediaFormat_delete(ofmt);
        } else if (outIdx >= 0) {
            if (info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) outputEOF = true;
            if (info.size > 0 && vidW > 0 && vidH > 0 && info.presentationTimeUs >= nextCaptureUs) {
                size_t outSize = 0;
                uint8_t* data = AMediaCodec_getOutputBuffer(codec, outIdx, &outSize);
                if (data) {
                    int targetH = std::max(1, (vidH * targetW) / vidW);
                    RgbFrame fr{targetW, targetH, std::vector<uint8_t>(targetW * targetH * 3)};
                    const uint8_t* yPlane = data + info.offset;
                    const uint8_t* uvPlane = yPlane + (stride * sliceH);
                    bool isPlanar = (colorFmt == 19);
                    const uint8_t* uPlane = uvPlane;
                    const uint8_t* vPlane = uvPlane + ((stride / 2) * (sliceH / 2));

                    for (int gy = 0; gy < targetH; ++gy) {
                        int sy = (gy * vidH) / targetH;
                        for (int gx = 0; gx < targetW; ++gx) {
                            int sx = (gx * vidW) / targetW;
                            int Y = yPlane[sy * stride + sx];
                            int U = 128, V = 128;
                            if (isPlanar) {
                                U = uPlane[(sy / 2) * (stride / 2) + (sx / 2)];
                                V = vPlane[(sy / 2) * (stride / 2) + (sx / 2)];
                            } else {
                                size_t uvIdx = (sy / 2) * stride + (sx & ~1);
                                U = uvPlane[uvIdx];
                                V = uvPlane[uvIdx + 1];
                            }
                            int c = Y - 16, d = U - 128, e = V - 128;
                            int r = std::clamp((298 * c + 409 * e + 128) >> 8, 0, 255);
                            int g = std::clamp((298 * c - 100 * d - 208 * e + 128) >> 8, 0, 255);
                            int b = std::clamp((298 * c + 516 * d + 128) >> 8, 0, 255);
                            size_t di = (gy * targetW + gx) * 3;
                            fr.rgb[di] = r; fr.rgb[di + 1] = g; fr.rgb[di + 2] = b;
                        }
                    }
                    out.push_back(std::move(fr));
                    nextCaptureUs += stepUs;
                }
            }
            AMediaCodec_releaseOutputBuffer(codec, outIdx, false);
        }
    }

    AMediaCodec_stop(codec);
    AMediaCodec_delete(codec);
    AMediaFormat_delete(fmt);
    AMediaExtractor_delete(ex);
    close(fd);
    return out;
}

static void placeVideoInLevel(LevelEditorLayer* editor, const fs::path& filePath) {
    if (!editor || filePath.empty() || !fs::exists(filePath)) {
        FLAlertLayer::create("No Video", "Tap PICK VIDEO first!", "OK")->show();
        return;
    }

    int targetW = std::clamp(static_cast<int>(Mod::get()->getSettingValue<int64_t>("grid-width")), 8, 64);
    float fps = std::clamp(static_cast<float>(Mod::get()->getSettingValue<double>("fps")), 1.f, 15.f);
    float sc = std::clamp(static_cast<float>(Mod::get()->getSettingValue<double>("scale")), 0.25f, 4.f);
    int maxFrames = std::clamp(static_cast<int>(Mod::get()->getSettingValue<int64_t>("max-frames")), 10, 600);

    auto frames = decodeVideoAndroid(filePath, targetW, fps, maxFrames);
    if (frames.empty()) {
        FLAlertLayer::create("Decode Failed", "Could not decode video. Try an MP4/MOV/WEBM file.", "OK")->show();
        return;
    }

    CCPoint cam = editor->m_objectLayer
        ? editor->m_objectLayer->convertToNodeSpace(CCDirector::sharedDirector()->getWinSize() / 2)
        : CCPoint(300.f, 200.f);

    // Smooth overlapping soft glow circles (Object 1764) + solid dark backing plate (Object 211)
    float blockStep = 5.0f * sc;
    float circleScaleX = 0.88f * sc; // Slight overlap blends adjacent pixels into smooth gradients!
    float circleScaleY = 0.88f * sc;
    float delaySec = 1.0f / fps;
    int baseFrameGid = 100;
    int baseStepGid = 1000;
    std::stringstream objStr;
    int totalBlocks = 0;

    // Solid black backing screen behind the glow circles so colors stay rich and deep
    float screenW = frames[0].w * blockStep;
    float screenH = frames[0].h * blockStep;
    objStr << "1,211,2," << cam.x << ",3," << cam.y
           << ",128," << ((screenW + 6.f) / 30.f) << ",129," << ((screenH + 6.f) / 30.f)
           << ",21,1,41,1,43,0a0.00a0.05a0a0,24,-1;";

    auto colorDist = [](const uint8_t* a, const uint8_t* b) {
        return std::abs(int(a[0]) - int(b[0])) + std::abs(int(a[1]) - int(b[1])) + std::abs(int(a[2]) - int(b[2]));
    };

    for (size_t fi = 0; fi < frames.size(); ++fi) {
        const auto& fr = frames[fi];
        int frameGid = baseFrameGid + static_cast<int>(fi);
        int stepGid = baseStepGid + static_cast<int>(fi);
        int nextStepGid = baseStepGid + static_cast<int>((fi + 1) % frames.size());

        for (int gy = 0; gy < fr.h; ++gy) {
            int gx = 0;
            while (gx < fr.w) {
                size_t idx = (gy * fr.w + gx) * 3;
                const uint8_t* c0 = &fr.rgb[idx];
                int run = 1;
                while (gx + run < fr.w && colorDist(c0, &fr.rgb[(gy * fr.w + gx + run) * 3]) <= 24) {
                    run++;
                }

                float centerGx = gx + (run - 1) * 0.5f;
                float px = cam.x + (centerGx - fr.w * 0.5f) * blockStep;
                float py = cam.y + ((fr.h - 1 - gy) - fr.h * 0.5f) * blockStep;
                auto hsv = rgbToGdHsv(c0[0], c0[1], c0[2]);
                // Stretch capsule smoothly across merged horizontal pixels
                float sx = circleScaleX * (1.0f + (run - 1) * 0.62f);

                // Object 1764 = soft anti-aliased glow circle, 24=1 (Z-layer above black backing)
                objStr << "1,1764,2," << px << ",3," << py << ",128," << sx << ",129," << circleScaleY
                       << ",21,1,41,1,43," << hsv << ",57," << frameGid << ",24,1;";
                totalBlocks++;
                gx += run;
            }
        }

        float ctrlX = cam.x - 140.f + (fi * 8.f);
        float ctrlY = cam.y - (fr.h * 0.5f * blockStep) - 35.f;

        if (fi > 0) {
            objStr << "1,1049,2," << ctrlX << ",3," << (ctrlY - 45.f) << ",51," << frameGid << ",56,0;";
            int prevFrameGid = baseFrameGid + static_cast<int>(fi - 1);
            objStr << "1,1049,2," << ctrlX << ",3," << ctrlY << ",57," << stepGid << ",62,1,87,1,51," << prevFrameGid << ",56,0;";
        } else {
            int lastFrameGid = baseFrameGid + static_cast<int>(frames.size() - 1);
            objStr << "1,1049,2," << ctrlX << ",3," << ctrlY << ",57," << stepGid << ",62,1,87,1,51," << lastFrameGid << ",56,0;";
            objStr << "1,1268,2," << (cam.x - 165.f) << ",3," << ctrlY << ",51," << baseStepGid << ",63,0.05;";
        }

        objStr << "1,1049,2," << ctrlX << ",3," << (ctrlY - 15.f) << ",57," << stepGid << ",62,1,87,1,51," << frameGid << ",56,1;";
        objStr << "1,1268,2," << ctrlX << ",3," << (ctrlY - 30.f) << ",57," << stepGid << ",62,1,87,1,51," << nextStepGid << ",63," << delaySec << ";";
    }

    editor->createObjectsFromString(objStr.str().c_str(), true, true);
    FLAlertLayer::create("Smooth Video Imported!", fmt::format("Placed smooth {}x{} circle screen ({} frames, {} objects)!", frames[0].w, frames[0].h, frames.size(), totalBlocks).c_str(), "OK")->show();
}

class LevelVideoPopup : public geode::Popup {
protected:
    LevelEditorLayer* m_editor = nullptr;
    CCLabelBMFont* m_statusLbl = nullptr;
    std::string m_selectedPath;
    async::TaskHolder<Result<std::optional<asp::fs::Path>>> m_pickTask;

    bool init(LevelEditorLayer* editor) {
        if (!Popup::init(420.f, 225.f)) return false;
        m_editor = editor;
        this->setTitle("Video Importer");
        auto win = m_mainLayer->getContentSize();

        auto makeBox = [&](const char* label, const std::string& val, float x, std::function<void(const std::string&)> cb) {
            auto lbl = CCLabelBMFont::create(label, "goldFont.fnt");
            lbl->setScale(0.42f);
            lbl->setAnchorPoint({1.f, 0.5f});
            lbl->setPosition({x - 34.f, win.height - 58.f});
            m_mainLayer->addChild(lbl);

            auto bg = CCScale9Sprite::create("square02_small.png");
            bg->setContentSize({60.f, 28.f});
            bg->setOpacity(150);
            bg->setPosition({x, win.height - 58.f});
            m_mainLayer->addChild(bg);

            auto inp = TextInput::create(56.f, val);
            inp->setCommonFilter(CommonFilter::Float);
            inp->setString(val);
            inp->setCallback(cb);
            inp->setPosition({x, win.height - 58.f});
            m_mainLayer->addChild(inp);
        };

        makeBox("WIDTH:", std::to_string(Mod::get()->getSettingValue<int64_t>("grid-width")), 86.f, [](const std::string& s) {
            if (auto v = numFromString<int64_t>(s)) Mod::get()->setSettingValue("grid-width", std::clamp<int64_t>(*v, 8, 40));
        });
        makeBox("FPS:", fmt::format("{:.1f}", Mod::get()->getSettingValue<double>("fps")), 182.f, [](const std::string& s) {
            if (auto v = numFromString<double>(s)) Mod::get()->setSettingValue("fps", std::clamp(*v, 1.0, 15.0));
        });
        makeBox("MAX:", std::to_string(Mod::get()->getSettingValue<int64_t>("max-frames")), 278.f, [](const std::string& s) {
            if (auto v = numFromString<int64_t>(s)) Mod::get()->setSettingValue("max-frames", std::clamp<int64_t>(*v, 10, 600));
        });
        makeBox("SIZE:", fmt::format("{:.2f}", Mod::get()->getSettingValue<double>("scale")), 374.f, [](const std::string& s) {
            if (auto v = numFromString<double>(s)) Mod::get()->setSettingValue("scale", std::clamp(*v, 0.25, 4.0));
        });

        auto b1 = CCMenuItemSpriteExtra::create(ButtonSprite::create("PICK VIDEO", "goldFont.fnt", "GJ_button_01.png", 0.75f), this, menu_selector(LevelVideoPopup::onPickVideo));
        b1->setPosition({win.width / 2.f, 118.f});
        m_buttonMenu->addChild(b1);

        auto b2 = CCMenuItemSpriteExtra::create(ButtonSprite::create("IMPORT INTO LEVEL", "goldFont.fnt", "GJ_button_02.png", 0.75f), this, menu_selector(LevelVideoPopup::onImport));
        b2->setPosition({win.width / 2.f, 74.f});
        m_buttonMenu->addChild(b2);

        m_statusLbl = CCLabelBMFont::create("Select any .mp4, .mov, or .webm video", "chatFont.fnt");
        m_statusLbl->setScale(0.8f);
        m_statusLbl->setPosition({win.width / 2.f, 32.f});
        m_mainLayer->addChild(m_statusLbl);

        return true;
    }

    void onPickVideo(CCObject*) {
        file::FilePickOptions opts;
        opts.defaultPath = "/sdcard/Download";
        m_pickTask.spawn(file::pick(file::PickMode::OpenFile, opts), [this](auto res) {
            if (res.isErr()) {
                FLAlertLayer::create("Picker Error", res.unwrapErr().c_str(), "OK")->show();
                return;
            }
            auto opt = res.unwrap();
            if (!opt.has_value() || opt->empty()) return;

            std::error_code ec;
            fs::path saveDir(Mod::get()->getSaveDir().string());
            fs::create_directories(saveDir, ec);
            auto bytesRes = file::readBinary(*opt);
            if (bytesRes.isOk()) {
                auto dest = saveDir / ("import_video" + fs::path(opt->string()).extension().string());
                if (file::writeBinary(asp::fs::Path(dest.string()), bytesRes.unwrap()).isOk()) {
                    m_selectedPath = dest.string();
                } else {
                    m_selectedPath = opt->string();
                }
            } else {
                m_selectedPath = opt->string();
            }

            auto fname = fs::path(opt->string()).filename().string();
            if (m_statusLbl) m_statusLbl->setString(fmt::format("Ready: {}", fname).c_str());
        });
    }

    void onImport(CCObject*) {
        placeVideoInLevel(m_editor, fs::path(m_selectedPath));
    }

public:
    static LevelVideoPopup* create(LevelEditorLayer* editor) {
        auto ret = new LevelVideoPopup();
        if (ret && ret->init(editor)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};

class $modify(VideoEditorUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        auto spr = CCSprite::createWithSpriteFrameName("GJ_plusBtn_001.png");
        spr->setScale(0.7f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(VideoEditorUI::onOpenPopup));
        auto menu = CCMenu::createWithItem(btn);
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        menu->setPosition({winSize.width - 110.f, winSize.height - 28.f});
        this->addChild(menu, 20);
        return true;
    }
    void onOpenPopup(CCObject*) {
        if (auto pop = LevelVideoPopup::create(m_editorLayer)) pop->show();
    }
};
