#!/usr/bin/env python
"""Syntax-check every decomp .c file with psp-gcc and report what blocks a PSP build.

Mirrors src/ and include/ into build/census with the three mechanical shims from
docs/port/host_build_census.md (no __int128, no mode(TI), asm function bodies dropped),
so the decomp checkout itself is never edited.

  python tools/psp_census.py            # syntax only, writes build/census/report.txt
  python tools/psp_census.py --compile  # real -O2 objects, plus repair passes for per-TU prototype conflicts
"""
import os, re, shutil, subprocess, sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from psp_make_data import K
from psp_vu0 import translate as translate_vu0

ROOT = Path(__file__).resolve().parent.parent
DECOMP = ROOT / "ext" / "Persona4-Decompilation"
OUT = ROOT / "build" / "census"
OBJ = ROOT / "build" / "obj"
GCC = Path(os.environ["PSPDEV"]) / "bin" / "psp-gcc.exe"

ASM_FN = re.compile(r"^[ \t]*(?:static[ \t]+)?asm[ \t]+([^;{()\n]+\([^)]*\))\s*\{", re.M)
MODE_TI = re.compile(r"__attribute__\s*\(\(\s*(?:__)?mode(?:__)?\s*\(\s*(?:__)?TI(?:__)?\s*\)\s*\)\)")
ERROR = re.compile(r"^(.+?):(\d+):(?:\d+: )?(?:fatal )?[Ee]rror: (.*)$", re.M)
MODE_TI_TYPEDEF = re.compile(r"typedef\s+[\w ]+?\s+(\w+)\s*__attribute__\s*\(\(\s*(?:__)?mode(?:__)?\s*\(\s*(?:__)?TI(?:__)?\s*\)\s*\)\)\s*;")
INT128 = re.compile(r"(?:(?:un)?signed\s+)?__int128(?:_t)?\b")
SECTION_ATTR = re.compile(r"\s*__attribute__\s*\(\(\s*section\s*\(\s*\"\.sdata\"\s*\)\s*\)\)")
# Local prototypes that fight each other inside one function: the header's or an implicit call stands in.
# ponytail: no s64 or float argument may depend on one of these; check each when its caller is first run.
DROP_LOCAL = {
    "src/Battle/btlAICommand.c": ["btlAICommandSetActionCode"],
    "src/Battle/btlCamera_inferred_001c0e40.c": ["btlUnitGetSphereWorldCenter"],
    "src/Battle/btlEffect_inferred_001e8d80.c": ["scrGetParamInt", "scrSetReturnInt"],
    "src/Battle/btlTarget_inferred_001f1030.c": ["btlConditionMessageId"],
    "src/promoted/code1_003c.c": ["func_003e1220", "func_003cb820"],
    "src/promoted/code1_003d.c": ["func_003df590"],
    "src/rw/skyblit.c": ["func_003ec330"],
}
FIXES = {
    # b584 memory audit: chkmemAllocSiteTag(file, line) is retail's empty debug hook before a game allocation; keep
    # the tag so main.c's memstat books the block to its source file and line instead of chkmemAllocate.
    "src/Kernel/sdkChkmem.c": [
        ("void chkmemAllocSiteTag(const void *file, s32 line) {}",
         "const void *p4_ms_tag_file; s32 p4_ms_tag_line;\nvoid chkmemAllocSiteTag(const void *file, s32 line) { p4_ms_tag_file = file; p4_ms_tag_line = line; }\n"
         "/* b585: an untagged allocation (RenderWare's RwMalloc calls) is booked to the caller of chkmem*: line -1 */\n"
         "#define P4MSRA (p4_ms_tag_file ? 0 : (p4_ms_tag_file = __builtin_return_address(0), p4_ms_tag_line = -1))"),
        ("    block = (ChkMemEntry *)malloc(allocationAddressOrSize);", "    P4MSRA;\n    block = (ChkMemEntry *)malloc(allocationAddressOrSize);"),
        ("    block = (ChkMemEntry *)malloc(allocationSize);", "    P4MSRA;\n    block = (ChkMemEntry *)malloc(allocationSize);"),
        ("        block = (s32)malloc(allocationSize);", "        P4MSRA;\n        block = (s32)malloc(allocationSize);"),
        ("        newBlock = (s32)malloc(newAllocationSize);", "        P4MSRA;\n        newBlock = (s32)malloc(newAllocationSize);"),
        ("    block = (s32)malloc(allocationAddressOrSize);", "    P4MSRA;\n    block = (s32)malloc(allocationAddressOrSize);"),
    ],
    # Velvet Room after a fusion (from persona4-portable 29b0fcf): the return reloads field 8/3 room 1 but, unlike
    # the normal entry (y_fclCombine.c, US 0x310f20), never restarts anim 13, so Margaret stood instead of sitting.
    "src/unplaced/unplaced_inferred_0033d310.c": [
        ('#include "fcl_combine_internal.h"',
         '#include "fcl_combine_internal.h"\n#include "scene_resource_internal.h"\n'
         '#include "model_motion_internal.h"\nextern u8 *MT_Scene_GetResListHead(s32);'),
        ("         view = kwlnGetCamera();",
         "         ResrcHeader *actor;\n"
         "         for (actor = (ResrcHeader *)MT_Scene_GetResListHead(3);\n"
         "              actor; actor = (ResrcHeader *)actor->next) {\n"
         "             if ((actor->resTypeId & 0x3ff) == 0x38)\n"
         "                 mdlDispatchAnimIfPresent(((SceneCharacterUpdate *)actor)->model, 0, 13, 0, 1);\n"
         "         }\n"
         "         view = kwlnGetCamera();"),
    ],
    # Retail reads this word with lwr/lwl (0x0019cf54): offset 0x4e is not 4-aligned. A plain lw raised an address
    # error on the PSP when the first battle's units refreshed their placement.
    "src/Battle/btlUnit_inferred_0019c0d0.c": [
        ("*(u32 *)&((BtlUnit *)entry)->unk_4e);",
         "({ u32 tag_; __builtin_memcpy(&tag_, ((BtlUnit *)entry)->unk_4e, 4); tag_; }));"),
    ],
    # C equivalents of PCSX2's SLUS-21782 widescreen patch (pavachan / nemesis2000).
    "src/Event/Fcl/fclBankManager_inferred_00103510.c": [
        ("((FclBankScale *)((u8 *)D_00796728 + offset))->bits = 0x3f800000;",
         "((FclBankScale *)((u8 *)D_00796728 + offset))->bits = 0x3f400000;"),
    ],
    "src/Scene/mt_sceneFunc.c": [
        ("K_View_SetFov(scene, *(f32 *)&((SceneCameraUpdate *)resource)->fov);",
         "K_View_SetFov(scene, *(f32 *)&((SceneCameraUpdate *)resource)->fov / 1.2578125f);"),
    ],
    "src/frFontRaster.c": [
        ("void frFontRasterUploadGlyph(int entryAddress, u8 *bitmap, int palette)\n{", "__attribute__((noipa)) void frFontRasterUploadGlyph(int entryAddress, u8 *bitmap, int palette)\n{"),
        ('    s32 blueShifted;\n', '    s32 blueShifted;\n    extern int p4_font_skip, p4_font_skip_prepare(void);\n    int p4_font_skip_ = p4_font_skip && p4_font_skip_prepare();\n'),
        ('    originX = (f32)x / 16.0f;', '    if (p4_font_skip_) goto p4_font_cache_;\n    originX = (f32)x / 16.0f;'),
        ('    if (MEMBER(u8 *, glyph, FrFontGlyphData, raster) == NULL) {', 'p4_font_cache_:\n    if (MEMBER(u8 *, glyph, FrFontGlyphData, raster) == NULL) {'),
        ('    ((FrFontRasterEntry *)raster)->flags |= 1;\n    if (opacity == 0)', '    ((FrFontRasterEntry *)raster)->flags |= 1;\n    if (p4_font_skip_) {\n        if ((rgba & 0xFF) == 0) return 0;\n        goto p4_font_bind_;\n    }\n    if (opacity == 0)'),
        ('    D_00887300[0](1, ((FrFontRasterEntry *)raster)->texture);', 'p4_font_bind_:\n    D_00887300[0](1, ((FrFontRasterEntry *)raster)->texture);'),
        ('    D_00887310[0](4, vertices, 4);', '    if (!p4_font_skip_) D_00887310[0](4, vertices, 4);'),
        ("originX = (f32)x / 16.0f;", "originX = (f32)x / 21.0f;"),
        ("extentX = (f32)(u32)width;", "extentX = (f32)((width * 12) >> 4);"),
    ],
    "src/nmCmdList_inferred_00353b50.c": [
        ("width = 256.0f * ((DatScreenWipe *)wipe)->scaleX.f;", "width = 192.0f * ((DatScreenWipe *)wipe)->scaleX.f;"),
    ],
    "src/unplaced/unplaced_inferred_00222210.c": [
        ("256.0f * scale[0],  512.0f * scale[1]", "192.0f * scale[0],  512.0f * scale[1]"),
    ],
    # The CRI splash: a 640x448 active picture in a 1024x512 atlas, drawn 4:3 and centred (persona4-portable, home25).
    # Issue #55: title screen state crossfade samples RpSkyGetDisplayBufferRaster() with PS2 1024x512 UVs
    # (0.625 x 0.875) and without p4_display_front(1), causing a zoomed-in ghost of the new frame instead of
    # fading out the previous frame. Sample the front buffer with full 0..1 UVs (NULL -> defaultUv).
    "src/promoted/code1_0012.c": [
        ("        sflDataDrawTexturedQuad(0, 0, 0.0f, 0x400, 0x200, 0xFFFFFF, 0xFF, 1, 0, 0, 0, fullImage, 0);",
         "        { extern void p4_draw_cri_logo(s32 texture); p4_draw_cri_logo(fullImage); }"),
        ("        sflDataDrawTexturedQuad(0, 0, 0.0f, 0x280, 0x1C0, 0xFFFFFF, fadeAlpha,\n"
         "                      1, 0, 0, NULL, RpSkyGetDisplayBufferRaster(), fadeUv.pairs);",
         "        { extern void p4_display_front(int); p4_display_front(1);\n"
         "        sflDataDrawTexturedQuad(0, 0, 0.0f, 0x280, 0x1C0, 0xFFFFFF, fadeAlpha,\n"
         "                      1, 0, 0, NULL, RpSkyGetDisplayBufferRaster(), NULL);\n"
         "        p4_display_front(0); }"),
    ],
    # The fusion list's 16x16 indicators keep their 4:3 shape around the original column centres (home25).
    "src/Event/y_fclCmbBall.c": [
        ("    position.x += packetIndex * 19;",
         "    const f32 halfWidth = 8.0f * (4.0f * 272.0f / (3.0f * 480.0f)); position.x += packetIndex * 19;"),
        ("->x = position.x;", "->x = position.x + 8.0f - halfWidth;"),
        ("->x = 16.0f + position.x;", "->x = position.x + 8.0f + halfWidth;"),
    ],
    # Retail sign-extends the room's low halfword; on an s32 roomId the 48-bit shift is undefined
    # (secondary room fix from MeMeNT0xMoRii's fork; the primary compare has the same shape).
    # The digit fade reads RGBA at sprite + 0x75. GCC ignores packed on the typedef name, leaving an unaligned lw
    # that raises an address error on the PSP when a fusion's Persona rows retract (fix from MeMeNT0xMoRii's fork,
    # P4-057: PSP Go crash after the second Persona; PPSSPP tolerates the load).
    "src/nmCmdList_inferred_002ba080.c": [
        ("    typedef struct {\n        u32 word;\n    } DigitStoredWord __attribute__((packed));",
         "    typedef struct __attribute__((packed, may_alias)) {\n"
         "        u32 word;\n"
         "    } DigitStoredWord;\n"
         "    _Static_assert(_Alignof(DigitStoredWord) == 1, \"digit color must be byte-aligned\");"),
    ],
    # Social Stats (P4-052, MeMeNT0xMoRii's fork): radarDrawSegment's last argument is a full register.
    "src/Kernel/h_malloc_inferred_001400f0.c": [
        ("extern void radarDrawSegment(s64 work, s64 value, s32 context, f32 depth, u8 option);",
         "extern void radarDrawSegment(s64 work, s64 value, s32 context, f32 depth, s32 option);"),
    ],
    "src/Kernel/h_malloc_inferred_001441e0.c": [
        ("->primaryRoom != ((s64)(roomId << 0x30) >> 0x30)", "->primaryRoom != (s16)roomId"),
        ("->secondaryRoom != ((s64)(roomId << 0x30) >> 0x30)", "->secondaryRoom != (s16)roomId"),
    ],
    # Issue #72: unsquish the entire top-right Date/Time/Weather corner HUD uniformly around the right edge (640),
    # removing the old time-of-day-only signedScaleX=0xBF6 hack that shifted the time text left of the date pill.
    "src/datCalendar_inferred_001228c0.c": [
        ("void calendarDrawBackdrop(void *unusedNode, void *work)\n{", f'#include "{(ROOT / "port/calendar_skip.h").as_posix()}"\nvoid calendarDrawBackdrop(void *unusedNode, void *work)\n{{\n    extern int p4_calendar_skip, p4_calendar_skip_prepare(void);\n    extern void p4_ui_aspect_right(int);\n    int p4skip;\n    unsigned p4initial;'),
        ("    calendar = (CalendarState *)work;", "    p4skip = p4_calendar_skip && p4_calendar_skip_prepare();\n    calendar = (CalendarState *)work;\n    p4initial = calendar->field_0C;\n    if (!p4skip) p4_ui_aspect_right(1);"),
        ("        startFrame = calendar->records[1].field_28;", "        if (p4skip) goto p4_calendar_end_;\n        startFrame = calendar->records[1].field_28;"),
        ("    if ((calendar->field_0C & 2) != 0)", "    if (!p4skip && (calendar->field_0C & 2) != 0)"),
        ("    if ((calendar->field_0C & 4) != 0)", "    if (!p4skip && (calendar->field_0C & 4) != 0)"),
        ("    states[0](rwRENDERSTATEFOGENABLE, (void *)savedFog);", "p4_calendar_end_:\n    p4_ui_aspect_right(0);\n    if (p4skip) p4_calendar_restore_state(calendar, p4initial);\n    states[0](rwRENDERSTATEFOGENABLE, (void *)savedFog);"),
    ],
    # The Forecast's portrait keeps its 4:3 shape on 480x272, right-edge crop and slide kept (persona4-portable fork, b651).
    "src/unplaced/unplaced_inferred_0033e1e0.c": [
        ("    sdkSpriteDrawQueued(x, y, 104.0f, color, 0xFF, 1, ((FclBustupWork *)work)->sprite.pointer,\n"
         "                  1, 0, 0, 0.0f, 1.0f, 1.0f, D_007955C0);",
         "    const f32 fitX = (4.0f * 272.0f) / (3.0f * 480.0f);\n"
         "    x = 640.0f + (x - 640.0f) * fitX;\n"
         "    sdkSpriteDrawQueued(x, y, 104.0f, color, 0xFF, 1, ((FclBustupWork *)work)->sprite.pointer,\n"
         "                  1, 0, 0, 0.0f, fitX, 1.0f, D_007955C0);"),
    ],
    # Iris scene transition (issue #37): 1066/1000 corrected 640x448 for 4:3; on PSP 480x272 (square pixels) a true
    # circle needs (272/448) / (480/640) = 17/21.
    "src/unplaced/unplaced_inferred_00121af0.c": [
        ("((scale * sine * 1066.0f) / 1000.0f)", "((scale * sine * (272.0f * 640.0f)) / (448.0f * 480.0f))"),
        ("((sine * 600.0f * 1066.0f) / 1000.0f)", "((sine * 600.0f * (272.0f * 640.0f)) / (448.0f * 480.0f))"),
    ],
    # Social Link cutscenes (issue #40): keep tarot cards at their 4:3 aspect ratio across all 3D/Z rotations,
    # and centre lines using the widescreen glyph advance (16/21 of the 4:3 width returned by frFontNodeWidth).
    "src/cmmRankUp.c": [
        ("extern s32 sflDataDrawTexturedQuad(s32 x, s32 y, f32 z, s32 width, s32 height, s32 rgb,\n"
         "                          s32 alpha, s32 mode, s16 centerX, s16 centerY,\n"
         "                          struct RwMatrixTag *matrix, s32 texture, f32 (*uv)[2]);",
         "extern s32 sflDataDrawTexturedQuad(s32 x, s32 y, f32 z, s32 width, s32 height, s32 rgb,\n"
         "                          s32 alpha, s32 mode, s16 centerX, s16 centerY,\n"
         "                          struct RwMatrixTag *matrix, s32 texture, f32 (*uv)[2]);\n"
         "static s32 p4_cmm_draw_quad(s32 x, s32 y, f32 z, s32 width, s32 height, s32 rgb,\n"
         "                            s32 alpha, s32 mode, s16 centerX, s16 centerY,\n"
         "                            struct RwMatrixTag *matrix, s32 texture, f32 (*uv)[2]) {\n"
         "    const f32 fitX = (4.0f * 272.0f) / (3.0f * 480.0f);\n"
         "    struct RwMatrixTag scaled;\n"
         "    if (matrix != NULL) {\n"
         "        scaled = *matrix;\n"
         "        scaled.right.x *= fitX;\n"
         "        scaled.up.x *= fitX;\n"
         "        scaled.at.x *= fitX;\n"
         "        scaled.pos.x *= fitX;\n"
         "        matrix = &scaled;\n"
         "    }\n"
         "    return sflDataDrawTexturedQuad(x, y, z, width, height, rgb, alpha, mode,\n"
         "                                   centerX, centerY, matrix, texture, uv);\n"
         "}\n"
         "#define sflDataDrawTexturedQuad p4_cmm_draw_quad"),
        ("(s32)((0.0f + state.x) - (f32)width * center)",
         "(s32)((0.0f + state.x) - (f32)width * center * ((4.0f * 272.0f) / (3.0f * 480.0f)))"),
        ("(s32)((0.0f + state.x) - (f32)state.width * center)",
         "(s32)((0.0f + state.x) - (f32)state.width * center * ((4.0f * 272.0f) / (3.0f * 480.0f)))"),
        ("frFontMoveListToFloat(line, x - ((f32)width / 2.0f), y);",
         "frFontMoveListToFloat(line, x - ((f32)width * (8.0f / 21.0f)), y);"),
    ],
    "src/shdPersona.c": [
        ("middleX = 256.0f + x;", "middleX = 192.0f + x;"),
        ("rightX = 256.0f + middleX;", "rightX = 192.0f + middleX;"),
        ("MEMBER(f32, work, ShdPersonaModelWork, current.x), ((ShdPersonaModelWork *)work)->current.y,",
         "MEMBER(f32, work, ShdPersonaModelWork, current.x) / 0.5078125f, ((ShdPersonaModelWork *)work)->current.y,"),
        # Issues #53, #60: keep the Persona drop shadow and level-up/reveal flash aligned with the 384-wide widescreen portrait.
        ("shdDrawColourQuad(0.0f, packed, sx, sy, sx, sy, 512.0f, 512.0f, shdPersonaDispCtlGetLoadedValue(model), 0, 1);",
         "shdDrawColourQuad(0.0f, packed, sx / 0.5078125f, sy, sx / 0.5078125f, sy, 384.0f, 512.0f, shdPersonaDispCtlGetLoadedValue(model), 0, 1);"),
        ("MEMBER(f32, work, ShdPersonaModelWork, committed.x) + ((ShdPersonaModelWork *)work)->offset.x,\n"
         "                      MEMBER(f32, work, ShdPersonaModelWork, committed.y) + ((ShdPersonaModelWork *)work)->offset.y,\n"
         "                      ((ShdPersonaModelWork *)work)->current.x, ((ShdPersonaModelWork *)work)->current.y,\n"
         "                      512.0f, 512.0f, ((ShdPersonaModelWork *)work)->loaded, 1, 0);",
         "MEMBER(f32, work, ShdPersonaModelWork, committed.x) / 0.5078125f + ((ShdPersonaModelWork *)work)->offset.x * 0.75f,\n"
         "                      MEMBER(f32, work, ShdPersonaModelWork, committed.y) + ((ShdPersonaModelWork *)work)->offset.y,\n"
         "                      ((ShdPersonaModelWork *)work)->current.x / 0.5078125f, ((ShdPersonaModelWork *)work)->current.y,\n"
         "                      384.0f, 512.0f, ((ShdPersonaModelWork *)work)->loaded, 1, 0);"),
        # The reveal's phase and scroll values were read unset before their flag / frame thresholds (persona4-portable fork, b651).
        ("    f32 f25;\n    f32 f24;\n    f32 f23;\n    f32 f22;\n"
         "    /* Retail leaves f21 unwritten when frame < 7 and f20 unwritten when frame < 9. */\n"
         "    f32 f21;\n    f32 f20;",
         "    /* The reveal begins with panels off-screen and no horizontal scroll. */\n"
         "    f32 f25 = 1.0f;\n    f32 f24 = 1.0f;\n    f32 f23 = 1.0f;\n    f32 f22 = 1.0f;\n"
         "    f32 f21 = 0.0f;\n    f32 f20 = 0.0f;"),
    ],
    "src/Camp/cmpPersona.c": [
        # Issue #60: align the Persona select highlight pulse with the 384-wide widescreen portrait.
        ("shdDrawColourQuad(0.0f, pulseColor, position.x, position.y, position.x, position.y, 512.0f, 512.0f,",
         "shdDrawColourQuad(0.0f, pulseColor, position.x / 0.5078125f, position.y, position.x / 0.5078125f, position.y, 384.0f, 512.0f,"),
    ],
    "src/Kosaka/Field/k_fldFrame_inferred_0016b8a0.c": [
        # At a path endpoint both selected keys can be the same; keep that key's rotation.
        ("interpolationFraction = (seededTime - lowTime) / span;", "interpolationFraction = span == 0.0f ? 0.0f : (seededTime - lowTime) / span;"),
    ],
    # Battle effects share the retail battle state; a private zero pointer becomes a GCC null trap.
    "src/Battle/btlEPL.c": [("static u8 *D_0072449C;", "extern u8 *D_0072449C;")],
    # Issue #63: unprototyped externs let callers pass s64/u64 locals in aligned EABI32 register pairs, shifting
    # later arguments (in btlEffectScriptPick{Hansya,Kyusyu,Mukou,Taisei}Unit and btlEffect_inferred_001e6d20.c,
    # s64 flags took a2:a3 so selectionFlags 0x2E landed in t1 and jalr jumped to 0x2C, bus error on fetch).
    "src/Battle/btlEffect.c": [
        ("extern s32 btlAICommandSelectCandidates();",
         "extern s32 btlAICommandSelectCandidates(void *, s32, s32, s32, s32, void *);"),
        ("extern s32 btlAICommandCollectSkillCandidates();",
         "extern s32 btlAICommandCollectSkillCandidates(u8 *, u8 *, s32, s32);"),
        ("extern s32 btlAICommandCollectCommandsOfType();",
         "extern s32 btlAICommandCollectCommandsOfType(u8 *, u8 *, s16, s32);"),
    ],
    "src/Battle/btlEffect_inferred_001e6d20.c": [
        ("extern s32 btlAICommandSelectCandidates();",
         "extern s32 btlAICommandSelectCandidates(void *, s32, s32, s32, s32, void *);"),
    ],
    "src/Battle/btlEffect_inferred_001e7400.c": [
        ("extern s32 btlAICommandSelectCandidates();",
         "extern s32 btlAICommandSelectCandidates(void *, s32, s32, s32, s32, void *);"),
    ],
    "src/Battle/btlEffect_inferred_001e8d80.c": [
        ("extern s32 btlAICommandSelectCandidates();",
         "extern s32 btlAICommandSelectCandidates(void *, s32, s32, s32, s32, void *);"),
        ("extern s32 btlAICommandCollectSkillCandidates();",
         "extern s32 btlAICommandCollectSkillCandidates(u8 *, u8 *, s32, s32);"),
    ],
    # cmmArcanaCandidateAt reads the runtime-loaded persona table (gp - 0x4C2C); a private static pointer becomes a GCC null deref (issue #43).
    "src/cmmMisc.c": [("static u8 *iGpffffb3d4;", "extern u8 *iGpffffb3d4;")],
    # Fishing effects (issue #34): pos was declared s64 (8 bytes), so writing value[2] (Z = -1068.0) at +8 overlapped
    # resourceSize at 8(sp); H_Cdvd_LookupRequest overwrote Z with the EPL file size (~0.0f), placing all TURI_*.EPL
    # fishing bobber/bubble/ripple effects 1000+ units off-screen.
    "src/cmmScript.c": [
        ("    s64 pos;\n    f32 originZ;", "    CmmFishingOrigin pos;\n    f32 originZ;"),
        ("    pos = posXY;\n    originZ = posZ;\n    ((CmmFishingPosition *)&pos)->value[2] = originZ;",
         "    pos.alignment = posXY;\n    originZ = posZ;\n    pos.value.value[2] = originZ;"),
    ],
    # Mini-map clip masks (issue #41): the 4 invisible (alpha = 0) Z-writing overlays around the minimap square
    # rely on ATE=0 (on PS2 RwRenderStateSet resets TEST_1, whereas our sky_state[3] stayed at 0x717FB FB_ONLY,
    # causing gs_alpha_fb_only to drop Z writes for alpha=0 so corridor tiles poked outside the minimap frame).
    "src/Yajima/y_smap.c": [
        ("    ((void (**)(s32, s32))fp)[0](1, 0);\n}",
         "    ((void (**)(s32, s32))fp)[0](1, 0);\n"
         "    RpSkyRenderStateSet(2, 0x44);\n"
         "    RpSkyRenderStateSet(3, 0x50000);\n}"),
    ],
    # sdkDbprt init must set the shared gp slots that sdkDbprt_inferred_* and fclBankManager read, not private copies.
    "src/sdkDbprt.c": [
        ("static s32 *iGpffffb9e8;", "extern s32 *iGpffffb9e8;"),
        ("static void *iGpffffb9e0;", "extern void *iGpffffb9e0;"),
    ],
    # Field unit pass reads the flag k_viewer sets; a private static folds the check to always-true.
    "src/Kosaka/Field/k_fldUnit.c": [("static s32 D_00764350;", "extern s32 D_00764350;")],
    # Text placed by its measured width: glyphs advance 16/21 of frFontNodeWidth on the PSP (src/frFont.c fix), so
    # centring, right alignment and run chaining use the drawn width (same fix as cmmRankUp, issue #40).
    "src/evtScript.c": [("frFontMoveListToFloat(p, x - (f32)sum / 2.0f, y);",
                         "frFontMoveListToFloat(p, x - (f32)sum * (8.0f / 21.0f), y);")],
    "src/shdWindow.c": [("x - (f32)runWidth / 2.0f,", "x - (f32)runWidth * (8.0f / 21.0f),")],
    "src/unplaced/unplaced_inferred_00210c70.c": [
        ("(0xD1 - textWidth / 2) << 4", "(0xD1 - textWidth * 8 / 21) << 4"),
        ("(0x130 - textWidth / 2) << 4", "(0x130 - textWidth * 8 / 21) << 4"),
    ],
    # Issue #75: centre the Help pop-up text block horizontally on the 16:9 banner using the PSP drawn width (16/21).
    "src/itfMsgProcedure_Window.c": [
        ("(progress * 443.0f - 4.0f) - (float)textWidth",
         "(progress * 443.0f - 4.0f) - (float)textWidth * (16.0f / 21.0f)"),
        ("            frFontMoveListToFloat(textList, 57.0f, 169.0f);",
         "            {\n"
         "                u8 *p4_head = (u8 *)textList;\n"
         "                u8 *p4_n;\n"
         "                f32 p4_min = 1e9f, p4_max = -1e9f, p4_x = 57.0f;\n"
         "                while (*(u32 *)(p4_head + 0x24) != 0)\n"
         "                    p4_head = (u8 *)(*(u32 *)(p4_head + 0x24));\n"
         "                for (p4_n = p4_head; p4_n != (u8 *)0; p4_n = (u8 *)(*(u32 *)(p4_n + 0x28))) {\n"
         "                    s32 p4_w = frFontNodeWidth((void *)p4_n);\n"
         "                    if (p4_w > 0) {\n"
         "                        f32 p4_l = (f32)(*(s32 *)(p4_n + 0x04)) / 16.0f;\n"
         "                        f32 p4_r = p4_l + (f32)p4_w * (16.0f / 21.0f);\n"
         "                        if (p4_l < p4_min) p4_min = p4_l;\n"
         "                        if (p4_r > p4_max) p4_max = p4_r;\n"
         "                    }\n"
         "                }\n"
         "                if (p4_max > p4_min) {\n"
         "                    p4_x = 320.0f - (p4_max - p4_min) * 0.5f + ((f32)(*(s32 *)(p4_head + 0x04)) / 16.0f - p4_min);\n"
         "                    if (p4_x < 57.0f) p4_x = 57.0f;\n"
         "                }\n"
         "                frFontMoveListToFloat(textList, p4_x, 169.0f);\n"
         "            }"),
    ],
    "src/Main/OpEd/ed_scroll.c": [("width += (f32)frFontNodeWidth(handle);",
                                   "width += (f32)frFontNodeWidth(handle) * (16.0f / 21.0f);")],
    # No prototype is in scope at these calls, so an s64 argument takes a register pair on PSP (one register on the
    # EE) and the callee reads the wrong register. Issue #83: message point grants (job shifts) added 0 points.
    "src/itfMesManager.c": [("x + (f32)frFontNodeWidth(r)", "x + (f32)frFontNodeWidth(r) * (16.0f / 21.0f)"),
                            ("frFontSetNodeId(tmp, (s64)(s16)nodeId);", "frFontSetNodeId(tmp, (s16)nodeId);")],
    "src/frFont_inferred_00270100.c": [("    cmmCommunityAddPoints(first & 0xFFFF, second & 0xFFFF, -1);",
                                        "    cmmCommunityAddPoints((s32)(first & 0xFFFF), (s32)(second & 0xFFFF), -1);")],
    # frFontExLayoutText / frFontExCreateText centre (flag 8) and right-align (flag 2) every frFontEx caller (menus,
    # shop, config, battle analyze): offset by the drawn width. The returned width stays the measured one.
    "src/frFontEx.c": [
        ("x -= (f32)(width >> 1);", "x -= (f32)width * (8.0f / 21.0f);"),
        ("            x -= (f32)width;", "            x -= (f32)width * (16.0f / 21.0f);"),
    ],
    "src/promoted/code1_0042.c": [
        ("func_00421820(D_0070C684[0]);", "((void (*)())func_00421820)(D_0070C684[0]);"),
        ("u32 segment = 0x00710000;", f"u32 segment = {0x710000 + K:#x};"),
    ],
    # These promoted routines form absolute data addresses as a segment plus a signed offset.
    "src/promoted/code1_004c.c": [
        ("u32 segment = 0x00710000;", f"u32 segment = {0x710000 + K:#x};"),
        ("u32 segment = 0x00720000;", f"u32 segment = {0x720000 + K:#x};"),
    ],
    "src/Graphics/Effect/effObjectParticle.c": [("*(f32 (*)[1])", "*(f32 *)")],
    "src/frFont.c": [
        ("extern u8 iGpffffa748;", "extern s8 iGpffffa748;"),
        # Run anchors use sixteenths of a pixel, glyph advances twenty-firsts in the PSP rasterizer (fix from
        # MeMeNT0xMoRii's fork: gaps around inserted names and in stat messages).
        ("x = ((FrFontTextRun *)node)->x;", "x = (((FrFontTextRun *)node)->x * 21) / 16;"),
        ("((FrFontTextRun *)tail)->width * 0x10;", "((FrFontTextRun *)tail)->width * 256 / 21;"),
    ],
    "src/Event/Fcl/fclCombineMisc.c": [("typedef struct p4_q s128;", "typedef long long s128;")],  # holds a small integer
    # The point transform reads all three components, even for the screen-plane rotation; retail leaves z unwritten
    # (fix from MeMeNT0xMoRii's fork).
    # b311 TMX images over 512 a side reduced for the GE (fix from MeMeNT0xMoRii's fork, P4-001: blank CRI logo).
    "src/Kernel/sdkUttmx.c": [
        ("    return image;\n}\n\n\n/* Read the TMX header",
         "    if (image->width > 512 || image->height > 512) {\n"
         "        extern unsigned p4_tmx_texture_size(unsigned size);\n"
         "        extern void p4_tmx_reduce(void *, unsigned, const void *, unsigned, unsigned, unsigned, int);\n"
         "        /* RwImage stores one byte per index even for a four-bit palette. */\n"
         "        p4_tmx_reduce(image->cpPixels, image->stride, image->cpPixels, image->stride,\n"
         "                      image->width, image->height, image->depth == 4 ? 8 : image->depth);\n"
         "        image->width = p4_tmx_texture_size(image->width);\n"
         "        image->height = p4_tmx_texture_size(image->height);\n"
         "    }\n"
         "    return image;\n}\n\n\n/* Read the TMX header"),
        ("textureHandle = func_003ec590(width, height, bitsPerPixel, resourceValue);",
         "{ extern unsigned p4_tmx_texture_size(unsigned size);\n"
         "    textureHandle = func_003ec590(p4_tmx_texture_size(width), p4_tmx_texture_size(height), bitsPerPixel, resourceValue); }"),
        ("  switch (bitsPerPixel)\n  {",
         "  if (width > 512 || height > 512) {\n"
         "    extern void p4_tmx_copy_limited(void *, const void *, unsigned, unsigned, int);\n"
         "    p4_tmx_copy_limited((void *)textureBuffer, (const void *)sourceAddressOrBits, width, height, bitsPerPixel);\n"
         "  } else switch (bitsPerPixel)\n  {"),
    ],
    # b312 silhouette tint and TV rings (from MeMeNT0xMoRii's fork).
    "src/shdMisc.c": [
        ("    ShdQuadVertex verts[4];\n",
         "    extern int p4_texture_tint;\n"
         "    extern void p4_draw_texture_tint(u32, f32, f32, f32, f32, f32, f32, void *, int, int);\n"
         "    if (p4_texture_tint && texture && (blendMode == 0 || blendMode == 1)) {\n"
         "        p4_draw_texture_tint(color, x, y, maskX, maskY, width, height, *(void **)texture,\n"
         "                             drawMask && (color & 255) != 255, blendMode);\n"
         "        return;\n"
         "    }\n"
         "    ShdQuadVertex verts[4];\n"),
    ],
    "src/Scene/mt_scene_inferred_00266a40.c": [
        ("    if (shape == 9) {\n        specialCount = counts.value[shape * 2];",
         "    {\n"
         "        extern int p4_draw_tv_ring(const void *, int, const void *, int, float, float,\n"
         "                                  int, int, float, float, float, unsigned, unsigned);\n"
         "        if ((unsigned)shape < 9 &&\n"
         "            p4_draw_tv_ring(sources.value[shape * 2], counts.value[shape * 2],\n"
         "                            sources.value[shape * 2 + 1], counts.value[shape * 2 + 1],\n"
         "                            x, y, originX, originY, rotation, scaleX, scaleY, rgb, alpha))\n"
         "            return;\n"
         "    }\n"
         "    if (shape == 9) {\n        specialCount = counts.value[shape * 2];"),
    ],
    # b323 Shuffle Time card scopes for the back-face culling in im3d_draw (MeMeNT0xMoRii's fork, P4-032).
    "src/Battle/btlShuffleCard.c": [
        ("    pscModelDraw(card);",
         "    extern void p4_shuffle_card_begin(int);\n"
         "    p4_shuffle_card_begin(1);\n"
         "    pscModelDraw(card);\n"
         "    p4_shuffle_card_begin(0);"),
    ],
    "src/Battle/btlShuffleDraw.c": [
        ("extern s32 func_004106a0(BtlShufflePrimitive primitive);",
         "extern s32 p4_shuffle_render_primitive(BtlShufflePrimitive primitive);"),
        ("func_004106a0(4);", "p4_shuffle_render_primitive(4);"),
    ],
    "src/Kernel/sdkSpr.c": [
        ("    /* Retail leaves source[].z unwritten, yet both point-transform providers read Z, so these calls\n"
         "     * read uninitialized input. */\n",
         "    for (copyIndex = 0; copyIndex < 4; copyIndex++) {\n"
         "        source[copyIndex].z = 0.0f;\n"
         "    }\n"),
    ],
    "src/unplaced/unplaced_inferred_0046a770.c": [
        ("        /* Retail leaves the third component unwritten before rotation. */", "        d->z = 0.0f;"),
    ],
}
# FldFrame_RaycastFieldWorlds gets NULL from MT_Scene_GetRes (b112-b130, dungeon corridors, near treasure chests): the
# key is not a resource id but the low half of a stack address (fc20, f030, e440 ... one frame size apart). The PS2
# read kernel RAM at 0x228 and went on; the PSP faults. b131: the camera's cell from its frame's cached LTM. b118/b130
# took it through RwFrameGetLTM, whose frame sync raycasts again: recursion until the stack overflowed (thread killed,
# StackFree 0). b119's return 0 spun the main thread.
# The real corridor freeze (b112-b131): FldFrame_RaycastFieldObjects walks D_007E8020.objects[k] until NULL, but
# the table declares objects[1]. GCC took k > 0 as undefined, so the loop body ran once and the function ended in a
# jal RpClumpForAllAtomics with no return: it fell through into FldFrame_RaycastFieldWorlds with stale registers
# (a stack address as the key), which tail-calls RaycastFieldObjects again, until the 1 MB stack overflowed. A
# flexible array has no bound to assume.
FIXES["src/Kosaka/Field/k_fldFrame.c"] = [("    u8 *objects[1];\n", "    u8 *objects[];\n"), ('        field = (u8*)MT_Scene_GetRes(fieldId);\n        fieldFlags = fieldId & 0xffff;\n        if (fieldFlags == 0xffff)\n',
    '        field = (u8*)MT_Scene_GetRes(fieldId);\n        fieldFlags = fieldId & 0xffff;\n        if (field == NULL && fieldFlags != 0xffff)\n        {\n            extern void p4_log(const char *format, ...);\n            static s32 p4MissingLogged;\n            if (p4MissingLogged < 16)\n            {\n                u32 ids[8] = { 0 };\n                s32 n = 0;\n                u8 *listed = (u8*)MT_Scene_GetResListHead((fieldId >> 10) & 0x3f);\n                while (listed != NULL && n < 8)\n                {\n                    ids[n++] = *(u16*)listed;\n                    listed = (u8 *)((ResrcRecord *)(listed))->next;\n                }\n                p4MissingLogged++;\n                p4_log("TRACE field res %04x missing, type %d has %d: %04x %04x %04x %04x %04x %04x %04x %04x\\n", fieldFlags,\n                       (fieldId >> 10) & 0x3f, n, ids[0], ids[1], ids[2], ids[3], ids[4], ids[5], ids[6], ids[7]);\n            }\n            /* the camera\'s cell from the LTM its frame already holds (RwFrame: object, dirty link, modelling, ltm at\n               0x50). RwFrameGetLTM would sync the frame, and its callbacks raycast again: b130 recursed here until the\n               1 MB stack overflowed. */\n            object = (u8 *)((RwObject *)((u8*)((u8*)(uintptr_t)kwlnGetCamera())))->parent + 0x50;\n            fieldX = (s32)((((RwMatrixTag *)(object))->pos.x + 600.0f) / 1200.0f);\n            fieldY = (s32)((((RwMatrixTag *)(object))->pos.z + 600.0f) / 1200.0f);\n        }\n        else if (fieldFlags == 0xffff)\n')]
