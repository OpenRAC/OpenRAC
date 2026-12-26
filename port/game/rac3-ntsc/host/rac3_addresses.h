/* Written by port/trespasser/translator/match/release_carry_rac3.py; do not edit. */
/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * NTSC-U's address for each PAL address the shared host C writes as RAC3_ADDR(0x...u) (rac3_version.h):
 * the global or function of that address renamed (config/us/names.tsv, config/us/map.tsv), else
 * release/release.json's `addresses`. One not known is 0: what reads it reads nothing of the game's. */
#ifndef OPENRAC_RAC3_ADDRESSES_H
#define OPENRAC_RAC3_ADDRESSES_H

/* release.json: newlib's heap end, which sbrk moves (host/kernel.c, func_0011F4F0): NTSC-U's sbrk is the same code at the same place (config/us/map.tsv match) and reads and writes it as PAL's does, lui 0x14 and -0x2414 (asm/us/boot_elf/2_core_text/f_0011F4F0.s at 0x0011F514 and 0x0011F538) */
#define RAC3_ADDR_0x0013DBECu 0x0013DBECu
/* D_00141850 (names.tsv, the same address) */
#define RAC3_ADDR_0x00141850u 0x00141850u
/* D_00142430 (names.tsv, the same address) */
#define RAC3_ADDR_0x00142430u 0x00142430u
/* D_001425C0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001425C0u 0x001425C0u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_00317C48 (NTSC-U func_L01_003177F8) +0x120, 34 of 34 places agree */
#define RAC3_ADDR_0x00142660u 0x00142660u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_00301798 (NTSC-U func_L01_003015F0) +0x94, 3 of 3 places agree */
#define RAC3_ADDR_0x00142668u 0x00142668u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_0030F0B0 (NTSC-U func_L01_0030EDC0) +0xC0, 18 of 18 places agree */
#define RAC3_ADDR_0x001427F0u 0x001427F0u
/* D_00142CA0 (names.tsv, the same address) */
#define RAC3_ADDR_0x00142CA0u 0x00142CA0u
/* D_00142DE0 (names.tsv, the same address) */
#define RAC3_ADDR_0x00142DE0u 0x00142DE0u
/* D_00143950 (names.tsv, the same address) */
#define RAC3_ADDR_0x00143950u 0x00143950u
/* release.json: the same instruction of the same code in Veldin's program (rac3_level_pairs.py): func_L01_004D0E90 (NTSC-U func_L01_004CD1D0) +0x68, 2 of 2 places; the options block D_00143950 is at the same address on both discs */
#define RAC3_ADDR_0x001439F4u 0x001439F4u
/* D_001439FD (names.tsv, the same address) */
#define RAC3_ADDR_0x001439FDu 0x001439FDu
/* release.json: the same instruction of the same code in Veldin's program (rac3_level_pairs.py): func_L01_0049FBC8 (NTSC-U func_L01_0049C368) +0x1DC, 2 of 2 places; the options block D_00143950 is at the same address on both discs */
#define RAC3_ADDR_0x00143A70u 0x00143A70u
/* D_00160C40 (names.tsv, the same address) */
#define RAC3_ADDR_0x00160C40u 0x00160C40u
/* D_0016C580 (names.tsv, the same address) */
#define RAC3_ADDR_0x0016C580u 0x0016C580u
/* D_001A4BE0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001A4BE0u 0x001A4BE0u
/* D_001A4C60 (names.tsv, the same address) */
#define RAC3_ADDR_0x001A4C60u 0x001A4C60u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_004E51A0 (NTSC-U func_L01_004E13D8) +0x20, 3 of 3 places agree */
#define RAC3_ADDR_0x001A4C70u 0x001A4C70u
/* release.json: hero_carried, hero + 0x150: the hero D_001A4BE0 is at the same address on both discs (names.tsv), and names.tsv describes hero_carried at NTSC-U 0x001A4D30 */
#define RAC3_ADDR_0x001A4D30u 0x001A4D30u
/* release.json: hero_ledge_block, hero + 0x500 (rac3-decomp include/structs/hero.h); the hero D_001A4BE0 is at the same address on both discs (names.tsv), and names.tsv describes the block at NTSC-U 0x001A50E0 */
#define RAC3_ADDR_0x001A50E0u 0x001A50E0u
/* release.json: Veldin's program (rac3_level_pairs.py): between the same code's 0x001A5780 and 0x001A57F8, both moved by +0x0 (NTSC-U 0x001A5780, 0x001A57F8) */
#define RAC3_ADDR_0x001A57BCu 0x001A57BCu
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_0034DBE8 (NTSC-U func_L01_0034D168) +0x8, 3 of 3 places agree */
#define RAC3_ADDR_0x001A5E08u 0x001A5E08u
/* release.json: the hero's vehicle, hero + 0x19E0 (func_L01_005143C0 reads it in state 0x31); the hero D_001A4BE0 is at the same address on both discs (names.tsv) */
#define RAC3_ADDR_0x001A65C0u 0x001A65C0u
/* release.json: Qwark's gun type, hero + 0x1B04 (the Vid-comics' gun pickup func_L30_0034E040 and the shot func_L30_004E58F8); the hero D_001A4BE0 is at the same address on both discs (names.tsv) */
#define RAC3_ADDR_0x001A66E4u 0x001A66E4u
/* release.json: Qwark's gun ammo, hero + 0x1B08 (the same pickup and shot); the hero D_001A4BE0 is at the same address on both discs (names.tsv) */
#define RAC3_ADDR_0x001A66E8u 0x001A66E8u
/* release.json: the same instruction of the same code in Veldin's program (rac3_level_pairs.py): func_L01_003090E0 (NTSC-U func_L01_00308E58) +0x80, 31 of 31 places agree */
#define RAC3_ADDR_0x001A71A0u 0x001A71A0u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_003261E8 (NTSC-U func_L01_00325CE8) +0x100, 8 of 8 places agree */
#define RAC3_ADDR_0x001A71A4u 0x001A71A4u
/* release.json: Veldin's program (rac3_level_pairs.py): between the same code's 0x001A71C5 and 0x001A71D4, both moved by +0x0 (NTSC-U 0x001A71C5, 0x001A71D4) */
#define RAC3_ADDR_0x001A71D2u 0x001A71D2u
/* D_001A7430 (names.tsv, the same address) */
#define RAC3_ADDR_0x001A7430u 0x001A7430u
/* release.json: the hero's backpack-off short, hero + 0x2884 (func_L01_004F1638, func_L01_0050FB40); the hero D_001A4BE0 is at the same address on both discs (names.tsv), and NTSC-U's func_L19_003CD2B8 reads D_001A7464 too */
#define RAC3_ADDR_0x001A7464u 0x001A7464u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_00317C48 (NTSC-U func_L01_003177F8) +0x78, 24 of 24 places agree */
#define RAC3_ADDR_0x001BBC40u 0x001BBC40u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_00325F60 (NTSC-U func_L01_00325A60) +0xA8, 2 of 2 places agree */
#define RAC3_ADDR_0x001C5290u 0x001C5290u
/* D_001CD0C0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001CD0C0u 0x001CD0C0u
/* D_001CFEC0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001CFEC0u 0x001CFEC0u
/* D_001D4B48 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4B48u 0x001D4B48u
/* D_001D4B50 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4B50u 0x001D4B50u
/* D_001D4B54 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4B54u 0x001D4B54u
/* D_001D4BB0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4BB0u 0x001D4BB0u
/* D_001D4BD0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4BD0u 0x001D4BD0u
/* release.json: Veldin's program (rac3_level_pairs.py): the same instruction of the same code: func_L01_004CA270 (NTSC-U func_L01_004C6638) +0x138, 7 of 7 places agree */
#define RAC3_ADDR_0x001D4C40u 0x001D4C40u
/* D_001D4C60 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4C60u 0x001D4C60u
/* release.json: Veldin's program (rac3_level_pairs.py): between the same code's 0x001D4C80 and 0x001D4CA8, both moved by +0x0 (NTSC-U 0x001D4C80, 0x001D4CA8) */
#define RAC3_ADDR_0x001D4CA0u 0x001D4CA0u
/* D_001D4CE8 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4CE8u 0x001D4CE8u
/* D_001D4CEC (names.tsv, the same address) */
#define RAC3_ADDR_0x001D4CECu 0x001D4CECu
/* release.json: the active pad's not-ready flag the pad update writes ($gp - 0x7BBC: NTSC-U's func_003A3A00 stores to it as PAL's func_003A3B40 does, asm/us/boot_elf/13_text/f_003A3A00.s at 0x003A3A64, and both programs' $gp is 0x001DC8B0, config/gp.tsv) */
#define RAC3_ADDR_0x001D4CF4u 0x001D4CF4u
/* D_001D52FC (names.tsv, the same address) */
#define RAC3_ADDR_0x001D52FCu 0x001D52FCu
/* D_001D5300 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5300u 0x001D5300u
/* D_001D5304 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5304u 0x001D5304u
/* D_001D5458 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5458u 0x001D5458u
/* D_001D545C (names.tsv, the same address) */
#define RAC3_ADDR_0x001D545Cu 0x001D545Cu
/* D_001D5477 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5477u 0x001D5477u
/* release.json: the two font headers (FontUpload func_0038E2B0 reads them, FontSelect func_0038E530 copies the selected one's into 0x001D55C0): NTSC-U's boot program registers a font's header at the same address (f_0038E140: lui 0x1D, addiu 0x55D0, the font's index times 4, sw), and Veldin's FontSelect reads it there too (f_0040D548) */
#define RAC3_ADDR_0x001D55D0u 0x001D55D0u
/* D_001D55E8 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D55E8u 0x001D55E8u
/* D_001D5688 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5688u 0x001D5688u
/* D_001D568C (names.tsv, the same address) */
#define RAC3_ADDR_0x001D568Cu 0x001D568Cu
/* D_001D5690 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5690u 0x001D5690u
/* D_001D5694 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5694u 0x001D5694u
/* D_001D5B38 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5B38u 0x001D5B38u
/* D_001D5B3C (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5B3Cu 0x001D5B3Cu
/* D_001D5B74 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5B74u 0x001D5B74u
/* D_001D5B90 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5B90u 0x001D5B90u
/* D_001D5B94 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5B94u 0x001D5B94u
/* D_001D5BDC (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5BDCu 0x001D5BDCu
/* D_001D5C90 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D5C90u 0x001D5C90u
/* D_001D6DF0 (names.tsv, the same address) */
#define RAC3_ADDR_0x001D6DF0u 0x001D6DF0u
/* D_001D6EEC (names.tsv, the same address) */
#define RAC3_ADDR_0x001D6EECu 0x001D6EECu
/* D_001D89B8 (names.tsv) */
#define RAC3_ADDR_0x001D89B8u 0x001D89E8u
/* D_001D89BC (names.tsv) */
#define RAC3_ADDR_0x001D89BCu 0x001D89ECu
/* D_001D8CD4 (names.tsv) */
#define RAC3_ADDR_0x001D8CD4u 0x001D8D04u
/* D_001D8CE8 (names.tsv) */
#define RAC3_ADDR_0x001D8CE8u 0x001D8D18u
/* D_001D8CEC (names.tsv) */
#define RAC3_ADDR_0x001D8CECu 0x001D8D1Cu
/* D_001D8CF8 (names.tsv) */
#define RAC3_ADDR_0x001D8CF8u 0x001D8D28u
/* D_001D8CFC (names.tsv) */
#define RAC3_ADDR_0x001D8CFCu 0x001D8D2Cu
/* D_001D934C (names.tsv) */
#define RAC3_ADDR_0x001D934Cu 0x001D938Cu
/* D_001D936C (names.tsv) */
#define RAC3_ADDR_0x001D936Cu 0x001D93ACu
/* D_001D9BC8 (names.tsv) */
#define RAC3_ADDR_0x001D9BC8u 0x001D9C48u
/* D_001D9BE0 (names.tsv) */
#define RAC3_ADDR_0x001D9BE0u 0x001D9C60u
/* D_001D9BFC (names.tsv) */
#define RAC3_ADDR_0x001D9BFCu 0x001D9C7Cu
/* D_001D9C00 (names.tsv) */
#define RAC3_ADDR_0x001D9C00u 0x001D9C80u
/* D_001D9D04 (names.tsv) */
#define RAC3_ADDR_0x001D9D04u 0x001D9D84u
/* D_001D9EA8 (names.tsv) */
#define RAC3_ADDR_0x001D9EA8u 0x001D9F28u
/* D_001D9EAC (names.tsv) */
#define RAC3_ADDR_0x001D9EACu 0x001D9F2Cu
/* D_001DA048 (names.tsv) */
#define RAC3_ADDR_0x001DA048u 0x001DA0C8u
/* D_001DA050 (names.tsv) */
#define RAC3_ADDR_0x001DA050u 0x001DA0D0u
/* D_001DA058 (names.tsv) */
#define RAC3_ADDR_0x001DA058u 0x001DA0D8u
/* D_001DA05C (names.tsv) */
#define RAC3_ADDR_0x001DA05Cu 0x001DA0DCu
/* D_001DA268 (names.tsv) */
#define RAC3_ADDR_0x001DA268u 0x001DA2E8u
/* D_001DA290 (names.tsv) */
#define RAC3_ADDR_0x001DA290u 0x001DA310u
/* D_001DA4D0 (names.tsv) */
#define RAC3_ADDR_0x001DA4D0u 0x001DA550u
/* release.json: the boot program's particle pool (PartProc's copy func_003CD790, a match with NTSC-U's func_003CD628, reads it 8 bytes before the highest slot D_001DA5C8, which is 0x001DA648 in names.tsv); names.tsv pairs D_001DA5C0 with 0x001DA640 in frontbin too */
#define RAC3_ADDR_0x001DA5C0u 0x001DA640u
/* D_001DA5C8 (names.tsv) */
#define RAC3_ADDR_0x001DA5C8u 0x001DA648u
/* D_001DA5F0 (names.tsv) */
#define RAC3_ADDR_0x001DA5F0u 0x001DA670u
/* D_001DA610 (names.tsv) */
#define RAC3_ADDR_0x001DA610u 0x001DA690u
/* D_001DA6B0 (names.tsv) */
#define RAC3_ADDR_0x001DA6B0u 0x001DA730u
/* D_001DA6C0 (names.tsv) */
#define RAC3_ADDR_0x001DA6C0u 0x001DA740u
/* D_001DA6D0 (names.tsv) */
#define RAC3_ADDR_0x001DA6D0u 0x001DA750u
/* D_001DA6F0 (names.tsv) */
#define RAC3_ADDR_0x001DA6F0u 0x001DA770u
/* D_001DA938 (names.tsv) */
#define RAC3_ADDR_0x001DA938u 0x001DA9B8u
/* D_001DAA08 (names.tsv) */
#define RAC3_ADDR_0x001DAA08u 0x001DAA88u
/* D_00222420 (names.tsv) */
#define RAC3_ADDR_0x00222420u 0x002224A0u
/* D_00225700 (names.tsv) */
#define RAC3_ADDR_0x00225700u 0x00225780u
/* D_00225734 (names.tsv) */
#define RAC3_ADDR_0x00225734u 0x002257B4u
/* D_00225900 (names.tsv) */
#define RAC3_ADDR_0x00225900u 0x00225980u
/* D_00225C00 (names.tsv) */
#define RAC3_ADDR_0x00225C00u 0x00225C80u
/* D_00226000 (names.tsv) */
#define RAC3_ADDR_0x00226000u 0x00226080u
/* D_00227400 (names.tsv) */
#define RAC3_ADDR_0x00227400u 0x00227480u
/* D_00227480 (names.tsv) */
#define RAC3_ADDR_0x00227480u 0x00227500u
/* D_0022758C (names.tsv) */
#define RAC3_ADDR_0x0022758Cu 0x0022760Cu
/* D_00280CF0 (names.tsv) */
#define RAC3_ADDR_0x00280CF0u 0x00280D70u
/* D_002D2008 (names.tsv) */
#define RAC3_ADDR_0x002D2008u 0x002D2088u
/* D_002DA100 (names.tsv) */
#define RAC3_ADDR_0x002DA100u 0x002DA180u
/* D_002FC840 (names.tsv) */
#define RAC3_ADDR_0x002FC840u 0x002FC8C0u
/* D_0037F830 (names.tsv) */
#define RAC3_ADDR_0x0037F830u 0x0037F8B0u

