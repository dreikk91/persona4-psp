"""Regression checks for retail address casts in the PSP source mirror."""
import unittest

from psp_census import shim, trap_ee_asm, void_quad_setters
from psp_make_data import K


class AddressCasts(unittest.TestCase):
    def test_noise_pair_keeps_complete_fallback(self):
        from pathlib import Path
        root = Path(__file__).resolve().parents[1]
        rel = 'src/Graphics/Effect/effDistortParticle.c'
        source = (root / 'ext/Persona4-Decompilation' / rel).read_text()
        converted = shim(source, rel)
        self.assertEqual(converted.count('if (p4_cloud_draw('), 1)
        self.assertIn('memcpy(p4_mask, quad, sizeof p4_mask);', converted)
        mask = converted.index('[0](4, p4_mask, 4);')
        noise = converted.index('[0](4, quad, 4);', mask)
        self.assertLess(mask, noise)
        self.assertIn('mdlEffectEmitTagPair();', converted[mask:noise])
        self.assertIn('case 1:', converted[noise:])

    def test_script_integer_result_matches_canonical_header(self):
        self.assertEqual(shim('extern s64 scrGetParamInt();'), 'extern s32 scrGetParamInt();')
        self.assertEqual(shim('s64 actual_wide_result(void);'), 's64 actual_wide_result(void);')

    def test_quad_callback_aliases_do_not_add_hidden_result_pointer(self):
        for quad in ('s128', 'u128', 'u_long128'):
            with self.subTest(quad=quad):
                source = f'{quad} EffBattleStoreRotation(char *instance, {quad} *value) {{\n{quad} copy = *value; (({quad} *)instance)[1] = copy; return copy;\n}}'
                converted = void_quad_setters(source)
                self.assertTrue(converted.startswith('void EffBattleStoreRotation('))
                self.assertIn(')[1] = copy; return;', converted)
                self.assertNotIn('return copy;', converted)
        self.assertEqual(void_quad_setters('s128 get_value(void) { return value; }'),
                         's128 get_value(void) { return value; }')

    def test_battle_effects_use_shared_state(self):
        self.assertEqual(shim('static u8 *D_0072449C;', 'src/Battle/btlEPL.c'),
                         'extern u8 *D_0072449C;')

    def test_battle_ai_candidate_prototypes_narrow_wide_locals(self):
        from pathlib import Path
        root = Path(__file__).resolve().parents[1]
        for rel in (
            'src/Battle/btlEffect.c',
            'src/Battle/btlEffect_inferred_001e6d20.c',
            'src/Battle/btlEffect_inferred_001e7400.c',
            'src/Battle/btlEffect_inferred_001e8d80.c',
        ):
            with self.subTest(rel=rel):
                source = (root / 'ext/Persona4-Decompilation' / rel).read_text(encoding='utf-8')
                converted = shim(source, rel)
                self.assertNotIn('btlAICommandSelectCandidates();', converted)
                self.assertIn('btlAICommandSelectCandidates(void *, s32, s32, s32, s32, void *);', converted)
                self.assertNotIn('btlAICommandCollectSkillCandidates();', converted)
                self.assertNotIn('btlAICommandCollectCommandsOfType();', converted)

    def test_crossfade_capture_samples_front_buffer(self):
        from pathlib import Path
        root = Path(__file__).resolve().parents[1]
        rel = 'src/promoted/code1_004b.c'
        source = (root / 'ext/Persona4-Decompilation' / rel).read_text(encoding='utf-8')
        converted = shim(source, rel)
        self.assertIn('if (p4_skipping()) return 0;', converted)
        self.assertIn('p4_display_front(1);', converted)
        self.assertIn('p4_display_front(0);', converted)

    def test_all_out_attack_cutin_scales_from_height(self):
        from pathlib import Path
        root = Path(__file__).resolve().parents[1]
        rel = 'src/Graphics/Model/mdlEffect_inferred_004acb50.c'
        source = (root / 'ext/Persona4-Decompilation' / rel).read_text(encoding='utf-8')
        converted = shim(source, rel)
        self.assertIn('temp = ((near_height * (4.0f / 3.0f)) / 640.0f) * scale;', converted)
        self.assertIn('frame.scale.x = (width / 640.0f) * scale;', converted)

    def test_named_stack_colour_output(self):
        asm = r'''void f(void) { __asm__ volatile("qmfc2.ni $2, $vf10\n" "ppach $2, $0, $2\n" "ppacb $2, $0, $2\n" "sw $2, 0x64($sp)\n" : : : "$2", "memory");'''
        reload = '\n/* Output slot in the retail stack. */\nresult = *(volatile s32 *)&combinedColor;'
        translated = trap_ee_asm(asm + reload)
        self.assertNotIn('P4_EE_ASM()', translated)
        self.assertIn('((char *)&combinedColor)', translated)
        self.assertIn('p4_ppacb(', translated)
        self.assertIn('P4_EE_ASM()', trap_ee_asm(asm + '\nresult = combinedColor;'))
        self.assertIn('P4_EE_ASM()', trap_ee_asm(asm.replace('sw $2', 'lw $2') + reload))

    def test_data_and_callback_addresses(self):
        for cast in ("(u32 *)", "(u32 **)", "(s32 (**)(s32, void*, s32))"):
            for literal in ("0x00887310", "0x887310"):
                with self.subTest(cast=cast, literal=literal):
                    source = f"*{cast}{literal}"
                    self.assertEqual(shim(source), f"*{cast}{0x887310 + K:#x}")

    def test_title_crossfade_uses_front_buffer_and_unit_uvs(self):
        from pathlib import Path
        rel = "src/promoted/code1_0012.c"
        path = Path(__file__).resolve().parents[1] / "ext/Persona4-Decompilation" / rel
        text = shim(path.read_text(encoding="utf-8"), rel)
        self.assertIn("p4_display_front(1);", text)
        self.assertIn("RpSkyGetDisplayBufferRaster(), NULL);", text)
        self.assertIn("p4_display_front(0);", text)

    def test_help_popup_text_is_centered(self):
        from pathlib import Path
        rel = "src/itfMsgProcedure_Window.c"
        path = Path(__file__).resolve().parents[1] / "ext/Persona4-Decompilation" / rel
        text = shim(path.read_text(encoding="utf-8"), rel)
        self.assertNotIn("frFontMoveListToFloat(textList, 57.0f, 169.0f);", text)
        self.assertIn("frFontMoveListToFloat(textList, p4_x, 169.0f);", text)
        self.assertIn("320.0f - (p4_max - p4_min) * 0.5f", text)

    def test_calendar_hud_unsquished_right_anchored(self):
        from pathlib import Path
        rel = "src/datCalendar_inferred_001228c0.c"
        path = Path(__file__).resolve().parents[1] / "ext/Persona4-Decompilation" / rel
        text = shim(path.read_text(encoding="utf-8"), rel)
        self.assertIn("signedScaleX = 0xFF6;", text)
        self.assertNotIn("signedScaleX = 0xBF6;", text)
        self.assertIn("p4_ui_aspect_right(1);", text)
        self.assertIn("p4_ui_aspect_right(0);", text)

    def test_non_address_values(self):
        for source in ("mask = 0x00887310;", "(void *)0x10000000", "(void *)0x08873100"):
            with self.subTest(source=source):
                self.assertEqual(shim(source), source)


if __name__ == "__main__":
    unittest.main()
