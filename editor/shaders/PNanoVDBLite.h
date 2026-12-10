

struct acc_t
{
    uint64_t root;
    uint64_t upper;
    uint64_t lower;
    uint64_t leaf;
    uint64_t key;
    uint64_t path;
};

void acc_init(inout acc_t acc)
{
    uint64_t root_offset = buf[87u]; // grid/tree->node_offset_root
    acc.root = ((672 + root_offset) >> 3u);
    acc.upper = 0u;
    acc.lower = 0u;
    acc.leaf = 0u;
    acc.key = ~0llu;
    acc.path = ~0llu;
}

float3 grid_world_to_index(float3 ray_origin)
{
    return 10.f * ray_origin; // TODO
}
float3 grid_world_to_index_dir(float3 ray_dir)
{
    return ray_dir; // TODO
}

void acc_get_bbox(inout acc_t acc, inout int3 bbox_min, inout int3 bbox_max)
{
    uint64_t a = buf[acc.root + 0u];
    uint64_t b = buf[acc.root + 1u];
    uint64_t c = buf[acc.root + 2u];
    bbox_min.x = int(a);
    bbox_min.y = int(a >> 32u);
    bbox_min.z = int(b);
    bbox_max.x = int(b >> 32u);
    bbox_max.y = int(c);
    bbox_max.z = int(c >> 32u);
}

float read_float(uint64_t addr)
{
    uint64_t raw = buf[(addr >> 3u)];
    if ((addr & 4) != 0u) { raw = raw >> 32u;}
    return asfloat(uint(raw));
}

// table fot float/uint grids
static const uint off_table_size = 3u;
static const uint off_table_uint64[4] = {12u, 136u, 1032u, 9u};
static const uint off_mask_uint64[4] = {0u, 68u, 516u, 0u};
static const uint stride_root_tile = 4u;
static const uint off_table[5] = {96u, 1088u, 8256u, 84u, 28u};
static const uint stride_table[5] = {4u, 8u, 8u, 32u, 0};

static const uint path_n_shift[5] = {0u, 9u, 21u, 36u, 0u};
static const uint path_n_mask[5] = {0x1FF, 0xFFF, 0x7FFF, 0xFFFFFFu, 0u};

uint64_t coord_to_key(int3 ijk)
{
    uint64_t iu = uint(ijk.x) >> 12u;
    uint64_t ju = uint(ijk.y) >> 12u;
    uint64_t ku = uint(ijk.z) >> 12u;
    return (ku) | (ju << 21u) | (iu << 42u);
}
uint64_t coord_to_path(int3 ijk)
{
    return
        (uint64_t(ijk.x & 0x07) << 6) | (uint64_t(ijk.x & 0x78) << 14) | (uint64_t(ijk.x & 0xF80) << 24) |
        (uint64_t(ijk.y & 0x07) << 3) | (uint64_t(ijk.y & 0x78) << 10) | (uint64_t(ijk.y & 0xF80) << 19) |
        (uint64_t(ijk.z & 0x07) << 0) | (uint64_t(ijk.z & 0x78) <<  6) | (uint64_t(ijk.z & 0xF80) << 14);
}