# Profiler (b137): sdkOtFlushBuckets runs every draw of the frame; time each node's start callback, its command (by
# type, or the atomic's render callback) and its end callback (port/rwsky.c p4_ot_begin/p4_ot_end, hwot in the log).
FIXES["src/Kosaka/k_clump/k_clump_inferred.c"] = [
    ('    void (*endCallback)(u8 *, s32, void *);\n    extern void RwCameraClear(s32, s8 *, s32);\n', '    void (*endCallback)(u8 *, s32, void *);\n    u32 p4OtStart;\n    extern void RwCameraClear(s32, s8 *, s32);\n'),
    ('            startCallback(bucket + 0x1C, MEMBER(s32, bucket, OtPrimitiveNode, callbackData), (void *)startCallback);\n', '            { extern u32 p4_ot_begin(void); extern void p4_ot_end(u32, u32); extern int p4_ui_layout_cb_begin(void *); extern void p4_ui_layout_end(int); extern u32 p4_ot_begin_fn(u32); u32 p4t = p4_ot_begin_fn((u32)startCallback); int p4ul = p4_ui_layout_cb_begin((void *)startCallback);\n            startCallback(bucket + 0x1C, MEMBER(s32, bucket, OtPrimitiveNode, callbackData), (void *)startCallback);\n            p4_ui_layout_end(p4ul); p4_ot_end(p4t, (u32)startCallback); }\n'),
    ('        type = ((OtPrimitiveNode *)bucket)->command;\n', '        type = ((OtPrimitiveNode *)bucket)->command;\n        { extern u32 p4_ot_begin_type(u32); p4OtStart = p4_ot_begin_type(type); }\n'),
    ('        endCallback = (void (*)(u8 *, s32, void *))(u32)((OtPrimitiveNode *)bucket)->endCallback;\n', '        { extern void p4_ot_end(u32, u32); p4_ot_end(p4OtStart, type == 4 ? (u32)((struct RpAtomic *)((OtPrimitiveNode *)bucket)->primitive)->renderCallBack\n                                                   : type == 9 ? 0x109u : type); }\n        endCallback = (void (*)(u8 *, s32, void *))(u32)((OtPrimitiveNode *)bucket)->endCallback;\n'),
    ('            endCallback(bucket + 0x1C, MEMBER(s32, bucket, OtPrimitiveNode, endCallbackData), (void *)endCallback);\n', '            { extern u32 p4_ot_begin(void); extern void p4_ot_end(u32, u32); extern u32 p4_ot_begin_fn(u32); u32 p4t = p4_ot_begin_fn((u32)endCallback);\n            endCallback(bucket + 0x1C, MEMBER(s32, bucket, OtPrimitiveNode, endCallbackData), (void *)endCallback);\n            p4_ot_end(p4t, (u32)endCallback); }\n'),
]
# Profiler (b139): mdlAdvanceModel is ~1 ms a character in Heaven (mdlQueueModelForDraw 3.0 of draw scene's 3.1 Mcycles);
# time its steps: 0 frame matrix, 1 attached matrices, 2 animation layers, 3 anim control, 4 effect transforms, 5 motion.
# mdlEffectResolveChildOffset loads values[] as a full quadword: the fourth word was a stray stack slot.
FIXES["src/Graphics/Model/mdlEffect_inferred_00486780.c"] = [("u32 values[3];", "u32 values[4] = {0};")]
FIXES["src/Graphics/Model/mdlManager.c"] = [
    # The local matrices' flags were or-ed into an unset stack word (fix from MeMeNT0xMoRii's fork).
    ("      identityMatrix.flags = identityMatrix.flags | 0x20003;", "      identityMatrix.flags = 0x20003;"),
    ("      baseMatrix.flags |= 0x20003;", "      baseMatrix.flags = 0x20003;"),
    # b154: log the per-node scale the hierarchy scale hook applies (Margaret's head drawn as a line)
    ('        *(f32*)D_00922BB4_abs = hierarchyScale->aspect;\n',
     '        *(f32*)D_00922BB4_abs = hierarchyScale->aspect;\n        { extern void p4_scale_hook_note(void *layer, int node, const float *scale, float model_scale, float aspect, int speed_zero);\n          p4_scale_hook_note(layer, hierarchyScale->node, (const float *)(scaleFields + 4), hierarchyScale->modelScale, hierarchyScale->aspect,\n                             ((MdlLayerState *)layer)->speed == 0.0f); }\n'),
    ('                    mdlBlendAnimInterpolators(currentInterpolator,\n                        *(void * *)&((RpHAnimHierarchy *)((MdlLayerState *)previousLayer)->hierarchy)->currentAnim,\n                        currentInterpolator, 1.0f);\n',
     '                    { extern void p4_sec(int, int); p4_sec(6, 1); }\n                    mdlBlendAnimInterpolators(currentInterpolator,\n                        *(void * *)&((RpHAnimHierarchy *)((MdlLayerState *)previousLayer)->hierarchy)->currentAnim,\n                        currentInterpolator, 1.0f);\n                    { extern void p4_sec(int, int); p4_sec(6, 0); }\n'),
    ('                mdlRebaseLayerPose(layer);\n                if (updatePose != 0) {\n',
     '                { extern void p4_sec(int, int); p4_sec(7, 1); }\n                mdlRebaseLayerPose(layer);\n                { extern void p4_sec(int, int); p4_sec(7, 0); }\n                if (updatePose != 0) {\n'),
    ('                        mdlUpdateHierarchyPose(*(void * *)&((MdlLayerState *)layer)->hierarchy, layer, layer + 0x54, 0);\n',
     '                        { extern void p4_sec(int, int); p4_sec(8, 1); }\n                        { extern int p4_look_begin(u8 *, f32 *); extern void p4_look_end(u8 *, f32); f32 p4keep; if (p4_look_begin(layer + 0x54, &p4keep)) {\n                        mdlUpdateHierarchyPose(*(void * *)&((MdlLayerState *)layer)->hierarchy, layer, layer + 0x54, 0); p4_look_end(layer + 0x54, p4keep); } }\n                        { extern void p4_sec(int, int); p4_sec(8, 0); }\n'),
    ('        func_003e9cb0(frame, &matrix, 0);\n',
     '        { extern void p4_sec(int, int); p4_sec(0, 1); }\n        { extern int p4_root_lite(void *, const void *); if (!p4_root_lite(frame, &matrix)) func_003e9cb0(frame, &matrix, 0); }\n        { extern void p4_sec(int, int); p4_sec(0, 0); }\n'),
    ('        mdlSetAttachedModelMatrices((Model*)model, &matrix);\n',
     '        { extern void p4_sec(int, int); p4_sec(1, 1); }\n        { extern int p4_root_lite_last; if (!p4_root_lite_last) mdlSetAttachedModelMatrices((Model*)model, &matrix); }\n        { extern void p4_sec(int, int); p4_sec(1, 0); }\n'),
    ('                previousLayer = mdlAdvanceLayer(model + animationLayer * 0xA4 + 0xEC,\n                                             previousLayer, tick);\n',
     '                { extern void p4_sec(int, int); p4_sec(2, 1); }\n'
     '                { MdlLayerState *p4l = (MdlLayerState *)(model + animationLayer * 0xA4 + 0xEC); extern void p4_anim_lazy_scope(void *, void *);\n'
     '                  p4_anim_lazy_scope(p4l->hierarchy ? (void *)((RpHAnimHierarchy *)p4l->hierarchy)->currentAnim : 0, (void *)p4l->rebaseInput); }\n'
     '                { extern int p4_anim_freeze; if (!(p4_anim_freeze & 1))\n'
     '                previousLayer = mdlAdvanceLayer(model + animationLayer * 0xA4 + 0xEC,\n                                             previousLayer, tick); }\n'
     '                { extern void p4_anim_lazy_scope(void *, void *); p4_anim_lazy_scope(0, 0); }\n'
     '                { extern void p4_sec(int, int); p4_sec(2, 0); }\n'),
    ('        mdlAdvanceAnimControl(model + 0x23C, model + 0xEC);\n',
     '        { extern void p4_sec(int, int); p4_sec(3, 1); }\n        { extern void p4_anim_lazy_materials(int); p4_anim_lazy_materials(1); }\n'
     '        { extern int p4_anim_freeze; if (!(p4_anim_freeze & 4)) mdlAdvanceAnimControl(model + 0x23C, model + 0xEC); }\n'
     '        { extern void p4_anim_lazy_materials(int); p4_anim_lazy_materials(0); }\n        { extern void p4_sec(int, int); p4_sec(3, 0); }\n'),
    ('                mdlEffectListBuildTransforms(*(u8** *)&((Model *)model)->effects, model);\n',
     '                { extern void p4_sec(int, int); p4_sec(4, 1); }\n                { extern int p4_tick_lite(int); if (!p4_tick_lite(2)) mdlEffectListBuildTransforms(*(u8** *)&((Model *)model)->effects, model); }\n                { extern void p4_sec(int, int); p4_sec(4, 0); }\n'),
    ('        mdlTickMotionState(model + 0x2D0);\n',
     '        { extern void p4_sec(int, int); p4_sec(5, 1); }\n        mdlTickMotionState(model + 0x2D0);\n        { extern void p4_sec(int, int); p4_sec(5, 0); }\n'),
]
# b279: section 19 (aadv): mdlAdvanceModel as mdlQueueModelForDraw calls it, inclusive; qmodel minus aadv is the queue itself
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('        mdlAdvanceModel(model, (flags & 1) == 0);\n',
     '        { extern void p4_sec(int, int); p4_sec(19, 1); mdlAdvanceModel(model, (flags & 1) == 0); p4_sec(19, 0); }\n'),
    # b283: one statement, it is the body of `if ((flags & 4) == 0)`. b279-b282 had three: the advance ran for every
    # model, flag 4 too (models the game advances elsewhere), and their animation ran twice as fast.
]
# b476: sections 20 (the model matrix multiply) and 21 (the tick branch: effect scales and transforms, attachments)
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('        RwMatrixMultiply(&matrix, &((Model*)model)->identityMat, model);\n',
     '        { extern void p4_sec(int, int); p4_sec(20, 1); RwMatrixMultiply(&matrix, &((Model*)model)->identityMat, model); p4_sec(20, 0); }\n'),
    ('        if (tick != 0) {\n            draw = ((Model *)model)->effects;\n',
     '        { extern void p4_sec(int, int); p4_sec(21, 1); }\n        if (tick != 0) {\n            draw = ((Model *)model)->effects;\n'),
    ('        { extern void p4_sec(int, int); p4_sec(5, 1); }\n        mdlTickMotionState(model + 0x2D0);\n',
     '        { extern void p4_sec(int, int); p4_sec(21, 0); }\n        { extern void p4_sec(int, int); p4_sec(5, 1); }\n        mdlTickMotionState(model + 0x2D0);\n'),
]
# b478: the emitter kind updates (mdlEffectAdvanceEmitter's table D_00713D50) in the OT/callback table (hwot), keyed
# by function | 2 (Heaven: ParticleReleaseEmitterAndUpdate ~0.67 M cycles a drawn frame, nearly all here)
FIXES["src/Graphics/Model/mdlEffect.c"] = FIXES.get("src/Graphics/Model/mdlEffect.c", []) + [
    ('    D_00713D50[*(u16 *)emitter * 4](emitter);\n',
     '    { extern unsigned p4_ot_begin(void); extern void p4_ot_end(unsigned, unsigned); void (*p4fn)(u8 *) = D_00713D50[*(u16 *)emitter * 4];\n'
     '      extern unsigned p4_ot_begin_fn(unsigned); unsigned p4t = p4_ot_begin_fn((unsigned)p4fn); p4fn(emitter); p4_ot_end(p4t, (unsigned)p4fn | 2); }\n'),
]
# b278 p4_tick_lite (port/rwsky.c): in a tick frameskip leaves undrawn, mdlAdvanceModel skips what the next drawn tick
# sets again from scratch: bit 1 the root frame and attached model matrices, 2 the effect transforms, 4 the child models'
# indexed matrix copies. Clocks, layers, motion and attachment delays still run every tick.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('                        mdlEffectListBuildTransforms((u8**)attachments->primaryDraw, model);\n',
     '                        { extern int p4_tick_lite(int); if (!p4_tick_lite(2)) mdlEffectListBuildTransforms((u8**)attachments->primaryDraw, model); }\n'),
    ('                            mdlCopyIndexedMatrix(model, childFrame, childMatrix);\n',
     '                            { extern int p4_tick_lite(int); if (!p4_tick_lite(4)) mdlCopyIndexedMatrix(model, childFrame, childMatrix); }\n'),
]
# Profiler (b182): mdlUpdateDrawState is the character shadow pass (OT node 28, ~4 Mcycles a frame of its own in a
# battle): time its parts, and check whether the flattened pose is the normal one times the shear (port/rwsky.c
# p4_shadow_check), which would let the GE draw the shadow from the body's bones. b183 (p4_shadow_skip): in a frame
# frameskip leaves undrawn, take the game's own no-shadow path (alpha 0: one pose update, no shadow pose, draw or
# restore), then the effect transforms and attachment delays as every frame; b182 battle: 1.45 Mcycles of skipped frames.
# b186 (p4_shadow_shear): without look-at, pose once for the body and draw the shadow sheared from it. b187: blend
# tracks too (b186 excluded them, and every battle character has one; b185 matched with the track between the poses).
# b192 (p4_shadow_lookat): look-at models too. The game's look-at pose blends a stored rotation toward its target on
# every call and ran twice a tick (shadow, body); the one body call now takes blend' = 1 - (1 - blend)^2, two steps.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('void mdlUpdateDrawState(MdlDrawState* owner)\n{\n',
     'extern void p4_sec(int, int); extern void p4_shadow_check(void *, const void *, int); extern void p4_shadow_shear_set(const void *); static void p4_mdlUpdateDrawState(MdlDrawState* owner); void mdlUpdateDrawState(MdlDrawState* owner) { p4_sec(9, 1); p4_mdlUpdateDrawState(owner); p4_shadow_shear_set(0); p4_sec(9, 0); } static void p4_mdlUpdateDrawState(MdlDrawState* owner)\n{ extern int p4_shadow_skip(void); extern int p4_shadow_shear_on(void); extern int p4_shadow_lookat_on(void); extern void p4_shadow_shear_set(const void *); extern void p4_shadow_shear_set_color(const void *, unsigned); extern int p4_shadow_direct_on(void); int p4skip = p4_shadow_skip(), p4shear = 0, p4direct = 0;\n'),
    ('    if (color.alpha == 0) {\n', '    if (color.alpha == 0 || p4skip) { p4_shadow_check(owner->hierarchy, 0, 3);\n'),
    # b183: ... then the effect transforms and attachment delays, which tick every frame, and returns
    ('            j++;\n        }\n        }\n        return;\n    }\n', '            j++;\n        }\n        }\n        if (p4skip) goto p4_fx; return;\n    }\n'),
    ('    RwMatrixMultiply(&matrix0, &owner->identityMatrix, owner);\n    RwMatrixMultiply(&matrix1, &matrix0, &identity);\n    func_003e9cb0(frame, &matrix1, 0);\n',
     '    p4_sec(15, 1); p4shear = (!(owner->flags140 & 0x4000) || p4_shadow_lookat_on()) && p4_shadow_shear_on(); if (!p4shear) { RwMatrixMultiply(&matrix0, &owner->identityMatrix, owner);\n    RwMatrixMultiply(&matrix1, &matrix0, &identity);\n    func_003e9cb0(frame, &matrix1, 0); } p4_sec(15, 0);\n'),
    ('    if ((owner->flags140 & 0x4000) != 0) {\n        mdlUpdateHierarchyPose(owner->hierarchy,\n                      (u8*)&owner->animFlags, (u8*)&owner->flags140,\n                      &identity);\n    } else {\n        func_00397c40(owner->hierarchy);\n    }\n',
     '    p4_shadow_check(owner->hierarchy, &identity, 0); p4_sec(10, 1); if (p4shear) { f32 *p4blend = &((MdlLookState *)&owner->flags140)->blend, p4keep = *p4blend; if ((owner->flags140 & 0x4000) && p4keep > 0.0f && p4keep < 1.0f) *p4blend = 1.0f - (1.0f - p4keep) * (1.0f - p4keep); mdlUpdateModelMatrix((Model*)owner); if ((owner->animFlags & 0x10) != 0) mdlInstallHierarchyScaleHook(owner->hierarchy, (u8*)&owner->animFlags); else if ((owner->flags140 & 0x81E0) != 0) mdlUpdateHierarchyPose(owner->hierarchy, (u8*)&owner->animFlags, (u8*)&owner->flags140, 0); else func_00397c40(owner->hierarchy); *p4blend = p4keep; } else if ((owner->flags140 & 0x4000) != 0) {\n        mdlUpdateHierarchyPose(owner->hierarchy,\n                      (u8*)&owner->animFlags, (u8*)&owner->flags140,\n                      &identity);\n    } else {\n        func_00397c40(owner->hierarchy);\n    } p4_sec(10, 0); p4_shadow_check(owner->hierarchy, &identity, (owner->flags140 & 0x4000) ? 11 : 1);\n'),
    ('    mdlClumpApplyMatColorScale(owner->clump, (u32*)&color,\n                        (u16)(s64)((owner->flags & 8) != 0));\n',
     '    p4_sec(12, 1); mdlClumpApplyMatColorScale(owner->clump, (u32*)&color,\n                        (u16)(s64)((owner->flags & 8) != 0)); p4_sec(12, 0);\n'),
    ('    mdlDrawVisibleAtomics(owner->clump);\n    mdlUpdateModelMatrix((Model*)owner);\n',
     '    p4_sec(13, 1); if (p4shear) p4_shadow_shear_set_color(&identity, color.alpha); mdlDrawVisibleAtomics(owner->clump); p4direct = p4shear && p4_shadow_direct_on(); if (!p4direct) p4_shadow_shear_set(0); p4_sec(13, 0);\n    p4_sec(11, 1); if (!p4shear) { mdlUpdateModelMatrix((Model*)owner);\n'),
    ('    {\n    u8* effect;\n    effect = owner->effect2CC;\n',
     '    } p4_sec(11, 0); p4_shadow_check(owner->hierarchy, &identity, 2); p4_fx: p4_sec(14, 1); {\n    u8* effect;\n    effect = owner->effect2CC;\n'),
    ('    {\n    struct { u16 index; u8* slot; MdlDrawState* model; } attached;\n',
     '    p4_sec(14, 0); if (p4skip) return; {\n    struct { u16 index; u8* slot; MdlDrawState* model; } attached;\n'),
]
# b787 p4_shadow_direct (port/shadow_capsules.h): the weapons' shadows join their owner's sheared pass (the shear stays
# set; the wrapper above clears it on every return). A weapon frame takes its model matrix once before the draw instead
# of a sheared copy, the draw and the model matrix again; its atomics reach the shadow mesh path like the body's.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('                RwMatrixMultiply(&matrix0, &attached.model->identityMatrix, attached.model);\n                RwMatrixMultiply(&matrix1, &matrix0, &identity);\n                func_003e9cb0(material, &matrix1, 0);\n',
     '                if (p4direct) mdlUpdateModelMatrix((Model*)attached.model); else {\n                RwMatrixMultiply(&matrix0, &attached.model->identityMatrix, attached.model);\n                RwMatrixMultiply(&matrix1, &matrix0, &identity);\n                func_003e9cb0(material, &matrix1, 0); }\n'),
    ('                mdlDrawVisibleAtomics(source);\n                mdlUpdateModelMatrix((Model*)attached.model);\n',
     '                mdlDrawVisibleAtomics(source);\n                if (!p4direct) mdlUpdateModelMatrix((Model*)attached.model);\n'),
]
# b198: the three material-group passes have an existing record==NULL no-draw path.
# Use it only in undrawn ticks. The OT start/end callbacks, including blend-track and
# optional model callbacks, still run. Tint is reconstructed from per3modelMatColor on
# every drawn tick, not accumulated from the previous material colour.
FIXES["src/Kosaka/k_clump/k_clump_inferred_00461560.c"] = [
    ('    record = (u8 *)((OtPrimitiveNode *)bucket)->primitive;\n',
     '    record = (u8 *)((OtPrimitiveNode *)bucket)->primitive;\n    { extern int p4_skip_visual_prep(int); if (p4_skip_visual_prep(1)) record = NULL; }\n'),
]
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('    RpClumpForAllAtomics(clump, mdlMatColorScaleCallback, &colorScaleContext);\n',
     '    { extern int p4_skip_visual_prep(int); if (!p4_skip_visual_prep(2))\n        RpClumpForAllAtomics(clump, mdlMatColorScaleCallback, &colorScaleContext); }\n'),
]
# b361 p4_frame_lazy: mdlUpdateHierarchyPose walks the modelling matrices of the frames above a hierarchy when its root
# is dirty; one of them may be a lazy bone frame of another hierarchy (a model attached to a bone): written first.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('        baseMatrix = *(const RwMatrix *)&((MdlFrame *)frameOrStride)->modelling;\n',
     '        { extern void p4_frame_chain(void *); p4_frame_chain((void *)frameOrStride); }\n'
     '        baseMatrix = *(const RwMatrix *)&((MdlFrame *)frameOrStride)->modelling;\n'),
]
# b786 p4_pose_lazy (port/hanim.h): the pose marks its bone frames lazy instead of writing modelling, LTM and flags.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('    parentMatrix = (RwMatrix *)parentTransform;\n    for (nodeIndex = 0; nodeIndex < hierarchy->numNodes; nodeIndex = nodeIndex + 1) {\n',
     '    parentMatrix = (RwMatrix *)parentTransform;\n'
     '    extern int p4_pose_lazy_begin(const void *, unsigned, const void *); extern void p4_pose_lazy_mark(u8 *);\n'
     '    int p4lazy = p4_pose_lazy_begin(hierarchy, hierarchyFlags, &baseMatrix);\n'
     '    for (nodeIndex = 0; nodeIndex < hierarchy->numNodes; nodeIndex = nodeIndex + 1) {\n'),
    ('      nodeFrame = *(int *)&((RpHAnimNodeInfo *)nodeInfoAddress)->pFrame;\n      if (nodeFrame != 0) {\n',
     '      nodeFrame = *(int *)&((RpHAnimNodeInfo *)nodeInfoAddress)->pFrame;\n'
     '      if (nodeFrame != 0 && p4lazy) p4_pose_lazy_mark((u8 *)nodeFrame); else\n      if (nodeFrame != 0) {\n'),
]
# b840 p4_me_bones (port/me_bones.h): the pose reads its parent hierarchy's matrices and writes its own: wait when either
# is still on the Media Engine.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('  hierarchy = (RpHAnimHierarchy *)hierarchyData;\n  hierarchyFlags = hierarchy->flags;\n',
     '  { extern void p4_me_bones_pose(const void *); p4_me_bones_pose(hierarchyData); }\n'
     '  hierarchy = (RpHAnimHierarchy *)hierarchyData;\n  hierarchyFlags = hierarchy->flags;\n'),
]
# b823 p4_fx_keys (port/fx_keys.h): a particle's colour, size and angle for its age are kept per emitter; later particles
# at that age copy them instead of sampling the key blocks again (angle mode 2 excluded).
FIXES.setdefault("src/Graphics/Model/mdlEffect_inferred_0048a980.c", [])
FIXES["src/Graphics/Model/mdlEffect_inferred_0048a980.c"] += [
    ('    size = (colorParameters = (MdlEffectEmitterParameters *)parameters)->lifetime; /* Each lifetime read goes through its own typed pointer, as retail addresses it. */\n',
     '    { extern int p4_fx_keys_take(u8 *, u8 *, s32); if (p4_fx_keys_take(particle, parameters, frame)) return; }\n'
     '    size = (colorParameters = (MdlEffectEmitterParameters *)parameters)->lifetime; /* Each lifetime read goes through its own typed pointer, as retail addresses it. */\n'),
    ('            mdlEffectSampleScalarKeys(parameters + 0x8C, frame, size);\n        return;\n',
     '            mdlEffectSampleScalarKeys(parameters + 0x8C, frame, size);\n'
     '        { extern void p4_fx_keys_put(u8 *, u8 *, s32); p4_fx_keys_put(particle, parameters, frame); }\n        return;\n'),
]
# b824 p4_fx_tilt (port/fx_keys.h): the orbit emitter's per-tick tilt matrix kept per particle.
FIXES.setdefault("src/Graphics/Model/mdlEffect_inferred_0048d8c0.c", [])
FIXES["src/Graphics/Model/mdlEffect_inferred_0048d8c0.c"] += [
    ('    state[5] = state[5] + ((MdlEffectOrbitState *)state)->radiusStep;\n    effMiscRotateXVU(((MdlEffectOrbitState *)state)->tiltX);\n    effMiscRotateYVU(((MdlEffectOrbitState *)state)->tiltY);\n    effMiscCombineRotationVU();\n',
     '    state[5] = state[5] + ((MdlEffectOrbitState *)state)->radiusStep;\n    { extern void p4_fx_tilt_apply(const f32 *, f32, f32); p4_fx_tilt_apply(state, ((MdlEffectOrbitState *)state)->tiltX, ((MdlEffectOrbitState *)state)->tiltY); }\n'),
]
# Issue #49 (Arcana Chance / Shuffle Time slowdown):
# - Skip plain PTank buffer preparation (kinds 1/4) on skipped ticks (p4_skip_visual_bits bit 4), keeping angle wrap.
# - Replace the per-particle VU0 matrix loop in ParticleProjectVertices (kinds 1/4, flags & 1) with a whole-loop native
#   builder (port/particle_psp.h, p4_particle_psp) that checks matrix regularity once and materializes final VU0 state once.
FIXES.setdefault("src/Graphics/Effect/effParticle.c", [])
FIXES["src/Graphics/Effect/effParticle.c"] += [
    ('void ParticleProjectVertices(u8* particle, f32 scale)\n{',
     '#include "particle_skip.h"\nvoid ParticleProjectVertices(u8* particle, f32 scale)\n{'),
    ('    emitterOrObjects = instance->emitter.bytes;\n',
     '    if (p4_particle_skip_prepare(particle)) return;\n    emitterOrObjects = instance->emitter.bytes;\n'),
    ('            transformedPosition = (f32*)transformedPoint;\n'
     '            while (transformedIndex < particleCount)\n',
     '            transformedPosition = (f32*)transformedPoint;\n'
     '            { extern int p4_particle_psp_streams(void *, int, const void *, void *, void *, void *, void *, float, float, float, float, float);\n'
     '              int p4_fast = p4_particle_psp_streams(record, particleCount, transformMatrix,\n'
     '                  &positionLock, &colorLock, &sizeLock, &rotationLock, scaleX, scaleY, upperAngle, angleStep, lowerAngle);\n'
     '              if (p4_fast >= 0) { activeCount = p4_fast; transformedIndex = particleCount; } }\n'
     '            while (transformedIndex < particleCount)\n'),
]
# Issue #49: native Catmull-Rom spline in mdlEffect.c (port/effect_math.h, p4_effect_math).
FIXES.setdefault("src/Graphics/Model/mdlEffect.c", [])
FIXES["src/Graphics/Model/mdlEffect.c"] += [
    ('  square = progress * progress;\n  cube = square * progress;\n',
     '  { extern int p4_effect_catmull_rom(float, const void *); if (p4_effect_catmull_rom(progress, points)) return; }\n'
     '  square = progress * progress;\n  cube = square * progress;\n'),
]

