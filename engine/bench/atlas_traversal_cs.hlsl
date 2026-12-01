#include "atlas_traversal_layout.hlsli"
#include "../shaders/brick_atlas_access.hlsli"
#include "../shaders/atlas_dda.hlsli"
Texture3D<float> fixtureAtlas : register(t1);
RWStructuredBuffer<uint> fixtureOutput : register(u1);

bool input_range(uint address, uint bytes) {
    // Root buffer descriptor содержит только GPU address, без длины.
    // Размер передаёт host из реальной allocation; GetDimensions здесь нельзя.
    return (address & 3) == 0 && address <= inputBytes && bytes <= inputBytes - address;
}

bool input_record(uint base, uint index, uint stride, out uint address) {
    address = 0;
    if ((base & 3) != 0 || base > inputBytes || index >= (inputBytes - base) / stride) return false;
    address = base + index * stride;
    return true;
}

bool read_ray(uint index, out DdaRay ray) {
    ray = (DdaRay)0;
    uint address;
    if (index >= rayCount || !input_record(sampleOffset, index, 32, address)) return false;
    [unroll] for (uint axis = 0; axis < 3; ++axis) {
        ray.origin[axis] = asint(atlasInput.Load(address + 4 * axis));
        ray.direction[axis] = asint(atlasInput.Load(address + 12 + 4 * axis));
    }
    ray.tau_power = atlasInput.Load(address + 24);
    ray.field_index = atlasInput.Load(address + 28);
    return true;
}

bool read_job(uint base, uint index, out BrickJob job) {
    job = (BrickJob)0;
    uint address;
    if (index >= jobCount || !input_record(base, index, 32, address)) return false;
    uint4 a = atlasInput.Load4(address), b = atlasInput.Load4(address + 16);
    job.latticeBase = asint(a.xyz); job.programOffset = a.w;
    job.atlasBase = b.xyz; job.programCount = b.w;
    return true;
}

// Trusted BAKE и traversal metadata разделены: повреждённый адрес не должен
// попасть в запись текстуры раньше, чем отрицательный тест успеет его проверить.
uint cell_job(DdaRay ray, DdaState state, out BrickJob job) {
    job = (BrickJob)0;
    uint address;
    if (fieldCount > 32 || ray.field_index >= fieldCount ||
        !input_record(fieldOffset, ray.field_index, 16, address)) return 31;
    uint4 descriptor = atlasInput.Load4(address);
    if (descriptor.z != 8 || descriptor.w != 0 || descriptor.y > jobCount ||
        8 > jobCount - descriptor.y || !input_range(descriptor.x, 32)) return 31;
    uint3 brick = uint3(state.cell[0], state.cell[1], state.cell[2]) / 7;
    uint logical = brick.x + 2 * (brick.y + 2 * brick.z);
    uint index = atlasInput.Load(descriptor.x + 4 * logical);
    if (index == 0xffffffffu) return 21;
    if (index < descriptor.y || index - descriptor.y >= 8) return 31;
    BrickJob trusted;
    if (!read_job(jobOffset, index, trusted) || !read_job(traversalJobOffset, index, job)) return 31;
    uint width, height, depth;
    fixtureAtlas.GetDimensions(width, height, depth);
    uint3 extent = uint3(width, height, depth);
    if (any(extent < 8) || any(job.atlasBase > extent - 8) || any((job.atlasBase & 7) != 0) ||
        any(job.latticeBase != int3(7 * brick)) || any(trusted.latticeBase != job.latticeBase) ||
        any(trusted.atlasBase != job.atlasBase) || trusted.programOffset != job.programOffset ||
        trusted.programCount != job.programCount) return 31;
    if (sampleCount > outputWords || index >= outputWords - sampleCount) return 31;
    if (fixtureOutput[sampleCount + index] != 0) return 22;
    return 0;
}

void write_result(uint index, CellHit hit, uint cells, uint visited) {
    uint ll, lh, hl, hh;
    asuint(hit.lo, ll, lh); asuint(hit.hi, hl, hh);
    uint base = index * 8;
    fixtureOutput[base] = hit.status;
    fixtureOutput[base + 1] = hit.reason;
    fixtureOutput[base + 2] = cells;
    fixtureOutput[base + 3] = visited;
    fixtureOutput[base + 4] = ll;
    fixtureOutput[base + 5] = lh;
    fixtureOutput[base + 6] = hl;
    fixtureOutput[base + 7] = hh;
}

