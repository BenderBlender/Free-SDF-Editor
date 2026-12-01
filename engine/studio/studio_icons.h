#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace sdf_studio {

constexpr uint32_t kIconAtlasSize = 1024u;
constexpr uint32_t kIconCellSize = 64u;
constexpr uint32_t kIconGridCols = 16u;
constexpr uint32_t kIconMipLevels = 4u; // 1024, 512, 256, 128

enum class StudioIconId : uint16_t {
    // Row 0: File / History / Transform Tools
    NewDoc = 0,
    OpenDoc = 1,
    SaveDoc = 2,
    ExportObj = 3,
    Undo = 4,
    Redo = 5,
    GizmoComposite = 6,
    GizmoMove = 7,
    GizmoRotate = 8,
    GizmoScale = 9,
    Brush = 10,
    SprayPaint = 11,
    CopyAttr = 12,
    PasteAttr = 13,
    ResetAttr = 14,
    SpaceToggle = 15,

    // Row 1: Core Primitives
    PrimBox = 16,
    PrimRoundBox = 17,
    PrimSphere = 18,
    PrimCylinder = 19,
    PrimTorus = 20,
    PrimCapsule = 21,
    PrimCone = 22,
    PrimTriangle = 23,
    PrimPolygon = 24,
    PrimHexPrism = 25,
    PrimRhombus = 26,
    PrimBPoly = 27,
    PrimTube = 28,
    PrimPipe = 29,
    PrimLink = 30,
    PrimCoin = 31,

    // Row 2: Secondary Primitives & View Modes
    PrimPill = 32,
    PrimBicapsule = 33,
    PrimRoundCone = 34,
    PrimSubBox = 35,
    PrimTunnelCut = 36,
    PrimArray = 37,
    ViewModelClay = 38,
    ViewRender = 39,
    ViewNormals = 40,
    ViewBricks = 41,

    // Row 3: CSG Operations, Profiles, Blend, Symmetry, Shell, Hole
    CsgUnion = 48,
    CsgSubtract = 49,
    CsgIntersect = 50,
    CsgInset = 51,
    ProfileExtrude = 52,
    ProfileRevolve = 53,
    ProfileTorus = 54,
    BlendNone = 55,
    BlendSmooth = 56,
    BlendChamfer = 57,
    BlendInverted = 58,
    MirrorX = 59,
    MirrorY = 60,
    MirrorZ = 61,
    ShellHollow = 62,
    HoleBore = 63,

    // Row 4: Outliner & Camera & Viewport Controls
    EyeOpen = 64,
    EyeClosed = 65,
    LockClosed = 66,
    MoveUp = 67,
    MoveDown = 68,
    Duplicate = 69,
    DeleteTrash = 70,
    CamPersp = 71,
    CamOrtho = 72,
    CamFree = 73,
    CamFocus = 74,
    CamReorient = 75,
    ToggleGrid = 76,
    ToggleAO = 77,
    DropFloor = 78,
    ToggleShadows = 79,
    SurfaceSnap = 80,
    CsgReplace = 81,
    Eyedropper = 82,

    // Row 5: Wave 3 & 4 Contour2D Primitives & Viewport Tools
    PrimChr = 83,
    PrimSvg = 84,
    PrimCircle = 85,
    Ruler3D = 86,
    WireframeMode = 87,
    BrowserDocs = 88,
    KitbashLib = 89,
    PrimGear = 90,
};

struct IconAtlasData {
    uint32_t width = kIconAtlasSize;
    uint32_t height = kIconAtlasSize;
    std::array<std::vector<uint8_t>, kIconMipLevels> mips;
};

struct IconUvRect {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
};

IconAtlasData generate_studio_icon_atlas();
IconUvRect icon_uv_rect(StudioIconId id) noexcept;

} // namespace sdf_studio
