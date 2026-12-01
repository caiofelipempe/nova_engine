// Scene <-> physics (frontend): turns physics components into bodies of a physics::PhysicsWorld,
// steps it, writes results back into the ECS and exposes queries in entities. Talks to physics
// only through the global contract; backends (the torus adapter, Jolt) live in physics/backend.
// Components hold fixed point (the simulation state); this is where it becomes the engine's floats
// (fl()) and where the engine's results are quantized back.
#include "nova/scene/Scene.h"

#include "nova/core/Log.h"

#include <algorithm>
#include <cstring>

namespace nova {

// ----------------------------------------------------------------- physics --
// The scene talks to physics only in global positions (physics::PhysicsWorld). Whatever a backend
// needs to reach that precision (floating origins, regions...) lives behind that interface.
namespace {
u64 toUserData(entt::entity e) { return static_cast<u64>(entt::to_integral(e)); }
entt::entity fromUserData(u64 v) { return static_cast<entt::entity>(static_cast<entt::id_type>(v)); }

// Fixed point → the physics engine's floats.
template <typename Int, unsigned F, typename Tag>
f32 fl(Fixed<Int, F, Tag> v) { return toFloat(v); }
f32 fl(Angle a) { return a.radiansF(); }
template <typename T>
glm::vec3 fl(const Vec3<T>& v) { return v.toGlm(); }
glm::quat fl(const Quat& q) { return q.toGlm(); }
// An offset in Q13.18 is a whole number of world steps: added to a position exactly.
GlobalOffset steps(const LengthVec& v) { return GlobalOffset::fromFixed(v); }
} // namespace

void Scene::startSimulation(physics::Backend backend) {
    if (m_physics) return;
    physics::WorldDesc desc;
    desc.gravity = fl(m_physicsSettings.gravity);
    desc.layers = m_physicsSettings.layers;
    startSimulation(physics::PhysicsWorld::create(backend, desc));
}

void Scene::setPhysicsSettings(const PhysicsSettings& settings) {
    m_physicsSettings = settings;
    if (!m_physics) return;
    m_physics->setGravity(fl(settings.gravity));
    m_physics->setCollisionLayers(settings.layers);
}

void Scene::startSimulation(Scope<physics::PhysicsWorld> world) {
    if (m_physics || !world) return;
    activateWorld();
    m_physics = std::move(world);
    m_physics->setGravity(fl(m_physicsSettings.gravity)); // a world made elsewhere follows the scene too
    m_physics->setCollisionLayers(m_physicsSettings.layers);
    m_physicsAccumulator = Duration();
    m_stepPoses.clear();
    pushPhysicsFocus(); // before the bodies: they are placed where the action is
    for (auto e : m_registry.view<RigidBodyComponent>()) createBody(e);
    for (auto e : m_registry.view<JointComponent>()) createJoint(e);
    for (auto e : m_registry.view<CharacterControllerComponent>()) createCharacter(e);
}

void Scene::stopSimulation() {
    if (!m_physics) return;
    m_stepPoses.clear();
    for (auto [e, cc] : m_registry.view<CharacterControllerComponent>().each()) cc.character = {};
    for (auto [e, jc] : m_registry.view<JointComponent>().each()) {
        jc.joint = {};
        jc.connectedBody = {};
        jc.broken = false; // a new run starts whole
    }
    for (auto [e, rb] : m_registry.view<RigidBodyComponent>().each()) rb.body = {};
    m_dormantBodies.clear();
    m_dormantCharacters.clear();
    m_physics.reset();
    m_geometry.clear();
    m_warnedMeshOnDynamic.clear();
    m_warnedNoVertices.clear();
}

namespace {
Scene::MeshSource& defaultMeshSource() {
    static Scene::MeshSource source;
    return source;
}
u32 floatBits(f32 v) {
    u32 b;
    std::memcpy(&b, &v, sizeof(b));
    return b;
}
} // namespace

void Scene::setDefaultMeshSource(MeshSource source) { defaultMeshSource() = std::move(source); }

const MeshData* Scene::meshData(MeshHandle mesh) const {
    if (!mesh) return nullptr;
    if (m_meshSource) return m_meshSource(mesh);
    const MeshSource& fallback = defaultMeshSource();
    return fallback ? fallback(mesh) : nullptr;
}

std::shared_ptr<const physics::ShapeGeometry> Scene::meshGeometry(MeshHandle mesh, const glm::vec3& scale, bool triangles) {
    const auto key = std::make_tuple(mesh.id, floatBits(scale.x), floatBits(scale.y), floatBits(scale.z), triangles);
    if (auto it = m_geometry.find(key); it != m_geometry.end()) return it->second;
    const MeshData* data = meshData(mesh);
    if (!data || data->vertices.empty()) return nullptr;
    auto g = std::make_shared<physics::ShapeGeometry>();
    g->points.reserve(data->vertices.size());
    for (const Vertex& v : data->vertices) g->points.push_back(v.position * scale); // local to the body, scaled
    if (triangles) g->indices = data->indices;
    m_geometry.emplace(key, g);
    return g;
}

GlobalPosition Scene::currentFocus() {
    if (m_fixedOrigin) return WorldOrigin::snapped(*m_fixedOrigin); // the origin stays there
    if (m_hasPhysicsFocus) return m_physicsFocus;
    if (Entity cam = primaryCamera()) return cam.transform().position;
    return {};
}

void Scene::pushPhysicsFocus() { m_physics->setFocus(currentFocus()); }

physics::BodyDesc Scene::bodyDescFor(entt::entity e) {
    auto& rb = m_registry.get<RigidBodyComponent>(e);
    auto& t = m_registry.get<TransformComponent>(e);
    const glm::vec3 s = glm::abs(t.scaleF());

    // Every collider on the entity is a part; several make one compound shape. Sizes and offsets
    // follow the scale along the collider's own axes (exact unless rotated and scaled unevenly).
    std::vector<physics::ShapeDesc> parts;
    if (auto* box = m_registry.try_get<BoxColliderComponent>(e)) {
        physics::ShapeDesc p;
        p.type = physics::ShapeType::Box;
        p.halfExtents = fl(box->halfExtents) * s;
        p.offset = fl(box->offset) * s;
        p.rotation = fl(box->rotation);
        parts.push_back(p);
    }
    if (auto* sphere = m_registry.try_get<SphereColliderComponent>(e)) {
        physics::ShapeDesc p;
        p.type = physics::ShapeType::Sphere;
        p.radius = fl(sphere->radius) * std::max({s.x, s.y, s.z});
        p.offset = fl(sphere->offset) * s;
        parts.push_back(p);
    }
    if (auto* capsule = m_registry.try_get<CapsuleColliderComponent>(e)) {
        physics::ShapeDesc p;
        p.type = physics::ShapeType::Capsule;
        p.radius = fl(capsule->radius) * std::max(s.x, s.z);
        p.halfHeight = fl(capsule->halfHeight) * s.y;
        p.offset = fl(capsule->offset) * s;
        p.rotation = fl(capsule->rotation);
        parts.push_back(p);
    }
    if (auto* cylinder = m_registry.try_get<CylinderColliderComponent>(e)) {
        physics::ShapeDesc p;
        p.type = physics::ShapeType::Cylinder;
        p.radius = fl(cylinder->radius) * std::max(s.x, s.z);
        p.halfHeight = fl(cylinder->halfHeight) * s.y;
        p.offset = fl(cylinder->offset) * s;
        p.rotation = fl(cylinder->rotation);
        parts.push_back(p);
    }
    if (m_registry.any_of<ConvexHullColliderComponent, MeshColliderComponent>(e)) {
        // Polyhedra from the mesh's vertices, local to the body (scaled; the rotation is the body's).
        const auto* hull = m_registry.try_get<ConvexHullColliderComponent>(e);
        const auto* mc = m_registry.try_get<MeshColliderComponent>(e);
        MeshHandle mesh = hull ? hull->mesh : mc->mesh;
        if (!mesh)
            if (const auto* m = m_registry.try_get<MeshComponent>(e)) mesh = m->mesh;
        bool triangles = mc != nullptr && !hull;
        if (triangles && rb.type == physics::BodyType::Dynamic) {
            if (m_warnedMeshOnDynamic.insert(e).second)
                NOVA_CORE_WARN("Scene: '{}' has a MeshCollider on a dynamic body; using its convex hull",
                               Entity{e, this}.name());
            triangles = false;
        }
        physics::ShapeDesc p;
        p.type = triangles ? physics::ShapeType::Mesh : physics::ShapeType::ConvexHull;
        p.geometry = meshGeometry(mesh, s, triangles);
        if (hull) {
            p.offset = fl(hull->offset) * s;
            p.rotation = fl(hull->rotation);
        }
        if (p.geometry) {
            parts.push_back(p);
        } else if (m_warnedNoVertices.insert(e).second) {
            NOVA_CORE_WARN("Scene: no vertices for the collider of '{}' (mesh {}); ignoring it",
                           Entity{e, this}.name(), mesh.id);
        }
    }

    physics::BodyDesc desc;
    if (parts.empty()) {
        desc.shape.type = physics::ShapeType::Box;
        desc.shape.halfExtents = 0.5f * s;
    } else if (parts.size() == 1) {
        desc.shape = parts.front();
    } else {
        desc.shape.type = physics::ShapeType::Compound;
        desc.shape.children = std::make_shared<const std::vector<physics::ShapeDesc>>(std::move(parts));
    }
    desc.type = rb.type;
    desc.position = t.position; // global: the backend decides how to get there
    desc.rotation = fl(t.rotation);
    desc.mass = fl(rb.mass);
    desc.friction = fl(rb.friction);
    desc.restitution = fl(rb.restitution);
    desc.linearDamping = fl(rb.linearDamping);
    desc.angularDamping = fl(rb.angularDamping);
    desc.gravityFactor = fl(rb.gravityFactor);
    desc.isSensor = rb.isSensor;
    desc.layer = std::min(rb.layer, physics::kCollisionLayerCount - 1);
    desc.continuousCollision = rb.continuousCollision;
    desc.lockedAxes = rb.locks.bits();
    desc.userData = toUserData(e);
    return desc;
}

namespace {
struct Hasher {
    u64 h = 1469598103934665603ull;
    void bytes(const void* data, size_t size) {
        const auto* b = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= b[i];
            h *= 1099511628211ull;
        }
    }
    template <typename T>
    void operator()(const T& v) {
        bytes(&v, sizeof(v));
    }
    void shape(const physics::ShapeDesc& s) {
        (*this)(s.type);
        (*this)(s.halfExtents);
        (*this)(s.radius);
        (*this)(s.halfHeight);
        (*this)(s.offset);
        (*this)(s.rotation);
        (*this)(s.geometry.get()); // geometries are shared per mesh and scale
        if (s.children)
            for (const physics::ShapeDesc& c : *s.children) shape(c);
    }
};

// What needs a new body when it changes.
u64 shapeKey(const physics::BodyDesc& d) {
    Hasher h;
    h.shape(d.shape);
    h(d.type);
    h(d.mass);
    h(d.lockedAxes);
    return h.h | 1; // never 0 ("nothing applied")
}

// What changes in place.
u64 propertiesKey(const physics::BodyDesc& d) {
    Hasher h;
    h(d.friction);
    h(d.restitution);
    h(d.linearDamping);
    h(d.angularDamping);
    h(d.gravityFactor);
    h(d.isSensor);
    h(d.layer);
    h(d.continuousCollision);
    return h.h | 1;
}

u64 poseKey(const TransformComponent& t) {
    Hasher h;
    h(t.position.raw());
    h(t.rotation);
    return h.h | 1;
}
} // namespace

