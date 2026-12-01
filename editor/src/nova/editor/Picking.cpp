#include "nova/editor/Picking.h"

#include <cmath>
#include <algorithm>
#include <unordered_map>
#include <vector>

namespace nova::editor {

namespace {

// Whole laps that bring `d` (from a lap's center) within half a lap, on the circular axes (the
// shader's lapShift).
glm::vec3 lapShift(const glm::vec3& d, const glm::vec3& size) {
    glm::vec3 s(0.0f);
    for (int a = 0; a < 3; ++a)
        if (size[a] > 0.0f) s[a] = -std::floor(d[a] / size[a] + 0.5f) * size[a];
    return s;
}

// Möller–Trumbore, two-sided, in world space (`dir` normalized): the distance, or < 0 for a miss.
f32 rayTriangle(const glm::vec3& o, const glm::vec3& dir, const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    const glm::vec3 e1 = b - a, e2 = c - a;
    const glm::vec3 n = glm::cross(e1, e2);
    if (glm::dot(n, n) <= 1e-12f * glm::dot(e1, e1) * glm::dot(e2, e2)) return -1.0f; // degenerate
    const glm::vec3 p = glm::cross(dir, e2);
    const f32 det = glm::dot(e1, p);
    if (std::abs(det) < 1e-12f) return -1.0f;
    const f32 inv = 1.0f / det;
    constexpr f32 kEdgeEps = 1e-5f; // rays through a shared edge hit one of its triangles
    const glm::vec3 s = o - a;
    const f32 u = glm::dot(s, p) * inv;
    if (u < -kEdgeEps || u > 1.0f + kEdgeEps) return -1.0f;
    const glm::vec3 q = glm::cross(s, e1);
    const f32 v = glm::dot(dir, q) * inv;
    if (v < -kEdgeEps || u + v > 1.0f + kEdgeEps) return -1.0f;
    return glm::dot(e2, q) * inv;
}

// The nearest hit on a mesh instance as the vertex shader draws it: each triangle moved to the lap
// of its centroid (the per-triangle path), and/or cut at the edges of the lap centered at `cell`
// (split copies, crop). Positions are camera relative.
std::optional<MeshRayHit> raycastDrawn(const MeshData& mesh, const glm::mat4& model, const WrapInstance& instance,
                                       const glm::vec3& size, bool clipped, const glm::vec3& origin,
                                       const glm::vec3& dir, f32 maxDistance) {
    if (!instance.triangles && !clipped) return raycastMesh(mesh, model, origin, dir, maxDistance);
    if (!instance.triangles) {
        // Cut copies are where their mesh is: skip the triangles when its box is missed.
        const Bounds b = mesh.bounds();
        const glm::vec3 center(model * glm::vec4(b.center(), 1.0f));
        const f32 scale = std::max({glm::length(glm::vec3(model[0])), glm::length(glm::vec3(model[1])), glm::length(glm::vec3(model[2]))});
        const f32 radius = glm::length(b.extents()) * scale;
        const glm::vec3 oc = origin - center;
        const f32 h = glm::dot(oc, dir);
        if (glm::dot(oc, oc) - h * h > radius * radius || (h > radius && glm::dot(oc, oc) > radius * radius)) return std::nullopt;
    }
    std::optional<MeshRayHit> best;
    f32 bestT = maxDistance;
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        glm::vec3 p[3];
        for (int k = 0; k < 3; ++k) p[k] = glm::vec3(model * glm::vec4(mesh.vertices[mesh.indices[i + k]].position, 1.0f));
        if (instance.triangles) {
            const glm::vec3 shift = lapShift((p[0] + p[1] + p[2]) / 3.0f - instance.cell, size);
            for (glm::vec3& q : p) q += shift;
        }
        const f32 t = rayTriangle(origin, dir, p[0], p[1], p[2]);
        if (t < 0.0f || t >= bestT) continue;
        const glm::vec3 point = origin + dir * t;
        bool inside = true;
        if (clipped)
            for (int a = 0; a < 3; ++a)
                if (size[a] > 0.0f && std::abs(point[a] - instance.cell[a]) > size[a] * 0.5f) inside = false;
        if (!inside) continue; // cut away: a triangle behind it may still be drawn
        bestT = t;
        glm::vec3 n = glm::normalize(glm::cross(p[1] - p[0], p[2] - p[0]));
        if (glm::dot(n, dir) > 0.0f) n = -n;
        best = MeshRayHit{t, point, n, static_cast<u32>(i / 3)};
    }
    return best;
}

// Ray vs the marker sphere of an entity without a mesh (`center` relative to the ray's frame).
std::optional<f32> rayMarker(const glm::vec3& origin, const glm::vec3& dir, const glm::vec3& center, f32 radius) {
    const glm::vec3 oc = origin - center;
    const f32 b = glm::dot(oc, dir);
    const f32 c = glm::dot(oc, oc) - radius * radius;
    const f32 disc = b * b - c;
    if (disc < 0.0f) return std::nullopt;
    f32 d = -b - std::sqrt(disc);
    if (d < 0.0f) d = -b + std::sqrt(disc);
    if (d < 0.0f) return std::nullopt;
    return d;
}

} // namespace

