// Debug tool: fits a VRM to the reference skeleton, poses it and software-
// rasterises the skinned mesh (flat shaded, material base colours) with the
// game skeleton drawn on top. Writes a PPM image.
//   pose_render avatar.vrm out.ppm
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "Avatar.h"
#include "BoneMap.h"
#include "ReferenceSkeleton.h"
#include "Retarget.h"

using namespace i2v;

struct Img {
    int w, h;
    std::vector<float> rgb, z;
    Img(int w_, int h_) : w(w_), h(h_), rgb(size_t(w_ * h_ * 3), 0.15f), z(size_t(w_ * h_), 1e30f) {}
    void px(int x, int y, float r, float g, float b) {
        if (x < 0 || y < 0 || x >= w || y >= h) return;
        size_t i = size_t(y * w + x) * 3;
        rgb[i] = r; rgb[i + 1] = g; rgb[i + 2] = b;
    }
};

// Orthographic projection looking along Unreal -X... view from the front-left.
static void project(const Vec3& p, float yawDeg, float scale, float cx, float cy, float& sx, float& sy, float& depth) {
    float a = yawDeg * 3.14159265f / 180.0f;
    float x = p.x * std::cos(a) + p.y * std::sin(a);   // towards camera
    float y = -p.x * std::sin(a) + p.y * std::cos(a);  // screen right
    sx = cx + y * scale;
    sy = cy - p.z * scale;
    depth = -x;
}

static void tri(Img& im, const float* x, const float* y, const float* z, float r, float g, float b) {
    int minx = std::max(0, int(std::floor(std::min({x[0], x[1], x[2]})))), maxx = std::min(im.w - 1, int(std::ceil(std::max({x[0], x[1], x[2]}))));
    int miny = std::max(0, int(std::floor(std::min({y[0], y[1], y[2]})))), maxy = std::min(im.h - 1, int(std::ceil(std::max({y[0], y[1], y[2]}))));
    float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
    if (std::fabs(area) < 1e-9f) return;
    for (int py = miny; py <= maxy; ++py)
        for (int px = minx; px <= maxx; ++px) {
            float fx = px + 0.5f, fy = py + 0.5f;
            float w0 = ((x[1] - fx) * (y[2] - fy) - (x[2] - fx) * (y[1] - fy)) / area;
            float w1 = ((x[2] - fx) * (y[0] - fy) - (x[0] - fx) * (y[2] - fy)) / area;
            float w2 = 1 - w0 - w1;
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            float d = w0 * z[0] + w1 * z[1] + w2 * z[2];
            size_t i = size_t(py * im.w + px);
            if (d >= im.z[i]) continue;
            im.z[i] = d;
            im.px(px, py, r, g, b);
        }
}

