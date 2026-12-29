/**
 * @file NativeCaptcha.h
 * @brief 原生行为验证码（滑块/旋转）— 纯 C++ 本地生成，不依赖 captcha-server
 *
 * 功能概述：
 *   - 滑块：生成 300x150 场景 PNG（渐变底+随机图形），挖出 48x48 拼块，
 *     答案 X 存入 MemCache（120s 一次性），前端拖拽提交 x 偏移校验
 *   - 旋转：生成 160x160 圆图（箭头指示方向）旋转 θ 度，
 *     答案角度存 MemCache，前端提交恢复角度校验（±10° 容差）
 *   - 出图格式 data:image/png;base64,... 与 captcha-server/gRPC 返回一致，
 *     CaptchaCtrl 原样透传，前端协议零改动
 *
 * 校验：
 *   - verifySlide:  |提交x - 目标x| <= 6 视为通过，命中即销毁 key（防重放）
 *   - verifyRotate: 提交角度与目标角度（或其补角）环形距离 <= 10 通过
 *
 * 说明：PNG 编码为最小实现（zlib stored blocks，无压缩依赖），
 *       每张图几 KB，登录低频场景足够。
 */
#pragma once

#include <string>
#include <vector>
#include <random>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <optional>
#include <unordered_map>
#include <json/json.h>
#include <drogon/utils/Utilities.h>
#include <trantor/utils/Logger.h>
#include "../common/TokenCache.h"   // MemCache