# b826 p4_sprite_stack (port/im2d.h): the draw-once sprite's temporary node on the stack instead of chkmem's heap.
FIXES.setdefault("src/unplaced/unplaced_inferred_0034edc0.c", [])
FIXES["src/unplaced/unplaced_inferred_0034edc0.c"] += [
    ('    sprite = sdkSpriteNewNode(packAddress, image);\n    sdkSpriteDrawSized(sprite, x, y, depth, red, green, blue,\n                  alpha, scaleX, scaleY, pivotX, angle, pivotY);\n    sdkSpriteFreeNode(sprite);\n',
     '    { extern int p4_sprite_stack; int p4own = p4_sprite_stack; u32 p4node[12] __attribute__((aligned(16)));\n'
     '    if (p4own) {\n'
     '        __builtin_memset(p4node, 0, sizeof p4node); sprite = (u8 *)p4node;\n'
     '        ((SdkSpriteSample *)sprite)->red = 0xFF; ((SdkSpriteSample *)sprite)->green = 0xFF; ((SdkSpriteSample *)sprite)->blue = 0xFF;\n'
     '        ((SdkSpriteSample *)sprite)->packAddress = packAddress; ((SdkSpriteSample *)sprite)->recordIndex = image;\n'
     '    } else {\n'
     '        extern u32 p4_ot_begin(void); extern void p4_ot_end(u32, u32); u32 p4t = p4_ot_begin(); /* b829: hwot 0xa0fd0001 node */\n'
     '        sprite = sdkSpriteNewNode(packAddress, image);\n'
     '        p4_ot_end(p4t, 0xa0fd0001u);\n'
     '    }\n'
     '    { extern u32 p4_ot_begin(void); extern void p4_ot_end(u32, u32); u32 p4t = p4_ot_begin(); /* b829: 0xa0fd0002 the draw */\n'
     '    sdkSpriteDrawSized(sprite, x, y, depth, red, green, blue,\n                  alpha, scaleX, scaleY, pivotX, angle, pivotY);\n'
     '    p4_ot_end(p4t, 0xa0fd0002u); }\n'
     '    if (!p4own)\n        sdkSpriteFreeNode(sprite); }\n'),
]

