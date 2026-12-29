#include <Geode/Geode.hpp>
#include <Geode/binding/SimplePlayer.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/EditorUI.hpp>
#include <Geode/binding/GJGarageLayer.hpp>
#include <Geode/binding/ButtonSprite.hpp>
#include <Geode/binding/CCMenuItemToggler.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/SimplePlayer.hpp>
#include <Geode/modify/GJGarageLayer.hpp>
#include <Geode/modify/ProfilePage.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <vector>
#include <cmath>

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

using namespace geode::prelude;
namespace fs = std::filesystem;

struct Vec3 { float x, y, z; };
struct Tri { int a, b, c; };

// Converts RGB (0-255) to GD HSV string (Hue -180..180, Sat 0..1, Val 0..1) for Object 917 (white pixel block)
static std::string rgbToGdHsv(unsigned char r, unsigned char g, unsigned char b) {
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

static void importMediaIntoEditor(LevelEditorLayer* editor, const fs::path& filePath) {
    if (!editor) {
        FLAlertLayer::create("Editor Only", "Open a level in the Level Editor first!", "OK")->show();
        return;
    }
    if (filePath.empty() || !fs::exists(filePath)) {
        FLAlertLayer::create("No File Selected", "Tap PICK GIF / IMAGE or PICK 3D .OBJ first!", "OK")->show();
        return;
    }

    auto ext = filePath.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    CCPoint cam = editor->m_objectLayer
        ? editor->m_objectLayer->convertToNodeSpace(CCDirector::sharedDirector()->getWinSize() / 2)
        : CCPoint(300.f, 200.f);

    if (ext == ".obj") {
        std::ifstream file(filePath);
        if (!file) return;
        std::vector<Vec3> verts;
        std::string line;
        Vec3 minV{1e9f, 1e9f, 1e9f}, maxV{-1e9f, -1e9f, -1e9f};
        while (std::getline(file, line)) {
            std::istringstream iss(line);
            std::string prefix;
            iss >> prefix;
            if (prefix == "v") {
                Vec3 v{};
                iss >> v.x >> v.y >> v.z;
                minV = {std::min(minV.x, v.x), std::min(minV.y, v.y), std::min(minV.z, v.z)};
                maxV = {std::max(maxV.x, v.x), std::max(maxV.y, v.y), std::max(maxV.z, v.z)};
                verts.push_back(v);
            }
        }
        if (verts.empty()) {
            FLAlertLayer::create("Invalid OBJ", "Could not read vertices from .obj file.", "OK")->show();
            return;
        }
        Vec3 center{(minV.x + maxV.x) * 0.5f, (minV.y + maxV.y) * 0.5f, (minV.z + maxV.z) * 0.5f};
        float scale = 150.f / std::max({maxV.x - minV.x, maxV.y - minV.y, maxV.z - minV.z, 0.001f});
        std::stringstream objStr;
        size_t step = std::max<size_t>(1, verts.size() / 500);
        int count = 0;
        for (size_t i = 0; i < verts.size(); i += step) {
            float vx = (verts[i].x - center.x) * scale, vy = (verts[i].y - center.y) * scale, vz = (verts[i].z - center.z) * scale;
            float fov = 240.f / (240.f + vz);
            objStr << "1,1764,2," << (cam.x + vx * fov) << ",3," << (cam.y + vy * fov) << ",32," << std::clamp(fov * 0.65f, 0.2f, 1.5f) << ";";
            count++;
        }
        editor->createObjectsFromString(objStr.str().c_str(), true, true);
        FLAlertLayer::create("3D Imported!", fmt::format("Placed {} 3D model points into your level!", count).c_str(), "OK")->show();
        return;
    }

    // Image or GIF -> Convert pixels into colored GD blocks (Object 917) at camera center!
    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load(filePath.string().c_str(), &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        FLAlertLayer::create("Load Failed", "Could not decode image/GIF pixels.", "OK")->show();
        return;
    }

    int targetW = std::clamp(static_cast<int>(Mod::get()->getSettingValue<int64_t>("grid-width")), 8, 64);
    int targetH = std::max(1, (h * targetW) / w);
    float blockStep = 7.5f * static_cast<float>(Mod::get()->getSettingValue<double>("scale"));
    float blockScale = 0.25f * static_cast<float>(Mod::get()->getSettingValue<double>("scale"));

    std::stringstream objStr;
    int placed = 0;
    for (int gy = 0; gy < targetH; ++gy) {
        for (int gx = 0; gx < targetW; ++gx) {
            int sx = (gx * w) / targetW;
            int sy = (gy * h) / targetH;
            size_t idx = (static_cast<size_t>(sy) * w + sx) * 4;
            unsigned char r = pixels[idx], g = pixels[idx + 1], b = pixels[idx + 2], a = pixels[idx + 3];
            if (a < 80) continue; // Skip transparent background pixels

            float px = cam.x + (gx - targetW * 0.5f) * blockStep;
            float py = cam.y + ((targetH - 1 - gy) - targetH * 0.5f) * blockStep;
            auto hsv = rgbToGdHsv(r, g, b);
            // Object 917 = tintable mini block, 21=1 (Base Color 1), 41=1 (HSV enabled), 43=HSV string
            objStr << "1,917,2," << px << ",3," << py << ",32," << blockScale << ",21,1,41,1,43," << hsv << ";";
            placed++;
        }
    }
    stbi_image_free(pixels);

    if (placed == 0) {
        FLAlertLayer::create("Empty Image", "Image had no visible opaque pixels.", "OK")->show();
        return;
    }

    editor->createObjectsFromString(objStr.str().c_str(), true, true);
    FLAlertLayer::create("Imported!", fmt::format("Placed {} pixel blocks ({}x{}) into your level!", placed, targetW, targetH).c_str(), "OK")->show();
}
class MediaControlPopup : public geode::Popup {
protected:
    LevelEditorLayer* m_editor = nullptr;
    CCLabelBMFont* m_statusLbl = nullptr;
    async::TaskHolder<Result<std::optional<asp::fs::Path>>> m_pickTask;

    void handlePickedFile(const fs::path& picked, bool forceSeq) {
        std::error_code ec;
        fs::path saveDir(Mod::get()->getSaveDir().string());
        fs::create_directories(saveDir, ec);
        std::string finalPath = picked.string();

        if (!forceSeq) {
            auto dest = saveDir / ("active_media" + picked.extension().string());
            fs::copy_file(picked, dest, fs::copy_options::overwrite_existing, ec);
            if (!ec && fs::exists(dest)) finalPath = dest.string();
        }

        CCTextureCache::sharedTextureCache()->removeTextureForKey(finalPath.c_str());
        Mod::get()->setSettingValue("media-file", finalPath);
        Mod::get()->setSettingValue("is-sequence", forceSeq);
        Mod::get()->setSettingValue("enabled", true);

        if (m_statusLbl) {
            m_statusLbl->setString(fmt::format("Loaded: {}", picked.filename().string()).c_str());
        }
        if (auto* garage = CCDirector::sharedDirector()->getRunningScene()->getChildByType<GJGarageLayer>(0)) {
            if (garage->m_playerObject) {
                garage->m_playerObject->updatePlayerFrame(GameManager::get()->getPlayerFrame(), IconType::Cube);
            }
        }
        FLAlertLayer::create("Media Loaded!", fmt::format("Selected: {}", picked.filename().string()).c_str(), "OK")->show();
    }

    void launchPicker(bool forceSeq) {
        file::FilePickOptions opts;
        opts.defaultPath = "/sdcard/Download";

        m_pickTask.spawn(file::pick(file::PickMode::OpenFile, opts), [this, forceSeq](auto res) {
            if (res.isErr()) {
                FLAlertLayer::create("Picker Error", res.unwrapErr().c_str(), "OK")->show();
                return;
            }
            auto opt = res.unwrap();
            if (!opt.has_value() || opt->empty()) return;
            handlePickedFile(fs::path(opt->string()), forceSeq);
        });
    }

    bool init(LevelEditorLayer* editor) {
        if (!Popup::init(430.f, 265.f)) return false;
        m_editor = editor;
        this->setTitle("Custom Media, GIFs & 3D Studio");
        auto win = m_mainLayer->getContentSize();

        auto makeDarkBox = [&](const char* label, const std::string& val, float x, std::function<void(const std::string&)> cb) {
            auto lbl = CCLabelBMFont::create(label, "goldFont.fnt");
            lbl->setScale(0.42f);
            lbl->setAnchorPoint({1.f, 0.5f});
            lbl->setPosition({x - 36.f, win.height - 56.f});
            m_mainLayer->addChild(lbl);

            auto bg = CCScale9Sprite::create("square02_small.png");
            bg->setContentSize({64.f, 28.f});
            bg->setOpacity(150);
            bg->setPosition({x, win.height - 56.f});
            m_mainLayer->addChild(bg);

            auto inp = TextInput::create(60.f, val);
            inp->setCommonFilter(CommonFilter::Float);
            inp->setString(val);
            inp->setCallback(cb);
            inp->setPosition({x, win.height - 56.f});
            m_mainLayer->addChild(inp);
        };

        makeDarkBox("WIDTH:", std::to_string(Mod::get()->getSettingValue<int64_t>("grid-width")), 88.f, [](const std::string& s) {
            if (auto v = numFromString<int64_t>(s)) Mod::get()->setSettingValue("grid-width", std::clamp<int64_t>(*v, 8, 64));
        });
        makeDarkBox("FRAMES:", std::to_string(Mod::get()->getSettingValue<int64_t>("end-frame")), 190.f, [](const std::string& s) {
            if (auto v = numFromString<int64_t>(s)) Mod::get()->setSettingValue("end-frame", std::max<int64_t>(0, *v));
        });
        makeDarkBox("FPS:", fmt::format("{:.1f}", Mod::get()->getSettingValue<double>("fps")), 286.f, [](const std::string& s) {
            if (auto v = numFromString<double>(s)) Mod::get()->setSettingValue("fps", std::clamp(*v, 1.0, 120.0));
        });
        makeDarkBox("SIZE:", fmt::format("{:.2f}", Mod::get()->getSettingValue<double>("scale")), 380.f, [](const std::string& s) {
            if (auto v = numFromString<double>(s)) Mod::get()->setSettingValue("scale", std::clamp(*v, 0.1, 5.0));
        });

        auto addToggle = [&](const char* text, const char* key, float x, SEL_MenuHandler sel) {
            auto tog = CCMenuItemToggler::createWithStandardSprites(this, sel, 0.7f);
            tog->toggle(Mod::get()->getSettingValue<bool>(key));
            tog->setPosition({x, win.height - 96.f});
            m_buttonMenu->addChild(tog);
            auto lbl = CCLabelBMFont::create(text, "bigFont.fnt");
            lbl->setScale(0.32f);
            lbl->setAnchorPoint({0.f, 0.5f});
            lbl->setPosition({x + 16.f, win.height - 96.f});
            m_mainLayer->addChild(lbl);
        };

        addToggle("ENABLED", "enabled", 44.f, menu_selector(MediaControlPopup::onTogEn));
        addToggle("ROTATE", "rotate-with-cube", 142.f, menu_selector(MediaControlPopup::onTogRot));
        addToggle("ICON KIT", "show-in-garage", 236.f, menu_selector(MediaControlPopup::onTogGar));
        addToggle("PROFILE", "show-in-profile", 332.f, menu_selector(MediaControlPopup::onTogProf));

        auto b1 = CCMenuItemSpriteExtra::create(ButtonSprite::create("PICK GIF / IMAGE", "goldFont.fnt", "GJ_button_01.png", 0.65f), this, menu_selector(MediaControlPopup::onPickGifImg));
        b1->setPosition({84.f, 120.f});
        m_buttonMenu->addChild(b1);

        auto b2 = CCMenuItemSpriteExtra::create(ButtonSprite::create("PICK VIDEO SEQ", "goldFont.fnt", "GJ_button_02.png", 0.65f), this, menu_selector(MediaControlPopup::onPickVideo));
        b2->setPosition({218.f, 120.f});
        m_buttonMenu->addChild(b2);

        auto b3 = CCMenuItemSpriteExtra::create(ButtonSprite::create("PICK 3D .OBJ", "goldFont.fnt", "GJ_button_03.png", 0.65f), this, menu_selector(MediaControlPopup::onPickObj));
        b3->setPosition({348.f, 120.f});
        m_buttonMenu->addChild(b3);

        auto b4 = CCMenuItemSpriteExtra::create(ButtonSprite::create("PLACE IN LEVEL", "goldFont.fnt", "GJ_button_02.png", 0.72f), this, menu_selector(MediaControlPopup::onPlaceLevel));
        b4->setPosition({215.f, 78.f});
        m_buttonMenu->addChild(b4);

        auto b5 = CCMenuItemSpriteExtra::create(ButtonSprite::create("CLEAR CUBE", "goldFont.fnt", "GJ_button_06.png", 0.65f), this, menu_selector(MediaControlPopup::onClear));
        b5->setPosition({86.f, 36.f});
        m_buttonMenu->addChild(b5);

        auto cur = fs::path(Mod::get()->getSettingValue<std::string>("media-file")).filename().string();
        m_statusLbl = CCLabelBMFont::create(cur.empty() ? "No file selected" : fmt::format("Active: {}", cur).c_str(), "chatFont.fnt");
        m_statusLbl->setScale(0.75f);
        m_statusLbl->setAnchorPoint({0.f, 0.5f});
        m_statusLbl->setPosition({155.f, 36.f});
        m_mainLayer->addChild(m_statusLbl);

        return true;
    }

    void onTogEn(CCObject* s) { Mod::get()->setSettingValue("enabled", !static_cast<CCMenuItemToggler*>(s)->isToggled()); }
    void onTogRot(CCObject* s) { Mod::get()->setSettingValue("rotate-with-cube", !static_cast<CCMenuItemToggler*>(s)->isToggled()); }
    void onTogGar(CCObject* s) { Mod::get()->setSettingValue("show-in-garage", !static_cast<CCMenuItemToggler*>(s)->isToggled()); }
    void onTogProf(CCObject* s) { Mod::get()->setSettingValue("show-in-profile", !static_cast<CCMenuItemToggler*>(s)->isToggled()); }

    void onPickGifImg(CCObject*) { launchPicker(false); }
    void onPickVideo(CCObject*)  { launchPicker(true); }
    void onPickObj(CCObject*)    { launchPicker(false); }

    void onPlaceLevel(CCObject*) {
        auto p = fs::path(Mod::get()->getSettingValue<std::string>("media-file"));
        importMediaIntoEditor(m_editor, p);
    }

    void onClear(CCObject*) {
        Mod::get()->setSettingValue("media-file", std::string(""));
        if (m_statusLbl) m_statusLbl->setString("No file selected");
        if (auto* garage = CCDirector::sharedDirector()->getRunningScene()->getChildByType<GJGarageLayer>(0)) {
            if (garage->m_playerObject) {
                garage->m_playerObject->updatePlayerFrame(GameManager::get()->getPlayerFrame(), IconType::Cube);
            }
        }
        FLAlertLayer::create("Cleared", "Reset cube back to standard GD icon.", "OK")->show();
    }

public:
    static MediaControlPopup* create(LevelEditorLayer* editor = nullptr) {
        auto ret = new MediaControlPopup();
        if (ret && ret->init(editor)) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }
};
class MediaOverlayNode : public CCNode {
protected:
    CCSprite* m_sprite = nullptr;
    CCDrawNode* m_drawNode = nullptr;
    std::vector<CCTexture2D*> m_textures;
    std::vector<Vec3> m_verts;
    std::vector<Tri> m_tris;
    bool m_is3D = false;
    float m_rotX = 0.f, m_rotY = 0.f, m_timer = 0.f;
    size_t m_currentIdx = 0;

public:
    ~MediaOverlayNode() override {
        for (auto* tex : m_textures) if (tex) tex->release();
    }

    static MediaOverlayNode* create(const std::string& pathStr) {
        auto ret = new MediaOverlayNode();
        if (ret && ret->initWithMedia(fs::path(pathStr))) {
            ret->autorelease();
            return ret;
        }
        CC_SAFE_DELETE(ret);
        return nullptr;
    }

    bool loadObjModel(const fs::path& objPath) {
        std::ifstream file(objPath);
        if (!file) return false;
        std::string line;
        Vec3 minV{1e9f, 1e9f, 1e9f}, maxV{-1e9f, -1e9f, -1e9f};
        while (std::getline(file, line)) {
            std::istringstream iss(line);
            std::string prefix;
            iss >> prefix;
            if (prefix == "v") {
                Vec3 v{};
                iss >> v.x >> v.y >> v.z;
                minV = {std::min(minV.x, v.x), std::min(minV.y, v.y), std::min(minV.z, v.z)};
                maxV = {std::max(maxV.x, v.x), std::max(maxV.y, v.y), std::max(maxV.z, v.z)};
                m_verts.push_back(v);
            } else if (prefix == "f") {
                std::vector<int> idx;
                std::string tok;
                while (iss >> tok) {
                    size_t slash = tok.find('/');
                    int vi = std::stoi(slash == std::string::npos ? tok : tok.substr(0, slash));
                    if (vi < 0) vi = static_cast<int>(m_verts.size()) + vi + 1;
                    idx.push_back(vi - 1);
                }
                for (size_t i = 1; i + 1 < idx.size(); ++i) m_tris.push_back({idx[0], idx[i], idx[i + 1]});
            }
        }
        if (m_verts.empty() || m_tris.empty()) return false;
        Vec3 center{(minV.x + maxV.x) * 0.5f, (minV.y + maxV.y) * 0.5f, (minV.z + maxV.z) * 0.5f};
        float norm = 26.f / std::max({maxV.x - minV.x, maxV.y - minV.y, maxV.z - minV.z, 0.001f});
        for (auto& v : m_verts) v = {(v.x - center.x) * norm, (v.y - center.y) * norm, (v.z - center.z) * norm};
        m_drawNode = CCDrawNode::create();
        this->addChild(m_drawNode);
        m_is3D = true;
        return true;
    }

    void render3D() {
        if (!m_drawNode) return;
        m_drawNode->clear();
        float cx = std::cos(m_rotX * 0.01745329f), sx = std::sin(m_rotX * 0.01745329f);
        float cy = std::cos(m_rotY * 0.01745329f), sy = std::sin(m_rotY * 0.01745329f);
        std::vector<Vec3> rotVerts(m_verts.size());
        std::vector<CCPoint> proj(m_verts.size());
        for (size_t i = 0; i < m_verts.size(); ++i) {
            auto v = m_verts[i];
            float x1 = v.x * cy + v.z * sy, z1 = -v.x * sy + v.z * cy;
            float y2 = v.y * cx - z1 * sx, z2 = v.y * sx + z1 * cx;
            rotVerts[i] = {x1, y2, z2};
            float fov = 90.f / (90.f + z2);
            proj[i] = CCPoint(x1 * fov, y2 * fov);
        }
        std::vector<std::pair<float, size_t>> order(m_tris.size());
        for (size_t i = 0; i < m_tris.size(); ++i) {
            const auto& t = m_tris[i];
            order[i] = {(rotVerts[t.a].z + rotVerts[t.b].z + rotVerts[t.c].z) / 3.f, i};
        }
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (const auto& [_, ti] : order) {
            const auto& t = m_tris[ti];
            Vec3 p0 = rotVerts[t.a], p1 = rotVerts[t.b], p2 = rotVerts[t.c];
            Vec3 u{p1.x - p0.x, p1.y - p0.y, p1.z - p0.z}, v{p2.x - p0.x, p2.y - p0.y, p2.z - p0.z};
            Vec3 n{u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
            float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (len <= 0.0001f) continue;
            float light = std::clamp((-n.z / len) * 0.7f + 0.3f, 0.15f, 1.0f);
            CCPoint pts[3] = {proj[t.a], proj[t.b], proj[t.c]};
            m_drawNode->drawPolygon(pts, 3, {0.25f * light, 0.85f * light, 1.0f * light, 0.92f}, 0.4f, {1.f, 1.f, 1.f, 0.45f});
        }
    }

    bool loadGifFrames(const fs::path& gifPath, int startF, int endF) {
        std::ifstream file(gifPath, std::ios::binary | std::ios::ate);
        if (!file) return false;
        std::streamsize size = file.tellg();
        file.seekg(0, std::ios::beg);
        std::vector<unsigned char> buffer(size);
        if (!file.read(reinterpret_cast<char*>(buffer.data()), size)) return false;
        int* delays = nullptr;
        int w = 0, h = 0, frames = 0, comp = 0;
        unsigned char* data = stbi_load_gif_from_memory(buffer.data(), static_cast<int>(size), &delays, &w, &h, &frames, &comp, 4);
        if (!data || frames <= 0) { if (data) stbi_image_free(data); if (delays) free(delays); return false; }
        int s = std::clamp(startF - 1, 0, frames - 1);
        int e = (endF <= 0 || endF > frames) ? frames : endF;
        if (s >= e) { s = 0; e = frames; }
        size_t frameBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
        for (int i = s; i < e; ++i) {
            auto* tex = new CCTexture2D();
            if (tex->initWithData(data + (i * frameBytes), kCCTexture2DPixelFormat_RGBA8888, w, h, CCSize(w, h))) m_textures.push_back(tex);
            else tex->release();
        }
        stbi_image_free(data);
        if (delays) free(delays);
        return !m_textures.empty();
    }

    bool initWithMedia(const fs::path& filePath) {
        if (!CCNode::init() || filePath.empty() || !fs::exists(filePath)) return false;
        auto ext = filePath.extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (ext == ".obj") {
            if (!loadObjModel(filePath)) return false;
            render3D();
            this->scheduleUpdate();
            return true;
        }
        bool seqMode = Mod::get()->getSettingValue<bool>("is-sequence");
        int startF = std::max(1, static_cast<int>(Mod::get()->getSettingValue<int64_t>("start-frame")));
        int endF = static_cast<int>(Mod::get()->getSettingValue<int64_t>("end-frame"));
        if (ext == ".gif" && !seqMode) {
            if (!loadGifFrames(filePath, startF, endF)) return false;
        } else if (seqMode) {
            std::vector<std::string> paths;
            for (const auto& entry : fs::directory_iterator(filePath.parent_path())) {
                if (!entry.is_regular_file()) continue;
                auto fext = entry.path().extension().string();
                std::transform(fext.begin(), fext.end(), fext.begin(), ::tolower);
                if (fext == ".png" || fext == ".jpg" || fext == ".jpeg" || fext == ".webp") paths.push_back(entry.path().string());
            }
            std::sort(paths.begin(), paths.end());
            if (paths.empty()) return false;
            size_t s = std::min(static_cast<size_t>(startF - 1), paths.size() - 1);
            size_t e = (endF <= 0 || static_cast<size_t>(endF) > paths.size()) ? paths.size() : static_cast<size_t>(endF);
            if (s >= e) { s = 0; e = paths.size(); }
            for (size_t i = s; i < e; ++i) {
                if (auto* tex = CCTextureCache::sharedTextureCache()->addImage(paths[i].c_str(), false)) { tex->retain(); m_textures.push_back(tex); }
            }
        } else {
            if (auto* tex = CCTextureCache::sharedTextureCache()->addImage(filePath.string().c_str(), false)) { tex->retain(); m_textures.push_back(tex); }
        }
        if (m_textures.empty()) return false;
        m_sprite = CCSprite::createWithTexture(m_textures[0]);
        if (!m_sprite) return false;
        m_sprite->setColor({255, 255, 255});
        float maxDim = std::max(m_sprite->getContentWidth(), m_sprite->getContentHeight());
        if (maxDim > 0.f) m_sprite->setScale(30.f / maxDim);
        this->addChild(m_sprite);
        this->scheduleUpdate();
        return true;
    }

    void update(float dt) override {
        this->setScale(static_cast<float>(Mod::get()->getSettingValue<double>("scale")));
        if (m_is3D) {
            m_rotX += static_cast<float>(Mod::get()->getSettingValue<double>("spin-3d-x")) * dt;
            m_rotY += static_cast<float>(Mod::get()->getSettingValue<double>("spin-3d-y")) * dt;
            render3D();
            return;
        }
        if (m_textures.size() <= 1) return;
        float frameDur = 1.f / std::max(1.f, static_cast<float>(Mod::get()->getSettingValue<double>("fps")));
        m_timer += dt;
        while (m_timer >= frameDur) {
            m_timer -= frameDur;
            m_currentIdx = (m_currentIdx + 1) % m_textures.size();
            auto* tex = m_textures[m_currentIdx];
            m_sprite->setTexture(tex);
            m_sprite->setTextureRect({0.f, 0.f, tex->getContentSize().width, tex->getContentSize().height});
        }
    }
};

class $modify(MediaPlayerObject, PlayerObject) {
    struct Fields { MediaOverlayNode* m_mediaNode = nullptr; };
    bool init(int player, int ship, GJBaseGameLayer* gameLayer, CCLayer* layer, bool playLayer) {
        if (!PlayerObject::init(player, ship, gameLayer, layer, playLayer)) return false;
        if (!Mod::get()->getSettingValue<bool>("enabled")) return true;
        if (auto node = MediaOverlayNode::create(Mod::get()->getSettingValue<std::string>("media-file"))) {
            if (m_iconSprite) m_iconSprite->setVisible(false);
            if (m_iconSpriteSecondary) m_iconSpriteSecondary->setVisible(false);
            if (m_iconSpriteWhitener) m_iconSpriteWhitener->setVisible(false);
cat << 'EOF' >> "$HOME/CustomMediaCube/src/main.cpp"
            if (m_iconGlow) m_iconGlow->setVisible(false);
            this->addChild(node, 10);
            m_fields->m_mediaNode = node;
        }
        return true;
    }
    void update(float dt) override {
        PlayerObject::update(dt);
        if (m_fields->m_mediaNode && !Mod::get()->getSettingValue<bool>("rotate-with-cube")) m_fields->m_mediaNode->setRotation(-this->getRotation());
    }
};

class $modify(MediaSimplePlayer, SimplePlayer) {
    void updatePlayerFrame(int frame, IconType type) {
        SimplePlayer::updatePlayerFrame(frame, type);
        if (auto existing = this->getChildByID("media-cube-overlay")) existing->removeFromParent();
        if (m_firstLayer) m_firstLayer->setVisible(true);
        if (m_secondLayer) m_secondLayer->setVisible(true);
        if (m_detailSprite) m_detailSprite->setVisible(true);
        if (m_outlineSprite) m_outlineSprite->setVisible(true);

        if (!Mod::get()->getSettingValue<bool>("enabled") || !Mod::get()->getSettingValue<bool>("show-in-garage") || type != IconType::Cube) return;
        if (!this->getParent() || !typeinfo_cast<GJGarageLayer*>(this->getParent())) return;
        if (auto node = MediaOverlayNode::create(Mod::get()->getSettingValue<std::string>("media-file"))) {
            node->setID("media-cube-overlay");
            if (m_firstLayer) m_firstLayer->setVisible(false);
            if (m_secondLayer) m_secondLayer->setVisible(false);
            if (m_detailSprite) m_detailSprite->setVisible(false);
            if (m_outlineSprite) m_outlineSprite->setVisible(false);
            this->addChild(node, 10);
        }
    }
};

class $modify(MediaProfilePage, ProfilePage) {
    void loadPageFromUserInfo(GJUserScore* score) {
        ProfilePage::loadPageFromUserInfo(score);
        if (!Mod::get()->getSettingValue<bool>("enabled") || !Mod::get()->getSettingValue<bool>("show-in-profile") || !m_ownProfile) return;
        if (auto* player = static_cast<SimplePlayer*>(this->getChildByIDRecursive("player-icon"))) {
            if (auto existing = player->getChildByID("media-cube-overlay")) existing->removeFromParent();
            if (auto node = MediaOverlayNode::create(Mod::get()->getSettingValue<std::string>("media-file"))) {
                node->setID("media-cube-overlay");
                if (player->m_firstLayer) player->m_firstLayer->setVisible(false);
                if (player->m_secondLayer) player->m_secondLayer->setVisible(false);
                if (player->m_detailSprite) player->m_detailSprite->setVisible(false);
                if (player->m_outlineSprite) player->m_outlineSprite->setVisible(false);
                player->addChild(node, 10);
            }
        }
    }
};

class $modify(MediaGarageLayer, GJGarageLayer) {
    bool init() {
        if (!GJGarageLayer::init()) return false;
        auto spr = CCSprite::createWithSpriteFrameName("GJ_plusBtn_001.png");
        spr->setScale(0.75f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(MediaGarageLayer::onOpenPopup));
        auto menu = CCMenu::createWithItem(btn);
        menu->setPosition({35.f, 80.f});
        this->addChild(menu, 20);
        return true;
    }
    void onOpenPopup(CCObject*) {
        if (auto pop = MediaControlPopup::create(nullptr)) pop->show();
    }
};

class $modify(MediaEditorUI, EditorUI) {
    bool init(LevelEditorLayer* editor) {
        if (!EditorUI::init(editor)) return false;
        auto spr = CCSprite::createWithSpriteFrameName("GJ_plusBtn_001.png");
        spr->setScale(0.7f);
        auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(MediaEditorUI::onOpenPopup));
        auto menu = CCMenu::createWithItem(btn);
        auto winSize = CCDirector::sharedDirector()->getWinSize();
        menu->setPosition({winSize.width - 110.f, winSize.height - 28.f});
        this->addChild(menu, 20);
        return true;
    }
    void onOpenPopup(CCObject*) {
        if (auto pop = MediaControlPopup::create(m_editorLayer)) pop->show();
    }
};
