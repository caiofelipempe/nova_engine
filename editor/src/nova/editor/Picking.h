#pragma once

/// @file
/// @brief Ray picking of scene entities (editor selection, placement tools).

#include "nova/renderer/WrapInstances.h"
#include "nova/scene/Scene.h"

#include <functional>
#include <limits>
#include <optional>

namespace nova::editor {

/// @brief What a pick ray hit.
struct PickHit {
    Entity entity;           ///< Hit entity.
    GlobalPosition point;    ///< World hit point (exact far from the origin).
    glm::vec3 normal{0.0f};  ///< World-space surface normal (facing the ray).
    f32 distance = 0.0f;     ///< Distance from the ray origin.
};

/// @brief Resolves a mesh handle to its CPU geometry (normally Renderer::meshData).
using MeshLookup = std::function<const MeshData*(MeshHandle)>;

/// @brief The image the ray is cast into: its camera and how it draws the circular world.
///
/// With it, meshes are picked where the image shows them: across a seam (each triangle in the lap
/// of its centroid, or a copy cut at the seam), in further laps (RenderSettings::wrapRepeat), or
/// cut at one lap (WrapShift::Crop). Clicking any copy picks its entity.
struct PickView {
    CameraData camera; ///< The camera the image was rendered with (ViewportState::camera).
    WrapOptions wrap;  ///< How it was drawn (drawnWrapOptions()); the world size and center come from the scene and camera.

    /// @brief The image `renderer` draws with `camera` (in a tool: `PickView::of(ctx.renderer(), vp.camera)`).
    static PickView of(Renderer& renderer, const CameraData& camera) {
        PickView v;
        v.camera = camera;
        drawnWrapOptions(renderer, v.wrap);
        return v;
    }
};

/// @brief Options for pick().
struct PickOptions {
    /// @brief Radius of the pick sphere used for entities without a mesh (lights, cameras, empties). 0 = not pickable.
    f32 markerRadius = 0.3f;
    /// @brief Entities for which this returns true are ignored (e.g. the ones a brush is painting).
    std::function<bool(Entity)> ignore;
    f32 maxDistance = std::numeric_limits<f32>::infinity(); ///< Maximum ray length.
    /// @brief The image picked in. None: each entity at its copy nearest the ray origin, whole.
    std::optional<PickView> view;
};

/// @brief Closest entity along a ray: exact triangles for meshes (skinned ones in their current
///        pose), a small sphere for the rest.
/// Geometry is tested relative to `origin` (or to the camera of PickOptions::view), so picking
/// stays precise far from the world origin.
std::optional<PickHit> pick(Scene& scene, const MeshLookup& meshes, const GlobalPosition& origin,
                            const glm::vec3& direction, const PickOptions& options = {});

} // namespace nova::editor