# b824: hwot sub-keys inside the party panel row (Heaven run: cmpPartyPanelDraw 1.5 ms inclusive): 0xa0010000 the
# HP/SP reads, 0xa0020000 the three sprites, 0xa0030000 the two gauges. Timed only with p4_clock_prof or the profiler.
FIXES.setdefault("src/Camp/cmpPartyPanel.c", [])
FIXES["src/Camp/cmpPartyPanel.c"] += [
    ('        hpCur = datCalcGetHpById(id) & 0xFFFF;\n',
     '        extern u32 p4_ot_begin(void); extern void p4_ot_end(u32, u32); u32 p4t = p4_ot_begin();\n        hpCur = datCalcGetHpById(id) & 0xFFFF;\n'),
    ('        spMax = datCalcMaxSpById(id) & 0xFFFF;\n',
     '        spMax = datCalcMaxSpById(id) & 0xFFFF;\n        p4_ot_end(p4t, 0xa0010000u); p4t = p4_ot_begin();\n'),
    ('        sdkSpriteDrawOnceAt(gaugeSprite, 1, x13, y35, 0xFF, 0xFF, 0xFF, 0xFF);\n        cmpPartyPanelDrawGauge(x13, y35, ratio);\n',
     '        sdkSpriteDrawOnceAt(gaugeSprite, 1, x13, y35, 0xFF, 0xFF, 0xFF, 0xFF);\n        p4_ot_end(p4t, 0xa0020000u); p4t = p4_ot_begin();\n        cmpPartyPanelDrawGauge(x13, y35, ratio);\n        p4_ot_end(p4t, 0xa0030000u); p4t = p4_ot_begin();\n'),
    ('        sdkSpriteDrawOnceAt(gaugeSprite, 2, x13, y39, 0xFF, 0xFF, 0xFF, 0xFF);\n        ratio = (f32)spCur / (f32)spMax;\n        cmpPartyPanelDrawGauge(x13, y39, ratio);\n',
     '        sdkSpriteDrawOnceAt(gaugeSprite, 2, x13, y39, 0xFF, 0xFF, 0xFF, 0xFF);\n        p4_ot_end(p4t, 0xa0020000u); p4t = p4_ot_begin();\n        ratio = (f32)spCur / (f32)spMax;\n        cmpPartyPanelDrawGauge(x13, y39, ratio);\n        p4_ot_end(p4t, 0xa0030000u);\n'),
]
# b846 p4_skip_2d bit 2: undrawn ticks step the rows' motions only
FIXES["src/Camp/cmpPartyPanel.c"] += [
    ('    if (menu->flags & 1) {\n        sdkRenderStateSetDefault();\n',
     '    { extern int p4_skip_2d_now(int); if (p4_skip_2d_now(2)) return; }\n'
     '    if (menu->flags & 1) {\n        sdkRenderStateSetDefault();\n'),
]
# b846 p4_skip_2d bit 4 and p4_filter_keep: the field colour filter (56 quads) rebuilt 224 vertex colours every tick
FIXES["src/Kosaka/Field/k_fldFilter_inferred_00160440.c"] = [
    ('    inv = 1.0f - b;\n    i = 0;\n',
     '    inv = 1.0f - b;\n'
     '    { extern int p4_skip_2d_now(int), p4_filter_same(int, float, int, int, const void *);\n'
     '      int p4type = (s32)((FldFilterEntry *)(iGpffffb2b0 + cur * 0x124))->type;\n'
     '      if (p4_skip_2d_now(4)) {\n'
     '          res = PrimQueueDrawPrimitive(p4type == 3 ? (void *)D_007943C0 : (void *)D_00794960, 4, D_007E4320, 4);\n'
     '          ((PrimQueueDrawNode *)(res))->begin.callback = (void *)FldFilterResetRenderState;\n'
     '          ((PrimQueueDrawNode *)(res))->begin.argument.handle = 0;\n'
     '          if (p4type == 3) {\n'
     '              ((PrimQueueDrawNode *)(res))->begin.endCallback = (void *)FldFilterApplyColour;\n'
     '              ((PrimQueueDrawNode *)(res))->endArgument.handle = 0;\n'
     '          }\n'
     '          return;\n'
     '      }\n'
     '      if (p4_filter_same(cur, b, D_007643A4, iGpffff9ef8, iGpffffb2b0)) {\n'
     '          for (i = 0; i < 56; i++) {\n'
     '              res = PrimQueueDrawPrimitive(p4type == 3 ? (void *)D_007943C0 : (void *)D_00794960, 4, D_007E4320 + i * 0x100, 4);\n'
     '              if (i == 0) {\n'
     '                  ((PrimQueueDrawNode *)(res))->begin.callback = (void *)FldFilterResetRenderState;\n'
     '                  ((PrimQueueDrawNode *)(res))->begin.argument.handle = 0;\n'
     '              }\n'
     '              if (i == 55 && p4type == 3) {\n'
     '                  ((PrimQueueDrawNode *)(res))->begin.endCallback = (void *)FldFilterApplyColour;\n'
     '                  ((PrimQueueDrawNode *)(res))->endArgument.handle = 0;\n'
     '              }\n'
     '          }\n'
     '          return;\n'
     '      } }\n'
     '    i = 0;\n'),
]