namespace nativecaptcha {

// ===================== 随机数 =====================
inline std::mt19937& rng() {
    static std::mt19937 gen(std::random_device{}());
    return gen;
}
inline int randInt(int lo, int hi) {
    std::uniform_int_distribution<int> d(lo, hi);
    return d(rng());
}
inline double randF(double lo, double hi) {
    std::uniform_real_distribution<double> d(lo, hi);
    return d(rng());
}

// ===================== RGBA 画布 =====================
struct Img {
    int w = 0, h = 0;
    std::vector<uint8_t> px;   // RGBA
    Img(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_ * 4, 0) {}
    uint8_t* at(int x, int y) { return &px[((size_t)y * w + x) * 4]; }
    const uint8_t* at(int x, int y) const { return &px[((size_t)y * w + x) * 4]; }
    void set(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        uint8_t* p = at(x, y); p[0] = r; p[1] = g; p[2] = b; p[3] = a;
    }
    /// alpha 混合覆盖
    void blend(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        uint8_t* p = at(x, y);
        float t = a / 255.0f;
        p[0] = (uint8_t)(r * t + p[0] * (1 - t));
        p[1] = (uint8_t)(g * t + p[1] * (1 - t));
        p[2] = (uint8_t)(b * t + p[2] * (1 - t));
        p[3] = 255;
    }
    void fillCircle(int cx, int cy, int r, uint8_t cr, uint8_t cg, uint8_t cb, uint8_t a) {
        for (int y = cy - r; y <= cy + r; ++y)
            for (int x = cx - r; x <= cx + r; ++x) {
                int dx = x - cx, dy = y - cy;
                if (dx * dx + dy * dy <= r * r) blend(x, y, cr, cg, cb, a);
            }
    }
};

// ===================== PNG 编码（zlib stored blocks）=====================
inline uint32_t crc32Of(const uint8_t* d, size_t n) {
    static uint32_t tbl[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            tbl[i] = c;
        }
        init = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = tbl[(c ^ d[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

inline void be32(std::string& s, uint32_t v) {
    s += (char)((v >> 24) & 0xFF); s += (char)((v >> 16) & 0xFF);
    s += (char)((v >> 8) & 0xFF);  s += (char)(v & 0xFF);
}

inline void pngChunk(std::string& png, const char* type, const std::string& data) {
    be32(png, (uint32_t)data.size());
    size_t off = png.size();
    png.append(type, 4); png += data;
    be32(png, crc32Of((const uint8_t*)png.data() + off, 4 + data.size()));
}

inline std::string encodePng(const Img& img) {
    // 原始扫描线：每行前加 filter=0
    std::string raw;
    raw.reserve((size_t)img.h * (img.w * 4 + 1));
    for (int y = 0; y < img.h; ++y) {
        raw += '\0';
        raw.append((const char*)&img.px[(size_t)y * img.w * 4], img.w * 4);
    }
    // zlib stored blocks（0x78 0x01 + deflate stored + adler32）
    std::string z;
    z += '\x78'; z += '\x01';
    size_t pos = 0;
    while (pos < raw.size()) {
        uint16_t len = (uint16_t)std::min<size_t>(65535, raw.size() - pos);
        bool last = (pos + len == raw.size());
        z += (char)(last ? 1 : 0);
        z += (char)(len & 0xFF); z += (char)((len >> 8) & 0xFF);
        uint16_t nlen = ~len;
        z += (char)(nlen & 0xFF); z += (char)((nlen >> 8) & 0xFF);
        z.append(raw, pos, len);
        pos += len;
    }
    uint32_t s1 = 1, s2 = 0;
    for (uint8_t c : raw) { s1 = (s1 + c) % 65521; s2 = (s2 + s1) % 65521; }
    be32(z, (s2 << 16) | s1);

    std::string png = "\x89PNG\r\n\x1a\n";
    std::string ihdr;
    be32(ihdr, (uint32_t)img.w); be32(ihdr, (uint32_t)img.h);
    ihdr += (char)8; ihdr += (char)6; ihdr += '\0'; ihdr += '\0'; ihdr += '\0';
    pngChunk(png, "IHDR", ihdr);
    pngChunk(png, "IDAT", z);
    pngChunk(png, "IEND", "");
    return png;
}

inline std::string dataUriPng(const Img& img) {
    std::string png = encodePng(img);
    return "data:image/png;base64," + drogon::utils::base64Encode(
        (const unsigned char*)png.data(), png.size());
}

// ===================== 场景生成 =====================
/// 渐变底 + 随机圆形/线条/噪点的杂景
inline Img makeScene(int w, int h) {
    Img img(w, h);
    uint8_t r1 = (uint8_t)randInt(60, 200), g1 = (uint8_t)randInt(60, 200), b1 = (uint8_t)randInt(120, 230);
    uint8_t r2 = (uint8_t)randInt(60, 200), g2 = (uint8_t)randInt(60, 200), b2 = (uint8_t)randInt(120, 230);
    for (int y = 0; y < h; ++y) {
        float t = (float)y / h;
        for (int x = 0; x < w; ++x)
            img.set(x, y,
                    (uint8_t)(r1 + (r2 - r1) * t),
                    (uint8_t)(g1 + (g2 - g1) * t),
                    (uint8_t)(b1 + (b2 - b1) * t), 255);
    }
    for (int i = 0; i < 6; ++i)   // 随机圆
        img.fillCircle(randInt(0, w - 1), randInt(0, h - 1), randInt(8, 30),
                       (uint8_t)randInt(80, 240), (uint8_t)randInt(80, 240),
                       (uint8_t)randInt(80, 240), (uint8_t)randInt(40, 110));
    for (int i = 0; i < 4; ++i) { // 干扰折线
        int x0 = randInt(0, w - 1), y0 = randInt(0, h - 1);
        int x1 = randInt(0, w - 1), y1 = randInt(0, h - 1);
        int steps = std::max(abs(x1 - x0), abs(y1 - y0));
        for (int s = 0; s <= steps; ++s) {
            int x = x0 + (x1 - x0) * s / steps, y = y0 + (y1 - y0) * s / steps;
            img.blend(x, y, (uint8_t)randInt(50, 200), (uint8_t)randInt(50, 200),
                      (uint8_t)randInt(50, 200), 160);
        }
    }
    for (int i = 0; i < 200; ++i) // 噪点
        img.blend(randInt(0, w - 1), randInt(0, h - 1),
                  (uint8_t)randInt(0, 255), (uint8_t)randInt(0, 255),
                  (uint8_t)randInt(0, 255), (uint8_t)randInt(60, 160));
    return img;
}

// 答案存储前缀：必须与登录票据前缀 "bhc:" 不同，
// 否则客户端可用 code="ncap:<uuid>" 冒充票据绕过验证码
inline const std::string kAnsPrefix = "ncap:";

/// 取出并销毁答案（一次性）
inline std::optional<std::string> takeAnswer(const std::string& uuid) {
    auto v = MemCache::instance().getString(kAnsPrefix + uuid);
    if (v) MemCache::instance().remove(kAnsPrefix + uuid);
    return v;
}

// ===================== 拖动轨迹人机校验 =====================
/// track: [[x,y,t],...]  x/y 像素，t 毫秒（相对/绝对均可，只看差值）
/// 规则：点数 6~2000、耗时 250ms~20s、时间单调；
///       速度变异系数过低（匀速）且 Y 完全无抖动 → 判机器；
///       checkFinal 时轨迹终点须与提交值一致（防只伪造结果不伪造过程）
inline bool humanTrack(const Json::Value& tr, double finalX, bool checkFinal) {
    if (!tr.isArray() || tr.size() < 6 || tr.size() > 2000) return false;
    std::vector<double> xs, ys, ts;
    for (Json::ArrayIndex i = 0; i < tr.size(); ++i) {
        const auto& p = tr[i];
        if (!p.isArray() || p.size() < 3) return false;
        if (!p[0u].isNumeric() || !p[1u].isNumeric() || !p[2u].isNumeric()) return false;
        xs.push_back(p[0u].asDouble());
        ys.push_back(p[1u].asDouble());
        ts.push_back(p[2u].asDouble());
    }
    for (size_t i = 1; i < ts.size(); ++i) if (ts[i] < ts[i - 1]) return false;
    double dur = ts.back() - ts.front();
    if (dur < 250 || dur > 20000) return false;
    if (checkFinal && std::abs(xs.back() - finalX) > 4) return false;

    std::vector<double> v;
    for (size_t i = 1; i < xs.size(); ++i) {
        double dt = ts[i] - ts[i - 1];
        if (dt > 0) v.push_back((xs[i] - xs[i - 1]) / dt);
    }
    if (v.size() < 4) return false;
    double mean = 0; for (double a : v) mean += a; mean /= v.size();
    double var = 0;  for (double a : v) var += (a - mean) * (a - mean); var /= v.size();
    double cv = std::abs(mean) > 1e-6 ? std::sqrt(var) / std::abs(mean) : 0;
    auto [ymin, ymax] = std::minmax_element(ys.begin(), ys.end());
    double yRange = *ymax - *ymin;

    if (cv < 0.05) return false;                    // 近乎完美匀速
    if (cv < 0.15 && yRange < 1) return false;      // 匀速 + 纯水平直线
    return true;
}

// ===================== 滑块验证码 =====================
struct SlideOut {
    std::string key, masterUri, tileUri;
    int tileX = 0, tileY = 0, tileW = 0, tileH = 0;
    int mw = 0, mh = 0;
};

inline SlideOut genSlide() {
    const int MW = 300, MH = 150, TW = 48, TH = 48;
    Img scene = makeScene(MW, MH);
    int tx = randInt(TW + 20, MW - TW - 10);   // 留出起始拖动空间
    int ty = randInt(6, MH - TH - 6);

    // 拼块：从场景抠出 + 白边圆角
    Img tile(TW, TH);
    const int RR = 6;
    for (int y = 0; y < TH; ++y)
        for (int x = 0; x < TW; ++x) {
            bool corner = false;
            for (auto [cx, cy] : {std::pair{RR - 1, RR - 1}, {TW - RR, RR - 1},
                                  {RR - 1, TH - RR}, {TW - RR, TH - RR}}) {
                int dx = x - cx, dy = y - cy;
                if ((x < RR || x >= TW - RR) && (y < RR || y >= TH - RR)
                    && dx * dx + dy * dy > RR * RR) corner = true;
            }
            if (corner) { tile.set(x, y, 0, 0, 0, 0); continue; }
            const uint8_t* s = scene.at(tx + x, ty + y);
            bool edge = (x < 2 || x >= TW - 2 || y < 2 || y >= TH - 2);
            if (edge) tile.set(x, y, 255, 255, 255, 255);
            else      tile.set(x, y, s[0], s[1], s[2], 255);
        }

    // 缺口：场景上把该区域压暗 + 描边
    for (int y = 0; y < TH; ++y)
        for (int x = 0; x < TW; ++x) {
            bool edge = (x < 2 || x >= TW - 2 || y < 2 || y >= TH - 2);
            if (edge) scene.blend(tx + x, ty + y, 255, 255, 255, 140);
            else      scene.blend(tx + x, ty + y, 0, 0, 0, 120);
        }

    std::string uuid = drogon::utils::getUuid();
    SlideOut out;
    out.key = "nc:s:" + uuid;
    out.masterUri = dataUriPng(scene);
    out.tileUri   = dataUriPng(tile);
    out.tileX = 0;              // 拼块初始 x=0（用户向右拖）
    out.tileY = ty;
    out.tileW = TW; out.tileH = TH;
    out.mw = MW; out.mh = MH;
    MemCache::instance().setString(kAnsPrefix + uuid, std::to_string(tx), 120);
    return out;
}

inline bool verifySlide(const std::string& uuid, int x, const Json::Value& track) {
    auto v = takeAnswer(uuid);   // 先销毁：轨迹不过也作废，防同 key 反复试
    if (!v) return false;
    int target = 0;
    try { target = std::stoi(*v); } catch (...) { return false; }
    if (std::abs(x - target) > 6) return false;
    return humanTrack(track, x, true);
}

// ===================== 旋转验证码 =====================
struct RotateOut { std::string key, masterUri, thumbUri; };

/// 带方向的圆图：渐变圆底 + 向上箭头 + 刻度
inline Img makeRotateScene(int size) {
    Img img(size, size);
    int cx = size / 2, cy = size / 2, R = size / 2 - 2;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            int dx = x - cx, dy = y - cy;
            int d2 = dx * dx + dy * dy;
            if (d2 > R * R) { img.set(x, y, 0, 0, 0, 0); continue; }
            float t = std::sqrt((double)d2) / R;
            img.set(x, y, (uint8_t)(70 + 120 * t), (uint8_t)(90 + 80 * t),
                    (uint8_t)(180 + 60 * t), 255);
        }
    // 刻度环
    for (int i = 0; i < 24; ++i) {
        double a = i * M_PI / 12;
        int x = cx + (int)(R * 0.9 * std::cos(a));
        int y = cy + (int)(R * 0.9 * std::sin(a));
        img.fillCircle(x, y, 1, 255, 255, 255, 200);
    }
    // 向上箭头（杆 + 箭头三角）
    int aw = size / 18;
    for (int y = cy - size / 4; y <= cy + size / 4; ++y)
        for (int x = cx - aw; x <= cx + aw; ++x)
            img.set(x, y, 255, 255, 255, 255);
    for (int dy = 0; dy <= size / 6; ++dy) {
        int half = size / 6 - dy;
        for (int x = cx - half; x <= cx + half; ++x)
            img.set(x, cy - size / 4 - dy, 255, 255, 255, 255);
    }
    // 中心锚点
    img.fillCircle(cx, cy, size / 14, 230, 90, 60, 255);
    return img;
}

/// 图像旋转（最近邻，越界透明）
inline Img rotateImg(const Img& src, double deg) {
    Img dst(src.w, src.h);
    double rad = deg * M_PI / 180.0;
    double cs = std::cos(-rad), sn = std::sin(-rad);
    double cx = src.w / 2.0, cy = src.h / 2.0;
    for (int y = 0; y < src.h; ++y)
        for (int x = 0; x < src.w; ++x) {
            double dx = x - cx, dy = y - cy;
            int sx = (int)std::lround(cs * dx - sn * dy + cx);
            int sy = (int)std::lround(sn * dx + cs * dy + cy);
            if (sx >= 0 && sy >= 0 && sx < src.w && sy < src.h) {
                const uint8_t* p = src.at(sx, sy);
                uint8_t* q = dst.at(x, y);
                q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = p[3];
            }
        }
    return dst;
}

/// 最近邻缩放
inline Img scaleImg(const Img& src, int w, int h) {
    Img dst(w, h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = src.at(x * src.w / w, y * src.h / h);
            uint8_t* q = dst.at(x, y);
            q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = p[3];
        }
    return dst;
}

inline RotateOut genRotate() {
    const int SIZE = 160;
    Img upright = makeRotateScene(SIZE);
    int angle = randInt(15, 345);
    Img rotated = rotateImg(upright, (double)angle);
    Img thumb   = scaleImg(rotated, 80, 80);

    std::string uuid = drogon::utils::getUuid();
    RotateOut out;
    out.key = "nc:r:" + uuid;
    out.masterUri = dataUriPng(rotated);
    out.thumbUri  = dataUriPng(thumb);
    MemCache::instance().setString(kAnsPrefix + uuid, std::to_string(angle), 120);
    return out;
}

/// track 为旋转滑条的拖动轨迹（滑条位置↔角度线性映射，终点不强校验）
inline bool verifyRotate(const std::string& uuid, int angle, const Json::Value& track) {
    auto v = takeAnswer(uuid);
    if (!v) return false;
    if (!humanTrack(track, 0, false)) return false;
    int stored = 0;
    try { stored = std::stoi(*v); } catch (...) { return false; }
    // 图已被顺时针转了 θ，用户顺时针再转 360-θ 即复位；环形距离 ±10°
    int a = ((angle % 360) + 360) % 360;
    int want = (360 - stored) % 360;
    int d = std::abs(a - want);
    return std::min(d, 360 - d) <= 10;
}

// ===================== 文字点选验证码 =====================
/// 5x7 点阵（排除易混淆 I/L/O/Q/V/0/1/9）
inline const std::vector<uint8_t>& clickGlyph(char c) {
    static const std::unordered_map<char, std::vector<uint8_t>> font = {
        {'2', {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}}, {'3', {0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}},
        {'4', {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}}, {'5', {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}},
        {'6', {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}}, {'7', {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}},
        {'8', {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}},
        {'A', {0x04,0x0A,0x11,0x1F,0x11,0x11,0x11}}, {'B', {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}},
        {'C', {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}}, {'D', {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}},
        {'E', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}}, {'F', {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}},
        {'G', {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}}, {'H', {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}},
        {'J', {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}}, {'K', {0x11,0x12,0x14,0x18,0x14,0x12,0x11}},
        {'M', {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}}, {'N', {0x11,0x19,0x15,0x13,0x11,0x11,0x11}},
        {'P', {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}}, {'R', {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}},
        {'S', {0x0E,0x11,0x10,0x0E,0x01,0x11,0x0E}}, {'T', {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}},
        {'U', {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}}, {'W', {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}},
        {'X', {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}}, {'Y', {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}},
        {'Z', {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}},
    };
    static const std::vector<uint8_t> blank(7, 0);
    auto it = font.find(c);
    return it != font.end() ? it->second : blank;
}

/// 渲染单字符：放大 4 倍 + 深色描边 + 随机旋转，返回 40x40 透明底图
inline Img renderChar(char c) {
    const int S = 40, SC = 4;
    Img g(S, S);
    const auto& gl = clickGlyph(c);
    int ox = (S - 5 * SC) / 2, oy = (S - 7 * SC) / 2;
    uint8_t r = (uint8_t)randInt(200, 255), gg = (uint8_t)randInt(200, 255), b = (uint8_t)randInt(60, 255);
    for (int pass = 0; pass < 2; ++pass)          // pass0 描边，pass1 正文
        for (int row = 0; row < 7; ++row)
            for (int col = 0; col < 5; ++col) {
                if (!(gl[row] & (0x10 >> col))) continue;
                int e = pass == 0 ? 1 : 0;
                for (int y = -e; y < SC + e; ++y)
                    for (int x = -e; x < SC + e; ++x) {
                        if (pass == 0) g.set(ox + col * SC + x, oy + row * SC + y, 20, 20, 30, 255);
                        else           g.set(ox + col * SC + x, oy + row * SC + y, r, gg, b, 255);
                    }
            }
    return rotateImg(g, randF(-45, 45));
}

struct ClickOut { std::string key, masterUri, hint; int mw = 0, mh = 0; };

/// 场景随机散布 5 个字符，其中 3 个为目标；用户按提示顺序依次点击
inline ClickOut genClick() {
    const int MW = 300, MH = 150, N = 5, NT = 3;
    static const char pool[] = "2345678ABCDEFGHJKMNPRSTUWXYZ";
    Img scene = makeScene(MW, MH);

    std::vector<char> chars;
    while ((int)chars.size() < N) {
        char c = pool[randInt(0, (int)sizeof(pool) - 2)];
        if (std::find(chars.begin(), chars.end(), c) == chars.end()) chars.push_back(c);
    }
    std::vector<std::pair<int,int>> pos;
    for (int tries = 0; (int)pos.size() < N && tries < 500; ++tries) {
        int x = randInt(24, MW - 24), y = randInt(24, MH - 24);
        bool ok = true;
        for (auto& p : pos) {
            int dx = p.first - x, dy = p.second - y;
            if (dx * dx + dy * dy < 44 * 44) { ok = false; break; }
        }
        if (ok) pos.push_back({x, y});
    }
    if ((int)pos.size() < N) {                   // 极小概率布局失败：退化为水平均分
        pos.clear();
        for (int i = 0; i < N; ++i) pos.push_back({30 + i * 60, randInt(30, MH - 30)});
    }
    for (int i = 0; i < N; ++i) {
        Img ch = renderChar(chars[i]);
        for (int y = 0; y < ch.h; ++y)
            for (int x = 0; x < ch.w; ++x) {
                const uint8_t* p = ch.at(x, y);
                if (p[3]) scene.blend(pos[i].first - ch.w / 2 + x, pos[i].second - ch.h / 2 + y,
                                      p[0], p[1], p[2], p[3]);
            }
    }
    // 随机选 3 个目标并打乱点击顺序
    std::vector<int> idx(N);
    for (int i = 0; i < N; ++i) idx[i] = i;
    std::shuffle(idx.begin(), idx.end(), rng());
    std::string ans, hint;
    for (int k = 0; k < NT; ++k) {
        int i = idx[k];
        if (k) { ans += ';'; hint += ' '; }
        ans += std::to_string(pos[i].first) + "," + std::to_string(pos[i].second);
        hint += chars[i];
    }
    std::string uuid = drogon::utils::getUuid();
    MemCache::instance().setString(kAnsPrefix + uuid, ans, 120);
    ClickOut out;
    out.key = "nc:c:" + uuid;
    out.masterUri = dataUriPng(scene);
    out.hint = hint;
    out.mw = MW; out.mh = MH;
    return out;
}

/// track: [[x,y,t],...] 即每次点击；须恰好 3 次、按序落在目标 20px 内、
/// 相邻点击间隔 ≥120ms、总耗时 ≥500ms（机器瞬间连点判失败）
inline bool verifyClick(const std::string& uuid, const Json::Value& track) {
    auto v = takeAnswer(uuid);
    if (!v) return false;
    std::vector<std::pair<int,int>> want;
    size_t s = 0;
    while (s < v->size()) {
        size_t e = v->find(';', s);
        std::string seg = v->substr(s, e == std::string::npos ? std::string::npos : e - s);
        size_t c = seg.find(',');
        if (c == std::string::npos) return false;
        try { want.push_back({std::stoi(seg.substr(0, c)), std::stoi(seg.substr(c + 1))}); }
        catch (...) { return false; }
        if (e == std::string::npos) break;
        s = e + 1;
    }
    if (!track.isArray() || track.size() != want.size()) return false;
    double prevT = 0, firstT = 0;
    for (Json::ArrayIndex i = 0; i < track.size(); ++i) {
        const auto& p = track[i];
        if (!p.isArray() || p.size() < 3 || !p[0u].isNumeric()
            || !p[1u].isNumeric() || !p[2u].isNumeric()) return false;
        double x = p[0u].asDouble(), y = p[1u].asDouble(), t = p[2u].asDouble();
        double dx = x - want[i].first, dy = y - want[i].second;
        if (dx * dx + dy * dy > 20 * 20) return false;
        if (i == 0) firstT = t;
        else if (t - prevT < 120) return false;
        prevT = t;
    }
    return prevT - firstT >= 500;
}

// ===================== 无感验证（行为评分）=====================
/// 前端采集页面行为统计，返回 0~100 分：
///   dur   停留毫秒    mm 鼠标移动事件数   turns 移动方向变化次数
///   kd    按键次数    tch 触摸事件数      wd navigator.webdriver
/// 注意：统计值由客户端上报可被伪造，只用于"免挑战"快通道，
///       调用方必须叠加 IP 频次限制，超限即强制弹出挑战
inline int silentScore(const Json::Value& b) {
    auto num = [&](const char* k) -> double {
        return b.isMember(k) && b[k].isNumeric() ? b[k].asDouble() : 0;
    };
    if (b.isMember("wd") && b["wd"].isBool() && b["wd"].asBool()) return 0;
    double dur = num("dur"), mm = num("mm"), turns = num("turns"),
           kd = num("kd"), tch = num("tch");
    int s = 0;
    s += dur >= 2000 ? 25 : dur >= 800 ? 10 : 0;
    s += (mm >= 30 || tch >= 3) ? 25 : mm >= 10 ? 10 : 0;
    s += (turns >= 8 || tch >= 3) ? 20 : turns >= 3 ? 10 : 0;
    s += kd >= 6 ? 20 : kd >= 2 ? 10 : 0;
    if (dur > 0 && mm / (dur / 1000.0) > 400) s -= 40;   // 鼠标事件密度异常（脚本灌事件）
    return std::max(0, std::min(100, s));
}

} // namespace nativecaptcha