uint64_t acc_get_value_address(inout acc_t acc, int3 ijk, inout uint level)
{
    uint64_t key = coord_to_key(ijk);
    uint64_t path = coord_to_path(ijk);

    // mark all nodes invalid until proven otherwise
    path |= (15llu << 60u);

    // FORCE RESET
    //acc_init(acc);

    // compute which parts of path are dirty
    uint dirty = 0;
    if (((path ^ acc.path) & 0x1FF) != 0u)
    {
        dirty |= 0x01u;
    }
    if ((((path ^ acc.path) >> 9) & 0xFFF) != 0u)
    {
        dirty |= 0x03u;
    }
    if ((((path ^ acc.path) >> 21) & 0x7FFF) != 0u)
    {
        dirty |= 0x07u;
    }
    if (key != acc.key)
    {
        dirty |= 0x0Fu;
    }

    // invalidate nodes for dirty parts of path
    if ((dirty & 0x08) != 0u) { acc.path |= (1llu << 62u); acc.upper = 0u; }
    if ((dirty & 0x04) != 0u) { acc.path |= (1llu << 61u); acc.lower = 0u;}
    if ((dirty & 0x02) != 0u) { acc.path |= (1llu << 60u); acc.leaf = 0u;}

    // for things not dirty, merge over path info from acc
    if ((dirty & 0x08) == 0u)
    {
        path = (acc.path & 0xCFFFFFF000000000llu) | (path & ~0xCFFFFFF000000000llu);
    }
    if ((dirty & 0x04) == 0u)
    {
        path = (acc.path & 0x2000000FFFE00000llu) | (path & ~0x2000000FFFE00000llu);
    }
    if ((dirty & 0x02) == 0u)
    {
        path = (acc.path & 0x10000000001FFE00llu) | (path & ~0x10000000001FFE00llu);
    }

    // now resolve dirty parts of path
    if ((dirty & 0x08) != 0u)
    {
        uint tile_count = uint(buf[acc.root + off_table_size]);
        uint n = 0u;
        for (; n < tile_count; n++)
        {
            uint64_t key_cmp = buf[acc.root + off_table_uint64[3] + n * stride_root_tile - 1u];
            if (key == key_cmp)
            {
                break;
            }
        }
        if (n < tile_count)
        {
            uint64_t child_offset = buf[acc.root + off_table_uint64[3] + n * stride_root_tile];
            acc.upper = child_offset != 0u ? acc.root + (child_offset >> 3u) : 0u;
            if (child_offset != 0u)
            {
                path &= ~(3llu << 62u); // clear invalid upper and root tile
            }
            else
            {
                path &= ~(1llu << 63u); // clear invalid root tile
            }
            path = (uint64_t(n) << 36) | (path & ~0xCFFFFFF000000000llu);
        }
    }
    if ((dirty & 0x04) != 0u && acc.upper != 0u)
    {
        uint n = uint(path >> 21) & 0x7FFF;
        uint64_t child_offset = buf[acc.upper + off_table_uint64[2] + n];
        uint64_t child_mask = buf[acc.upper + off_mask_uint64[2] + (n >> 6u)];
        bool is_child = ((1llu << (n & 63)) & child_mask) != 0u;
        acc.lower = (child_offset != 0u && is_child) ? acc.upper + (child_offset >> 3u) : 0u;
        if (child_offset != 0u && is_child)
        {
            path &= ~(1llu << 61u); // clear invalid lower
        }
    }
    if ((dirty & 0x02) != 0u && acc.lower != 0u)
    {
        uint n = uint(path >> 9) & 0xFFF;
        uint64_t child_offset = buf[acc.lower + off_table_uint64[1] + n];
        uint64_t child_mask = buf[acc.lower + off_mask_uint64[1] + (n >> 6u)];
        bool is_child = ((1llu << (n & 63)) & child_mask) != 0u;
        acc.leaf = (child_offset != 0u && is_child) ? acc.lower + (child_offset >> 3u) : 0u;
        if (child_offset != 0u && is_child)
        {
            path &= ~(1llu << 60u); // clear invalid leaf
        }
    }

    // commit final path/key, with resolve root tile index
    acc.path = path;
    acc.key = key;

    // resolve level and node_addr purely from path
    level = 4u;
    uint64_t node_addr = acc.root;
    if ((acc.path & (1llu << 63u)) == 0u) {level = 3u;}
    if ((acc.path & (1llu << 62u)) == 0u) {level = 2u; node_addr = acc.upper;}
    if ((acc.path & (1llu << 61u)) == 0u) {level = 1u; node_addr = acc.lower;}
    if ((acc.path & (1llu << 60u)) == 0u) {level = 0u; node_addr = acc.leaf;}

    // do actual table lookup
    uint n = uint(acc.path >> path_n_shift[level]) & path_n_mask[level];
    uint64_t val_addr = (node_addr << 3) + off_table[level] + n * stride_table[level];
    return val_addr;
}