# b218 p4_head_trace: probes inside the head look-at (node 0x1389) of mdlUpdateHierarchyPose; rwsky.c prints them when
# the call leaves the look rotation non-finite (b215: one call turns a finite rotation into NaN, inputs finite).
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('                 RwMatrixRotate((struct RwMatrixTag*)rotationMatrix, (const RwV3d*)((u8 *)&axisMatrix), yaw + baseYaw, rwCOMBINEPOSTCONCAT);\n',
     '                 { extern void p4_look_probe(int, const float *, int); float p4v[10] = { pitch, basePitch, yaw, baseYaw, look[0], look[1], look[2], workingVector.x, workingVector.y, workingVector.z }; p4_look_probe(0, p4v, 10); }\n'
     '                 RwMatrixRotate((struct RwMatrixTag*)rotationMatrix, (const RwV3d*)((u8 *)&axisMatrix), yaw + baseYaw, rwCOMBINEPOSTCONCAT);\n'),
    ('              RtQuatConvertFromMatrix((struct RtQuat *)(&rotation.value[0]),(const RwMatrix *)(outputMatrix));\n            } else {\n              if ((controllerFlags & 0x80) != 0) {\n',
     '              RtQuatConvertFromMatrix((struct RtQuat *)(&rotation.value[0]),(const RwMatrix *)(outputMatrix));\n'
     '              { extern void p4_look_probe(int, const float *, int); p4_look_probe(1, rotation.value, 4); p4_look_probe(2, outputMatrix, 12); }\n'
     '            } else {\n              if ((controllerFlags & 0x80) != 0) {\n'),
    ('            /* Snapshot the complete starting controller quaternion. */\n',
     '            { extern void p4_look_probe(int, const float *, int); p4_look_probe(3, rotation.value, 4); }\n            /* Snapshot the complete starting controller quaternion. */\n'),
    ('            func_003dcc70((struct RtQuat *)(&startRotation.value[0]),(struct RtQuat *)(&rotation.value[0]),(struct RtQuatSlerpCache *)(&interpolation.from[0]));\n',
     '            func_003dcc70((struct RtQuat *)(&startRotation.value[0]),(struct RtQuat *)(&rotation.value[0]),(struct RtQuatSlerpCache *)(&interpolation.from[0]));\n'
     '            { extern void p4_look_probe(int, const float *, int); p4_look_probe(4, interpolation.from, 10); }\n'),
    ('            if (((*controller & 0x2000) != 0) && (limitRotation != 0)) {\n',
     '            { extern void p4_look_probe(int, const float *, int); float p4v[5] = { blendedRotation.value[0], blendedRotation.value[1], blendedRotation.value[2], blendedRotation.value[3], (float)limitRotation }; p4_look_probe(5, p4v, 5); }\n'
     '            if (((*controller & 0x2000) != 0) && (limitRotation != 0)) {\n'),
    ('              if (angleOrTime * 2.0f <= fGpffff8068 * ((MdlLookState *)controller)->yawLimit) {\n',
     '              { extern void p4_look_probe(int, const float *, int); float p4v[5] = { angleOrTime, fallbackRotation.value[0], fallbackRotation.value[1], fallbackRotation.value[2], fallbackRotation.value[3] }; p4_look_probe(6, p4v, 5);\n'
     '                p4_look_probe(7, &localMatrix.right.x, 12); }\n'
     '              if (angleOrTime * 2.0f <= fGpffff8068 * ((MdlLookState *)controller)->yawLimit) {\n'),
]
# b219: the headless party members (b155-b218). effMiscQuatAngle called __sqrt(x, 0.0f) with no declaration: gnu89 made
# it int __sqrt(double, double), so the length went out as a double in a0-a3 and came back from v0 through cvt.s.w,
# whatever v0 held. Divided by that, the head look-at's dot was NaN whenever v0 was 0, its acos NaN, and the look
# rotation NaN for good (mdlUpdateHierarchyPose keeps it). The port's __sqrt is float __sqrt(float), the EE's sqrt.s.
FIXES["src/Graphics/Effect/effMisc_inferred_004bd4a0.c"] = [
    ('    firstLength = __sqrt(firstLength, 0.0f);\n',
     '    { extern float __sqrt(float); firstLength = __sqrt(firstLength); }\n'),
    ('    secondLength = __sqrt(secondLength, 0.0f);\n',
     '    { extern float __sqrt(float); secondLength = __sqrt(secondLength); }\n'),
]
# b225: the battle panel frame (btlPanelDrawFrame FUN_0020B1A0, btlPanelDrawBackdropGrid FUN_0020B3A0). Once the panel
# has grown (scaleFrame >= 11, or <= 0) neither sets its scale: retail passes whatever its caller left in $f20. On the
# PSP that was NaN: the frame outline, its fill and the backdrop disc went to the GE with NaN corners and drew as long
# stripes across the attack target select. PCSX2 (ss_aim.p2s, Margaret's target select) shows no frame there; on the
# PSP any scale above 0 draws a rounded box over the target ring. p4_panel_scale (0) holds the value.
FIXES["src/Battle/btlEffect_inferred_00202c60.c"] = [
    ('    f32 progress;\n    f32 scale;\n',
     '    f32 progress;\n    extern float p4_panel_scale; f32 scale = p4_panel_scale;\n'),
    ('    s16 growthFrame;\n    f32 scale;\n\n    glyphs',
     '    s16 growthFrame;\n    extern float p4_panel_scale; f32 scale = p4_panel_scale;\n\n    glyphs'),
    # b535: btlUnitGetAttachedSphereCenter writes an RwV3d (12 bytes) into Frame.sphereCenter, which held two floats:
    # z landed on the stack word holding glyphs, and btlUiSetOrigin stored through a float (PSP b534: R in a battle,
    # exception 5 in btlUiSetOrigin, badvaddr 0x4229dd83 = glyphs + 4, from btlSelectionDrawTargetFrame).
    ('        f32 sphereCenter[2];\n', '        f32 sphereCenter[4];\n'),
    # Target name centred in its 138 px box by the drawn width (16/21 of frFontNodeWidth, see src/frFont.c fix).
    ('widthSpace = 138.0f - (f32)nameWidth;', 'widthSpace = 138.0f - (f32)nameWidth * (16.0f / 21.0f);'),
]
# b202 p4_anim_lazy (rwsky.c): the readers of an interpolator's frames. The layer blend and the rebase may be recorded
# instead of run (the port replays them through the p4_ bodies); look-at materialises and runs its own RtAnim calls
# without deferral.
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('u32 mdlBlendAnimInterpolators(RtAnimInterpolator* destination, RtAnimInterpolator* first,\n                  RtAnimInterpolator* second, f32 blend)\n{\n',
     'u32 p4_mdlBlendAnimInterpolators(RtAnimInterpolator* destination, RtAnimInterpolator* first, RtAnimInterpolator* second, f32 blend);\n'
     'u32 mdlBlendAnimInterpolators(RtAnimInterpolator* destination, RtAnimInterpolator* first, RtAnimInterpolator* second, f32 blend)\n'
     '{ extern int p4_anim_lazy_blend(void *, void *, void *, f32); if (p4_anim_lazy_blend(destination, first, second, blend)) return 1;\n'
     '  return p4_mdlBlendAnimInterpolators(destination, first, second, blend); }\n'
     'u32 p4_mdlBlendAnimInterpolators(RtAnimInterpolator* destination, RtAnimInterpolator* first,\n                  RtAnimInterpolator* second, f32 blend)\n{\n'),
    ('void mdlRebaseLayerPose(u8 *layer)\n{\n',
     'void p4_mdlRebaseLayerPose(u8 *layer);\n'
     'void mdlRebaseLayerPose(u8 *layer)\n'
     '{ extern int p4_anim_lazy_rebase(void *, void *, void *, void *, int, f32); MdlLayerState *p4l = (MdlLayerState *)layer;\n'
     '  if (p4_anim_lazy_rebase(layer, p4l->hierarchy ? (void *)((RpHAnimHierarchy *)p4l->hierarchy)->currentAnim : 0, (void *)p4l->rebaseInput,\n'
     '                          (void *)p4l->rebaseRotation, p4l->rebaseInput != 0 && (*(u16 *)layer & 0x80) != 0, iGpffff8040)) return;\n'
     '  p4_mdlRebaseLayerPose(layer); }\n'
     'void p4_mdlRebaseLayerPose(u8 *layer)\n{\n'),
    ('s32 mdlUpdateHierarchyPose(u8 *hierarchyData, u8 *layerState, u8 *controllerState, void *parentTransform)\n\n{\n    RwMatrix *parentMatrix;\n',
     'static s32 p4_mdlUpdateHierarchyPose(u8 *hierarchyData, u8 *layerState, u8 *controllerState, void *parentTransform);\n'
     's32 mdlUpdateHierarchyPose(u8 *hierarchyData, u8 *layerState, u8 *controllerState, void *parentTransform)\n'
     '{ extern void p4_anim_lazy_pause(void *, int); s32 p4r; void *p4cur = ((RpHAnimHierarchy *)hierarchyData)->currentAnim;\n'
     '  extern int p4_anim_freeze; if (p4_anim_freeze & 2) return 1;\n'
     '  extern void p4_look_check(void *, void *, void *, int);\n'
     '  p4_anim_lazy_pause(p4cur, 1); p4_look_check(hierarchyData, controllerState, parentTransform, 0);\n'
     '  p4r = p4_mdlUpdateHierarchyPose(hierarchyData, layerState, controllerState, parentTransform);\n'
     '  p4_look_check(hierarchyData, controllerState, parentTransform, 1); p4_anim_lazy_pause(p4cur, 0); return p4r; }\n'
     'static s32 p4_mdlUpdateHierarchyPose(u8 *hierarchyData, u8 *layerState, u8 *controllerState, void *parentTransform)\n\n{\n    RwMatrix *parentMatrix;\n'),
]
# b269: the parts of mdlAdvanceModel no section timed yet (Heaven b258: ~2.5 M cycles of qmodel outside every
# section): 16 ascale (mdlHasActiveMode + mdlCopyScale), 17 ahandle (the attachment handle switch), 18 achild (the
# child models: weapons through mdlCopyIndexedMatrix and a recursive mdlAdvanceModel; inclusive).
FIXES["src/Graphics/Model/mdlManager.c"] += [
    ('        if (mdlHasActiveMode(model) != 0) {\n            mdlCopyScale(model, &((Model*)model)->scale);\n        }\n',
     '        { extern void p4_sec(int, int); p4_sec(16, 1); }\n'
     '        if (mdlHasActiveMode(model) != 0) {\n            mdlCopyScale(model, &((Model*)model)->scale);\n        }\n'
     '        { extern void p4_sec(int, int); p4_sec(16, 0); }\n'),
    ('        for (switchLayer = 0; switchLayer < 2; switchLayer++) {\n',
     '        { extern void p4_sec(int, int); p4_sec(17, 1); }\n        for (switchLayer = 0; switchLayer < 2; switchLayer++) {\n'),
    ('        if (tick != 0) {\n            draw = ((Model *)model)->effects;\n',
     '        { extern void p4_sec(int, int); p4_sec(17, 0); }\n        if (tick != 0) {\n            draw = ((Model *)model)->effects;\n'),
    ('        for (child = 0; child < 5; child++) {\n',
     '        { extern void p4_sec(int, int); p4_sec(18, 1); }\n        for (child = 0; child < 5; child++) {\n'),
    ('                        mdlAdvanceModel(*updateSlot, tick);\n                    }\n                }\n            }\n        }\n    }\n}\n',
     '                        mdlAdvanceModel(*updateSlot, tick);\n                    }\n                }\n            }\n        }\n'
     '        { extern void p4_sec(int, int); p4_sec(18, 0); }\n    }\n}\n'),
]
# b287 (Shuffle Time, docs/shuffle_time_perf.md): the effect tree walks call each child's kind callbacks, +0x08 advance
# (mdlEffectCommitTreeFrame) and +0x0C draw (mdlEffectFlushTreeFrame). Timed into the hwot table keyed by callback
# address | 1 (advance) or | 2 (draw); inclusive, nested trees count again. p4_fx_skip_draw (port/rwsky.c) may leave
# the draw callback out in ticks frameskip does not draw.
_FX_CALL = "(((MdlEffectPrimitiveRecord *)primitive)->instance.handle);\n"
FIXES["src/Graphics/Model/mdlEffect_inferred_00484bb0.c"] = [
    ('        (*(void (**)(s32))(D_00713480 + (((MdlEffectPrimitiveRecord *)primitive)->kind << 6) + 0x08))' + _FX_CALL,
     '        { extern unsigned p4_ot_begin(void); extern void p4_ot_end(unsigned, unsigned);\n'
     '          void (*p4fn)(s32) = *(void (**)(s32))(D_00713480 + (((MdlEffectPrimitiveRecord *)primitive)->kind << 6) + 0x08);\n'
     '          extern unsigned p4_ot_begin_fn(unsigned); unsigned p4t = p4_ot_begin_fn((unsigned)p4fn); p4fn' + _FX_CALL.rstrip('\n') + ' p4_ot_end(p4t, (unsigned)p4fn | 1); }\n'),
    ('        (*(void (**)(s32))(D_00713480 + (((MdlEffectPrimitiveRecord *)primitive)->kind << 6) + 0x0C))' + _FX_CALL,
     '        { extern unsigned p4_ot_begin(void); extern void p4_ot_end(unsigned, unsigned); extern int p4_fx_draw_skipped(void);\n'
     '          void (*p4fn)(s32) = *(void (**)(s32))(D_00713480 + (((MdlEffectPrimitiveRecord *)primitive)->kind << 6) + 0x0C);\n'
     '          if (!p4_fx_draw_skipped()) { extern unsigned p4_ot_begin_fn(unsigned); unsigned p4t = p4_ot_begin_fn((unsigned)p4fn); p4fn' + _FX_CALL.rstrip('\n') + ' p4_ot_end(p4t, (unsigned)p4fn | 2); } }\n'),
]
# p4_fx_direct (port/fx_direct.h, 2026-11-15): effect atomics are marked where effGeometry.c makes them and unmarked when
# RenderWare destroys an atomic, so the port can draw them on their own path.
_FX_MARK = '{ extern void p4_fx_mark(void *); p4_fx_mark((void *)(%s)); }\n'
FIXES["src/Graphics/Effect/effGeometry.c"] = [
    ('    func_003c0210((RpAtomic *)atomic, (RpGeometry *)geometry, 0);\n',
     '    func_003c0210((RpAtomic *)atomic, (RpGeometry *)geometry, 0);\n    ' + _FX_MARK % 'atomic'),
    ('        func_003c0210(atomic, geometry, 0);\n',
     '        func_003c0210(atomic, geometry, 0);\n        ' + _FX_MARK % 'atomic'),
    ('    ((EffGeometryBlock *)block)->atomicData.signedValue = func_003a2340(resourceId & 0xFFFF, flags, 2);\n',
     '    ((EffGeometryBlock *)block)->atomicData.signedValue = func_003a2340(resourceId & 0xFFFF, flags, 2);\n    '
     + _FX_MARK % '((EffGeometryBlock *)block)->atomicData.signedValue'),
    ('    s32 resource = ((EffGeometryBlock *)block)->atomicData.signedValue;\n    if (resource != 0) {\n',
     '    s32 resource = ((EffGeometryBlock *)block)->atomicData.signedValue;\n'
     '    { extern void p4_fx_unmark(void *); p4_fx_unmark((void *)resource); }\n    if (resource != 0) {\n'),
]
# p4_shuffle_force_bonus (2026-11-15, port/rwsky.c): 1 = the Arcana Chance roll always passes once the game's own
# flags allow it, so the slow Arcana Chance screen of Shuffle Time can be measured on demand. 0: the retail roll.
FIXES["src/Battle/btlShuffleResult.c"] = [
    ('    if ((u8)chance < (u8)thresh) {\n',
     '    if ((u8)chance < (u8)thresh || ({ extern int p4_shuffle_force_bonus; p4_shuffle_force_bonus; })) {\n'),
]
# Issue #58: btlShuffleDrawWave enables GS PRIM.AA1 (shdEnableBlendFlag) and pre-subtracts (0x42) a polyline along the
# triangle strip's shared diagonals to cancel PS2 GS AA1 double-blending on interior edges. PSP GE has no AA1 double-add,
# so the subtractive polyline carves a zig-zag wireframe and leaves green pixels outside the strip. Keep the additive
# polyline only when the ribbon is edge-on (found == 0).
FIXES["src/unplaced/unplaced_inferred_00383c00.c"] = [
    ('        if (outer < 2) {\n'
     '            if (found != 0) {\n'
     '                RpSkyRenderStateSet(3, (void *)0x71801);\n'
     '                RpSkyRenderStateSet(2, (void *)0x42);\n'
     '            }\n'
     '            D_00887310[0](2, work.vertices, 62);\n'
     '            if (found != 0) {\n'
     '                RpSkyRenderStateSet(3, (void *)0x71801);\n'
     '                RpSkyRenderStateSet(2, (void *)0x48);\n'
     '            }\n'
     '        }\n',
     '        if (outer < 2 && found == 0) {\n'
     '            D_00887310[0](2, work.vertices, 62);\n'
     '        }\n'),
]
# Issue #56: mdlEffectDrawScreenTexture (used by hFadeTaskUpdate for the battle transition zoom-blur and
# TV-shape reveal) expects the previous frame's front buffer, not the current draw_buffer. Also clip
# zoomed quads (> 1.0x) to [0, 640] x [0, 448] with adjusted UVs so real PSP GE never sees negative 2D coords.
FIXES["src/Graphics/Model/mdlEffect_inferred_001fb480.c"] = [
    ('    ((MdlEffectScreenVertex *)work.packet)[0].x = x0;\n',
     '    { f32 p4_u0 = 0.0f, p4_v0 = 0.0f, p4_u1 = sx, p4_v1 = sy;\n'
     '      if (x1 > x0) {\n'
     '          if (x0 < 0.0f) p4_u0 = sx * (-x0) / (x1 - x0);\n'
     '          if (x1 > 640.0f) p4_u1 = sx * (640.0f - x0) / (x1 - x0);\n'
     '          if (x0 < 0.0f) x0 = 0.0f;\n'
     '          if (x1 > 640.0f) x1 = 640.0f;\n'
     '      }\n'
     '      if (y1 > y0) {\n'
     '          if (y0 < 0.0f) p4_v0 = sy * (-y0) / (y1 - y0);\n'
     '          if (y1 > 448.0f) p4_v1 = sy * (448.0f - y0) / (y1 - y0);\n'
     '          if (y0 < 0.0f) y0 = 0.0f;\n'
     '          if (y1 > 448.0f) y1 = 448.0f;\n'
     '      }\n'
     '    ((MdlEffectScreenVertex *)work.packet)[0].x = x0;\n'),
    ('    ((MdlEffectScreenVertex *)work.packet)[0].u.bits = 0;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[0].v.bits = 0;\n',
     '    ((MdlEffectScreenVertex *)work.packet)[0].u.value = p4_u0;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[0].v.value = p4_v0;\n'),
    ('    ((MdlEffectScreenVertex *)work.packet)[1].u.bits = 0;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[1].v.value = sy;\n',
     '    ((MdlEffectScreenVertex *)work.packet)[1].u.value = p4_u0;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[1].v.value = p4_v1;\n'),
    ('    ((MdlEffectScreenVertex *)work.packet)[2].u.value = sx;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[2].v.bits = 0;\n',
     '    ((MdlEffectScreenVertex *)work.packet)[2].u.value = p4_u1;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[2].v.value = p4_v0;\n'),
    ('    ((MdlEffectScreenVertex *)work.packet)[3].u.value = sx;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[3].v.value = sy;\n'
     '    D_00887310[0](4, work.packet, 4);\n',
     '    ((MdlEffectScreenVertex *)work.packet)[3].u.value = p4_u1;\n'
     '    ((MdlEffectScreenVertex *)work.packet)[3].v.value = p4_v1;\n'
     '    { extern void p4_display_front(int); p4_display_front(1);\n'
     '      D_00887310[0](4, work.packet, 4);\n'
     '      p4_display_front(0); } }\n'),
]
# Issue #62: effCrossfadeCaptureDisplay runs in CrossfadeUpdate before the new frame's scene is drawn (when
# draw_buffer holds only the clear colour), so sampling display_raster through the draw_buffer feedback path
# captured a solid background colour flash instead of the previous frame's displayed image. Also defer capture
# on frameskipped ticks (p4_skipping()): otherwise RwCameraBeginUpdate and Im2D skip silently, leaving the
# crossfade camera texture unallocated in VRAM and flashing solid white during mdlEffectDrawCameraFade.
FIXES["src/promoted/code1_004b.c"] = [
    ('    if (func_003e8120(((CrossfadeWork *)object)->camera) == 0) {\n',
     '    { extern int p4_skipping(void); if (p4_skipping()) return 0; }\n'
     '    if (func_003e8120(((CrossfadeWork *)object)->camera) == 0) {\n'),
    ('    D_00887310_abs[0](rwPRIMTYPETRISTRIP, vertices, 4);\n',
     '    { extern void p4_display_front(int); p4_display_front(1);\n'
     '      D_00887310_abs[0](rwPRIMTYPETRISTRIP, vertices, 4);\n'
     '      p4_display_front(0); }\n'),
]
# Issue #52 / #67: camera-attached EPL 3D models (All-Out Attack, weakness eye-strip cut-ins) were authored for 4:3
# and originally scaled uniformly by viewWindow.x / 640, cropping top/bottom on 16:9. Scale X by the 16:9 width so
# cut-ins reach both screen edges while keeping Y and Z at the 4:3 height scale so nothing is cropped vertically.
FIXES["src/Graphics/Model/mdlEffect_inferred_004acb50.c"] = [
    ('        temp = (width / 640.0f) * scale;\n'
     '        frame.scale.z = temp;\n'
     '        frame.scale.y = temp;\n'
     '        frame.scale.x = temp;\n',
     '        temp = ((near_height * (4.0f / 3.0f)) / 640.0f) * scale;\n'
     '        frame.scale.z = temp;\n'
     '        frame.scale.y = temp;\n'
     '        frame.scale.x = (width / 640.0f) * scale;\n'),
]
FIXES["src/promoted/code1_003c.c"] = [
    ('    self = arg0;\n    func_003e3c20(D_0070AF70, self);\n',
     '    self = arg0;\n    { extern void p4_fx_unmark(void *); p4_fx_unmark(self); }\n    func_003e3c20(D_0070AF70, self);\n'),
]
# b344: this pair's framebuffer alpha is scratch for its immediately following noise draw.
# Build the reader UVs before drawing, so unsupported cases still use the untouched two-pass path.
FIXES["src/Graphics/Effect/effDistortParticle.c"] = [
    ('        u32 primitiveTable;\n',
     '        u32 primitiveTable;\n        DistortVertex p4_mask[4];\n'
     '        extern int p4_cloud_draw(const void *, const void *, void *, unsigned);\n'
     '        memcpy(p4_mask, quad, sizeof p4_mask);\n'),
    ('        ((s32 (**)(s32, DistortVertex *, s32))primitiveTable)[0](4, quad, 4);\n'
     '        mdlEffectEmitTagPair();\n'
     '        ((void (**)(u32, u32))setStateTable)[0](1, *(u32 *)instance->texture);\n'
     '        RpSkyRenderStateSet(2, savedTextureState | 0x10);\n', ''),
    ('        quad[3].v = D_0071458C[uv].coordinate;\n',
     '        quad[3].v = D_0071458C[uv].coordinate;\n'
     '        if (p4_cloud_draw(p4_mask, quad, *(void **)instance->texture, savedTextureState | 0x10)) {\n'
     '            mdlEffectEmitTagPair();\n'
     '            ((void (**)(u32, u32))setStateTable)[0](1, *(u32 *)instance->texture);\n'
     '            RpSkyRenderStateSet(2, savedTextureState | 0x10);\n'
     '        } else {\n'
     '            ((s32 (**)(s32, DistortVertex *, s32))primitiveTable)[0](4, p4_mask, 4);\n'
     '            mdlEffectEmitTagPair();\n'
     '            ((void (**)(u32, u32))setStateTable)[0](1, *(u32 *)instance->texture);\n'
     '            RpSkyRenderStateSet(2, savedTextureState | 0x10);\n'),
    ('        mdlEffectEmitSlotPacket();\n        break;\n', '        }\n        mdlEffectEmitSlotPacket();\n        break;\n'),
]
RETAIL_LITERAL = re.compile(r"(\*\)\s*(?:\([^()\n]*\)\s*\)\s*)?\(?)(0x0{0,2}[5-9][0-9A-Fa-f]{5})\b")  # data and callback pointer casts move with the image
TIMER_CONTROL = re.compile(r"\*\s*\(\s*(?:volatile\s+)?u32\s*\*\s*\)\s*0x100000[123]0")
TIMER0 = re.compile(r"\*\s*\(\s*(?:volatile\s+)?(?:u32|unsigned int|s32|int)\s*\*\s*\)\s*0x10000000")
ASM_STMT = re.compile(r"\b(?:__asm__|asm)\s*(?:volatile|__volatile__)?\s*\(")
EE_ONLY = re.compile(r"\$?\bvf\d|\$?\bvi\d|\$ACC|\$Q\b|\b(?:q?mtc2|q?mfc2|c[tf]c2|lqc2|sqc2|lq|sq|vwaitq|vu\w+|v[a-z]+\d?\.[xyzw]+|p[a-z]{3,6}\d?w?|ei|di|dsll32|dsrl32|prot3w|mt(?:sa|hi1|lo1)|mf(?:hi1|lo1)|sync\.[lp])\b")
COMPILE = "--compile" in sys.argv
PASSES = 20
FLAGS = ["-std=gnu89", "-w", "-ffreestanding", "-fno-builtin", "-fms-extensions", "-fmax-errors=0",
         "-Iinclude", "-Isrc", "-I.", f"-I{ROOT / 'port'}", "-DINCLUDE_ASM(F,N)=", "-DINCLUDE_RODATA(F,N)=", "-include", str(ROOT / "port" / "compat.h")]


