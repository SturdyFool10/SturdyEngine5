// Voxelized acoustic scenes (grid, mesh voxelization, merged-box BVH) and the physically based reverb built on them: the solver's room
// measurements against Sabine/Eyring, its early reflections against the geometry of image sources, band-dependent decay, determinism, and
// the convolution effect that plays the result.

#include <Audio/AcousticReverb.hpp>
#include <Audio/AcousticVoxels.hpp>
#include <Audio/Acoustics.hpp>
#include <Audio/Effects.hpp>

#include <glm/geometric.hpp>

#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <string>

using namespace SFT::Audio;
using SFT::f32;
using SFT::u32;
using SFT::u8;
using SFT::usize;

namespace {
    int failures = 0;
    void check(bool ok, const std::string &what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }
    bool near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

    struct Room {
        std::shared_ptr<AcousticMaterialTable> materials = std::make_shared<AcousticMaterialTable>();
        AcousticVoxelGrid grid{0.25f};
        std::shared_ptr<VoxelBvh> bvh;
    };

    /// A closed shoebox of `size` meters (interior), walls one voxel thick on every side, floor and ceiling of their own materials.
    Room make_room(glm::vec3 size, AcousticMaterial wall, AcousticMaterial floor, AcousticMaterial ceiling) {
        Room room;
        const AcousticMaterialId wall_id = room.materials->add(std::move(wall)), floor_id = room.materials->add(std::move(floor)), ceiling_id = room.materials->add(std::move(ceiling));
        const int nx = static_cast<int>(size.x / 0.25f), ny = static_cast<int>(size.y / 0.25f), nz = static_cast<int>(size.z / 0.25f);
        using C = AcousticVoxelGrid::Coord;
        room.grid.fill_box(C(-1, -1, -1), C(nx, ny, nz), wall_id); // everything first (the shell is what is left)
        room.grid.fill_box(C(0, 0, 0), C(nx - 1, ny - 1, nz - 1), no_acoustic_material);
        room.grid.fill_box(C(-1, -1, -1), C(nx, -1, nz), floor_id);
        room.grid.fill_box(C(-1, ny, -1), C(nx, ny, nz), ceiling_id);
        room.bvh = VoxelBvh::build(room.grid);
        return room;
    }

    AcousticMaterial material(const char *name, std::array<f32, acoustic_bands> absorption, f32 scattering) {
        return AcousticMaterial{UString{name}, absorption, {0.0f, 0.0f, 0.0f}, scattering};
    }

    /// A box shell as a mesh: 12 triangles on planes through voxel centers of a 0.25 m grid.
    void box_mesh(const glm::vec3 &low, const glm::vec3 &high, std::vector<glm::vec3> &positions, std::vector<u32> &indices) {
        const u32 base = static_cast<u32>(positions.size());
        for (int i = 0; i < 8; ++i) positions.emplace_back((i & 1) ? high.x : low.x, (i & 2) ? high.y : low.y, (i & 4) ? high.z : low.z);
        const u32 faces[12][3] = {{0, 1, 3}, {0, 3, 2}, {4, 6, 7}, {4, 7, 5}, {0, 4, 5}, {0, 5, 1}, {2, 3, 7}, {2, 7, 6}, {0, 2, 6}, {0, 6, 4}, {1, 5, 7}, {1, 7, 3}};
        for (const auto &f : faces) {
            for (const u32 v : f) indices.push_back(base + v);
        }
    }
} // namespace