std::optional<PickHit> pick(Scene& scene, const MeshLookup& meshes, const GlobalPosition& origin,
                            const glm::vec3& direction, const PickOptions& options) {
    if (glm::dot(direction, direction) < 1e-20f) return std::nullopt;
    const glm::vec3 dir = glm::normalize(direction);
    // Everything is measured from `frame`: the camera's origin when the image is known (the copies
    // are placed as it places them), else the ray's origin.
    const GlobalPosition frame = options.view ? options.view->camera.origin : origin;
    const glm::vec3 rayOrigin = (origin - frame).toVec3();
    std::optional<PickHit> best;
    f32 bestDistance = options.maxDistance;
    auto take = [&](Entity e, const glm::vec3& point, const glm::vec3& normal, f32 distance) {
        bestDistance = distance;
        best = PickHit{e, frame + point, normal, distance};
    };

    std::vector<glm::mat4> joints;
    MeshData posed; // one skinned mesh at a time, in its current pose
    std::vector<entt::entity> candidates;
    for (auto handle : scene.registry().view<TransformComponent>()) candidates.push_back(handle);
    for (entt::entity handle : candidates) {
        Entity e{handle, &scene};
        if (options.ignore && options.ignore(e)) continue;

        const MeshComponent* mc = e.tryGet<MeshComponent>();
        const MeshData* mesh = (mc && mc->mesh && meshes) ? meshes(mc->mesh) : nullptr;
        if (mesh && options.view) continue; // tested below, as the image draws it
        if (mesh) {
            // Skinned: the triangles where they are drawn (the current pose), not the bind pose.
            if (!mesh->skin.empty() && e.has<SkinComponent>() && scene.skinPose(e, joints)) {
                posed = mesh->posed(joints);
                mesh = &posed;
            }
            // Where it is drawn: between the last two physics steps for what the physics moves.
            if (auto hit = raycastMesh(*mesh, scene.renderTransform(e).matrixRelativeTo(frame), rayOrigin, dir, bestDistance))
                take(e, hit->point, hit->normal, hit->distance);
            continue;
        }
        if (options.markerRadius <= 0.0f) continue;
        const glm::vec3 center = (scene.renderTransform(e).position - frame).toVec3();
        if (auto d = rayMarker(rayOrigin, dir, center, options.markerRadius); d && *d < bestDistance) {
            const glm::vec3 p = rayOrigin + dir * *d;
            take(e, p, glm::normalize(p - center), *d);
        }
    }
    if (!options.view) return best;

    // The meshes exactly as the image has them: the renderer's own draw list (the same entities, in
    // the same order, at the poses drawn between physics steps, skinned by the same joints) and its
    // expansion into copies (bind-pose bounds, as the renderer's), each tested as the shader places it.
    const CameraData& camera = options.view->camera;
    RenderScene image;
    std::vector<Entity> owners;
    scene.buildRenderScene(image, 1.0f, &camera, &owners);
    std::unordered_map<u32, Bounds> bounds;
    for (const DrawItem& d : image.draws)
        if (const MeshData* m = meshes ? meshes(d.mesh) : nullptr) bounds.try_emplace(d.mesh.id, m->bounds());
    WrapOptions wrap = options.view->wrap;
    wrap.size = image.wrapSize;
    wrap.worldCenter = image.worldCenter;
    std::vector<WrapInstance> instances;
    expandWrapInstances(image.draws, [&](MeshHandle h) -> const Bounds* {
        const auto it = bounds.find(h.id);
        return it == bounds.end() ? nullptr : &it->second;
    }, camera.projection * camera.view, wrap, instances);

    const bool clipped = wrap.mode == WrapShift::Split || wrap.mode == WrapShift::Crop;
    u32 posedDraw = ~0u; // the draw `posed` holds (a draw's copies come one after the other)
    for (const WrapInstance& instance : instances) {
        const Entity e = owners[instance.draw];
        if (options.ignore && options.ignore(e)) continue;
        const DrawItem& d = image.draws[instance.draw];
        const MeshData* mesh = meshes(d.mesh);
        if (d.jointCount > 0 && !mesh->skin.empty()) {
            if (posedDraw != instance.draw) {
                joints.assign(image.joints.begin() + d.jointOffset, image.joints.begin() + d.jointOffset + d.jointCount);
                posed = mesh->posed(joints);
                posedDraw = instance.draw;
            }
            mesh = &posed;
        }
        glm::mat4 model = d.transform;
        model[3] += glm::vec4(instance.offset, 0.0f);
        if (auto hit = raycastDrawn(*mesh, model, instance, wrap.size, clipped, rayOrigin, dir, bestDistance))
            take(e, hit->point, hit->normal, hit->distance);
    }
    return best;
}

} // namespace nova::editor