void Scene::createBody(entt::entity e) {
    auto& rb = m_registry.get<RigidBodyComponent>(e);
    const physics::BodyDesc desc = bodyDescFor(e);
    rb.body = m_physics->createBody(desc);
    rb.appliedShape = shapeKey(desc);
    rb.appliedProperties = propertiesKey(desc);
    rb.appliedPose = poseKey(m_registry.get<TransformComponent>(e));
}

// Edits made while simulating: rebuild, update in place, or move static bodies.
void Scene::syncBodies() {
    for (auto [e, rb, t] : m_registry.view<RigidBodyComponent, TransformComponent>().each()) {
        if (!rb.body) continue;
        const physics::BodyDesc desc = bodyDescFor(e);
        if (const u64 key = shapeKey(desc); key != rb.appliedShape) {
            const glm::vec3 v = m_physics->linearVelocity(rb.body), w = m_physics->angularVelocity(rb.body);
            physics::BodyDesc fresh = desc;
            if (rb.type == physics::BodyType::Dynamic) {
                m_physics->getTransform(rb.body, fresh.position, fresh.rotation); // where it is now
                fresh.linearVelocity = v;
            }
            m_physics->destroyBody(rb.body);
            rb.body = m_physics->createBody(fresh);
            if (rb.body && rb.type == physics::BodyType::Dynamic) m_physics->setAngularVelocity(rb.body, w);
            rb.appliedShape = key;
            rb.appliedProperties = propertiesKey(desc);
            rb.appliedPose = poseKey(t);
            continue;
        }
        if (const u64 key = propertiesKey(desc); key != rb.appliedProperties) {
            m_physics->setBodyProperties(rb.body, desc);
            rb.appliedProperties = key;
        }
        if (rb.type == physics::BodyType::Static)
            if (const u64 key = poseKey(t); key != rb.appliedPose) {
                m_physics->setTransform(rb.body, t.position, fl(t.rotation));
                rb.appliedPose = key;
            }
    }
}