/* The multiplayer executable's (release/mp_pairs.json). */
/* the function's pair: the same instructions (135 places), at the distance the nearest paired function 0x001266C0 moved by (+0x0) */
#define RAC3_MADDR_0x001260A0u 0x001260A0u
/* the function's pair: the same instructions, the only place they occur */
#define RAC3_MADDR_0x0014CE48u 0x0014CE48u
/* the function's pair: the same instructions, the only place they occur */
#define RAC3_MADDR_0x00152FB8u 0x00152FB8u
/* the function's pair: the same instructions, the only place they occur */
#define RAC3_MADDR_0x00183BDCu 0x00183CCCu
/* the function's pair: the executable's entry (its payload's records) */
#define RAC3_MADDR_0x00192D18u 0x00192E08u
/* the function's pair: the same instructions, the only place they occur */
#define RAC3_MADDR_0x001981D8u 0x00198318u
/* the same instruction of the same code: func 0x00126958 (NTSC-U 0x00126958) +0x48, 2 of 2 places agree */
#define RAC3_MADDR_0x0019DCFCu 0x0019DE7Cu
/* the same instruction of the same code: func 0x001619B8 (NTSC-U 0x001619B8) +0x8, 4 of 4 places agree */
#define RAC3_MADDR_0x001A2A58u 0x001A2BD8u
/* the same instruction of the same code: func 0x0017DFA8 (NTSC-U 0x0017DFA8) +0x10, 5 of 5 places agree */
#define RAC3_MADDR_0x001A30DCu 0x001A325Cu
/* the same instruction of the same code: func 0x0027EDA8 (NTSC-U 0x0027EDE8) +0x94, 1 of 1 places agree */
#define RAC3_MADDR_0x001A3800u 0x001A3980u
/* release.json: the options' HELPDESK TEXT byte, which the game mode's update clears when a match loses its connection (mp_dme.c keep_players_begin): rac3-decomp's NTSC-U func_L39_005F9780 (src/us/levels/func_L39_005F9780.c) stores 0 to D_001A5995 where PAL's func_L39_005FBF18 stores it to D_001A5815; the options block is 0x180 on, as 0x001A5810 (0x001A5990) */
#define RAC3_MADDR_0x001A5815u 0x001A5995u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A58B4u 0x001A5A34u
/* release.json: the first of the profile's three sensitivity tables (mp_wide.c rac3_mp_wide_rowoff): the multiplayer executable's data there is 0x180 on, as its other globals around it (0x001A3800, 0x001A5CD0 are 0x180 on) */
#define RAC3_MADDR_0x001A58D0u 0x001A5A50u
/* the same instruction of the same code: func 0x001966E8 (NTSC-U 0x001967D8) +0x4, 24 of 24 places agree */
#define RAC3_MADDR_0x001A5CD0u 0x001A5E50u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A5E18u 0x001A5F98u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A6310u 0x001A6490u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A6330u 0x001A64B0u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A635Cu 0x001A64DCu
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A637Du 0x001A64FDu
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A6480u 0x001A6600u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A64A5u 0x001A6625u
/* as far into the payload's record at PAL 0x0019D580 (NTSC-U 0x0019D700), 0x15D50 bytes on both */
#define RAC3_MADDR_0x001A64ADu 0x001A662Du
/* the same instruction of the same code: func 0x00192D18 (NTSC-U 0x00192E08) +0x1B0, 2 of 2 places agree */
#define RAC3_MADDR_0x001EBE00u 0x001EBF80u
/* as far into the payload's record at PAL 0x001C2B00 (NTSC-U 0x001C2C80), 0x7DC20 bytes on both */
#define RAC3_MADDR_0x001F0A00u 0x001F0B80u
/* the same instruction of the same code: func 0x00195010 (NTSC-U 0x00195100) +0x10, 1 of 1 places agree */
#define RAC3_MADDR_0x001FC6B0u 0x001FC830u
/* as far into the payload's record at PAL 0x001C2B00 (NTSC-U 0x001C2C80), 0x7DC20 bytes on both */
#define RAC3_MADDR_0x001FD7E8u 0x001FD968u
/* the same instruction of the same code: func 0x00299218 (NTSC-U 0x002991F8) +0xC, 1 of 1 places agree */
#define RAC3_MADDR_0x00228580u 0x00228700u
/* the same instruction of the same code: func 0x001998C0 (NTSC-U 0x00199A00) +0x18, 5 of 5 places agree */
#define RAC3_MADDR_0x0022F3D0u 0x0022F550u
/* the same instruction of the same code: func 0x00192D18 (NTSC-U 0x00192E08) +0x254, 2 of 2 places agree */
#define RAC3_MADDR_0x00240290u 0x00240410u
/* as far into the payload's record at PAL 0x001C2B00 (NTSC-U 0x001C2C80), 0x7DC20 bytes on both */
#define RAC3_MADDR_0x00240294u 0x00240414u
/* the same instruction of the same code: func 0x0027B1C0 (NTSC-U 0x0027B200) +0x13C, 4 of 4 places agree */
#define RAC3_MADDR_0x00240300u 0x00240480u
/* the same instruction of the same code: func 0x00297978 (NTSC-U 0x00297958) +0x8, 2 of 2 places agree */
#define RAC3_MADDR_0x00240304u 0x00240484u
/* the same instruction of the same code: func 0x0027EEB8 (NTSC-U 0x0027EEF8) +0xFC, 21 of 21 places agree */
#define RAC3_MADDR_0x00240310u 0x00240490u
/* release.json: the game state word the maps' main loop switches on (mp_probe.c's GAME_STATE, a test-only reader): release_names.json carries D_00241128 and D_L39_00241128 to 0x002412A8, 0x180 on, as the core's other globals there (0x00241458, 0x00241640) */
#define RAC3_MADDR_0x00241128u 0x002412A8u
/* release.json: the level whose program is loaded: read at $gp - 0x6CE4 in both cores (PAL 0x00199150, 0x002945BC, 0x00295534 with $gp 0x00247FC0; NTSC-U 0x00199290, 0x00295524 with $gp 0x00248140) */
#define RAC3_MADDR_0x002412DCu 0x0024145Cu
/* release.json: the two font headers: the multiplayer core's FontUpload and FontSelect (PAL mp_func_00280B18 / mp_func_00280D98) and level 39's and the maps' FontSelect copies (PAL mp_func_L39_00591BA0, NTSC-U mp_func_L40_0045DC68 among others) read and write it; NTSC-U's translation has it 0x180 on, as the core's other globals there (0x002412DC, 0x00241A00) (NTSC-U adds 0x15D8 to 0x00240000) */
#define RAC3_MADDR_0x00241458u 0x002415D8u
/* release.json: glyph tables at font headers +8, both discs' 0x1248-byte record +0xCE0 */
#define RAC3_MADDR_0x00241460u 0x002415E0u
/* release.json: kerning at font headers +16, both discs' 0x1248-byte record +0xCE8 */
#define RAC3_MADDR_0x00241468u 0x002415E8u
/* release.json: the font FontSelect chose last: the multiplayer core's FontUpload and FontSelect (PAL mp_func_00280B18 / mp_func_00280D98) and level 39's and the maps' FontSelect copies (PAL mp_func_L39_00591BA0, NTSC-U mp_func_L40_0045DC68 among others) read and write it; NTSC-U's translation has it 0x180 on, as the core's other globals there (0x002412DC, 0x00241A00) (NTSC-U's map copies store it at 0x002415F0) */
#define RAC3_MADDR_0x00241470u 0x002415F0u
/* the same instruction of the same code: func 0x001970F8 (NTSC-U 0x001971E8) +0xD0, 18 of 18 places agree */
#define RAC3_MADDR_0x00241640u 0x002417C0u
/* the start of the payload's record at PAL 0x00241A00 (NTSC-U 0x00241B80) */
#define RAC3_MADDR_0x00241A00u 0x00241B80u
/* release.json: the core's pointer to the current font's page handles: the multiplayer core's FontUpload and FontSelect (PAL mp_func_00280B18 / mp_func_00280D98) and level 39's and the maps' FontSelect copies (PAL mp_func_L39_00591BA0, NTSC-U mp_func_L40_0045DC68 among others) read and write it; NTSC-U's translation has it 0x180 on, as the core's other globals there (0x002412DC, 0x00241A00) (NTSC-U reads 0x00241E68 beside 0x00241E6C) */
#define RAC3_MADDR_0x00241CE8u 0x00241E68u
/* release.json: the core's pointer to the current font's palette handles, beside 0x00241CE8: the multiplayer core's FontUpload and FontSelect (PAL mp_func_00280B18 / mp_func_00280D98) and level 39's and the maps' FontSelect copies (PAL mp_func_L39_00591BA0, NTSC-U mp_func_L40_0045DC68 among others) read and write it; NTSC-U's translation has it 0x180 on, as the core's other globals there (0x002412DC, 0x00241A00) */
#define RAC3_MADDR_0x00241CECu 0x00241E6Cu
/* release.json: level 39's (and the maps') pointer to the current font's page handles: the multiplayer core's FontUpload and FontSelect (PAL mp_func_00280B18 / mp_func_00280D98) and level 39's and the maps' FontSelect copies (PAL mp_func_L39_00591BA0, NTSC-U mp_func_L40_0045DC68 among others) read and write it; NTSC-U's translation has it 0x180 on, as the core's other globals there (0x002412DC, 0x00241A00) (NTSC-U's map copies store 0x002429A0) */
#define RAC3_MADDR_0x00242820u 0x002429A0u
/* release.json: level 39's (and the maps') pointer to the palette handles, beside 0x00242820: the multiplayer core's FontUpload and FontSelect (PAL mp_func_00280B18 / mp_func_00280D98) and level 39's and the maps' FontSelect copies (PAL mp_func_L39_00591BA0, NTSC-U mp_func_L40_0045DC68 among others) read and write it; NTSC-U's translation has it 0x180 on, as the core's other globals there (0x002412DC, 0x00241A00) */
#define RAC3_MADDR_0x00242824u 0x002429A4u
/* release.json: level 39's lost-connection flag, which the game mode's update raises when a match loses its connection and the HUD pass (PAL func_L39_00635270) draws the network-error box for (mp_dme.c keep_players_begin, relocated to the map's copy): rac3-decomp's NTSC-U func_L39_005F9780 (src/us/levels/func_L39_005F9780.c) stores 1 to D_L39_00242B84 where PAL's func_L39_005FBF18 stores it to D_L39_00242A04, 0x180 on, as D_L39_00242A00 beside it (release_names.json 0x00242B80) */
#define RAC3_MADDR_0x00242A04u 0x00242B84u
/* the same instruction of the same code: func 0x00297978 (NTSC-U 0x00297958) +0x68, 8 of 8 places agree */
#define RAC3_MADDR_0x00243AA4u 0x00243C24u
/* the same instruction of the same code: func 0x00297978 (NTSC-U 0x00297958) +0x60, 1 of 1 places agree */
#define RAC3_MADDR_0x00243AA8u 0x00243C28u
/* the same instruction of the same code: func 0x00284D30 (NTSC-U 0x00284D70) +0x4, 2 of 2 places agree */
#define RAC3_MADDR_0x00244428u 0x00244628u
/* the same instruction of the same code: func 0x00284D30 (NTSC-U 0x00284D70) +0x20, 2 of 2 places agree */
#define RAC3_MADDR_0x0024442Cu 0x0024462Cu
/* the same instruction of the same code: func 0x0028F0A8 (NTSC-U 0x0028F068) +0x0, 2 of 2 places agree */
#define RAC3_MADDR_0x00244528u 0x00244728u
/* the same instruction of the same code: func 0x0028F0A8 (NTSC-U 0x0028F068) +0x14, 2 of 2 places agree */
#define RAC3_MADDR_0x00244530u 0x00244730u
/* the same instruction of the same code: func 0x00297978 (NTSC-U 0x00297958) +0x58, 10 of 10 places agree */
#define RAC3_MADDR_0x00244658u 0x00244858u
/* the same instruction of the same code: func 0x00297978 (NTSC-U 0x00297958) +0x38, 2 of 2 places agree */
#define RAC3_MADDR_0x0024465Cu 0x0024485Cu
/* the same instruction of the same code: func 0x0027E360 (NTSC-U 0x0027E3A0) +0xE4, 155 of 155 places agree */
#define RAC3_MADDR_0x002446A8u 0x002448A8u
/* release.json: Metropolis' death height: read at $gp + 0x170 at one place of each disc's map 44 (PAL 0x005309A0 with $gp 0x00247FC0, NTSC-U 0x0052E120 with $gp 0x00248140) */
#define RAC3_MADDR_0x00248130u 0x002482B0u
/* release.json: level 39's eight weapon name texts: the only place in each disc's level 39 program that holds 0xAA3, 0xB8, 0xD31, 0xD32, 0xD2F, 0xD30, 0x14D4, 0x38 */
#define RAC3_MADDR_0x00248450u 0x002485A0u
/* release.json: the particles' texture table: the same instruction of the same code, func_0028F0A8 (NTSC-U func_0028F068) +0x4C4, a lui and an addiu of $at */
#define RAC3_MADDR_0x0024D580u 0x0024D780u
/* the start of the payload's record at PAL 0x0027B100 (NTSC-U 0x0027B200) */
#define RAC3_MADDR_0x0027B100u 0x0027B200u
/* the end of the payload's record at PAL 0x0027B100 (NTSC-U 0x0027B200, 0x257C8 bytes) */
#define RAC3_MADDR_0x002A0A38u 0x002A09C8u
/* release.json: level 39 keyboard pages selected by func_L39_006AA0F0. Verified the 45 English keys at 0x004B0918 in the US level ELF and the four following 0x208-byte tables by unique byte matches on both discs */
#define RAC3_MADDR_0x004B0A98u 0x004B0918u

