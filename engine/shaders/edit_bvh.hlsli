#ifndef SDF_EDIT_BVH_HLSLI
#define SDF_EDIT_BVH_HLSLI

struct EditQueryBox { float3 lo; float3 hi; };

EditQueryBox load_edit_box(ByteAddressBuffer data, uint offset) {
    EditQueryBox box;
    box.lo = asfloat(data.Load3(offset));
    box.hi = asfloat(data.Load3(offset + 12));
    return box;
}

bool edit_boxes_overlap(EditQueryBox a, EditQueryBox b) {
    return all(a.lo <= b.hi) && all(b.lo <= a.hi);
}

// CPU ограничивает SAH двумя bit_width(N), ниже делит пополам.
// Для 31-битного числа правок хватает 96 отложенных узлов при обходе в глубину.
struct EditBVHCursor {
    uint pending[96];
    uint depth, nextIndex, remaining, visited, status;
};

void edit_bvh_begin(out EditBVHCursor cursor, uint nodeCount) {
    cursor = (EditBVHCursor)0;
    cursor.depth = (nodeCount > 0) ? 1 : 0;
}

// Номера исходного стека выдаются в пространственном порядке обхода.
// Потребитель восстанавливает порядок CSG при сборке программы кирпича.
bool edit_bvh_next(ByteAddressBuffer data, uint nodeCount, uint editCount, uint indicesOffset,
                   uint boundsOffset, EditQueryBox query, inout EditBVHCursor cursor, out uint edit) {
    edit = 0;
    [loop] while (cursor.remaining != 0 || cursor.depth != 0) {
        if (cursor.remaining != 0) {
            uint id = data.Load(indicesOffset + 4 * cursor.nextIndex++);
            --cursor.remaining;
            if (id >= editCount) { cursor.status = 1; break; }
            if (edit_boxes_overlap(query, load_edit_box(data, boundsOffset + 24 * id))) {
                edit = id;
                return true;
            }
            continue;
        }
        uint node = cursor.pending[--cursor.depth];
        if (node >= nodeCount || ++cursor.visited > nodeCount) { cursor.status = 2; break; }
        uint offset = 32 * node;
        if (!edit_boxes_overlap(query, load_edit_box(data, offset))) continue;
        uint2 link = data.Load2(offset + 24);
        uint first = link.x & 0x7fffffffu;
        if ((link.x & 0x80000000u) != 0) {
            if (link.y == 0 || link.y > 8 || first > editCount || link.y > editCount - first) {
                cursor.status = 3;
                break;
            }
            cursor.nextIndex = first;
            cursor.remaining = link.y;
        } else {
            if (first + 1 >= nodeCount || cursor.depth + 2 > 96) { cursor.status = 4; break; }
            cursor.pending[cursor.depth++] = first + 1;
            cursor.pending[cursor.depth++] = first;
        }
    }
    return false;
}
#endif