void Scene::onRigidBodyDestroyed(entt::registry& registry, entt::entity e) {
    m_dormantBodies.erase(e);
    auto& rb = registry.get<RigidBodyComponent>(e);
    if (m_physics && rb.body) {
        // Its joints go with it (the world destroys them too; forget the ids before they are reused).
        for (auto [je, jc] : registry.view<JointComponent>().each())
            if (jc.joint && (je == e || jc.connectedBody == rb.body)) destroyJoint(jc);
        m_physics->destroyBody(rb.body);
    }
    rb.body = {};
}

// -------------------------------------------------------------- characters --
namespace {
u64 characterKey(const CharacterControllerComponent& c) {
    u64 h = 1469598103934665603ull;
    auto add = [&h](const auto& v) {
        const auto* b = reinterpret_cast<const unsigned char*>(&v);
        for (size_t i = 0; i < sizeof(v); ++i) {
            h ^= b[i];
            h *= 1099511628211ull;
        }
    };
    add(c.radius);
    add(c.height);
    add(c.maxSlope);
    add(c.stepHeight);
    add(c.stickToFloor);
    add(c.mass);
    add(c.maxPushForce);
    add(c.gravityFactor);
    add(c.layer);
    return h | 1;
}
u64 positionKey(const GlobalPosition& p) {
    u64 h = 1469598103934665603ull;
    const auto raw = p.raw();
    const auto* b = reinterpret_cast<const unsigned char*>(&raw);
    for (size_t i = 0; i < sizeof(raw); ++i) {
        h ^= b[i];
        h *= 1099511628211ull;
    }
    return h | 1;
}
} // namespace

void Scene::createCharacter(entt::entity e) {
    auto& cc = m_registry.get<CharacterControllerComponent>(e);
    const auto& t = m_registry.get<TransformComponent>(e);
    physics::CharacterDesc d;
    d.radius = std::max(fl(cc.radius), 0.01f);
    d.halfHeight = std::max(fl(cc.height) * 0.5f - d.radius, 0.0f);
    d.position = t.position + steps(cc.offset);
    d.rotation = fl(t.rotation);
    d.maxSlopeAngle = fl(cc.maxSlope);
    d.stepHeight = fl(cc.stepHeight);
    d.stickToFloor = fl(cc.stickToFloor);
    d.mass = fl(cc.mass);
    d.maxPushForce = fl(cc.maxPushForce);
    d.gravityFactor = fl(cc.gravityFactor);
    d.layer = std::min(cc.layer, physics::kCollisionLayerCount - 1);
    d.userData = toUserData(e);
    cc.character = m_physics->createCharacter(d);
    m_physics->setCharacterVelocity(cc.character, fl(cc.velocity));
    cc.appliedKey = characterKey(cc);
    cc.appliedPose = positionKey(t.position);
}