def drop_asm_bodies(text):
    """asm <type> name(args) { ... }  ->  <type> name(args);  (the census only needs the prototype)"""
    out, pos = [], 0
    for m in iter(lambda: ASM_FN.search(text, pos), None):
        out.append(text[pos:m.start()] + m.group(1) + ";")
        depth, i = 1, m.end()
        while depth and i < len(text):
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
        pos = i
    return "".join(out) + text[pos:]


VU0_DONE = [0, 0]  # asm statements translated, left as traps
FUNCTION_HEAD = re.compile(r"^[A-Za-z_][^\n;(]*\(([^;{}()]*)\)\s*\{", re.M)


def enclosing_arguments(text, position):
    """Names of the integer arguments of the function around position, in register order."""
    head = None
    for m in FUNCTION_HEAD.finditer(text, max(0, position - 60000), position):
        head = m
    if head is None:
        return ()
    names = []
    for parameter in head[1].split(","):
        parameter = parameter.strip()
        if not parameter or parameter == "void":
            continue
        if re.match(r"(?:const\s+)?(?:f32|float|u_long128)\b(?!\s*\*)", parameter):
            continue  # floats go in FPU registers
        names.append(re.findall(r"\w+", parameter)[-1])
    return names


def trap_ee_asm(text):
    """Inline asm the Allegrex cannot run becomes C (psp_vu0.py) or else a runtime trap naming file and line."""
    out, pos = [], 0
    for m in ASM_STMT.finditer(text):
        if m.start() < pos:
            continue
        depth, i, quoted = 1, m.end(), False
        while depth and i < len(text):
            c = text[i]
            if c == '"' and text[i - 1] != "\\":
                quoted = not quoted
            elif not quoted:
                depth += {"(": 1, ")": -1}.get(c, 0)
            i += 1
        if EE_ONLY.search(text[m.end():i]):
            newlines = text.count("\n", m.start(), i)  # keep line numbers: errors map back to the decomp
            inner = text[m.end():i - 1].replace("\\\n", "\n")
            # A following volatile reload names the local behind MWCC's fixed stack output slot.
            following = re.match(r";\s*(?:/\*.*?\*/\s*)*([^;]*);", text[i:i + 1200], re.S)
            # b165: also without volatile (FallingFunnelWindPackColors, the Flash*PackColors: Megidolaon's colours)
            output = re.search(r"\*\s*\(\s*(?:volatile\s+)?(?:s32|u32)\s*\*\s*\)\s*&\s*(\w+)", following[1]) if following else None
            if output and len(re.findall(r"\$(?:sp|29)\b", inner)) == 1:
                inner = re.sub(r"(\bsw\s+\$\w+,\s*)(?:0x[0-9a-fA-F]+|\d+)\(\$(?:sp|29)\)", lambda match: match[1] + output[1], inner)
            translated = translate_vu0(inner, enclosing_arguments(text, m.start()))
            if translated:
                VU0_DONE[0] += 1
                out.append(text[pos:m.start()] + translated + ("\\\n" if "\\\n" in text[m.start():i] else "\n") * newlines)
                pos = i
                continue
            VU0_DONE[1] += 1
            in_macro = "\\\n" in text[m.start():i]
            file_scope = m.start() == 0 or text[m.start() - 1] == "\n"
            trap = "" if file_scope else "P4_EE_ASM()"
            out.append(text[pos:m.start()] + trap + ("\\\n" if in_macro else "\n") * newlines)
            pos = i
            if file_scope and text[pos:pos + 1] == ";":
                pos += 1
    return "".join(out) + text[pos:]


# b113: the Get...Vec accessors too (mdlEffectGetPositionVec): every caller declares them void, so with the hidden
# struct return the output pointer arrived in a2 and the PSP faulted storing to 0x6B (an event effect after a bustup).
QUAD_SETTERS = re.compile(r"\b(?:u_long128|s128|u128)(\s+\w*(?:Set|Store|Copy|InitParticleState|Get\w*Vec)\w*\s*\()")
QUAD_SETTER_BODY = re.compile(r"\bvoid\s+\w*(?:Set|Store|Copy|InitParticleState|Get\w*Vec)\w*\s*\([^;{)]*\)\s*\{")
QUAD_SETTER_RETURN = re.compile(r"\breturn\s+([^;]+);")
QUAD_ASSIGNMENT = re.compile(r"(?<![=!<>])=(?!=)")


# The quad loaders are defined to return a 128-bit value (a struct here: hidden first argument) and most callers say so,
# but effDistortParticle.c and effPolygonTrack.c declare them void: those calls passed the output where the callee
# reads the instance. Give them the real return type (b114).
QUAD_LOADERS_VOID = re.compile(r"\bextern\s+void(\s+mdlEffectLoadQuad[AB]\s*\()")


def quad_loaders_return(text):
    return QUAD_LOADERS_VOID.sub(r"extern struct p4_q\1", text)


def void_quad_setters(text):
    """A struct return takes a hidden first argument here, but retail's quad setters go through tables of plain calls
    and return the quad only in passing: they become void."""
    if not QUAD_SETTERS.search(text):
        return text

    def drop_value(match):
        value = match[1]
        # Some setters do their only store in the return expression (fix from MeMeNT0xMoRii's fork).
        if QUAD_ASSIGNMENT.search(value):
            return f"{{ {value}; return; }}"
        return "return;"

    text = QUAD_SETTERS.sub(r"void\1", text)
    out, pos = [], 0
    for m in QUAD_SETTER_BODY.finditer(text):
        depth, i = 1, m.end()
        while depth:
            depth += {"{": 1, "}": -1}.get(text[i], 0)
            i += 1
        out.append(text[pos:m.end()] + QUAD_SETTER_RETURN.sub(drop_value, text[m.end():i]))
        pos = i
    return "".join(out) + text[pos:]


# An EE register holds 64 bits, so decompiled code calls many int arguments s64. Here an s64 takes a register pair and
# shifts every argument after it, against both the real definition and reassembled retail code: they become 32-bit.
PROTOTYPE = re.compile(r"^([ \t]*(?:(?:extern|static)[ \t]+)?[A-Za-z_][\w \t*]*?[ \t*](\w+)[ \t]*\()([^;{}()]*)(\)[ \t]*(?:;|\{|$))", re.M)
WIDE_PARAMETER = re.compile(r"\b([su])64\b(?![ \t]*\*)")
REALLY_64_BIT = {"gsPackGifTag", "mdlEffectEmitValuePacket", "dpsub", "RunningStatAdd", "RFMAI_CnvS64toU32plusU32", "sprintf",
                 # b165: an s64 that carries two floats (x low, y high; callers pass *(s64 *)&vec2). Narrowed, y was
                 # lost: the minimap's player arrow drew at y ~0, above the map.
                 "mapSymbolMarkerDraw", "taskRecordSetPosition", "H_Dbprt_FmtAt", "sflDataDrawPersonaPanel",
                 "sflDataDrawByteValuePanel", "sflDataDrawNumberValue", "sflDataDrawTitledIcon", "sflDataDrawLevelBadge",
                 # Item cursor and Persona layout pass packed screen coordinates by value (MeMeNT0xMoRii's fork).
                 "radarDrawSpritePair", "shdPersonaDrawNamePlate", "shdPersonaDrawFramePair",
                 "shdPersonaDrawExpRow", "shdPersonaDrawArcanaBadge", "shdPersonaDrawLevelDigits",
                 "shdPersonaDrawPanelSprites", "radarDrawPalettePair", "radarDrawPaletteSet", "radarDrawItemCard",
                 # Social Stats draw calls too (P4-052, MeMeNT0xMoRii's fork).
                 "radarDrawNumber", "radarDrawSegment", "datGridEffectDrawStrip",
                 # Issues #30/#44: Shuffle Time's card-match grid passes the D-pad direction and the cursor card's
                 # screen point as packed floats. Narrowed, only x reached btlShuffleSeq4Dist and y was read from
                 # stack garbage: the cursor never moved.
                 "btlShuffleSeq4Dist"}


def narrow_parameters(text):
    def narrow(m):
        return m[0] if m[2] in REALLY_64_BIT else m[1] + WIDE_PARAMETER.sub(r"\g<1>32", m[3]) + m[4]
    return PROTOTYPE.sub(narrow, text)


# b775 field 20 reload crash (p4crash_b770_f20.txt): bus error at Cmd_PlaceFieldResource+0x258,
# lwc1 332(s0) with s0 = 0. The script asked to place a resource at a placement id that list 14 does not hold; the
# search leaves the record NULL and every case reads ->heading / ->placement through it. On the PS2 that read lands in
# low memory and places the model with whatever is there; on the PSP it is a bus error. Not a memory-pool fault: the
# retail command has no NULL check. Now the model stays where it is and the ids are logged.
FIXES["src/Kosaka/k_command.c"] = FIXES.get("src/Kosaka/k_command.c", []) + [
    ("        placementRecord = (ResrcRecord *)placement;\n",
     "        placementRecord = (ResrcRecord *)placement;\n"
     "        if (placementRecord == 0) {\n"
     "            extern void p4_log(const char *format, ...);\n"
     "            static s32 p4PlaceMissing;\n"
     "            if (p4PlaceMissing++ < 16)\n"
     "                p4_log(\"TRACE place field resource %05x: placement %d not in list 14, left in place\\n\", resourceId, placementId);\n"
     "            return 1;\n"
     "        }\n"),
]