void trace_geometry(uint index) {
    uint rayIndex = index / 64, ordinal = index % 64, base = index * 8;
    [unroll] for (uint word = 0; word < 8; ++word) fixtureOutput[base + word] = 0;
    DdaRay ray;
    if (!read_ray(rayIndex, ray)) { if (ordinal == 0) fixtureOutput[base] = 3; return; }
    DdaState state = dda_begin(ray);
    uint current = 0;
    [loop] while (state.status == DDA_ACTIVE && current < ordinal) {
        state = dda_next(ray, state); ++current;
    }
    if (state.status == DDA_ACTIVE) {
        fixtureOutput[base] = 1;
        fixtureOutput[base + 1] = ordinal;
        fixtureOutput[base + 2] = uint(state.cell[0] + 14 * (state.cell[1] + 14 * state.cell[2]));
        fixtureOutput[base + 3] = uint(state.t0);
        fixtureOutput[base + 4] = uint(state.t1);
    } else if (ordinal == 0) {
        if (state.status == 3 && state.reason == 20) fixtureOutput[base] = 2;
        else if (state.status == 4) fixtureOutput[base] = 3;
    }
}

void decode_node(uint index) {
    uint jobIndex = index / 512, local = index % 512;
    BrickJob job;
    if (!read_job(jobOffset, jobIndex, job)) { fixtureOutput[index] = 0x80000000u; return; }
    if (sampleCount > outputWords || jobIndex >= outputWords - sampleCount ||
        fixtureOutput[sampleCount + jobIndex] != 0) {
        fixtureOutput[index] = 0x80000000u; return;
    }
    uint3 p = uint3(local % 8, (local / 8) % 8, local / 64);
    uint width, height, depth;
    fixtureAtlas.GetDimensions(width, height, depth);
    uint3 extent = uint3(width, height, depth);
    if (any(extent < 8) || any(job.atlasBase > extent - 8)) {
        fixtureOutput[index] = 0x80000000u; return;
    }
    float value = fixtureAtlas.Load(int4(job.atlasBase + p, 0));
    fixtureOutput[index] = asuint(int(round(value * 32767.0f)));
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    uint index = firstLane + id.x;
    if (index >= laneCount) return;
    if (mode == 1) { decode_node(index); return; }
    if (mode == 2) { trace_geometry(index); return; }
    DdaRay ray;
    if (!read_ray(index, ray)) { write_result(index, cell_result(4, 30, 0, 0, 0, 0), 0, 0); return; }
    DdaState state = dda_begin_limited(ray, maxCells);
    uint cells = 0, visited = 0;
    [loop] while (state.status == DDA_ACTIVE) {
        BrickJob job;
        uint reason = cell_job(ray, state, job);
        if (reason != 0) {
            write_result(index, cell_result(reason >= 30 ? 4 : 3, reason, 0, 0,
                         double(state.t0), double(state.t1)), cells, visited); return;
        }
        DdaEndpoints endpoints = dda_endpoints(ray, state);
        if (endpoints.valid == 0) {
            write_result(index, cell_result(4, 31, 0, 0, double(state.t0), double(state.t1)), cells, visited); return;
        }
        uint3 local = uint3(state.cell[0], state.cell[1], state.cell[2]) % 7;
        int nodes[8];
        [unroll] for (uint corner = 0; corner < 8; ++corner) {
            uint3 q = local + uint3(corner & 1, (corner >> 1) & 1, (corner >> 2) & 1);
            nodes[corner] = int(round(fixtureAtlas.Load(int4(job.atlasBase + q, 0)) * 32767.0f));
        }
        ++cells;
        CellHit hit = cell_first_hit(nodes, endpoints.a_bits, endpoints.b_bits, ray.tau_power);
        visited += hit.visited;
        if (hit.status != 0) { write_result(index, dda_global_hit(state, hit), cells, visited); return; }
        state = dda_next(ray, state);
    }
    double lo = state.status == 0 ? 0 : double(state.t0);
    double hi = state.status == 0 ? 0 : double(state.t1);
    write_result(index, cell_result(state.status, state.reason, 0, 0, lo, hi), cells, visited);
}