void Scene::onCharacterDestroyed(entt::registry& registry, entt::entity e) {
    m_dormantCharacters.erase(e);
    auto& cc = registry.get<CharacterControllerComponent>(e);
    if (m_physics && cc.character) m_physics->destroyCharacter(cc.character);
    cc.character = {};
}

// Before the steps: new characters, rebuilt ones, teleports, and the velocity scripts asked for.
void Scene::syncCharacters() {
    for (auto [e, cc, t] : m_registry.view<CharacterControllerComponent, TransformComponent>().each()) {
        if (!cc.character) {
            if (!m_dormantCharacters.contains(e)) createCharacter(e);
            continue;
        }
        if (characterKey(cc) != cc.appliedKey) {
            m_physics->destroyCharacter(cc.character);
            createCharacter(e);
            continue;
        }
        if (positionKey(t.position) != cc.appliedPose) { // moved by code or the editor: a teleport
            m_physics->setCharacterTransform(cc.character, t.position + steps(cc.offset), fl(t.rotation));
            cc.appliedPose = positionKey(t.position);
        }
        m_physics->setCharacterVelocity(cc.character, fl(cc.velocity));
    }
}

// After the steps: where they went and what they stand on.
void Scene::readCharacters() {
    for (auto [e, cc, t] : m_registry.view<CharacterControllerComponent, TransformComponent>().each()) {
        if (!cc.character) continue;
        const physics::CharacterState s = m_physics->characterState(cc.character);
        const GlobalPosition before = t.position;
        t.position = s.position - steps(cc.offset);
        noteWrap(e, before, t.position);
        cc.appliedPose = positionKey(t.position);
        cc.velocity = s.velocity;
        cc.groundState = s.ground;
        cc.grounded = s.ground == physics::GroundState::OnGround;
        cc.groundNormal = s.groundNormal;
        cc.ground = {};
        if (s.ground != physics::GroundState::InAir && s.groundBody)
            cc.ground = refOf(Entity{fromUserData(s.groundUserData), this});
    }
}

// ------------------------------------------------------------------ joints --
namespace {
u64 jointKey(const JointComponent& j, const TransformComponent& t) {
    u64 h = 1469598103934665603ull;
    auto mix = [&h](const void* data, size_t size) {
        const auto* b = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= b[i];
            h *= 1099511628211ull;
        }
    };
    auto add = [&](const auto& v) { mix(&v, sizeof(v)); };
    add(j.type);
    add(j.connected.uuid);
    add(j.anchor);
    add(j.axis);
    add(j.connectedAnchor);
    add(j.limitsEnabled);
    add(j.angleMin);
    add(j.angleMax);
    add(j.limitMin);
    add(j.limitMax);
    add(j.minDistance);
    add(j.maxDistance);
    add(j.springFrequency);
    add(j.springDamping);
    add(j.breakForce);
    add(j.breakTorque);
    add(t.scale);
    return h | 1;
}

physics::JointMotor motorOf(const JointComponent& j) {
    physics::JointMotor m;
    m.mode = j.motorMode;
    // Hinges: an angular speed or an angle (radians for the physics); sliders: m/s or meters.
    if (j.type == physics::JointType::Hinge)
        m.target = j.motorMode == physics::JointMotorMode::Velocity ? j.motorSpeed.radiansPerSecondF() : fl(j.motorAngle);
    else
        m.target = j.motorMode == physics::JointMotorMode::Velocity ? fl(j.motorVelocity) : fl(j.motorPosition);
    m.maxForce = fl(j.motorMaxForce);
    return m;
}

u64 motorKey(const JointComponent& j) {
    const physics::JointMotor m = motorOf(j);
    u64 h = 1469598103934665603ull;
    for (const unsigned char* b = reinterpret_cast<const unsigned char*>(&m); b < reinterpret_cast<const unsigned char*>(&m) + sizeof(m); ++b) {
        h ^= *b;
        h *= 1099511628211ull;
    }
    return h | 1;
}
} // namespace