# Edits to inline asm itself: applied before trap_ee_asm translates it (FIXES run after).
ASM_FIXES = {
    # b165: the ring colour pack keeps temporaries in the retail frame, colourStack at sp + 0x40: name the array.
    "src/Graphics/Effect/effPolygonRing.c": [
        ('"sw          %1, 0x44($sp)       \\n"', '"sw          %1, 4(%3)           \\n"'),
        ('"addiu       $2, $sp, 0x44       \\n"', '"addiu       $2, %3, 4           \\n"'),
        ('"sw          $3, 0x40($sp)       \\n"', '"sw          $3, 0(%3)           \\n"'),
        (': "r"(baseColor), "r"((u32)value), "f"(scale)\n        : "$2", "$3", "memory");',
         ': "r"(baseColor), "r"((u32)value), "f"(scale), "r"(colourStack)\n        : "$2", "$3", "memory");'),
        # RingUpdateLineSegment (0x00499a30): the same pack with colourStack at sp + 0x50.
        ("sw %1, 0x54($sp)", "sw %1, 4(%3)"),
        ("addiu $2, $sp, 0x54", "addiu $2, %3, 4"),
        ("sw $3, 0x50($sp)", "sw $3, 0(%3)"),
        ('"r"(baseColor), "r"(sampledColor), "f"(scale)', '"r"(baseColor), "r"(sampledColor), "f"(scale), "r"(colourStack)'),
    ],
    # mdlEffectResolveChildOffset (0x00486840): $f0 only carries a zero or the Q bits; the Q length goes to values[],
    # retail's sp + 64. The .word is vsqrt Q, vf2x.
    "src/Graphics/Model/mdlEffect_inferred_00486780.c": [
        ("mtc1 $zero, $f0", "nop"),
        ("mfc1 %0, $f0", "or %0, $zero, $zero"),
        ("mfc1 $2, $f0", "or $2, $zero, $zero"),
        (".word 0x4a0203bd", "vsqrt $Q, $vf2x"),
        ("mtc1 $2, $f0", "nop"),
        ("sw $2, 64($sp)", "sw $2, 0(%0)"),
        ("sw $2, 68($sp)", "sw $2, 4(%0)"),
        ("sw $2, 72($sp)", "sw $2, 8(%0)"),
        ('            :\n            : "$2", "$f0", "$vf2", "$vf10", "Q", "memory");',
         '            : "r"(values)\n            : "$2", "$f0", "$vf2", "$vf10", "Q", "memory");'),
    ],
    # mdlEffectMultiplyPaletteColorVU (0x004ae2f0): the 1/255 scale is the small-data float at gp - 0x7e0c.
    "src/Graphics/Model/mdlEffect_inferred_004ae2f0.c": [
        ("lwc1 $f0, -0x7e0c($gp)", "nop"),
        ("mfc1 $2, $f0", "lw $2, fGpffff81f4"),
        ("mfc1 $3, $f0", "lw $3, fGpffff81f4"),
        ("lw $3, -0x7e0c($gp)", "lw $3, fGpffff81f4"),
    ],
    # mdlEffectCatmullRomVU: work[] is the frame at sp (tangents at 0x50/0x60), points arrives in a0.
    # enclosing_arguments cannot name `u8 (*points)[16]`, so both become operands.
    "src/Graphics/Model/mdlEffect.c": [
        ('0x0($a1)            \\n"\n      ".set reorder"\n      :\n      :',
         '0x0($a1)            \\n"\n      ".set reorder"\n      :\n      : "r"(work), "r"(points)'),
        ('$vf12        \\n"\n      ".set reorder"\n      :\n      :',
         '$vf12        \\n"\n      ".set reorder"\n      :\n      : "r"(work), "r"(points)'),
        ("0x0($a2)", "0x60(%0)"),
        ("0x0($a1)", "0x50(%0)"),
        ("($a0)", "(%1)"),
        ("$sp", "%0"),
    ],
    # Issue #49 / P3P 002c89a8 kind 2: native animated particle colour preparation (port/particle_animated.h).
    "src/Graphics/Effect/effParticle.c": [
        ('                            u32 particleColor = entry->color;\n'
         '                            u32 animationColor;\n'
         '                            f32 colorScale = fGpffff8044;\n',
         '                            extern int p4_particle_animated_color(u32, u32, f32, f32, u32 *);\n'
         '                            if (!p4_particle_animated_color(entry->color, animation.color, fGpffff8044, 255.0f, (u32 *)colorLock.data)) {\n'
         '                            u32 particleColor = entry->color;\n'
         '                            u32 animationColor;\n'
         '                            f32 colorScale = fGpffff8044;\n'),
        ('                            u32 particleColor = entry->color;\n'
         '                            u32 animationColor;\n'
         '                            __asm__ volatile',
         '                            extern int p4_particle_animated_color(u32, u32, f32, f32, u32 *);\n'
         '                            if (!p4_particle_animated_color(entry->color, animation.color, colorScale, colorByteScale, (u32 *)colorLock.data)) {\n'
         '                            u32 particleColor = entry->color;\n'
         '                            u32 animationColor;\n'
         '                            __asm__ volatile'),
        ('                            *(s32*)colorLock.data = (s32)particlePackAnimatedColor();\n',
         '                            *(s32*)colorLock.data = (s32)particlePackAnimatedColor();\n                            }\n'),
        ('                            *(s32*)colorLock.data = (s32)particlePackAnimatedColorTransformed(colorByteScale);\n',
         '                            *(s32*)colorLock.data = (s32)particlePackAnimatedColorTransformed(colorByteScale);\n                            }\n'),
    ],
    # Issue #49: native effect quaternion math (effMisc.c) and trail color step+pack (mdlEffect_inferred_0048a980.c)
    # placed in ASM_FIXES so trap_ee_asm still translates the retained fallback __asm__ bodies.
    "src/Graphics/Effect/effMisc.c": [
        ('void effMiscQuatMultiplyVU(void)\n{\n    __asm__ volatile (',
         'void effMiscQuatMultiplyVU(void)\n{\n    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(0, 0.0f, 0.0f, 0.0f, &p4chk)) return;\n    __asm__ volatile ('),
        ('        : "vf2", "ACC", "memory"\n    );\n}',
         '        : "vf2", "ACC", "memory"\n    );\n    p4_effect_math_finish(0, p4chk);\n}'),
        ('void effMiscNormalizeVU(void)\n{\n    __asm__ volatile (',
         'void effMiscNormalizeVU(void)\n{\n    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(1, 0.0f, 0.0f, 0.0f, &p4chk)) return;\n    __asm__ volatile ('),
        ('        : "vf2", "vf3", "ACC", "Q", "memory"\n    );\n}',
         '        : "vf2", "vf3", "ACC", "Q", "memory"\n    );\n    p4_effect_math_finish(1, p4chk);\n}'),
        ('void effMiscBuildRotationVU(void)\n{\n    __asm__ volatile (',
         'void effMiscBuildRotationVU(void)\n{\n    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(2, 0.0f, 0.0f, 0.0f, &p4chk)) return;\n    __asm__ volatile ('),
        ('        : "vf1", "vf2", "vf3", "vf4", "vf5", "vf6", "vf28", "vf29", "vf30", "vf31", "ACC", "memory"\n    );\n}',
         '        : "vf1", "vf2", "vf3", "vf4", "vf5", "vf6", "vf28", "vf29", "vf30", "vf31", "ACC", "memory"\n    );\n    p4_effect_math_finish(2, p4chk);\n}'),
        ('    halfAngle = -angleX * 0.5f;\n',
         '    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(3, angleX, angleY, angleZ, &p4chk)) return;\n    halfAngle = -angleX * 0.5f;\n'),
        ('        : "r" (&quaternion)\n        : "vf10", "memory"\n    );\n}',
         '        : "r" (&quaternion)\n        : "vf10", "memory"\n    );\n    p4_effect_math_finish(3, p4chk);\n}'),
        ('void effMiscRotateXVU(f32 angle)\n{\n    RwMatrix matrix;',
         'void effMiscRotateXVU(f32 angle)\n{\n    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(4, angle, 0.0f, 0.0f, &p4chk)) return;\n    RwMatrix matrix;'),
        ('    matrix.at.z = cosine;\n\n    __asm__ volatile (\n        ".set noreorder          \\n"\n        "lqc2 vf28, 0(%0)        \\n"\n        "lqc2 vf29, 16(%0)       \\n"\n        "lqc2 vf30, 32(%0)       \\n"\n        "lqc2 vf31, 48(%0)       \\n"\n        ".set reorder"\n        :\n        : "r" (&matrix)\n        : "vf28", "vf29", "vf30", "vf31", "memory"\n    );\n}',
         '    matrix.at.z = cosine;\n\n    __asm__ volatile (\n        ".set noreorder          \\n"\n        "lqc2 vf28, 0(%0)        \\n"\n        "lqc2 vf29, 16(%0)       \\n"\n        "lqc2 vf30, 32(%0)       \\n"\n        "lqc2 vf31, 48(%0)       \\n"\n        ".set reorder"\n        :\n        : "r" (&matrix)\n        : "vf28", "vf29", "vf30", "vf31", "memory"\n    );\n    p4_effect_math_finish(4, p4chk);\n}'),
        ('    angle_p = angle;\n    axis_p = axis;\n    matrix_p = matrix;\n',
         '    { extern int p4_effect_axis_angle_matrix(f32, const void *, void *); if (p4_effect_axis_angle_matrix(angle, axis, matrix)) return; }\n'
         '    angle_p = angle;\n    axis_p = axis;\n    matrix_p = matrix;\n'),
        ('void effMiscRotateYVU(f32 angle)\n{\n    RwMatrix matrix;',
         'void effMiscRotateYVU(f32 angle)\n{\n    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(5, angle, 0.0f, 0.0f, &p4chk)) return;\n    RwMatrix matrix;'),
        ('        : "vf24", "vf25", "vf26", "vf27", "memory"\n    );\n}',
         '        : "vf24", "vf25", "vf26", "vf27", "memory"\n    );\n    p4_effect_math_finish(5, p4chk);\n}'),
        ('void effMiscCombineRotationVU(void)\n{\n    __asm__ volatile (',
         'void effMiscCombineRotationVU(void)\n{\n    extern int p4_effect_math_begin(int, float, float, float, int *);\n'
         '    extern void p4_effect_math_finish(int, int);\n'
         '    int p4chk = 0; if (p4_effect_math_begin(6, 0.0f, 0.0f, 0.0f, &p4chk)) return;\n    __asm__ volatile ('),
        ('        : "vf28", "vf29", "vf30", "vf31", "ACC", "memory"\n    );\n}',
         '        : "vf28", "vf29", "vf30", "vf31", "ACC", "memory"\n    );\n    p4_effect_math_finish(6, p4chk);\n}'),
    ],
    "src/Graphics/Model/mdlEffect_inferred_0048a980.c": [
        ('            effectVuLoad10((EffectVuVector *)&colorVector);\n'
         '            effectVuLoad11((EffectVuVector *)&colorStep);\n'
         '            __asm__ volatile("vadd.xyzw $vf10, $vf10, $vf11" : : : "$vf10");\n'
         '            effectVuStore10((EffectVuVector *)&colorVector);\n'
         '            __asm__ volatile(\n'
         '                "qmtc2.ni %2, $vf2\\n"\n'
         '                "vmulx.xyzw $vf10, $vf10, $vf2x\\n"\n'
         '                "vftoi0.xyzw $vf10, $vf10\\n"\n'
         '                "qmfc2.ni %0, $vf10\\n"\n'
         '                "ppach %0, $0, %0\\n"\n'
         '                "ppacb %0, $0, %0\\n"\n'
         '                "sw %0, packedTmp\\n"\n'
         '                : "=r"(colorTransfer), "=m"(packedTmp)\n'
         '                : "r"(255.0f)\n'
         '                : "$vf2", "$vf10");\n',
         '            { extern int p4_trail_color_step_pack(void *, const void *, u32 *);\n'
         '              if (!p4_trail_color_step_pack(&colorVector, &colorStep, &packedTmp)) {\n'
         '                effectVuLoad10((EffectVuVector *)&colorVector);\n'
         '                effectVuLoad11((EffectVuVector *)&colorStep);\n'
         '                __asm__ volatile("vadd.xyzw $vf10, $vf10, $vf11" : : : "$vf10");\n'
         '                effectVuStore10((EffectVuVector *)&colorVector);\n'
         '                __asm__ volatile(\n'
         '                    "qmtc2.ni %2, $vf2\\n"\n'
         '                    "vmulx.xyzw $vf10, $vf10, $vf2x\\n"\n'
         '                    "vftoi0.xyzw $vf10, $vf10\\n"\n'
         '                    "qmfc2.ni %0, $vf10\\n"\n'
         '                    "ppach %0, $0, %0\\n"\n'
         '                    "ppacb %0, $0, %0\\n"\n'
         '                    "sw %0, packedTmp\\n"\n'
         '                    : "=r"(colorTransfer), "=m"(packedTmp)\n'
         '                    : "r"(255.0f)\n'
         '                    : "$vf2", "$vf10");\n'
         '              } }\n'),
    ],
}


# From the persona4-portable fork (b651, MIT): footstep cues on a marker crossing (port/field_footstep.h).
def bind_field_footsteps(text):
    start = text.index('/* Select an ambient surface cue')
    stop = text.index('\n#pragma push', start)
    original = text[start:stop]
    declarations, _ = original.split('    motionState = ', 1)
    terrain = original[original.index('    position = (f32 *)'):original.index('    switch (mode)')]
    body = '''    motionState = ((MdlFileModel *)model)->type;
    animation = mdlGetLayerAnimation(model, 0);
    animationFrame = mdlGetLayerWeight(model, 0);
    if (((s32 *)iGpffff9db0)[0] >= 200) {
        return;
    }
    int first = 0, second = 0;
    if (mode == 1) {
        if (motionState == 9 && animation == FldMoveAnimPrimary(mode)) {
            first = 7; second = 21;
        } else if ((motionState == 9 || motionState == 1) && animation == FldMoveAnimSecondary(mode)) {
            first = 9; second = 19;
        }
    } else if (motionState == 1 && animation == FldMoveAnimSecondary(mode)) {
        first = 8; second = 18;
    }
    if (!fldCrossedFootsteps(id, model, animation, animationFrame, first, second))
        return;
    if (mode != 1 && K_FldEvent_ArePosWithinDist(&((RainMatrix *)mdlGetMatrix(model))->pos,
                                &((RainMatrix *)mdlGetMatrix(D_007EFA00[0]))->pos, 1600.0f) == 0)
        return;
    if (mode == 8) {
        fldPlayAmbientCue(id, 2, 0x18);
        return;
    }
''' + terrain + '''    fldPlayAmbientCue(id, mode == 1 ? 1 : 2, area * 4);
}
'''
    text = text[:start] + declarations + body + text[stop:]
    text = text.replace('    memset(&iGpffffb310, 0, 4);',
                        '    memset(&iGpffffb310, 0, 4);\n    memset(footstepClocks, 0, sizeof(footstepClocks));', 1)
    return text.replace('// FUN_00182390\n',
                        f'#include "{(ROOT / "port/field_footstep.h").as_posix()}"\n\n// FUN_00182390\n', 1)


def chkmem_no_null_write(text):
    """chkmemAllocate / chkmemAllocAligned: when malloc fails retail asserts (nonfatal here) and then writes the header
    through NULL. Return 0 instead, the lock given back; the stream readers handle a failed allocation. chkmemAllocate's
    size rounding (size + 0x37) wraps past 0xffffffc8. (persona4-portable fork, b651)"""
    null_check = "    if (block == NULL) {\n        kAssertFail(D_007104E0, 0x4BA);\n    }"
    first = text.index(null_check, text.index("s32 chkmemAllocate(u32 size)"))
    text = text[:first] + "    if (block == NULL) {\n        if (lock != 0) func_0042ba70();\n        return 0;\n    }" + text[first + len(null_check):]
    second = text.index(null_check, text.index("s32 chkmemAllocAligned("))
    text = text[:second] + "    if (block == NULL)\n        return 0;" + text[second + len(null_check):]
    head = "    lock = func_0042ba20();\n    if (size == 0) {"
    assert text.count(head) == 1
    return text.replace(head, "    lock = func_0042ba20();\n    if (size > 0x7fffffc8u) {\n        if (lock != 0) func_0042ba70();\n        return 0;\n    }\n    if (size == 0) {")


def native_ui(text, rel):
    """Retain the stock body as fallback; compact variants share its P4 calculations."""
    names = {"src/frFontRaster.c": "frFontRasterDrawGlyph", "src/Kernel/sdkSpr.c": "sdkSpriteDraw"}
    if rel not in names:
        return text
    name = names[rel]
    match = re.search(rf"^(?:s32|void) {name}\([^;{{}}]*\)\s*\{{", text, re.M)
    assert match, (rel, name)
    end = text.index('\n}', match.end()) + 2
    body = text[match.start():end]
    clone = 'static ' + body.replace(name + '(', 'p4_native_' + name + '(', 1)
    if name == 'frFontRasterDrawGlyph':
        a, b = clone.index('    originX ='), clone.index('p4_font_cache_:')
        geometry = clone[a:b].replace('    opacity = rgba & 0xFF;\n', '')
        geometry = geometry.replace('    reciprocal = 1.0f / ((RwCamera *)(u32)kwlnGetCamera())->nearPlane;\n', '')
        clone = clone[:a] + '    opacity = rgba & 0xFF;\n' + clone[b:]
        clone = clone.replace('    if (p4_font_skip_) goto p4_font_cache_;\n', '')
        clone = clone.replace('f32 vertices[64];', 'P4UiVertex vertices[4];')
        clone = clone.replace('    memset(vertices, 0, 0x100);', geometry)
        a, b = clone.index('    while (vertexIndex < 4)'), clone.index('p4_font_bind_:')
        clone = clone[:a] + '''    while (vertexIndex < 4) {
        P4UiVertex *v = &vertices[vertexIndex];
        v->u.els.screen.x = corners[vertexIndex * 2];
        v->u.els.screen.y = corners[vertexIndex * 2 + 1];
        v->u.els.screen.z = depthZ;
        v->u.els.u = texture.coordinates[vertexIndex * 2];
        v->u.els.v = texture.coordinates[vertexIndex * 2 + 1];
        p4_ui_colour(v, redShifted, greenShifted, blueShifted, opacity);
        vertexIndex++;
    }
''' + clone[b:]
        clone = clone.replace('D_00887310[0](4, vertices, 4);', 'p4_ui_quad_draw(vertices);')
        bind = 'D_00887300[0](1, ((FrFontRasterEntry *)raster)->texture);'
        assert bind in clone
        clone = clone.replace(bind, 'if (p4_ui_native) p4_ui_raster((void *)((FrFontRasterEntry *)raster)->texture);\n    else ' + bind)
        dispatch = ('\n    if (p4_ui_font) return p4_native_frFontRasterDrawGlyph('
                    'x, y, depth, glyph, palette, width, height, rgba);\n')
    else:
        initial = body[body.index('    if (setStates != 0)'):body.index('    rasterIndex =')]
        sky = body[body.index('    if (setStates != 0)', body.index('    rasterIndex =')):body.index('    /* With a null initial raster')]
        a = body.index('    if ((((SdkSpriteRecord *)sdkSpriteTableRecord(sample))->flags & 8) == 0)')
        bind = body[a:body.index('    render =', a)]
        state_only = '''void p4_calendar_sprite_state(void *pack, unsigned record)
{
    SdkSpriteSample temporary = {0};
    u8 *sample = (u8 *)&temporary;
    s32 setStates = 1, rasterIndex;
    s32 (**states)(RwRenderState, void *);
    temporary.packAddress = (u32)pack;
    temporary.recordIndex = record;
''' + initial + '    rasterIndex = ((SdkSpriteRecord *)sdkSpriteIndexedRecord(sample))->rasterIndex;\n' + sky + bind + '}\n\n'
        direct = '''    p4_ui_sprite_state(
        (((SdkSpriteRecord *)sdkSpriteTableRecord(sample))->flags & 8) ? 0 : SDK_SPRITE_RASTERS(sample)[rasterIndex],
        ((SdkSpriteRecord *)sdkSpriteTableRecord(sample))->renderFlags, setStates);
'''
        # State-only calendar calls must leave exactly the same readable state as drawn sprites.
        state_only = state_only.replace(initial, '').replace(sky, '')
        state_only = state_only.replace(bind, '    if (p4_ui_native) {\n' + direct + '        return;\n    }\n' + initial + sky + bind)
        clone = clone.replace(initial, initial.replace('if (setStates != 0)', 'if (!p4_ui_native && setStates != 0)'))
        clone = clone.replace(sky, sky.replace('if (setStates != 0)', 'if (!p4_ui_native && setStates != 0)'))
        clone = clone.replace(bind, '    if (p4_ui_native) {\n' + direct + '    } else {\n' + bind + '    }\n')
        for raster in ('SDK_SPRITE_RASTERS(sample)[rasterIndex]', 'NULL'):
            call = f'states[0](1, {raster});'
            clone = clone.replace(call, f'if (p4_ui_native) p4_ui_raster({raster}); else {call}')
        clone = clone.replace('SdkSpriteVertex vertices[4];', 'P4UiVertex vertices[4];')
        clone = clone.replace('SdkSpriteVertex *vertex =', 'P4UiVertex *vertex =')
        clone = clone.replace('    reciprocalZ = 1.0f / ((RwCamera *)(u32)kwlnGetCamera())->nearPlane;\n', '')
        clone = clone.replace('            vertex->u.els.reciprocalZ = reciprocalZ;\n', '')
        clone = clone.replace('sdkSpriteVertexSetColor(', 'p4_ui_colour(')
        clone = clone.replace('sdkSpritePositionQuad(', 'p4_ui_position(')
        clone = clone.replace('render[0](4, vertices, 4);', 'p4_ui_quad_draw(vertices);')
        dispatch = ("\n    if (p4_ui_sprite && SDK_SPRITE_RASTERS(sample)["
                    "((SdkSpriteRecord *)sdkSpriteIndexedRecord(sample))->rasterIndex]) {\n"
                    "        p4_native_sdkSpriteDraw(sample, setStates); return;\n    }\n")
    header = f'#include "{(ROOT / "port/ui_quad.h").as_posix()}"\n'
    original = body[:match.end() - match.start()] + dispatch + body[match.end() - match.start():]
    return header + text[:match.start()] + (state_only if name == 'sdkSpriteDraw' else '') + clone + '\n\n' + original + text[end:]


