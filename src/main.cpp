#include <Geode/Geode.hpp>
#include <Geode/loader/SettingV3.hpp>
#include <Geode/binding/SimplePlayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <Geode/modify/SimplePlayer.hpp>
#include <Geode/modify/GJGarageLayer.hpp>
#include <Geode/modify/ProfilePage.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <vector>
#include <cmath>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_GIF
#include "stb_image.h"

using namespace geode::prelude;
namespace fs = std::filesystem;

struct Vec3 { float x, y, z; };
struct Tri { int a, b, c; };

class MediaOverlayNode : public CCNode {
protected:
    CCSprite* m_sprite = nullptr;
    CCDrawNode* m_drawNode = nullptr;
    std::vector<CCTexture2D*> m_textures;
    std::vector<Vec3> m_verts;
    std::vector<Tri> m_tris;
    bool m_is3D = false;
    float m_rotX = 0.f;
    float m_rotY = 0.f;
    float m_timer = 0.f;
    size_t m_currentIdx = 0;

public:
    ~MediaOverlayNode() override {
        for (auto* tex : m_textures) if (tex) tex->release();
    }

    static MediaOverlayNode* create(const fs::path& filePath) {
        auto ret = new MediaOverlayNode();
        if (ret && ret->initWithMedia(filePath)) {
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
        float maxExtent = std::max({maxV.x - minV.x, maxV.y - minV.y, maxV.z - minV.z, 0.001f});
        float norm = 26.f / maxExtent;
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
        if (auto node = MediaOverlayNode::create(Mod::get()->getSettingValue<std::filesystem::path>("media-file"))) {
            if (m_iconSprite) m_iconSprite->setVisible(false);
            if (m_iconSpriteSecondary) m_iconSpriteSecondary->setVisible(false);
            if (m_iconSpriteWhitener) m_iconSpriteWhitener->setVisible(false);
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
        if (!Mod::get()->getSettingValue<bool>("enabled") || !Mod::get()->getSettingValue<bool>("show-in-garage") || type != IconType::Cube) return;
        if (!this->getParent() || !typeinfo_cast<GJGarageLayer*>(this->getParent())) return;
        if (auto existing = this->getChildByID("media-cube-overlay")) existing->removeFromParent();
        if (auto node = MediaOverlayNode::create(Mod::get()->getSettingValue<std::filesystem::path>("media-file"))) {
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
        if (auto* player = typeinfo_cast<SimplePlayer*>(this->getChildByIDRecursive("player-icon"))) {
            if (auto existing = player->getChildByID("media-cube-overlay")) existing->removeFromParent();
            if (auto node = MediaOverlayNode::create(Mod::get()->getSettingValue<std::filesystem::path>("media-file"))) {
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