void Scene::createJoint(entt::entity e) {
    auto& jc = m_registry.get<JointComponent>(e);
    const auto* rb = m_registry.try_get<RigidBodyComponent>(e);
    if (!m_physics || jc.broken || !rb || !rb->body) return;
    physics::BodyId other;
    Entity target;
    if (jc.connected) {
        target = resolve(jc.connected);
        const auto* orb = target.valid() ? target.tryGet<RigidBodyComponent>() : nullptr;
        if (!orb || !orb->body || target.handle() == e) return; // waits for the other body
        other = orb->body;
    }
    const auto& t = m_registry.get<TransformComponent>(e);
    physics::JointDesc d;
    d.type = jc.type;
    d.bodyA = rb->body;
    d.bodyB = other;
    d.anchor = t.position + t.orientation() * (fl(jc.anchor) * t.scaleF());
    d.axis = t.orientation() * fl(jc.axis);
    if (target.valid()) {
        const auto& tb = target.transform();
        d.anchorB = tb.position + tb.orientation() * (fl(jc.connectedAnchor) * tb.scaleF());
    } else {
        d.anchorB = t.position + steps(jc.connectedAnchor);
    }
    const bool hinge = jc.type == physics::JointType::Hinge;
    d.limitsEnabled = jc.limitsEnabled;
    // Half a turn reads as −180° signed: as an upper limit it is +180°.
    const f32 angleMax = jc.angleMax == Angle::half() ? glm::pi<f32>() : fl(jc.angleMax);
    d.limitMin = hinge ? fl(jc.angleMin) : fl(jc.limitMin);
    d.limitMax = hinge ? angleMax : fl(jc.limitMax);
    d.minDistance = fl(jc.minDistance);
    d.maxDistance = fl(jc.maxDistance);
    d.springFrequency = fl(jc.springFrequency);
    d.springDamping = fl(jc.springDamping);
    d.motor = motorOf(jc);
    d.breakForce = fl(jc.breakForce);
    d.breakTorque = fl(jc.breakTorque);
    d.userData = toUserData(e);
    jc.joint = m_physics->createJoint(d);
    jc.connectedBody = other;
    jc.appliedKey = jointKey(jc, t);
    jc.appliedMotor = motorKey(jc);
}

void Scene::destroyJoint(JointComponent& jc) {
    if (m_physics && jc.joint) m_physics->destroyJoint(jc.joint);
    jc.joint = {};
    jc.connectedBody = {};
}

void Scene::onJointDestroyed(entt::registry& registry, entt::entity e) { destroyJoint(registry.get<JointComponent>(e)); }

void Scene::syncJoints() {
    for (auto [e, jc, t] : m_registry.view<JointComponent, TransformComponent>().each()) {
        if (jc.broken) {
            if (jc.joint) destroyJoint(jc);
            continue;
        }
        if (!jc.joint) {
            createJoint(e);
            continue;
        }
        if (jointKey(jc, t) != jc.appliedKey) { // rebuilt where the bodies are now
            destroyJoint(jc);
            createJoint(e);
        } else if (const u64 m = motorKey(jc); m != jc.appliedMotor) {
            m_physics->setJointMotor(jc.joint, motorOf(jc));
            jc.appliedMotor = m;
        }
    }
}

void Scene::stepPhysics(Duration dt) {
    activateWorld();
    pushPhysicsFocus(); // the float window follows the focus (the seam of the torus stays away from it)
    updateDormancy(); // what is beyond the physics ring leaves the engine; what came near is back
    syncBodies(); // edits since last frame
    for (auto [e, rb] : m_registry.view<RigidBodyComponent>().each()) // gained a rigid body since last frame
        if (!rb.body && !m_dormantBodies.contains(e)) createBody(e);
    syncJoints();
    syncCharacters();

    constexpr int kMaxSteps = 4; // avoid the spiral of death after a hitch
    m_physicsAccumulator += dt;
    int count = 0; // steps this frame
    for (Duration left = m_physicsAccumulator; fixedTimeStep > Duration() && left >= fixedTimeStep && count < kMaxSteps;
         left -= fixedTimeStep)
        ++count;
    if (count == 0) return;

    // Kinematic bodies go from where the physics has them to where the scene put them, spread
    // evenly over this frame's steps: a frame with two steps moves them half way in each (all in
    // the first would push what rides them at twice the speed, then not at all).
    struct Glide {
        physics::BodyId body;
        GlobalPosition from, to;
        glm::quat turnFrom, turnTo;
    };
    std::vector<Glide> glides;
    for (auto [e, rb, t] : m_registry.view<RigidBodyComponent, TransformComponent>().each())
        if (rb.type == physics::BodyType::Kinematic && rb.body) {
            Glide g{rb.body, {}, t.position, {}, fl(t.rotation)};
            m_physics->getTransform(rb.body, g.from, g.turnFrom);
            glides.push_back(g);
        }
    for (int done = 1; done <= count; ++done) {
        const f32 f = static_cast<f32>(done) / static_cast<f32>(count);
        const Unit fraction = fromRaw<Unit>((static_cast<i64>(done) << fractionBits<Unit>) / count); // integer slerp (Trig.h)
        for (const Glide& g : glides)
            if (done == count) m_physics->moveKinematic(g.body, g.to, g.turnTo, fixedTimeStep);
            else m_physics->moveKinematic(g.body, lerp(g.from, g.to, f), fl(slerp(Quat(g.turnFrom), Quat(g.turnTo), fraction)), fixedTimeStep);
        if (done == count) recordStepPoses(); // drawn between this pose and the next one
        m_physics->step(fixedTimeStep);
        m_physicsAccumulator -= fixedTimeStep;
    }
    if (count == kMaxSteps) m_physicsAccumulator = Duration();

    // Simulation -> ECS
    for (auto [e, rb, t] : m_registry.view<RigidBodyComponent, TransformComponent>().each()) {
        if (rb.type != physics::BodyType::Dynamic || !rb.body || !m_physics->isActive(rb.body)) continue;
        glm::quat q;
        const GlobalPosition before = t.position;
        m_physics->getTransform(rb.body, t.position, q);
        t.setRotation(q);
        noteWrap(e, before, t.position);
    }

    readCharacters();
    for (auto& [e, poses] : m_stepPoses) // where the last step left them
        if (const auto* t = m_registry.try_get<TransformComponent>(e)) poses.after = *t;
    dispatchContacts();
}