/* Levels' own globals (release.json's level_addresses). */
/* the same instruction of the same code: func_L01_003424B0 (NTSC-U func_L01_00341C10) +0x8, 46 of 46 places agree */
#define RAC3_LADDR_12_0x001D66E4u 0x001D66E4u
/* the same instruction of the same code: func_L01_003424B0 (NTSC-U func_L01_00341C10) +0x8, 48 of 48 places agree */
#define RAC3_LADDR_19_0x001D66D4u 0x001D66D4u
/* between the same code's 0x001D64E8 and 0x001D64FA, both moved by +0x0 (NTSC-U 0x001D64E8, 0x001D64FA) */
#define RAC3_LADDR_1_0x001D64ECu 0x001D64ECu
/* between the same code's 0x001D64E8 and 0x001D64FA, both moved by +0x0 (NTSC-U 0x001D64E8, 0x001D64FA) */
#define RAC3_LADDR_1_0x001D64F0u 0x001D64F0u
/* between the same code's 0x001D64E8 and 0x001D64FA, both moved by +0x0 (NTSC-U 0x001D64E8, 0x001D64FA) */
#define RAC3_LADDR_1_0x001D64F4u 0x001D64F4u
/* the same instruction of the same code: func_L01_003424B0 (NTSC-U func_L01_00341C10) +0x8, 46 of 46 places agree */
#define RAC3_LADDR_1_0x001D6694u 0x001D6694u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D855C) */
#define RAC3_LADDR_1_0x001D855Cu 0x001D858Cu
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D8560) */
#define RAC3_LADDR_1_0x001D8560u 0x001D8590u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D86E8) */
#define RAC3_LADDR_1_0x001D86E8u 0x001D8718u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D86EC) */
#define RAC3_LADDR_1_0x001D86ECu 0x001D871Cu
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D8838) */
#define RAC3_LADDR_1_0x001D8838u 0x001D8868u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D883C) */
#define RAC3_LADDR_1_0x001D883Cu 0x001D886Cu
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D8844) */
#define RAC3_LADDR_1_0x001D8844u 0x001D8874u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D8848) */
#define RAC3_LADDR_1_0x001D8848u 0x001D8878u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001D8BE0) */
#define RAC3_LADDR_1_0x001D8BE0u 0x001D8C10u
/* the same instruction of the same code: func_L01_00490050 (NTSC-U func_L01_0048C7D8) +0x29C, 4 of 4 places agree */
#define RAC3_LADDR_1_0x001D8D64u 0x001D8D94u
/* between the same code's 0x001DB8E4 and 0x001DB910, both moved by +0x40 (NTSC-U 0x001DB924, 0x001DB950) */
#define RAC3_LADDR_1_0x001DB8E8u 0x001DB928u
/* between the same code's 0x001DB8E4 and 0x001DB910, both moved by +0x40 (NTSC-U 0x001DB924, 0x001DB950) */
#define RAC3_LADDR_1_0x001DB8ECu 0x001DB92Cu
/* between the same code's 0x001DBCA0 and 0x001DBCBC, both moved by +0x40 (NTSC-U 0x001DBCE0, 0x001DBCFC) */
#define RAC3_LADDR_1_0x001DBCA4u 0x001DBCE4u
/* between the same code's 0x001DBCC4 and 0x001DBD10, both moved by +0x40 (NTSC-U 0x001DBD04, 0x001DBD50) */
#define RAC3_LADDR_1_0x001DBCC8u 0x001DBD08u
/* the same instruction of the same code: func_L01_00325F60 (NTSC-U func_L01_00325A60) +0x70, 3 of 3 places agree */
#define RAC3_LADDR_1_0x001DCA14u 0x001DCA54u
/* the same instruction of the same code: func_L01_003F1478 (NTSC-U func_L01_003EF538) +0xD0, 24 of 24 places agree */
#define RAC3_LADDR_1_0x001DF948u 0x001DF9C8u
/* the same instruction of the same code: func_L01_004B9810 (NTSC-U func_L01_004B5C78) +0x2C8, 1 of 1 places agree */
#define RAC3_LADDR_1_0x001DF960u 0x001DF9E0u
/* the same instruction of the same code: func_L01_0042D9C0 (NTSC-U func_L01_0042ABB0) +0x68, 2 of 2 places agree */
#define RAC3_LADDR_1_0x001DF97Cu 0x001DF9FCu
/* between the same code's 0x001DF97C and 0x001DF984, both moved by +0x80 (NTSC-U 0x001DF9FC, 0x001DFA04) */
#define RAC3_LADDR_1_0x001DF980u 0x001DFA00u
/* the same instruction of the same code: func_L01_004208E0 (NTSC-U func_L01_0041E1B0) +0x8, 1 of 1 places agree */
#define RAC3_LADDR_1_0x001DFD20u 0x001DFDA0u
/* the same instruction of the same code: func_L01_0041C4A0 (NTSC-U func_L01_00419D98) +0x34, 4 of 4 places agree */
#define RAC3_LADDR_1_0x001DFD24u 0x001DFDA4u
/* the same instruction of the same code: func_L01_002FBB10 (NTSC-U func_L01_002FBAE8) +0x58, 185 of 185 places agree */
#define RAC3_LADDR_1_0x001E001Cu 0x001E009Cu
/* the same instruction of the same code: func_L01_0042AF50 (NTSC-U func_L01_004281A8) +0xB8, 19 of 19 places agree */
#define RAC3_LADDR_1_0x001E0020u 0x001E00A0u
/* the same instruction of the same code: func_L01_00438EA0 (NTSC-U func_L01_00435DE0) +0x10, 39 of 39 places agree */
#define RAC3_LADDR_1_0x001E0024u 0x001E00A4u
/* between the same code's 0x001E002C and 0x001E0054, both moved by +0x80 (NTSC-U 0x001E00AC, 0x001E00D4) */
#define RAC3_LADDR_1_0x001E0050u 0x001E00D0u
/* the same instruction of the same code: func_L01_00325F60 (NTSC-U func_L01_00325A60) +0x23C, 21 of 21 places agree */
#define RAC3_LADDR_1_0x001E0100u 0x001E0180u
/* the same instruction of the same code: func_L01_004618E8 (NTSC-U func_L01_0045E440) +0x1C, 5 of 5 places agree */
#define RAC3_LADDR_1_0x001E0278u 0x001E02F8u
/* the same instruction of the same code: func_L01_004618E8 (NTSC-U func_L01_0045E440) +0xC, 8 of 8 places agree */
#define RAC3_LADDR_1_0x001E0280u 0x001E0300u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001E07B0) */
#define RAC3_LADDR_1_0x001E07B0u 0x001E0830u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001E0830) */
#define RAC3_LADDR_1_0x001E0830u 0x001E08B0u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001E0850) */
#define RAC3_LADDR_1_0x001E0850u 0x001E08D0u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_001E08E0) */
#define RAC3_LADDR_1_0x001E08E0u 0x001E0960u
/* between the same code's 0x001E0D30 and 0x001E0DC0, both moved by +0x80 (NTSC-U 0x001E0DB0, 0x001E0E40) */
#define RAC3_LADDR_1_0x001E0D70u 0x001E0DF0u
/* between the same code's 0x001E0D30 and 0x001E0DC0, both moved by +0x80 (NTSC-U 0x001E0DB0, 0x001E0E40) */
#define RAC3_LADDR_1_0x001E0D80u 0x001E0E00u
/* between the same code's 0x001E0D30 and 0x001E0DC0, both moved by +0x80 (NTSC-U 0x001E0DB0, 0x001E0E40) */
#define RAC3_LADDR_1_0x001E0D90u 0x001E0E10u
/* between the same code's 0x001E0D30 and 0x001E0DC0, both moved by +0x80 (NTSC-U 0x001E0DB0, 0x001E0E40) */
#define RAC3_LADDR_1_0x001E0DB0u 0x001E0E30u
/* between the same code's 0x001E0DF0 and 0x001E0E90, both moved by +0x80 (NTSC-U 0x001E0E70, 0x001E0F10) */
#define RAC3_LADDR_1_0x001E0E10u 0x001E0E90u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_1_0x001E0FD0u 0u
/* the same instruction of the same code: func_L01_003F8820 (NTSC-U func_L01_003F6678) +0x44, 8 of 8 places agree */
#define RAC3_LADDR_1_0x001E1060u 0x001E10E0u
/* the same instruction of the same code: func_L01_003F8820 (NTSC-U func_L01_003F6678) +0x6C, 96 of 96 places agree */
#define RAC3_LADDR_1_0x001E1068u 0x001E10E8u
/* the same instruction of the same code: func_L01_003F8820 (NTSC-U func_L01_003F6678) +0x3C, 8 of 8 places agree */
#define RAC3_LADDR_1_0x001E1074u 0x001E10F4u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_1_0x001E11A4u 0u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_1_0x001E11A8u 0u
/* between the same code's 0x001E11E8 and 0x001E13E0, both moved by +0x80 (NTSC-U 0x001E1268, 0x001E1460) */
#define RAC3_LADDR_1_0x001E1298u 0x001E1318u
/* between the same code's 0x001E11E8 and 0x001E13E0, both moved by +0x80 (NTSC-U 0x001E1268, 0x001E1460) */
#define RAC3_LADDR_1_0x001E12C0u 0x001E1340u
/* the same instruction of the same code: func_L01_003B4840 (NTSC-U func_L01_003B3040) +0x264, 44 of 44 places agree */
#define RAC3_LADDR_1_0x001E15E0u 0x001E1660u
/* between the same code's 0x001E2420 and 0x001E2449, both moved by +0x80 (NTSC-U 0x001E24A0, 0x001E24C9) */
#define RAC3_LADDR_1_0x001E2448u 0x001E24C8u
/* the same instruction of the same code: func_L01_00305D30 (NTSC-U func_L01_00305AD0) +0x68, 18 of 18 places agree */
#define RAC3_LADDR_1_0x001E2880u 0x001E2900u
/* the same instruction of the same code: func_L01_003649E8 (NTSC-U func_L01_00363C60) +0x74, 13 of 13 places agree */
#define RAC3_LADDR_1_0x001E29E0u 0x001E2A60u
/* the same instruction of the same code: func_L01_00313708 (NTSC-U func_L01_00313400) +0x5C, 65 of 65 places agree */
#define RAC3_LADDR_1_0x001E2A40u 0x001E2AC0u
/* the same instruction of the same code: func_L01_003E4428 (NTSC-U func_L01_003E2638) +0x14, 8 of 8 places agree */
#define RAC3_LADDR_1_0x001E2AA0u 0x001E2B20u
/* the same instruction of the same code: func_L01_003E7000 (NTSC-U func_L01_003E5198) +0x44, 5 of 5 places agree */
#define RAC3_LADDR_1_0x001E2B90u 0x001E2C10u
/* the same instruction of the same code: func_L01_00423AB8 (NTSC-U func_L01_00420D88) +0x50, 12 of 12 places agree */
#define RAC3_LADDR_1_0x001E6D80u 0x001E6E00u
/* the same instruction of the same code: func_L01_00423DF0 (NTSC-U func_L01_004210C0) +0x8, 2 of 2 places agree */
#define RAC3_LADDR_1_0x001E6DB4u 0x001E6E34u
/* the same instruction of the same code: func_L01_00403168 (NTSC-U func_L01_00400DF8) +0xB4, 10 of 10 places agree */
#define RAC3_LADDR_1_0x001E7580u 0x001E7600u
/* the same instruction of the same code: func_L01_0042D9C0 (NTSC-U func_L01_0042ABB0) +0x88, 1 of 1 places agree */
#define RAC3_LADDR_1_0x001E7880u 0x001E7900u
/* between the same code's 0x001E7880 and 0x001E8480, both moved by +0x80 (NTSC-U 0x001E7900, 0x001E8500) */
#define RAC3_LADDR_1_0x001E7C80u 0x001E7D00u
/* the overlays' state D_L01_001EA6C0 (func_L01_00415DD8 writes the overlay asked for at +0x40): release_names.json gives NTSC-U 0x001EA740, +0x80 as its neighbour 0x001EA7C0 */
#define RAC3_LADDR_1_0x001EA6C0u 0x001EA740u
/* the same instruction of the same code: func_L01_0047E908 (NTSC-U func_L01_0047B0A8) +0x124, 13 of 13 places agree */
#define RAC3_LADDR_1_0x001EA7C0u 0x001EA840u
/* between the same code's 0x001EA7C0 and 0x001EA940, both moved by +0x80 (NTSC-U 0x001EA840, 0x001EA9C0) */
#define RAC3_LADDR_1_0x001EA840u 0x001EA8C0u
/* the same instruction of the same code: func_L01_0031DFD8 (NTSC-U func_L01_0031DB28) +0x4C, 42 of 42 places agree */
#define RAC3_LADDR_1_0x001EAA00u 0x001EAA80u
/* the same instruction of the same code: func_L01_00444F38 (NTSC-U func_L01_00441E00) +0xEC, 2 of 2 places agree */
#define RAC3_LADDR_1_0x001FCB40u 0x001FCBC0u
/* between the same code's 0x00220840 and 0x00220E40, both moved by +0x80 (NTSC-U 0x002208C0, 0x00220EC0) */
#define RAC3_LADDR_1_0x00220A40u 0x00220AC0u
/* the decomp's table of NTSC-U level names (config/us/levels/names.tsv, D_L01_002446C0) */
#define RAC3_LADDR_1_0x002446C0u 0x00244740u
/* the same instruction of the same code: func_L01_00305880 (NTSC-U func_L01_00305620) +0x24, 133 of 133 places agree */
#define RAC3_LADDR_1_0x002C5600u 0x002C5640u
/* the same instruction of the same code: func_L01_0041BFE8 (NTSC-U func_L01_004198E0) +0xC, 3 of 3 places agree */
#define RAC3_LADDR_1_0x002E60D0u 0x002E6110u
/* the pause menu's state D_L01_002E9F98 (func_L01_0047DDC8 sets its page): release_names.json gives NTSC-U 0x002E9FD8, +0x40 as its neighbours 0x002E60D0 and 0x002EB038 */
#define RAC3_LADDR_1_0x002E9F98u 0x002E9FD8u
/* the same instruction of the same code: func_L01_00490970 (NTSC-U func_L01_0048D0C8) +0x28, 3 of 3 places agree */
#define RAC3_LADDR_1_0x002EB038u 0x002EB078u
/* the entry of the draw callback list runner itself (host/wide_view.c reads its tables from its code): PAL func_L01_00404858's twin is NTSC-U's func_L01_004024E8, the pair rac3-ntsc's carried libraries.tsv binds */
#define RAC3_LADDR_1_0x00404858u 0x004024E8u
/* the entry of the draw callback list runner itself (host/wide_view.c reads its tables from its code): PAL func_L01_00404920's twin is NTSC-U's func_L01_004025B0, the pair rac3-ntsc's carried libraries.tsv binds */
#define RAC3_LADDR_1_0x00404920u 0x004025B0u
/* the entry of the draw callback list runner itself (host/wide_view.c reads its tables from its code): PAL func_L01_00404998's twin is NTSC-U's func_L01_00402628, the pair rac3-ntsc's carried libraries.tsv binds */
#define RAC3_LADDR_1_0x00404998u 0x00402628u
/* the entry of the draw callback list runner itself (host/wide_view.c reads its tables from its code): PAL func_L01_00404A60's twin is NTSC-U's func_L01_004026F0, the pair rac3-ntsc's carried libraries.tsv binds */
#define RAC3_LADDR_1_0x00404A60u 0x004026F0u
/* the entry of the draw callback list runner itself (host/wide_view.c reads its tables from its code): PAL func_L01_00404B28's twin is NTSC-U's func_L01_004027B8, the pair rac3-ntsc's carried libraries.tsv binds */
#define RAC3_LADDR_1_0x00404B28u 0x004027B8u
/* the loading flight's lap start, the levels' copy: 45 of its 46 words are PAL's but for addresses (Veldin's programs of both discs), and it is as far ahead of the paired lap picker func_L01_004D8360 (NTSC-U func_L01_004D4688) on both; config/us/levels/functions.tsv row func_003B8700 places it in 34 levels */
#define RAC3_LADDR_1_0x004D8220u 0x004D4548u
/* the loading flight's lap end, the levels' copy: all 74 words are PAL's but for addresses (Veldin's programs of both discs); config/us/levels/functions.tsv row func_003BBC48 places it in 34 levels */
#define RAC3_LADDR_1_0x004DB780u 0x004D7A90u
/* the same instruction of the same code: func_L01_003F1E98 (NTSC-U func_L01_003EFF58) +0x20, 4 of 4 places agree */
#define RAC3_LADDR_2_0x001D5477u 0x001D5477u
/* between the same code's 0x001DC518 and 0x001DC570, both moved by +0x40 (NTSC-U 0x001DC558, 0x001DC5B0) */
#define RAC3_LADDR_2_0x001DC568u 0x001DC5A8u
/* the same instruction of the same code: func_L01_0032FF68 (NTSC-U func_L01_0032FA40) +0x8, 47 of 47 places agree */
#define RAC3_LADDR_2_0x001DE4C0u 0x001DE540u
/* the same instruction of the same code: func_L02_003102A8 (NTSC-U func_L02_0030FF70) +0x10, 5 of 5 places agree */
#define RAC3_LADDR_2_0x001E00D4u 0x001E0154u
/* the same instruction of the same code: func_L02_0030FC68 (NTSC-U func_L02_0030F930) +0x280, 1 of 1 places agree */
#define RAC3_LADDR_2_0x001E00DCu 0x001E015Cu
/* the same instruction of the same code: func_L02_00310368 (NTSC-U func_L02_00310030) +0x84, 1 of 1 places agree */
#define RAC3_LADDR_2_0x001E00E0u 0x001E0160u
/* the same instruction of the same code: func_L02_00310368 (NTSC-U func_L02_00310030) +0x78, 1 of 1 places agree */
#define RAC3_LADDR_2_0x001E00E4u 0x001E0164u
/* the same instruction of the same code: func_L02_00310368 (NTSC-U func_L02_00310030) +0xB4, 1 of 1 places agree */
#define RAC3_LADDR_2_0x001E00E8u 0x001E0168u
/* the same instruction of the same code: func_L02_00310368 (NTSC-U func_L02_00310030) +0xAC, 1 of 1 places agree */
#define RAC3_LADDR_2_0x001E00ECu 0x001E016Cu
/* the same instruction of the same code: func_L01_00305D30 (NTSC-U func_L01_00305AD0) +0x68, 22 of 22 places agree */
#define RAC3_LADDR_2_0x001E1140u 0x001E11C0u
/* the same instruction of the same code: func_L01_00403168 (NTSC-U func_L01_00400DF8) +0xB4, 15 of 15 places agree */
#define RAC3_LADDR_2_0x001E5E40u 0x001E5EC0u
/* the same instruction of the same code: func_L02_0030FC68 (NTSC-U func_L02_0030F930) +0x1C, 3 of 3 places agree */
#define RAC3_LADDR_2_0x0026EB80u 0x0026EC00u
/* the same instruction of the same code: func_L39_005771D0 (NTSC-U func_L39_00576490) +0x424, 6 of 6 places agree */
#define RAC3_LADDR_39_0x001A5810u 0x001A5990u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_39_0x002410F8u 0x00241278u
/* between the same code's 0x00245BB0 and 0x00245BCC, both moved by +0x180 (NTSC-U 0x00245D30, 0x00245D4C) */
#define RAC3_LADDR_39_0x00245BB4u 0x00245D34u
/* between the same code's 0x00245BD4 and 0x00245C08, both moved by +0x180 (NTSC-U 0x00245D54, 0x00245D88) */
#define RAC3_LADDR_39_0x00245BD8u 0x00245D58u
/* the same instruction of the same code: func_L39_006793D8 (NTSC-U func_L39_006769E0) +0xE8, 5 of 5 places agree */
#define RAC3_LADDR_39_0x00246674u 0x002467F4u
/* the same instruction of the same code: func_L39_00679630 (NTSC-U func_L39_00676C38) +0x68, 8 of 8 places agree */
#define RAC3_LADDR_39_0x0024667Cu 0x002467FCu
/* the same instruction of the same code: func_L39_00679630 (NTSC-U func_L39_00676C38) +0x60, 1 of 1 places agree */
#define RAC3_LADDR_39_0x00246680u 0x00246800u
/* the same instruction of the same code: func_L39_0067A4E0 (NTSC-U func_L39_00677AE8) +0xAC, 1 of 1 places agree */
#define RAC3_LADDR_39_0x002466E4u 0x00246864u
/* the same instruction of the same code: func_L39_00589538 (NTSC-U func_L39_005883C8) +0x40, 6 of 6 places agree */
#define RAC3_LADDR_39_0x0024B9FCu 0x0024BAFCu
/* the same instruction of the same code: func_L39_00589538 (NTSC-U func_L39_005883C8) +0x24, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0024BA00u 0x0024BB00u
/* between the same code's 0x0024BA00 and 0x0024BA08, both moved by +0x100 (NTSC-U 0x0024BB00, 0x0024BB08) */
#define RAC3_LADDR_39_0x0024BA04u 0x0024BB04u
/* a level's death height, between the verified +0x100 pairs at 0024BA08 and 0024BD00 */
#define RAC3_LADDR_39_0x0024BC30u 0x0024BD30u
/* the same instruction of the same code: func_L39_0059C910 (NTSC-U func_L39_0059B580) +0x4, 2 of 2 places agree */
#define RAC3_LADDR_39_0x0024BD00u 0x0024BE00u
/* the same instruction of the same code: func_L39_00589538 (NTSC-U func_L39_005883C8) +0x9C, 5 of 5 places agree */
#define RAC3_LADDR_39_0x0024BD04u 0x0024BE04u
/* moby pool bounds, between the verified +0x100 pairs at 0024BD04 and 0024BF90 */
#define RAC3_LADDR_39_0x0024BF5Cu 0x0024C05Cu
/* the same instruction of the same code: func_L39_005B25C8 (NTSC-U func_L39_005B06C8) +0x1B8, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0024BF90u 0x0024C090u
/* weapon box list, between the verified +0x100 pairs at 0024BF90 and 0024C188 */
#define RAC3_LADDR_39_0x0024C000u 0x0024C100u
/* the same instruction of the same code: func_L01_004C97C8 (NTSC-U func_L01_004C5C08) +0x28, 4 of 4 places agree */
#define RAC3_LADDR_39_0x0024C188u 0x0024C288u
/* the same instruction of the same code: func_L01_004C97C8 (NTSC-U func_L01_004C5C08) +0x8, 6 of 6 places agree */
#define RAC3_LADDR_39_0x0024C190u 0x0024C290u
/* D_L39_0024C410 of the decompilation's NTSC-U names (config/us/levels/names.tsv) */
#define RAC3_LADDR_39_0x0024C410u 0x0024C510u
/* D_L39_0024C4E8 of the decompilation's NTSC-U names (config/us/levels/names.tsv) */
#define RAC3_LADDR_39_0x0024C4E8u 0x0024C5E8u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x2C, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0024C880u 0x0024C980u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x34, 2 of 2 places agree */
#define RAC3_LADDR_39_0x0024C890u 0x0024C990u
/* between the same code's 0x0024C890 and 0x0024C8D0, both moved by +0x100 (NTSC-U 0x0024C990, 0x0024C9D0) */
#define RAC3_LADDR_39_0x0024C8A0u 0x0024C9A0u
/* between the same code's 0x0024C890 and 0x0024C8D0, both moved by +0x100 (NTSC-U 0x0024C990, 0x0024C9D0) */
#define RAC3_LADDR_39_0x0024C8B0u 0x0024C9B0u
/* between the same code's 0x0024C890 and 0x0024C8D0, both moved by +0x100 (NTSC-U 0x0024C990, 0x0024C9D0) */
#define RAC3_LADDR_39_0x0024C8C0u 0x0024C9C0u
/* the same instruction of the same code: func_L39_005EC4C0 (NTSC-U func_L39_005E9F50) +0x1F0, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0024C8E0u 0x0024C9E0u
/* between the same code's 0x0024C910 and 0x0024C9A0, both moved by +0x100 (NTSC-U 0x0024CA10, 0x0024CAA0) */
#define RAC3_LADDR_39_0x0024C940u 0x0024CA40u
/* the same instruction of the same code: func_L01_003F8820 (NTSC-U func_L01_003F6678) +0x6C, 122 of 122 places agree */
#define RAC3_LADDR_39_0x0024CAD0u 0x0024CBD0u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 30 of 30 places agree */
#define RAC3_LADDR_39_0x0024CE20u 0x0024CF20u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0024CF40u 0x0024D040u
/* the same instruction of the same code: func_L39_006793D8 (NTSC-U func_L39_006769E0) +0xAC, 7 of 7 places agree */
#define RAC3_LADDR_39_0x0024D000u 0x0024D100u
/* the same instruction of the same code: func_L39_00679630 (NTSC-U func_L39_00676C38) +0x58, 10 of 10 places agree */
#define RAC3_LADDR_39_0x0024D010u 0x0024D110u
/* the same instruction of the same code: func_L39_00679630 (NTSC-U func_L39_00676C38) +0x38, 2 of 2 places agree */
#define RAC3_LADDR_39_0x0024D014u 0x0024D114u
/* between the same code's 0x0024D510 and 0x0024D548, both moved by +0x100 (NTSC-U 0x0024D610, 0x0024D648) */
#define RAC3_LADDR_39_0x0024D528u 0x0024D628u
/* the same instruction of the same code: func_L39_00553148 (NTSC-U func_L39_005527F8) +0x13C, 8 of 8 places agree */
#define RAC3_LADDR_39_0x0024DE00u 0x0024DF00u
/* the same instruction of the same code: func_L39_0067A4E0 (NTSC-U func_L39_00677AE8) +0x18, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0024DE20u 0x0024DF20u
/* the same instruction of the same code: func_L01_003E4428 (NTSC-U func_L01_003E2638) +0x14, 7 of 7 places agree */
#define RAC3_LADDR_39_0x0024DEE0u 0x0024DFE0u
/* the same instruction of the same code: func_L01_00403168 (NTSC-U func_L01_00400DF8) +0xB4, 11 of 11 places agree */
#define RAC3_LADDR_39_0x0025D6C0u 0x0025D7C0u
/* the same instruction of the same code: func_L39_0059C910 (NTSC-U func_L39_0059B580) +0x60, 3 of 3 places agree */
#define RAC3_LADDR_39_0x0025D9C0u 0x0025DAC0u
/* the same instruction of the same code: func_L39_00589538 (NTSC-U func_L39_005883C8) +0x4C, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0025DDC0u 0x0025DEC0u
/* the same instruction of the same code: func_L39_005B25C8 (NTSC-U func_L39_005B06C8) +0xE8, 1 of 1 places agree */
#define RAC3_LADDR_39_0x0025F580u 0x0025F680u
/* memory_slots_mp: NTSC-U's own name table (config/us/levels/names.tsv, level 39) */
#define RAC3_LADDR_39_0x0025F680u 0x0025F780u
/* coll_line hit record, between the verified +0x100 pairs at 0025F580 and 00268F00 */
#define RAC3_LADDR_39_0x0025F740u 0x0025F840u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_39_0x00268F00u 0x00269000u
/* the same instruction of the same code: func_L01_00444F38 (NTSC-U func_L01_00441E00) +0xEC, 2 of 2 places agree */
#define RAC3_LADDR_39_0x00271500u 0x00271600u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_39_0x00293F38u 0x00294038u
/* between the same code's 0x00294FC0 and 0x002965C0, both moved by +0x100 (NTSC-U 0x002950C0, 0x002966C0) */
#define RAC3_LADDR_39_0x002961C0u 0x002962C0u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_39_0x00310900u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 24 of 24 places agree */
#define RAC3_LADDR_39_0x00352940u 0x00352A40u
/* between the same code's 0x00352B58 and 0x00352D10, both moved by +0x100 (NTSC-U 0x00352C58, 0x00352E10) */
#define RAC3_LADDR_39_0x00352CE0u 0x00352DE0u
/* between the same code's 0x00352B58 and 0x00352D10, both moved by +0x100 (NTSC-U 0x00352C58, 0x00352E10) */
#define RAC3_LADDR_39_0x00352CECu 0x00352DECu
/* between the same code's 0x00352B58 and 0x00352D10, both moved by +0x100 (NTSC-U 0x00352C58, 0x00352E10) */
#define RAC3_LADDR_39_0x00352D00u 0x00352E00u
/* the same instruction of the same code: func_L39_0067A4E0 (NTSC-U func_L39_00677AE8) +0x14, 1 of 1 places agree */
#define RAC3_LADDR_39_0x00352D10u 0x00352E10u
/* view_layout_table (Veldin's 0x002C5070) as mp/release_names.json carries it */
#define RAC3_LADDR_39_0x00481AC0u 0x00481B80u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_39_0x004840A0u 0x00484160u
/* the level program's entry (its ELF header: PAL 0x00575CC8, NTSC-U 0x00574F88) */
#define RAC3_LADDR_39_0x00575CC8u 0x00574F88u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_40_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_40_0x00249330u 0x002494B0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_40_0x00249450u 0x002495D0u
/* between the same code's 0x00249784 and 0x002497B0, both moved by +0x180 (NTSC-U 0x00249904, 0x00249930) */
#define RAC3_LADDR_40_0x00249790u 0x00249910u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_40_0x00265140u 0x002652C0u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_40_0x00290178u 0x002902F8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_40_0x00315040u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_40_0x00357260u 0x003573E0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_40_0x003AA6E0u 0x003AA820u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_41_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_41_0x00249530u 0x002496B0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_41_0x00249650u 0x002497D0u
/* between the same code's 0x002498D0 and 0x00249920, both moved by +0x180 (NTSC-U 0x00249A50, 0x00249AA0) */
#define RAC3_LADDR_41_0x00249900u 0x00249A80u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_41_0x00265280u 0x00265400u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_41_0x002902B8u 0x00290438u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_41_0x00315180u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_41_0x003573A0u 0x00357520u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_41_0x003A9D20u 0x003A9E60u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_42_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_42_0x00249420u 0x002495A0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_42_0x00249540u 0x002496C0u
/* between the same code's 0x002497C0 and 0x00249810, both moved by +0x180 (NTSC-U 0x00249940, 0x00249990) */
#define RAC3_LADDR_42_0x002497F0u 0x00249970u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_42_0x00265180u 0x00265300u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_42_0x002901B8u 0x00290338u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_42_0x0030D080u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_42_0x0034F2A0u 0x0034F420u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_42_0x003A1C20u 0x003A1D60u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_43_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_43_0x002492A0u 0x00249420u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_43_0x002493C0u 0x00249540u
/* between the same code's 0x00249640 and 0x00249690, both moved by +0x180 (NTSC-U 0x002497C0, 0x00249810) */
#define RAC3_LADDR_43_0x00249670u 0x002497F0u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_43_0x00265000u 0x00265180u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_43_0x00290038u 0x002901B8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_43_0x0030CF00u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_43_0x0034F120u 0x0034F2A0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_43_0x003A19E0u 0x003A1B20u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_44_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_44_0x00249320u 0x002494A0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_44_0x00249440u 0x002495C0u
/* between the same code's 0x00249690 and 0x002496E0, both moved by +0x180 (NTSC-U 0x00249810, 0x00249860) */
#define RAC3_LADDR_44_0x002496C0u 0x00249840u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_44_0x00265040u 0x002651C0u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_44_0x00290078u 0x002901F8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_44_0x0030CF40u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_44_0x0034F160u 0x0034F2E0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_44_0x003A1760u 0x003A18A0u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_45_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_45_0x002492A0u 0x00249420u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_45_0x002493C0u 0x00249540u
/* between the same code's 0x00249640 and 0x00249678, both moved by +0x180 (NTSC-U 0x002497C0, 0x002497F8) */
#define RAC3_LADDR_45_0x00249658u 0x002497D8u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_45_0x00265000u 0x00265180u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_45_0x00290038u 0x002901B8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_45_0x0030CF00u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_45_0x0034F120u 0x0034F2A0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_45_0x003A19A0u 0x003A1AE0u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_46_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 34 of 34 places agree */
#define RAC3_LADDR_46_0x00248EA0u 0x00249020u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_46_0x00248FC0u 0x00249140u
/* between the same code's 0x00249210 and 0x00249260, both moved by +0x180 (NTSC-U 0x00249390, 0x002493E0) */
#define RAC3_LADDR_46_0x00249240u 0x002493C0u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_46_0x00275BC0u 0x00275D40u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_46_0x002A0BF8u 0x002A0D78u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_46_0x0031DAC0u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 25 of 25 places agree */
#define RAC3_LADDR_46_0x0035FCE0u 0x0035FE60u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_46_0x003B1F20u 0x003B2060u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_47_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 34 of 34 places agree */
#define RAC3_LADDR_47_0x00248FA0u 0x00249120u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_47_0x002490C0u 0x00249240u
/* between the same code's 0x00249340 and 0x00249390, both moved by +0x180 (NTSC-U 0x002494C0, 0x00249510) */
#define RAC3_LADDR_47_0x00249370u 0x002494F0u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_47_0x00275D00u 0x00275E80u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_47_0x002A0D38u 0x002A0EB8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_47_0x0031DC00u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 25 of 25 places agree */
#define RAC3_LADDR_47_0x0035FE20u 0x0035FFA0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_47_0x003B2320u 0x003B2460u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_48_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 34 of 34 places agree */
#define RAC3_LADDR_48_0x00248FA0u 0x00249120u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_48_0x002490C0u 0x00249240u
/* between the same code's 0x00249370 and 0x002493C0, both moved by +0x180 (NTSC-U 0x002494F0, 0x00249540) */
#define RAC3_LADDR_48_0x002493A0u 0x00249520u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_48_0x00275D40u 0x00275EC0u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_48_0x002A0D78u 0x002A0EF8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_48_0x0031DC40u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 25 of 25 places agree */
#define RAC3_LADDR_48_0x0035FE60u 0x0035FFE0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_48_0x003B2AA0u 0x003B2BE0u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_49_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 34 of 34 places agree */
#define RAC3_LADDR_49_0x00248FA0u 0x00249120u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_49_0x002490C0u 0x00249240u
/* between the same code's 0x00249310 and 0x00249360, both moved by +0x180 (NTSC-U 0x00249490, 0x002494E0) */
#define RAC3_LADDR_49_0x00249340u 0x002494C0u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_49_0x00275CC0u 0x00275E40u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_49_0x002A0CF8u 0x002A0E78u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_49_0x0031DBC0u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 25 of 25 places agree */
#define RAC3_LADDR_49_0x0035FDE0u 0x0035FF60u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_49_0x003B2020u 0x003B2160u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_50_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_50_0x00249330u 0x002494B0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_50_0x00249450u 0x002495D0u
/* between the same code's 0x00249784 and 0x002497B0, both moved by +0x180 (NTSC-U 0x00249904, 0x00249930) */
#define RAC3_LADDR_50_0x00249790u 0x00249910u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_50_0x00276140u 0x002762C0u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_50_0x002A1178u 0x002A12F8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_50_0x00326040u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_50_0x00368260u 0x003683E0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_50_0x003BB6E0u 0x003BB820u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_51_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_51_0x00249530u 0x002496B0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_51_0x00249650u 0x002497D0u
/* between the same code's 0x002498D0 and 0x00249920, both moved by +0x180 (NTSC-U 0x00249A50, 0x00249AA0) */
#define RAC3_LADDR_51_0x00249900u 0x00249A80u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_51_0x00276280u 0x00276400u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_51_0x002A12B8u 0x002A1438u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_51_0x00326180u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_51_0x003683A0u 0x00368520u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_51_0x003BAD20u 0x003BAE60u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_52_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_52_0x00249420u 0x002495A0u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_52_0x00249540u 0x002496C0u
/* between the same code's 0x002497C0 and 0x00249810, both moved by +0x180 (NTSC-U 0x00249940, 0x00249990) */
#define RAC3_LADDR_52_0x002497F0u 0x00249970u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_52_0x00276180u 0x00276300u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_52_0x002A11B8u 0x002A1338u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_52_0x0031E080u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_52_0x003602A0u 0x00360420u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_52_0x003B2C20u 0x003B2D60u
/* the same instruction of the same code: func_L39_005EAE70 (NTSC-U func_L39_005E8900) +0x80, 1 of 1 places agree */
#define RAC3_LADDR_53_0x002410F8u 0x00241278u
/* the same instruction of the same code: func_L39_0053BA68 (NTSC-U func_L39_0053B2D0) +0x48, 36 of 36 places agree */
#define RAC3_LADDR_53_0x002492A0u 0x00249420u
/* the same instruction of the same code: func_L39_0066B7C8 (NTSC-U func_L39_00668EC0) +0x10, 6 of 6 places agree */
#define RAC3_LADDR_53_0x002493C0u 0x00249540u
/* between the same code's 0x00249640 and 0x00249690, both moved by +0x180 (NTSC-U 0x002497C0, 0x00249810) */
#define RAC3_LADDR_53_0x00249670u 0x002497F0u
/* the same instruction of the same code: func_L39_005AAD08 (NTSC-U func_L39_005A8E28) +0x10, 1 of 1 places agree */
#define RAC3_LADDR_53_0x00276000u 0x00276180u
/* the same instruction of the same code: func_L39_00537738 (NTSC-U func_L39_00536FB0) +0x8C, 4 of 4 places agree */
#define RAC3_LADDR_53_0x002A1038u 0x002A11B8u
/* not paired (rac3_level_pairs.py) */
#define RAC3_LADDR_53_0x0031DF00u 0u
/* the same instruction of the same code: func_L39_0055E2E0 (NTSC-U func_L39_0055D868) +0x138, 31 of 31 places agree */
#define RAC3_LADDR_53_0x00360120u 0x003602A0u
/* the same instruction of the same code: func_L39_005BD300 (NTSC-U func_L39_005BB350) +0x8, 4 of 4 places agree */
#define RAC3_LADDR_53_0x003B29E0u 0x003B2B20u

#endif /* OPENRAC_RAC3_ADDRESSES_H */