static void line(Img& im, float x0, float y0, float x1, float y1, float r, float g, float b) {
    int n = int(std::max(std::fabs(x1 - x0), std::fabs(y1 - y0))) + 1;
    for (int k = 0; k <= n; ++k) {
        float t = float(k) / float(n);
        int x = int(x0 + (x1 - x0) * t), y = int(y0 + (y1 - y0) * t);
        for (int dx = -1; dx <= 1; ++dx) for (int dy = -1; dy <= 1; ++dy) im.px(x + dx, y + dy, r, g, b);
    }
}

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: pose_render avatar.vrm out.ppm\n"); return 2; }
    Avatar av;
    std::string err;
    if (!loadVrmFile(argv[1], av, err)) { std::printf("%s\n", err.c_str()); return 1; }
    const float basis[9] = {0, 0, 1, -1, 0, 0, 0, 1, 0};
    av.transformBasis(basis, 100.0f);
    GameSkeleton ref = makeReferenceSkeleton(185.0f);
    HumanMap map = autoMapBones(ref.names, ref.parents);
    Retargeter rt;
    RetargetOptions opt;
    FitReport rep;
    if (!rt.setup(av, ref, map, opt, rep, err)) { std::printf("%s\n", err.c_str()); return 1; }
    std::printf("scale %.3f  avatar %.1f -> game %.1f  legRatio %.3f\n", rep.scale, rep.avatarHeight, rep.gameHeight, rep.legRatio);

    // Poses: reference A-pose, idle, and an exaggerated fighting pose.
    auto fightPose = [&] {
        size_t n = ref.restGlobal.size();
        std::vector<Xform> local(n), G(n);
        for (size_t i = 0; i < n; ++i) {
            int p = ref.parents[i];
            local[i] = p >= 0 ? ref.restGlobal[size_t(p)].inverse() * ref.restGlobal[i] : ref.restGlobal[i];
        }
        auto rot = [&](const char* name, Vec3 axis, float a) {
            for (size_t i = 0; i < n; ++i)
                if (ref.names[i] == name) local[i].r = (Quat::axisAngle(axis, a) * local[i].r).normalized();
        };
        rot("Spine", {0, 0, 1}, 0.5f);           // twist
        rot("Chest", {0, 1, 0}, 0.25f);          // lean forward
        rot("RightUpperArm", {1, 0, 0}, 1.6f);   // raise right arm sideways
        rot("RightLowerArm", {0, 0, 1}, -1.2f);  // bend elbow
        rot("LeftUpperArm", {0, 1, 0}, -1.3f);   // punch forward
        rot("LeftUpperLeg", {0, 1, 0}, -0.9f);   // knee up
        rot("LeftLowerLeg", {0, 1, 0}, 1.4f);
        rot("Head", {0, 0, 1}, -0.4f);
        for (size_t i = 0; i < n; ++i) {
            int p = ref.parents[i];
            G[i] = p >= 0 ? G[size_t(p)] * local[i] : local[i];
        }
        // Crouch: drop everything above the feet by 15cm (feet stay -> IK bends knees).
        for (size_t i = 0; i < n; ++i)
            if (ref.names[i].find("Foot") == std::string::npos && ref.names[i].find("Toes") == std::string::npos && ref.names[i] != "Root")
                G[i].t.z -= 15.0f;
        return G;
    };
    std::vector<std::vector<Xform>> poses = {ref.restGlobal, referenceIdlePose(ref, 1.3f), fightPose()};
    const float yaws[3] = {0, 0, 35};

    const int W = 420, H = 520;
    Img im(W * 3, H);
    for (int k = 0; k < 3; ++k) {
        std::vector<Xform> G;
        rt.solve(poses[size_t(k)], G);
        // CPU skinning
        std::vector<Mat4> skin(G.size());
        for (size_t b = 0; b < G.size(); ++b) skin[b] = (G[b] * av.bones[b].restGlobal.inverse()).toMat4();
        std::vector<Vec3> P(av.vertices.size()), N(av.vertices.size());
        for (size_t v = 0; v < av.vertices.size(); ++v) {
            const Vertex& vx = av.vertices[v];
            Vec3 p, n;
            for (int j = 0; j < 4; ++j) {
                if (vx.weights[j] <= 0) continue;
                p += skin[vx.joints[j]].transformPoint(vx.pos) * vx.weights[j];
                n += skin[vx.joints[j]].transformDir(vx.normal) * vx.weights[j];
            }
            P[v] = p;
            N[v] = normalize(n);
        }
        float cx = W * k + W * 0.5f, cy = H - 25.0f, sc = 2.5f;
        for (auto& prim : av.primitives) {
            const Material& m = av.materials[size_t(prim.material)];
            if (m.alphaMode == AlphaMode::Blend && m.baseColor[3] < 0.3f) continue;
            for (uint32_t i = prim.indexStart; i + 2 < prim.indexStart + prim.indexCount; i += 3) {
                float x[3], y[3], z[3];
                Vec3 nn;
                for (int c = 0; c < 3; ++c) {
                    uint32_t vi = av.indices[i + uint32_t(c)];
                    project(P[vi], yaws[k], sc, cx, cy, x[c], y[c], z[c]);
                    nn += N[vi];
                }
                float a = yaws[k] * 3.14159265f / 180.0f;
                Vec3 toCam{std::cos(a), std::sin(a), 0.3f};
                float shade = 0.35f + 0.65f * std::max(0.0f, dot(normalize(nn), normalize(toCam)));
                float base[3] = {m.baseColor[0], m.baseColor[1], m.baseColor[2]};
                if (m.baseTex >= 0) { base[0] = std::max(base[0] * 0.85f, 0.55f); base[1] = std::max(base[1] * 0.8f, 0.5f); base[2] = std::max(base[2] * 0.8f, 0.5f); }
                tri(im, x, y, z, base[0] * shade, base[1] * shade, base[2] * shade);
            }
        }
        // Game skeleton overlay
        const auto& pose = poses[size_t(k)];
        for (size_t b = 0; b < pose.size(); ++b) {
            int p = ref.parents[b];
            if (p <= 0) continue;
            float x0, y0, z0, x1, y1, z1;
            project(pose[size_t(p)].t, yaws[k], sc, cx, cy, x0, y0, z0);
            project(pose[b].t, yaws[k], sc, cx, cy, x1, y1, z1);
            line(im, x0, y0, x1, y1, 1.0f, 0.2f, 0.2f);
        }
        // ground line
        line(im, W * k + 20.0f, cy, W * (k + 1) - 20.0f, cy, 0.4f, 0.4f, 0.4f);
    }
    FILE* f = std::fopen(argv[2], "wb");
    if (!f) return 1;
    std::fprintf(f, "P6 %d %d 255\n", im.w, im.h);
    for (float c : im.rgb) std::fputc(int(std::clamp(c, 0.0f, 1.0f) * 255.0f + 0.5f), f);
    std::fclose(f);
    return 0;
}