// Before the last step of a frame: where what the physics moves is now (interpolatePhysics).
void Scene::recordStepPoses() {
    m_stepPoses.clear();
    if (!interpolatePhysics) return;
    for (auto [e, rb, t] : m_registry.view<RigidBodyComponent, TransformComponent>().each()) {
        if (!rb.body || rb.type == physics::BodyType::Static) continue;
        if (rb.type == physics::BodyType::Dynamic && !m_physics->isActive(rb.body)) continue; // asleep: still
        StepPoses& poses = m_stepPoses[e];
        poses.before = t; // the scale (and the rest) as it is
        glm::quat q;
        m_physics->getTransform(rb.body, poses.before.position, q);
        poses.before.setRotation(q);
        poses.kinematic = rb.type == physics::BodyType::Kinematic;
    }
    for (auto [e, cc, t] : m_registry.view<CharacterControllerComponent, TransformComponent>().each()) {
        if (!cc.character) continue;
        StepPoses& poses = m_stepPoses[e];
        poses.before = t;
        poses.before.position = m_physics->characterState(cc.character).position - steps(cc.offset);
    }
}

TransformComponent Scene::renderTransform(Entity e) {
    const TransformComponent& t = e.transform();
    TransformComponent drawn;
    return drawnPose(e.handle(), t, drawn) ? drawn : t;
}

// ------------------------------------------------------------------- world --
// The world is circular on every axis: positions go around it by themselves (GlobalPosition
// arithmetic on the active WorldSize) and the physics backend sees both sides of a seam as
// neighbours. What is left here: changing the size, and telling scripts about seams crossed.

void Scene::setWorldSize(const WorldSize& size) {
    const bool changed = !(size == m_worldSize);
    m_worldSize = size;
    activateWorld();
    if (!changed) return;
    for (auto [e, t] : m_registry.view<TransformComponent>().each()) t.position = t.position.rewrapped();
    if (m_hasPhysicsFocus) m_physicsFocus = m_physicsFocus.rewrapped();
    if (m_fixedOrigin) m_fixedOrigin = m_fixedOrigin->rewrapped();
    if (!m_physics) return;
    pushPhysicsFocus();
    for (auto [e, rb, t] : m_registry.view<RigidBodyComponent, TransformComponent>().each())
        if (rb.body) m_physics->setTransform(rb.body, t.position, fl(t.rotation));
    for (auto [e, cc, t] : m_registry.view<CharacterControllerComponent, TransformComponent>().each())
        if (cc.character) m_physics->setCharacterTransform(cc.character, t.position + steps(cc.offset), fl(t.rotation));
}

// A move that jumped more than half the world on an axis went across its seam.
void Scene::noteWrap(entt::entity e, const GlobalPosition& before, const GlobalPosition& after) {
    for (int i = 0; i < 3; ++i) {
        const i64 jump = after.raw(i) - before.raw(i); // plain, not the shortest way
        if (jump > m_worldSize.halfSteps(i) || jump < -m_worldSize.halfSteps(i))
            m_wrapHits.emplace_back(e, WorldWrapHit{i, jump < 0 ? 1 : -1});
    }
}

void Scene::dispatchWrapHits() {
    if (m_wrapHits.empty()) return;
    const auto hits = std::move(m_wrapHits); // scripts may move things again
    m_wrapHits.clear();
    for (const auto& [e, hit] : hits) {
        if (!m_registry.valid(e)) continue;
        if (auto* sc = m_registry.try_get<ScriptComponent>(e))
            for (size_t i = 0; i < sc->scripts.size(); ++i)
                if (sc->scripts[i]->m_created) sc->scripts[i]->onWorldWrap(hit);
    }
}

// Contact events to scripts, on both entities, each seen from its own side.
void Scene::dispatchContacts() {
    auto scriptsOf = [&](Entity e) -> ScriptComponent* { return e.valid() ? e.tryGet<ScriptComponent>() : nullptr; };
    auto each = [&](Entity self, auto&& fn) {
        if (auto* sc = scriptsOf(self))
            for (auto& s : sc->scripts)
                if (s->m_created) fn(*s);
    };
    for (const physics::JointBreakEvent& b : m_physics->drainJointBreaks()) {
        Entity self{fromUserData(b.userData), this};
        if (!self.valid()) continue;
        auto* jc = self.tryGet<JointComponent>();
        if (!jc || jc->joint != b.joint) continue;
        jc->broken = true;
        const Entity connected = jc->connected ? resolve(jc->connected) : Entity{};
        destroyJoint(*jc);
        each(self, [&](Script& s) { s.onJointBreak(connected); });
    }
    for (const physics::ContactEvent& c : m_physics->drainContactEvents()) {
        const bool began = c.type == physics::ContactEventType::Began;
        Entity a{fromUserData(c.userDataA), this};
        Entity b{fromUserData(c.userDataB), this};
        // Ended events may name a destroyed entity: hand it over invalid.
        const Entity otherOfA = b.valid() ? b : Entity{}, otherOfB = a.valid() ? a : Entity{};
        if (c.sensor) {
            if (began) {
                each(a, [&](Script& s) { s.onTriggerEnter(otherOfA); });
                each(b, [&](Script& s) { s.onTriggerEnter(otherOfB); });
            } else {
                each(a, [&](Script& s) { s.onTriggerExit(otherOfA); });
                each(b, [&](Script& s) { s.onTriggerExit(otherOfB); });
            }
            continue;
        }
        if (!began) {
            each(a, [&](Script& s) { s.onCollisionEnd(otherOfA); });
            each(b, [&](Script& s) { s.onCollisionEnd(otherOfB); });
            continue;
        }
        if (!a.valid() || !b.valid()) continue;
        // c.normal points from A to B: it pushes B out of A, so A is pushed along -normal.
        const Collision forA{b, -c.normal, c.pointA, c.pointB, c.surfaceNormalA, c.surfaceNormalB};
        const Collision forB{a, c.normal, c.pointB, c.pointA, c.surfaceNormalB, c.surfaceNormalA};
        each(a, [&](Script& s) { s.onCollision(forA); });
        each(b, [&](Script& s) { s.onCollision(forB); });
    }
}