int main() {
    // ---- the grid ---------------------------------------------------------------------------------------------------------------------
    {
        AcousticVoxelGrid grid(0.5f, glm::vec3(1.0f, 0.0f, -2.0f));
        check(grid.empty() && grid.voxel_size() == 0.5f, "a new grid is empty");
        grid.set({0, 0, 0}, 3);
        grid.set({-1, -9, 17}, 5);
        grid.set({100, 100, 100}, 7);
        check(grid.voxel_count() == 3 && grid.get({0, 0, 0}) == 3 && grid.get({-1, -9, 17}) == 5 && grid.get({1, 0, 0}) == no_acoustic_material, "voxels are stored and read back, negative coordinates included");
        grid.set({0, 0, 0}, no_acoustic_material);
        check(grid.voxel_count() == 2 && !grid.solid({0, 0, 0}), "clearing a voxel empties it");
        const AcousticVoxelGrid::Coord c = grid.coord_of(glm::vec3(1.26f, 0.1f, -2.1f));
        check(c == AcousticVoxelGrid::Coord(0, 0, -1), "world positions map to voxels through origin and size");
        glm::vec3 low, high;
        check(grid.world_bounds(low, high) && low.x <= 0.5f && high.x >= 51.0f, "world bounds cover the voxels");

        grid.fill_box({0, 0, 0}, {3, 3, 3}, 1);
        const auto bytes = grid.serialize();
        const auto loaded = AcousticVoxelGrid::deserialize(bytes);
        check(loaded.has_value() && loaded->voxel_count() == grid.voxel_count() && loaded->get({-1, -9, 17}) == 5 && loaded->get({2, 2, 2}) == 1 && loaded->voxel_size() == 0.5f && loaded->origin() == grid.origin(),
              "a grid survives serialization");
        check(!AcousticVoxelGrid::deserialize(std::span<const std::byte>(bytes.data(), bytes.size() / 2)).has_value(), "a truncated grid is refused");
        auto bad = bytes;
        bad[0] = std::byte{0};
        check(!AcousticVoxelGrid::deserialize(bad).has_value(), "a grid with a wrong magic is refused");
        // Hostile input must fail cleanly, never crash.
        std::mt19937 rng(9);
        for (int round = 0; round < 300; ++round) {
            auto mutated = bytes;
            for (int f = 0; f < 4; ++f) mutated[rng() % mutated.size()] = static_cast<std::byte>(rng() & 0xFF);
            (void)AcousticVoxelGrid::deserialize(mutated);
        }

        const std::vector<AcousticMaterialId> dense = {0, no_acoustic_material, 2, 3, 0, 0, no_acoustic_material, 1};
        const auto from = AcousticVoxelGrid::from_dense({2, 2, 2}, 1.0f, glm::vec3(10.0f, 0.0f, 0.0f), dense);
        check(from.has_value() && from->voxel_count() == 6 && from->get({0, 0, 0}) == 0 && from->get({0, 1, 0}) == 2 && from->get({1, 1, 0}) == 3 && from->get({1, 1, 1}) == 1, "a dense array of voxels becomes a grid (x fastest)");
        check(!AcousticVoxelGrid::from_dense({2, 2, 3}, 1.0f, glm::vec3(0.0f), dense).has_value(), "a dense array of the wrong size is refused");

        AcousticVoxelGrid other(0.5f, glm::vec3(1.5f, 0.0f, -2.0f)); // origin one voxel to the right: on the lattice
        other.set({0, 0, 0}, 9);
        check(grid.merge(other).has_value() && grid.get({1, 0, 0}) == 9, "grids on the same lattice merge");
        AcousticVoxelGrid off(0.5f, glm::vec3(1.2f, 0.0f, -2.0f));
        check(!grid.merge(off).has_value(), "grids off the lattice do not");
    }

    // ---- voxelizing meshes ----------------------------------------------------------------------------------------------------------
    {
        AcousticVoxelGrid grid(0.25f);
        // A 4 x 4 m floor on the plane through voxel centers (y = 0.125): one layer of 16 x 16 voxels, give or take the rim a triangle edge touches.
        const std::vector<glm::vec3> quad = {{0, 0.125f, 0}, {4, 0.125f, 0}, {4, 0.125f, 4}, {0, 0.125f, 4}};
        const std::vector<u32> quad_indices = {0, 1, 2, 0, 2, 3};
        const usize added = grid.voxelize_mesh(quad, quad_indices, 0);
        check(added >= 256 && added <= 17 * 17, "a floor quad fills one layer of voxels (" + std::to_string(added) + ")");
        glm::vec3 low, high;
        check(grid.world_bounds(low, high) && near(high.y - low.y, 0.25, 1e-4), "and the layer is one voxel thick");

        // A huge triangle is subdivided instead of tested cell by cell: a football pitch in well under a second.
        AcousticVoxelGrid big(0.5f);
        const std::vector<glm::vec3> pitch = {{-60, 0.25f, -40}, {60, 0.25f, -40}, {60, 0.25f, 40}, {-60, 0.25f, 40}};
        const auto t0 = std::chrono::steady_clock::now();
        const usize pitch_voxels = big.voxelize_mesh(pitch, quad_indices, 1);
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        check(pitch_voxels >= 240 * 160 && pitch_voxels < 242 * 162 + 1000 && seconds < 5.0, "a 120 x 80 m floor voxelizes quickly (" + std::to_string(pitch_voxels) + " voxels in " + std::to_string(seconds) + " s)");

        // A closed box mesh has no holes: rays from the inside never get out.
        AcousticVoxelGrid shell(0.25f);
        std::vector<glm::vec3> positions;
        std::vector<u32> indices;
        box_mesh({0.125f, 0.125f, 0.125f}, {5.125f, 3.125f, 4.125f}, positions, indices);
        shell.voxelize_mesh(positions, indices, 0);
        const auto bvh = VoxelBvh::build(shell);
        std::mt19937 rng(3);
        std::uniform_real_distribution<f32> unit(-1.0f, 1.0f);
        int escaped = 0;
        for (int i = 0; i < 2000; ++i) {
            glm::vec3 d(unit(rng), unit(rng), unit(rng));
            if (glm::dot(d, d) < 1e-4f) continue;
            AudioRayHit hit;
            if (!bvh->closest_hit(glm::vec3(2.6f, 1.6f, 2.1f), glm::normalize(d), 100.0f, hit)) ++escaped;
        }
        check(escaped == 0, "a voxelized closed mesh is watertight from inside");

        // Overwrite policy.
        AcousticVoxelGrid policy(0.25f);
        policy.voxelize_mesh(quad, quad_indices, 1);
        policy.voxelize_mesh(quad, quad_indices, 2, glm::mat4(1.0f), AcousticVoxelGrid::Overwrite::KeepExisting);
        check(policy.get(policy.coord_of({1.0f, 0.125f, 1.0f})) == 1, "KeepExisting keeps the first material");
        policy.voxelize_mesh(quad, quad_indices, 2);
        check(policy.get(policy.coord_of({1.0f, 0.125f, 1.0f})) == 2, "Replace takes the newest");
    }

    // ---- the BVH over the voxels ------------------------------------------------------------------------------------------------------
    {
        AcousticVoxelGrid grid(0.25f);
        grid.fill_box({0, 0, 0}, {79, 0, 79}, 0); // a 20 x 20 m slab
        const auto merged = VoxelBvh::build(grid);
        check(merged->box_count() == 1 && merged->voxel_count() == 6400, "a slab of 6400 voxels merges into one box");
        VoxelBvhSettings unmerged_settings;
        unmerged_settings.merge_voxels = false;
        check(VoxelBvh::build(grid, unmerged_settings)->box_count() == 6400, "merging can be turned off");

        // The BVH agrees with walking the grid, on a random scene and random rays.
        AcousticVoxelGrid scene(0.25f);
        std::mt19937 rng(21);
        std::uniform_int_distribution<int> coord(-20, 20), material(0, 3);
        for (int i = 0; i < 1500; ++i) scene.set({coord(rng), coord(rng), coord(rng)}, static_cast<AcousticMaterialId>(material(rng)));
        for (int i = 0; i < 12; ++i) scene.fill_box({coord(rng), coord(rng), coord(rng)}, {coord(rng) + 25, coord(rng) + 25, coord(rng) + 25}, 1);
        const auto bvh = VoxelBvh::build(scene);
        std::uniform_real_distribution<f32> position(-6.0f, 6.0f), unit(-1.0f, 1.0f);
        int agree = 0, tested = 0, disagree_material = 0;
        for (int i = 0; i < 3000; ++i) {
            const glm::vec3 origin(position(rng), position(rng), position(rng));
            // Start in the open: both queries treat a start inside solid differently by design.
            if (scene.solid(scene.coord_of(origin))) continue;
            glm::vec3 d(unit(rng), unit(rng), unit(rng));
            if (glm::dot(d, d) < 1e-4f) continue;
            d = glm::normalize(d);
            AudioRayHit a, b;
            const bool hit_grid = scene.raycast(origin, d, 30.0f, a), hit_bvh = bvh->closest_hit(origin, d, 30.0f, b);
            ++tested;
            if (hit_grid != hit_bvh) continue;
            if (!hit_grid) {
                ++agree;
                continue;
            }
            // Same distance for the same first solid voxel, whichever box it belongs to; normal is the entry face.
            if (near(a.distance, b.distance, 1e-3) && a.normal == b.normal) ++agree;
            if (a.material != b.material) ++disagree_material;
            check(bvh->any_hit(origin, d, 30.0f), "any_hit agrees with closest_hit");
        }
        check(agree == tested && disagree_material == 0, "the BVH and the grid walk give the same hits (" + std::to_string(agree) + " of " + std::to_string(tested) + ")");
        // A ray that starts inside a box leaves it before it can hit anything else in it.
        AudioRayHit h;
        check(merged->closest_hit({10.0f, 0.1f, 10.0f}, {0, 1, 0}, 10.0f, h) == false, "a ray from inside a box up and out finds nothing");
        check(merged->closest_hit({10.0f, 2.0f, 10.0f}, {0, -1, 0}, 10.0f, h) && near(h.distance, 1.75, 1e-4) && h.normal.y == 1.0f, "a ray from above hits the top face");
    }

    // ---- the solver against room acoustics --------------------------------------------------------------------------------------------
    ReverbSolverSettings draft;
    draft.rays = 20000;
    draft.air_absorption_db_per_meter = {0.0f, 0.0f, 0.0f};
    draft.max_seconds = 2.5f;
    {
        // 8 x 6 x 3 m, every surface absorbing 20% of the energy in every band.
        const AcousticMaterial wall = material("wall", {0.2f, 0.2f, 0.2f}, 0.5f);
        Room room = make_room({8.0f, 6.0f, 3.0f}, wall, wall, wall);
        ReverbSolver solver(room.bvh, room.materials);
        const RoomImpulseResponse r = solver.solve({2.0f, 1.5f, 1.5f}, {5.5f, 3.5f, 1.5f}, draft);
        const double V = 8 * 6 * 3, S = 2 * (8 * 6 + 8 * 3 + 6 * 3);
        const double sabine = 0.161 * V / (S * 0.2), eyring = 0.161 * V / (-S * std::log(1.0 - 0.2));
        std::cerr << "room 8x6x3, absorption 0.2: measured RT60 " << r.parameters.rt60_broadband << " s (Sabine " << sabine << ", Eyring " << eyring << "), EDT "
                  << r.parameters.early_decay_time << ", C80 " << r.parameters.clarity_c80 << " dB, D50 " << r.parameters.definition_d50 << ", " << r.paths_to_listener << " arrivals in "
                  << r.solve_seconds << " s\n";
        check(r.impulse && r.impulse->channels == 4 && r.impulse->frames() > 4800, "the solver produces a four-channel ambisonic response");
        check(r.paths_to_listener > 1000, "many paths reach the listener");
        check(near(r.parameters.rt60_broadband, eyring, 0.15 * eyring), "the reverberation time matches Eyring within 15%");
        check(r.parameters.early_decay_time > 0.0f && near(r.parameters.early_decay_time, r.parameters.rt60_broadband, 0.35 * r.parameters.rt60_broadband), "the early decay time is in the same range");
        for (u32 b = 0; b < acoustic_bands; ++b) check(near(r.parameters.rt60[b], eyring, 0.2 * eyring), "every band decays the same in a room with one material (band " + std::to_string(b) + ")");

        // Same seed, any thread count: the same room.
        ReverbSolverSettings one = draft, many = draft;
        one.rays = many.rays = 4000;
        one.threads = 1;
        many.threads = 6;
        const RoomImpulseResponse a = solver.solve({2.0f, 1.5f, 1.5f}, {5.5f, 3.5f, 1.5f}, one), b = solver.solve({2.0f, 1.5f, 1.5f}, {5.5f, 3.5f, 1.5f}, many);
        bool same = a.energy_time[1] == b.energy_time[1] && a.impulse->frames() == b.impulse->frames();
        check(same, "the response does not depend on the number of threads");
        ReverbSolverSettings other_seed = one;
        other_seed.seed = 2;
        check(solver.solve({2.0f, 1.5f, 1.5f}, {5.5f, 3.5f, 1.5f}, other_seed).energy_time[1] != a.energy_time[1], "a different seed gives a different random sample of the same room");
    }
    {
        // A carpeted room loses its highs first; a concrete one rings in every band.
        const AcousticMaterial hard = material("hard", {0.02f, 0.02f, 0.03f}, 0.4f), soft = material("soft", {0.05f, 0.25f, 0.7f}, 0.6f);
        Room mixed = make_room({8.0f, 6.0f, 3.0f}, hard, soft, hard);
        Room stone = make_room({8.0f, 6.0f, 3.0f}, hard, hard, hard);
        const RoomImpulseResponse m = ReverbSolver(mixed.bvh, mixed.materials).solve({2.0f, 1.5f, 1.5f}, {5.5f, 3.5f, 1.5f}, draft);
        const RoomImpulseResponse s = ReverbSolver(stone.bvh, stone.materials).solve({2.0f, 1.5f, 1.5f}, {5.5f, 3.5f, 1.5f}, draft);
        std::cerr << "carpeted floor RT60 per band: " << m.parameters.rt60[0] << " / " << m.parameters.rt60[1] << " / " << m.parameters.rt60[2] << " s; stone: " << s.parameters.rt60[0] << " / "
                  << s.parameters.rt60[1] << " / " << s.parameters.rt60[2] << " s\n";
        check(m.parameters.rt60[2] > 0.0f && m.parameters.rt60[2] < 0.75f * m.parameters.rt60[0], "a soft floor makes the highs die first");
        check(s.parameters.rt60[0] > 0.0f && near(s.parameters.rt60[2], s.parameters.rt60[0], 0.35 * s.parameters.rt60[0]), "a hard room rings alike in every band");
        check(s.parameters.rt60_broadband > m.parameters.rt60_broadband, "and longer than the carpeted one");
    }
    {
        // A room with no absorption at all keeps its energy: the field neither decays nor grows.
        const AcousticMaterial mirror = material("mirror", {0.0f, 0.0f, 0.0f}, 0.5f);
        Room room = make_room({6.0f, 5.0f, 3.0f}, mirror, mirror, mirror);
        ReverbSolverSettings settings = draft;
        settings.max_seconds = 2.0f;
        const RoomImpulseResponse r = ReverbSolver(room.bvh, room.materials).solve({1.5f, 1.5f, 1.5f}, {4.0f, 3.0f, 1.5f}, settings);
        const auto &e = r.energy_time[1];
        double mid = 0.0, late = 0.0;
        for (usize i = 500; i < 600; ++i) mid += e[i];
        for (usize i = 1800; i < 1900; ++i) late += e[i];
        check(mid > 0.0 && late > 0.5 * mid && late < 1.6 * mid, "a lossless room keeps its energy (late/mid = " + std::to_string(late / std::max(mid, 1e-12)) + ")");
        check(r.parameters.rt60_broadband == 0.0f || r.parameters.rt60_broadband > 6.0f, "and so has no reverberation time of a few seconds");
    }
    {
        // The geometry shows in the early reflections. Source at x = 2, listener at x = 5 in a room that is 8 m long: the wall at x = 0 returns an
        // echo from its image source at x = -2, 7 m from the listener, arriving 20.4 ms after the source speaks and from the left (-x).
        const AcousticMaterial mirror = material("mirror", {0.1f, 0.1f, 0.1f}, 0.0f); // perfectly specular
        Room room = make_room({8.0f, 6.0f, 3.0f}, mirror, mirror, mirror);
        ReverbSolverSettings settings = draft;
        settings.rays = 60000;
        settings.receiver_radius = 0.5f;
        settings.include_direct = true;
        const RoomImpulseResponse r = ReverbSolver(room.bvh, room.materials).solve({2.0f, 1.5f, 1.5f}, {5.0f, 1.5f, 1.5f}, settings);
        check(r.direct_visible && near(r.direct_distance, 3.0, 1e-4), "the direct sound is visible at 3 m");
        const f32 expected = 7.0f / 343.0f;
        double weight = 0.0;
        glm::dvec3 direction(0.0);
        for (const ReverbArrival &a : r.early) {
            if (std::fabs(a.seconds - expected) > 0.0015f) continue;
            const double e = a.energy[0] + a.energy[1] + a.energy[2];
            weight += e;
            direction += glm::dvec3(a.direction) * e;
        }
        std::cerr << "wall echo near " << expected * 1000.0f << " ms: energy " << weight << ", direction " << (weight > 0 ? direction.x / weight : 0.0) << "\n";
        check(weight > 0.0 && direction.x / weight < -0.7, "the wall behind the source returns its echo on time and from the wall's side");
        // The direct sound is the first thing in the response, at 1 / d in pressure.
        // Its energy is 1 / d^2 (the three bands' filters spread an impulse over a few hundred microseconds, so measure the energy, not the peak).
        const usize direct_index = static_cast<usize>(3.0 / 343.0 * 48000.0);
        double energy = 0.0;
        // (Ends before the first floor/ceiling echo, 1.2 m of path later: about 100 samples.)
        for (usize i = direct_index - 40; i < direct_index + 90; ++i) energy += static_cast<double>((*r.impulse->samples)[i * 4]) * (*r.impulse->samples)[i * 4];
        check(near(energy, 1.0 / 9.0, 0.3 / 9.0), "the direct sound carries the energy 1 / d^2 (" + std::to_string(energy) + " for d = 3, expected 0.111)");
    }

    // ---- decoding ambisonics to speakers ---------------------------------------------------------------------------------------------------------
    {
        SampleBuffer foa;
        foa.channels = 4;
        foa.sample_rate = 48000;
        // One impulse from the listener's left (-x), as the solver would encode it: W = 1, Y = u.y, Z = u.z, X = u.x.
        foa.samples = std::make_shared<std::vector<f32>>(std::vector<f32>{1.0f, 0.0f, 0.0f, -1.0f});
        const auto stereo = decode_ambisonic_impulse(foa, SpeakerLayout::stereo());
        check(stereo && stereo->channels == 2 && (*stereo->samples)[0] > (*stereo->samples)[1] * 2.0f, "an echo from the left is louder in the left speaker");
        const auto surround = decode_ambisonic_impulse(foa, SpeakerLayout::surround_5_1());
        const u32 lfe = SpeakerLayout::surround_5_1().lfe_channel();
        check(surround && surround->channels == 6 && (*surround->samples)[lfe] == 0.0f, "the LFE channel stays silent");
    }

    // ---- the effect that plays a response ----------------------------------------------------------------------------------------------------------
    {
        auto ir = std::make_shared<SampleBuffer>();
        ir->channels = 2;
        ir->sample_rate = 48000;
        auto data = std::make_shared<std::vector<f32>>(4000 * 2, 0.0f);
        (*data)[0 * 2 + 0] = 1.0f;     // left: a click now ...
        (*data)[1000 * 2 + 0] = 0.5f;  // ... and half as loud 1000 samples later
        (*data)[300 * 2 + 1] = 0.25f;  // right: one click at 300
        ir->samples = data;
        auto effect = make_impulse_reverb_effect(ir);
        effect->prepare(48000.0f, 2, 480);
        const u32 latency = effect->latency_frames();
        check(latency >= 480 && latency <= 1024, "the effect reports its one-partition latency (" + std::to_string(latency) + ")");
        std::vector<f32> left, right;
        AudioBuffer block(2, 480);
        for (int b = 0; b < 12; ++b) {
            for (u32 i = 0; i < 480; ++i) {
                block.data(0)[i] = b == 0 && i == 0 ? 1.0f : 0.0f; // a click at time 0 on the left channel; the effect sums its input to one
                block.data(1)[i] = 0.0f;
            }
            effect->process(block);
            left.insert(left.end(), block.data(0), block.data(0) + 480);
            right.insert(right.end(), block.data(1), block.data(1) + 480);
        }
        check(near(left[latency], 1.0, 1e-3) && near(left[latency + 1000], 0.5, 1e-3) && near(right[latency + 300], 0.25, 1e-3), "convolution places each tap where the response has it");
        double stray = 0.0;
        for (usize i = 0; i < left.size(); ++i) {
            if (i != latency && i != latency + 1000) stray = std::max(stray, static_cast<double>(std::fabs(left[i])));
        }
        check(stray < 1e-3, "and nothing else");

        // Replacing the response while audio runs crossfades without a jump.
        auto second = std::make_shared<SampleBuffer>(*ir);
        second->samples = std::make_shared<std::vector<f32>>(std::vector<f32>(4000 * 2, 0.0f));
        const_cast<std::vector<f32> &>(*second->samples)[2] = 0.0f;
        const_cast<std::vector<f32> &>(*second->samples)[0] = 2.0f; // twice as loud
        effect->set_impulse(second);
        std::vector<f32> energy_over_time;
        double biggest_step = 0.0;
        f32 previous = 0.0f;
        for (int b = 0; b < 200; ++b) {
            for (u32 i = 0; i < 480; ++i) {
                block.data(0)[i] = 0.5f; // a steady input, so the output level shows the response in force
                block.data(1)[i] = 0.0f;
            }
            effect->process(block);
            for (u32 i = 0; i < 480; ++i) {
                // (The first blocks hold the input's own step from silence to a steady level, which is not what is being measured.)
                if (b >= 8) biggest_step = std::max(biggest_step, static_cast<double>(std::fabs(block.data(0)[i] - previous)));
                previous = block.data(0)[i];
            }
            energy_over_time.push_back(block.data(0)[479]);
        }
        check(biggest_step < 0.2, "swapping responses does not click (largest sample step " + std::to_string(biggest_step) + ")");
        check(energy_over_time.back() > energy_over_time[20] * 1.2f || energy_over_time.back() > 0.5f, "the new response takes over");
    }

    // ---- keeping a bus tuned to the room -----------------------------------------------------------------------------------------------------------
    {
        const AcousticMaterial wall = material("wall", {0.15f, 0.15f, 0.15f}, 0.5f);
        Room room = make_room({8.0f, 6.0f, 3.0f}, wall, wall, wall);
        PhysicalReverbSettings settings;
        settings.solver.rays = 6000;
        settings.solver.max_seconds = 1.5f;
        settings.min_interval_seconds = 0.0f;
        settings.listener_distance = 1.0f;
        PhysicalReverb reverb(room.bvh, room.materials, settings, SpeakerLayout::stereo());
        auto effect = reverb.effect();
        effect->prepare(48000.0f, 2, 480);
        reverb.update({3.0f, 2.0f, 1.5f});
        reverb.wait();
        check(reverb.solves() == 1, "the first update solves the room");
        reverb.update({3.2f, 2.0f, 1.5f});
        reverb.wait();
        check(reverb.solves() == 1, "a small move does not solve it again");
        reverb.update({6.5f, 4.0f, 1.5f});
        reverb.wait();
        check(reverb.solves() == 2, "a big one does");
        check(reverb.parameters().rt60_broadband > 0.2f, "the room's measured decay is available");
        // A click through the effect rings out: the room's tail, not silence.
        AudioBuffer block(2, 480);
        double early = 0.0, late = 0.0;
        for (int b = 0; b < 60; ++b) {
            for (u32 i = 0; i < 480; ++i) {
                block.data(0)[i] = b == 0 && i == 0 ? 1.0f : 0.0f;
                block.data(1)[i] = 0.0f;
            }
            effect->process(block);
            double e = 0.0;
            for (u32 i = 0; i < 480; ++i) e += block.data(0)[i] * block.data(0)[i] + block.data(1)[i] * block.data(1)[i];
            (b < 20 ? early : late) += e;
        }
        check(early > 0.0 && late > 0.0 && late < early, "the effect rings with the room's tail, decaying");
        // Tied to a source: the response follows that source, and solves again when the source moves.
        {
            PhysicalReverb per_source(room.bvh, room.materials, settings, SpeakerLayout::stereo());
            auto per_source_effect = per_source.effect();
            per_source_effect->prepare(48000.0f, 2, 480);
            const glm::vec3 listener{4.0f, 3.0f, 1.5f};
            per_source.set_source(glm::vec3(4.8f, 3.0f, 1.5f)); // 0.8 m from the listener
            per_source.update(listener);
            per_source.wait();
            const RoomAcousticParameters near_source = per_source.parameters();
            check(per_source.solves() == 1, "a reverb tied to a source solves for it");
            per_source.update(listener);
            per_source.wait();
            check(per_source.solves() == 1, "and not again while nothing moved");
            per_source.set_source(glm::vec3(1.0f, 5.0f, 2.5f)); // across the room, near a corner
            per_source.update(listener);
            per_source.wait();
            const RoomAcousticParameters far_source = per_source.parameters();
            check(per_source.solves() == 2, "moving the source solves again");
            std::cerr << "per-source clarity: near " << near_source.clarity_c80 << " dB, far " << far_source.clarity_c80 << " dB; D50 " << near_source.definition_d50 << " / " << far_source.definition_d50 << "\n";
            check(std::fabs(near_source.definition_d50 - far_source.definition_d50) > 0.01f || std::fabs(near_source.clarity_c80 - far_source.clarity_c80) > 0.3f,
                  "the response of a source depends on where the source is");
        }
        check(effect->tail_frames() > 0, "the effect reports a tail");
        // The controller may go first: the effect, which the engine owns, keeps working with the last response.
        const u32 tail = effect->tail_frames();
        reverb.wait();
        check(effect->tail_frames() == tail, "the effect is unchanged by the controller waiting");
    }

    return failures == 0 ? 0 : 1;
}