def shim(text, rel=""):
    for old, new in ASM_FIXES.get(rel, ()):
        assert old in text, (rel, old)
        text = text.replace(old, new)
    # scr_internal.h defines a 32-bit result; stale s64 prototypes shift arguments of unprototyped calls.
    text = re.sub(r"\bs64(\s+scrGetParamInt\s*\()", r"s32\1", text)
    text = MODE_TI_TYPEDEF.sub(r"typedef struct p4_q \1;", trap_ee_asm(drop_asm_bodies(void_quad_setters(quad_loaders_return(narrow_parameters(text))))))
    text = INT128.sub("struct p4_q", MODE_TI.sub("", text))
    text = SECTION_ATTR.sub("", text)
    text = RETAIL_LITERAL.sub(lambda m: f"{m[1]}{int(m[2], 16) + K:#x}", text)
    text = TIMER_CONTROL.sub("P4_T0_CONTROL", text)
    text = TIMER0.sub("P4_T0_COUNT", text)
    for name in DROP_LOCAL.get(rel, ()):
        text = re.sub(rf"^[ \t]+extern[^;{{]*\b{name}\s*\([^;]*;.*$", "", text, flags=re.M)
    for old, new in FIXES.get(rel, ()):
        assert old in text, (rel, old)
        text = text.replace(old, new)
    # D_00713D14/18 are lanes y/z of the 16-byte VU scratch vector D_00713D10. As distinct extern objects GCC may
    # load them before the translated sqc2 store to D_00713D10 (fix from MeMeNT0xMoRii's fork, f4131b7).
    if "D_00713D10" in text:
        for label, lane in (("D_00713D14", 1), ("D_00713D18", 2)):
            text = text.replace(label + "[0]", f"D_00713D10[{lane}]")
            text = re.sub(r"(?<=\))" + label + r"\b", f"((u8 *)D_00713D10 + {4 * lane})", text)
    # (s64)(x << 0x30) >> 0x30 sign-extends x's low half. Once narrow_parameters makes x an s32 the shift is wider than
    # its type (cmmCommunityForArcana, fclCombineFadePanelSprite/CursorArrow). The cast says the same for any x.
    text = re.sub(r"\(s64\)\s*\((\w+) << 0x30\) >> 0x30", r"(s16)\1", text)
    text = re.sub(r"\(s64\)\s*\((\w+) << 0x38\) >> 0x38", r"(s8)\1", text)
    if rel == "src/Kernel/sdkChkmem.c":
        text = chkmem_no_null_write(text)
    if rel == "src/Yajima/y_misc_inferred_00182310.c":
        text = bind_field_footsteps(text)
    return native_ui(text, rel)


def regime_flags():
    """Include paths and defines per compiler regime, from the decomp's own version_flags.txt."""
    flags = {}
    for line in (DECOMP / "config" / "version_flags.txt").read_text(encoding="utf-8").splitlines():
        words = line.split()
        if words and not line.startswith("#"):
            flags.setdefault(words[0], []).extend(w for w in words[1:] if w.startswith(("-I", "-D")))
    return flags


REGIMES = regime_flags()


def mirror():
    shutil.rmtree(OUT, ignore_errors=True)
    for tree in ("src", "include"):
        for p in (DECOMP / tree).rglob("*"):
            if p.suffix in (".c", ".h", ".inc", ".def", ".rpe"):
                dst = OUT / p.relative_to(DECOMP)
                dst.parent.mkdir(parents=True, exist_ok=True)
                dst.write_text(shim(p.read_text(encoding="utf-8", errors="replace"), p.relative_to(DECOMP).as_posix()), encoding="utf-8")


def group(rel):
    parts = rel.split("/")
    if len(parts) > 2:
        if parts[1] in ("rw", "renderware"):
            return "RW"
        if parts[1] in ("cri", "sce", "middleware"):
            return parts[1].upper()
    return "FIRST"


def unit_flags(rel):
    if rel.startswith("src/cri/re4/"):
        return REGIMES["eegcc296re4"]
    return {"RW": REGIMES["cw3.0.1b119"], "CRI": REGIMES["eegcc296"]}.get(group(rel), [])


def check(rel):
    obj = OBJ / (rel.replace("/", "__")[:-2] + ".o")
    mode = ["-c", "-O2", "-G0", "-fno-strict-aliasing", "-o", str(obj)] if COMPILE else ["-fsyntax-only"]
    r = subprocess.run([str(GCC), *mode, *FLAGS, *unit_flags(rel), rel],
                       cwd=OUT, capture_output=True, text=True, errors="replace")
    return rel, ERROR.findall(r.stderr), r.returncode


def statement_end(lines, start):
    """Index of the line that ends the declaration starting at lines[start], or None if it is a definition."""
    for i in range(start, min(start + 12, len(lines))):
        code = lines[i].split("//")[0]
        if "{" in code:
            return None
        if ";" in code:
            return i
    return None


def top_level_before(lines, line):
    """First line of the top-level item that holds lines[line]."""
    at = line
    while at and not (lines[at - 1].startswith("}") or (lines[at - 1][:1].strip() and lines[at - 1].rstrip().endswith(";"))):
        at -= 1
    return at


def relabel(lines, line, name):
    """Keep a TU's own prototype: same symbol through an asm label, private C name where it is in scope.

    A block-scope prototype is renamed for its function only, as MWCC scopes it. Returns the first changed line."""
    end = statement_end(lines, line)
    if end is None:
        return None
    real = re.sub(r"__tu\d+$", "", name)
    if "__asm__" not in "".join(lines[line:end + 1]):
        code, semi, rest = lines[end].partition(";")
        lines[end] = f'{code} __asm__("{real}"){semi}{rest}'
    rename = [f"#undef {real}", f"#define {real} {real}__tu{line}"]
    if lines[line][:1].isspace():
        at = top_level_before(lines, line)
        close = next((i for i in range(end, len(lines)) if lines[i].startswith("}")), len(lines) - 1)
        lines[close + 1:close + 1] = [f"#undef {real}"]
        lines[at:at] = rename
        return at
    lines[line:line] = rename
    return line


def local_prototypes(lines, name):
    """Lines of every block-scope extern prototype of name."""
    real = re.sub(r"__tu\d+$", "", name)
    return [i for i, s in enumerate(lines) if s[:1].isspace() and re.search(rf"\bextern\b.*\b{real}\s*\(", s)]


def rename_definition(lines, line, name, static):
    """A definition that disagrees with an earlier prototype: compile it privately, publish the symbol with .set."""
    real = re.sub(r"__tu\d+$", "", name)
    close = next((i for i in range(line, len(lines)) if lines[i].startswith("}")), None)
    if close is None:
        return None
    private = f"{real}__def{line}"
    publish = "" if static else rf".globl {real}\n"
    lines[close + 1:close + 1] = [f"#undef {real}", rf'__asm__("{publish}.set {real}, {private}\n");']
    lines[line:line] = [f"#undef {real}", f"#define {real} {private}"] + (["__attribute__((used))"] if static else [])
    return line


def repair(results):
    """One pass over the mirror; returns the files changed. Bottom-up so earlier line numbers stay right."""
    changed = set()
    for rel, errors, rc in results:
        if not rc or not rel.endswith(".c"):
            continue
        path = OUT / rel
        lines = path.read_text(encoding="utf-8").split("\n")
        todo = set()
        for f, n, msg in errors:
            if f != rel:
                continue
            conflict = re.match(r"conflicting types for '([^']+)'", msg)
            implicit = re.match(r"incompatible implicit declaration of function '([^']+)'", msg)
            static = re.match(r"static declaration of '([^']+)' follows", msg)
            if conflict:
                todo.add((int(n) - 1, conflict[1]))
            elif static:
                todo.add((int(n) - 1, static[1]))
            elif implicit:
                todo.update((i, implicit[1]) for i in local_prototypes(lines, implicit[1]))
        floor = len(lines)
        for line, name in sorted(todo, reverse=True):
            if line < floor:  # a rename above moved everything below it: the rest waits for the next pass
                at = relabel(lines, line, name)
                if at is None:
                    at = rename_definition(lines, line, name, lines[line].lstrip().startswith("static"))
                if at is not None:
                    floor = at
                    changed.add(rel)
        if rel in changed:
            path.write_text("\n".join(lines), encoding="utf-8")
    return changed


def kind(msg):
    return re.sub(r"'[^']*'", "'X'", msg)[:70]


def main():
    mirror()
    OBJ.mkdir(exist_ok=True)
    files = sorted(p.relative_to(OUT).as_posix() for p in (OUT / "src").rglob("*.c"))
    with ThreadPoolExecutor(os.cpu_count()) as pool:
        results = list(pool.map(check, files))
        for _ in range(PASSES if COMPILE else 0):
            changed = repair(results)
            print(f"repair pass: {len(changed)} files")
            if not changed:
                break
            redo = dict(zip(sorted(changed), pool.map(check, sorted(changed))))
            results = [redo.get(r[0], r) for r in results]

    groups, kinds, bad = Counter(), Counter(), []
    for rel, errors, rc in results:
        groups[group(rel), "files"] += 1
        if rc:
            groups[group(rel), "failed"] += 1
            groups[group(rel), "errors"] += len(errors)
            bad.append((len(errors), rel))
            kinds.update(kind(e[2]) for e in errors)

    lines = [f"{g}: {groups[g, 'failed']}/{groups[g, 'files']} files fail, {groups[g, 'errors']} errors"
             for g in ("FIRST", "RW", "CRI", "SCE", "MIDDLEWARE")]
    lines += ["", "top kinds:"] + [f"{n:6} {k}" for k, n in kinds.most_common(25)]
    lines += ["", "worst files:"] + [f"{n:6} {r}" for n, r in sorted(bad, reverse=True)[:25]]
    report = "\n".join(lines)
    (OUT / ("report_compile.txt" if COMPILE else "report.txt")).write_text(report + "\n", encoding="utf-8")
    (OUT / ("failed_compile.txt" if COMPILE else "failed.txt")).write_text("\n".join(r for _, r in sorted(bad, key=lambda x: x[1])) + "\n", encoding="utf-8")
    (OUT / ("errors_compile.txt" if COMPILE else "errors.txt")).write_text(
        "".join(f"{e[0]}:{e[1]}: {e[2]}\n" for _, errors, rc in results if rc for e in errors), encoding="utf-8")
    print(report)
    assert sum(groups[g, "files"] for g in ("FIRST", "RW", "CRI", "SCE", "MIDDLEWARE")) == len(files)
    return 1 if bad else 0


# b785 p4_shadow_reuse (rwsky.c): the field shadow camera (FldShadow_CasterStep) redraws a caster's silhouette every
# other drawn frame. On a reuse frame the camera is still placed on the caster, but its texture is not cleared, the
# model is not queued into it and the three fade strips are not drawn: the last silhouette stays, the fade flag too.
# b790: a dungeon floor's field entered as a plain field (the scene launcher's "field 63 1") keeps a step task handle
# from an earlier floor (D_00764334, the gp word the retail game also reads); FldStepFileTask(1) then hands
# FldRc_RequestPositionSlot a word of freed memory and the first patrolling shadow that notices the player faults
# (b788, 2026-12-08: exception 7, badvaddr 0x1a136400, from FldAI_PatrolUpdate). A task that is not in the task list
# draws no notice mark. kwlnTaskIsLinked walks the list and never reads the handle.
FIXES["src/Kosaka/Field/k_fldrc_inferred.c"] = FIXES.get("src/Kosaka/Field/k_fldrc_inferred.c", []) + [
    ("s32 FldRc_RequestPositionSlot(u8 *task, f32 *position) {\n",
     "extern s32 kwlnTaskIsLinked(void *target);\n"
     "s32 FldRc_RequestPositionSlot(u8 *task, f32 *position) {\n"
     "    if (kwlnTaskIsLinked(task) != 1)\n        return -1;\n"),
    ("s32 FldRc_GetPositionSlotCount(u8 *task, s32 slotIndex) {\n    u8 *work;\n\n",
     "s32 FldRc_GetPositionSlotCount(u8 *task, s32 slotIndex) {\n    u8 *work;\n\n"
     "    if (kwlnTaskIsLinked(task) != 1)\n        return 0;\n"),
]
P4_REUSE = "p4_shadow_reuse_cam((void *)"
FIXES["src/Kosaka/k_shadow.c"] = FIXES.get("src/Kosaka/k_shadow.c", []) + [
    ("extern u8 *MT_Scene_GetResListHead(s32 resourceType);\n",
     "extern u8 *MT_Scene_GetResListHead(s32 resourceType);\n"
     "extern int p4_shadow_reuse_cam(void *camera);\nextern void p4_shadow_keep_fade(void);\n"),
    ("                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)sceneResources)->modelHandle164);\n",
     "                    if (!" + P4_REUSE + "((FldShadowCaster *)((u8 *)((KwlnTask *)((u8 *)sceneResource->handle224))->work))->camera))\n"
     "                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)sceneResources)->modelHandle164);\n"),
    ("                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)modelResources)->modelHandle164);\n",
     "                    if (!" + P4_REUSE + "((FldShadowCaster *)((u8 *)((KwlnTask *)((u8 *)modelResource->handle230))->work))->camera))\n"
     "                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)modelResources)->modelHandle164);\n"),
    ("        RwCameraClear(camera, &iGpffffb308, 3);\n",
     "        if (" + P4_REUSE + "camera)) p4_shadow_keep_fade(); else\n        RwCameraClear(camera, &iGpffffb308, 3);\n"),
    ("        RwCameraClear(camera, &iGpffffb30c, 3);\n",
     "        if (" + P4_REUSE + "camera)) p4_shadow_keep_fade(); else\n        RwCameraClear(camera, &iGpffffb30c, 3);\n"),
    ("        K_FldShadow_Draw(0.0f, ", "        if (!" + P4_REUSE + "camera)) K_FldShadow_Draw(0.0f, "),
]
# b791 p4_shadow_field_direct (port/shadow_capsules.h): a scene caster's silhouette from the shadow meshes, queued as
# one node in place of mdlQueueModelForDraw (which stays for casters the port cannot draw that way). b793: model casters too.
FIXES["src/Kosaka/k_shadow.c"] += [
    ("extern int p4_shadow_reuse_cam(void *camera);\n",
     "extern int p4_shadow_reuse_cam(void *camera);\nextern int p4_fshadow_queue(void *queue, unsigned char *model);\n"),
    ("                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)sceneResources)->modelHandle164);\n",
     "                    if (!p4_fshadow_queue(state + 4, (u8 *)((ResrcRecord *)sceneResources)->modelHandle164))\n"
     "                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)sceneResources)->modelHandle164);\n"),
    ("                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)modelResources)->modelHandle164);\n",
     "                    if (!p4_fshadow_queue(state + 4, (u8 *)((ResrcRecord *)modelResources)->modelHandle164))\n"
     "                    mdlQueueModelForDraw(state + 4, (u8 *)((ResrcRecord *)modelResources)->modelHandle164);\n"),
]



# b827 (profiling builds, clock profiler): a particle's child primitive by kind: hwot keys 0xa0fe03KK commit, 04KK
# data, 05KK scale (KK the kind); each kind's commit callback logged once ("fx child kind").
FIXES.setdefault("src/Graphics/Model/mdlEffect_inferred_00484830.c", [])
FIXES["src/Graphics/Model/mdlEffect_inferred_00484830.c"] += [
    ("    void (*fn)(s32) = D_00713488[((MdlEffectPrimitiveRecord *)record)->kind].callback;\n"
     "    fn(((MdlEffectPrimitiveRecord *)record)->instance.handle);\n",
     "    void (*fn)(s32) = D_00713488[((MdlEffectPrimitiveRecord *)record)->kind].callback;\n"
     "    { extern unsigned p4_fx_child_begin(unsigned, const void *); extern void p4_fx_child_end(unsigned, unsigned);\n"
     "      unsigned p4k = ((MdlEffectPrimitiveRecord *)record)->kind, p4t = p4_fx_child_begin(p4k, (const void *)fn);\n"
     "    fn(((MdlEffectPrimitiveRecord *)record)->instance.handle);\n"
     "      p4_fx_child_end(p4t, 0x300 | (p4k & 0xff)); }\n"),
    ("        fn(((MdlEffectPrimitiveRecord *)record)->instance.handle, data);\n",
     "        { extern unsigned p4_fx_child_begin(unsigned, const void *); extern void p4_fx_child_end(unsigned, unsigned);\n"
     "          unsigned p4t = p4_fx_child_begin(~0u, 0);\n"
     "        fn(((MdlEffectPrimitiveRecord *)record)->instance.handle, data);\n"
     "          p4_fx_child_end(p4t, 0x400 | (((MdlEffectPrimitiveRecord *)record)->kind & 0xff)); }\n"),
    ("        fn(((MdlEffectPrimitiveRecord *)record)->instance.handle, scale);\n",
     "        { extern unsigned p4_fx_child_begin(unsigned, const void *); extern void p4_fx_child_end(unsigned, unsigned);\n"
     "          unsigned p4t = p4_fx_child_begin(~0u, 0);\n"
     "        fn(((MdlEffectPrimitiveRecord *)record)->instance.handle, scale);\n"
     "          p4_fx_child_end(p4t, 0x500 | (((MdlEffectPrimitiveRecord *)record)->kind & 0xff)); }\n"),
]

# b827 (profiling builds): queued 2D primitives (OT node 11) counted by type, vertices, callbacks and how many sit
# next to another one they could share a draw with ("ot prim" log line, port/prof.h); p4_prim_merge (port/im2d.h)
# draws such a run as one triangle list and the loop goes on from its last node.
FIXES["src/Kosaka/k_clump/k_clump_inferred.c"] += [
    ("        case 11:\n            D_00887310[0](",
     "        case 11:\n            { extern void p4_ot_prim_note(const void *); p4_ot_prim_note(bucket); }\n            { extern u8 *p4_ot_prim_draw(u8 *); u8 *p4m = p4_ot_prim_draw(bucket); if (p4m) { bucket = p4m; break; } }\n            D_00887310[0]("),
]

# Issue #67 (port/cutin_fit.h): the cut-in table queue being flushed, for the per-material 16:9 fit (the whole
# queue, as Izanagi's p4gl_layout_queue_begin: the cut-in models are not all type-4 atomic nodes); restored at the end.
FIXES["src/Kosaka/k_clump/k_clump_inferred.c"] += [
    ("    u32 p4OtStart;\n", "    u32 p4OtStart;\n    s32 p4Cutin;\n"),
    ("    bucket = firstBucket;\n    while (bucket != NULL) {\n",
     "    { extern s32 p4_cutin_kind(u8 *); extern s32 p4_cutin_queue; p4Cutin = p4_cutin_queue; p4_cutin_queue = p4_cutin_kind(firstBucket); }\n"
     "    bucket = firstBucket;\n    while (bucket != NULL) {\n"),
    ("        bucket = *(u8 **)bucket;\n    }\n}\n",
     "        bucket = *(u8 **)bucket;\n    }\n    { extern s32 p4_cutin_queue; p4_cutin_queue = p4Cutin; }\n}\n"),
]

if __name__ == "__main__":
    sys.exit(main())
