ByteAddressBuffer mask : register(t0);
RWByteAddressBuffer queue : register(u0);
cbuffer Frame : register(b0) { uint ray_count; };

// queue[0] — число занятых записей, queue[1] — ошибки, queue[2..] — исходные rayIndex.
[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID) {
    if (id.x >= ray_count) return;
    const uint flag = mask.Load(id.x * 4);
    if (flag == 1) return;
    if (flag != 0) {
        queue.InterlockedOr(4, 1);
        return;
    }
    uint slot;
    queue.InterlockedAdd(0, 1, slot);
    if (slot >= ray_count) {
        queue.InterlockedOr(4, 2);
        return;
    }
    queue.Store((slot + 2) * 4, id.x);
}