physics::BodyId Scene::bodyOf(Entity e) {
    if (!m_physics || !e.valid()) return {};
    auto* rb = e.tryGet<RigidBodyComponent>();
    if (!rb) return {};
    if (!rb->body && !m_dormantBodies.contains(e.handle())) createBody(e.handle()); // dormant: stays out
    return rb->body;
}

void Scene::addForce(Entity e, const ForceVec& force) {
    if (auto b = bodyOf(e)) m_physics->addForce(b, force.toGlm());
}
void Scene::addImpulse(Entity e, const ForceVec& impulse) {
    if (auto b = bodyOf(e)) m_physics->addImpulse(b, impulse.toGlm());
}
// A dormant body keeps its velocities in the scene: read and set there, applied when it wakes.
void Scene::setLinearVelocity(Entity e, const SpeedVec& velocity) {
    if (auto it = e.valid() ? m_dormantBodies.find(e.handle()) : m_dormantBodies.end(); it != m_dormantBodies.end())
        it->second.velocity = velocity;
    else if (auto b = bodyOf(e))
        m_physics->setLinearVelocity(b, velocity.toGlm());
}
void Scene::setAngularVelocity(Entity e, const AngleSpeedVec& velocity) {
    if (auto it = e.valid() ? m_dormantBodies.find(e.handle()) : m_dormantBodies.end(); it != m_dormantBodies.end())
        it->second.spin = velocity;
    else if (physics::BodyId b = bodyOf(e))
        m_physics->setAngularVelocity(b, velocity.toGlm());
}

AngleSpeedVec Scene::angularVelocity(Entity e) {
    if (auto it = e.valid() ? m_dormantBodies.find(e.handle()) : m_dormantBodies.end(); it != m_dormantBodies.end())
        return it->second.spin;
    physics::BodyId b = bodyOf(e);
    return b ? AngleSpeedVec(m_physics->angularVelocity(b)) : AngleSpeedVec();
}

SpeedVec Scene::linearVelocity(Entity e) {
    if (auto it = e.valid() ? m_dormantBodies.find(e.handle()) : m_dormantBodies.end(); it != m_dormantBodies.end())
        return it->second.velocity;
    auto b = bodyOf(e);
    return b ? SpeedVec(m_physics->linearVelocity(b)) : SpeedVec();
}
void Scene::syncTransformToPhysics(Entity e) {
    if (auto b = bodyOf(e)) {
        auto& t = e.transform();
        m_physics->setTransform(b, t.position, fl(t.rotation));
        m_physics->setLinearVelocity(b, glm::vec3(0.0f));
        m_physics->setAngularVelocity(b, glm::vec3(0.0f));
    }
}

u64 Scene::stateHash() {
    std::vector<std::pair<u64, entt::entity>> ordered;
    for (auto [e, id] : m_registry.view<IdComponent>().each()) ordered.emplace_back(id.uuid, e);
    std::sort(ordered.begin(), ordered.end());
    u64 h = 1469598103934665603ull;
    auto mix = [&h](const void* data, size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0; i < size; ++i) {
            h ^= bytes[i];
            h *= 1099511628211ull;
        }
    };
    for (auto& [uuid, e] : ordered) {
        mix(&uuid, sizeof(uuid));
        if (const auto* t = m_registry.try_get<TransformComponent>(e)) {
            const glm::i64vec3 raw = t->position.raw();
            mix(&raw, sizeof(raw));
            mix(&t->rotation, sizeof(t->rotation));
            mix(&t->scale, sizeof(t->scale));
        }
        if (m_registry.all_of<RigidBodyComponent>(e)) {
            const SpeedVec v = linearVelocity({e, this});
            const AngleSpeedVec w = angularVelocity({e, this});
            mix(&v, sizeof(v));
            mix(&w, sizeof(w));
        }
    }
    return h;
}

// ----------------------------------------------------------------- queries --
physics::QueryFilter Scene::filterIgnoring(Entity e, u32 layerMask) const {
    physics::QueryFilter f;
    f.layerMask = layerMask;
    if (e.valid()) {
        if (auto* rb = e.tryGet<RigidBodyComponent>()) f.ignoreBody = rb->body;
        if (auto* cc = e.tryGet<CharacterControllerComponent>()) f.ignoreCharacter = cc->character;
    }
    return f;
}

SceneHit Scene::toSceneHit(const physics::QueryHit& hit) {
    SceneHit out;
    out.entity = Entity{fromUserData(hit.userData), this};
    if (!out.entity.valid()) out.entity = {};
    out.point = hit.point;
    // The physics engine's floats, quantized where they enter the scene's API.
    out.normal = UnitVec(hit.normal);
    out.hitSurfaceNormal = UnitVec(hit.hitSurfaceNormal);
    out.sweptPoint = hit.sweptPoint;
    out.sweptSurfaceNormal = UnitVec(hit.sweptSurfaceNormal);
    out.distance = Distance(hit.distance);
    return out;
}

std::optional<SceneHit> Scene::raycast(const GlobalPosition& origin, const UnitVec& direction, Distance maxDistance,
                                       Entity ignore, u32 layerMask) {
    if (!m_physics) return std::nullopt;
    physics::RaycastHit hit;
    if (!m_physics->raycast(origin, direction.toGlm(), toFloat(maxDistance), hit, filterIgnoring(ignore, layerMask))) return std::nullopt;
    return toSceneHit(hit);
}

std::optional<SceneHit> Scene::sweep(const physics::ShapeDesc& shape, const GlobalPosition& position,
                                     const Quat& rotation, const UnitVec& direction, Distance maxDistance,
                                     Entity ignore, u32 layerMask) {
    if (!m_physics) return std::nullopt;
    physics::SweepHit hit;
    if (!m_physics->sweep(shape, position, rotation.toGlm(), direction.toGlm(), toFloat(maxDistance), hit, filterIgnoring(ignore, layerMask)))
        return std::nullopt;
    return toSceneHit(hit);
}

std::vector<SceneHit> Scene::sweepAll(const physics::ShapeDesc& shape, const GlobalPosition& position,
                                      const Quat& rotation, const UnitVec& direction, Distance maxDistance,
                                      Entity ignore, u32 layerMask) {
    std::vector<SceneHit> out;
    if (!m_physics) return out;
    for (const auto& h :
         m_physics->sweepAll(shape, position, rotation.toGlm(), direction.toGlm(), toFloat(maxDistance), filterIgnoring(ignore, layerMask)))
        out.push_back(toSceneHit(h));
    return out;
}

std::optional<SceneHit> Scene::sweepSphere(const GlobalPosition& origin, Length radius, const UnitVec& direction,
                                           Distance maxDistance, Entity ignore, u32 layerMask) {
    physics::ShapeDesc s;
    s.type = physics::ShapeType::Sphere;
    s.radius = toFloat(radius);
    return sweep(s, origin, Quat::identity(), direction, maxDistance, ignore, layerMask);
}

std::optional<SceneHit> Scene::sweepBox(const GlobalPosition& center, const LengthVec& halfExtents,
                                        const Quat& rotation, const UnitVec& direction, Distance maxDistance,
                                        Entity ignore, u32 layerMask) {
    physics::ShapeDesc s;
    s.type = physics::ShapeType::Box;
    s.halfExtents = halfExtents.toGlm();
    return sweep(s, center, rotation, direction, maxDistance, ignore, layerMask);
}

std::optional<SceneHit> Scene::sweepCapsule(const GlobalPosition& center, Length radius, Length halfHeight,
                                            const Quat& rotation, const UnitVec& direction, Distance maxDistance,
                                            Entity ignore, u32 layerMask) {
    physics::ShapeDesc s;
    s.type = physics::ShapeType::Capsule;
    s.radius = toFloat(radius);
    s.halfHeight = toFloat(halfHeight);
    return sweep(s, center, rotation, direction, maxDistance, ignore, layerMask);
}

std::optional<SceneHit> Scene::sweepEntity(Entity entity, const UnitVec& direction, Distance maxDistance, u32 layerMask) {
    physics::BodyId body = bodyOf(entity);
    if (!body) return std::nullopt;
    physics::SweepHit hit;
    physics::QueryFilter f;
    f.layerMask = layerMask;
    if (!m_physics->sweepBody(body, direction.toGlm(), toFloat(maxDistance), hit, f)) return std::nullopt;
    return toSceneHit(hit);
}

std::vector<Entity> Scene::overlap(const physics::ShapeDesc& shape, const GlobalPosition& position,
                                   const Quat& rotation, Entity ignore, u32 layerMask, bool includeSensors) {
    std::vector<Entity> out;
    if (!m_physics) return out;
    physics::QueryFilter f = filterIgnoring(ignore, layerMask);
    f.includeSensors = includeSensors;
    for (const physics::OverlapHit& h : m_physics->overlap(shape, position, rotation.toGlm(), f)) {
        Entity e{fromUserData(h.userData), this};
        if (e.valid()) out.push_back(e);
    }
    return out;
}

std::vector<Entity> Scene::overlapSphere(const GlobalPosition& center, Length radius, Entity ignore, u32 layerMask,
                                         bool includeSensors) {
    physics::ShapeDesc s;
    s.type = physics::ShapeType::Sphere;
    s.radius = toFloat(radius);
    return overlap(s, center, Quat::identity(), ignore, layerMask, includeSensors);
}

std::vector<Entity> Scene::overlapBox(const GlobalPosition& center, const LengthVec& halfExtents,
                                      const Quat& rotation, Entity ignore, u32 layerMask, bool includeSensors) {
    physics::ShapeDesc s;
    s.type = physics::ShapeType::Box;
    s.halfExtents = halfExtents.toGlm();
    return overlap(s, center, rotation, ignore, layerMask, includeSensors);
}

} // namespace nova
