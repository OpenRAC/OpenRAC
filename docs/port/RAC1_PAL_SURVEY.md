# Ratchet & Clank (PAL): the first survey for a native build

What the decompilation of `SCES_509.16` showed about the game's disc, memory card and Sony
library calls. Measured on 2026-10-08 on rac1-decomp at `a35ffbee` (60.98 % of code matched).
Counts are from that day; the decompilation has moved on since. Paths are relative to
[games/rac1/decomp](../../games/rac1/decomp/README.md). Every address is a PAL address.

Tags: **[C]** read from the decompiled C, **[asm]** from the generated assembly, **[data]** from
the retail image through the project's own readers, **[ReRAC]** from ReRAC's docs (US
addresses), **[inferred]** a conclusion.

The rest of the October survey (frame loop, display list, VU programs, the path to the menu,
portability) is now covered by [RENDERER.md](RENDERER.md), [VU_PROGRAMS.md](VU_PROGRAMS.md),
[PORTABILITY.md](PORTABILITY.md) and [HARDWARE_SEMANTICS.md](HARDWARE_SEMANTICS.md). Git history
keeps the full version.


## 6. Files and discs

### 6.1 What the game reads and how [C][asm][data]

- ISO9660 is touched only for `SYSTEM.CNF`, `SCES_509.16` (by the BIOS) and `IOPRP243.IMG` (the IOP is rebooted with `cdrom0:\IOPRP243.IMG`; `func_0011D248` = `sceSifRebootIop`). `InitOnce` reads the sector at LBA 0x121 (289 = `SYSTEM.CNF`) raw and tests byte 0x33 against 'N' to set the PAL/NTSC flag. **Everything else is addressed by absolute 2048-byte sector (LBA)** through tables read at boot (docs/ASSETS.md):
  - Table of contents: `func_0012F3F8` reads 6 sectors at LBA 1500 and keeps 0x2960 bytes in `D_00137C80` (groups of `(LBA, size)`, see ASSETS.md "Table of contents groups"; offsets like 0x14E8 title world, 0x1500 HUD banks, 0x12C0 IOP modules, 0x1528 all text, 0x17F8 MPEG list, 0x1AB8 help audio LBAs).
  - Level table at +0x28C8: 19 `(header LBA, sectors)`; `func_0012F4A8(level)` reads the 0x2434-byte header (5 sectors) into `D_0013A5E0`, which gives the sector ranges for level data, NTSC gameplay, PAL gameplay, occlusion, plus music LBAs and scene audio/WAD LBAs.
- Primitive calls (all through libcdvd, `src/core/cdvd/callbacks.c` and `read.c`):
  - `sceCdInit`, `sceCdDiskReady`, `sceCdMmode(2)` (DVD) at init (UNDONE: `func_001211B0`, `func_00121490`).
  - **`sceCdRead(lba, nsectors, dst, mode)`** `func_00121750` (UNDONE, 480 B). `mode` = 4 bytes `{0x20 (trycount), D_0015EE58[0] (spindle ctrl), 0, 0}`.
  - `sceCdSync(1)` `func_00120F30` as a polled "is busy" check (10 exe sites); `sceCdGetError` `func_00121930` (retry loop if non-zero); `sceCdBreak` `func_001219C8`; `sceCdReadClock` `func_00121A80` (timestamps for saves).
- Wrappers: `wad_GetSectors(lba, n, buf)` `func_0012F348` (retry loop; 2 sites, InitOnce); `submit_audio_stream_io_request` `func_002175C8` (stream.c, the common request used by level streaming); `start_audio_stream_read` `func_00217628` -> `snd_StreamSafeCdRead` `func_0012EE98` (the IOP-aware read); **`Load(dst, lba, nsectors)` `func_002176C8`** = request + pump loop `{sceGsSyncV, music_Update, snd flush...}` until done (8 callers: debug font, title loop, memcard, `func_L00_00246EC0`, ...); movie streaming `func_0023CE30` (`strfile.c`) calls `sceCdRead` directly.
- The big loads run as a state machine: `func_00204C60` (UNDONE, 864 B) polls `sceCdSync`/`sceCdGetError`/`sceCdBreak`, loads sound banks (`snd_BankLoadFromEE_CB`), and the level core is WAD-decompressed (`func_0020C468`, hand-written, DMA-assisted) and relocated by the `loaders.c` functions. Level program overlays are copied by `ParseBin`.
- Compressed groups use "WAD": a 16-byte header, then an LZO-like stream with 0x2000-byte block refills through scratchpad (docs/ASSETS.md "WAD compression").
- **Audio streaming is done by the IOP, not the EE:** `snd_PlayVAGStreamByLocEx_CB` (`func_0012ED48`, 11 exe sites) and the music code pass LBAs to the 989snd IOP module, which reads the disc itself. Music LBAs are in the level header (+0x148). The movie player reads PSS/MPEG data from the sector list at TOC 0x17F8 (byte sizes) itself.
- Other file-like calls: `sceOpen/sceClose/sceLseek/sceRead/sceWrite` (libkernl fileio RPC): only debug code (`func_001F1088`, `func_L00_001F4918`), libscf (reads `rom0:` config for language/clock), and libgraph's model check (`func_00121D18`). No `host:`/`cdrom0:` file reads of game assets.

### 6.2 What a host file layer has to answer

1. `read(lba, nsectors) -> bytes` on the 2048-byte-sector disc image (a single mmap'd ISO is enough) and an immediate-or-polled completion: `sceCdSync`, `sceCdGetError == 0`. The EE-side callers are `sceCdRead` (UNDONE) and `wad_GetSectors`; everything above them takes LBAs.
2. For boot: sector 0x121 raw (region), `IOPRP243.IMG`/IOP bundle (not needed if IOP is replaced), TOC at LBA 1500, level table and level headers, then the level's four ranges.
3. A replacement for the IOP-side streaming API (989snd): LBA-addressed VAG streams and music; `rom0:` language/clock queries.
4. Movie sectors for the PSS/MPEG files (byte-size entries at TOC 0x17F8), or a pre-extracted file mapping.

---

## 7. Memory card

### 7.1 Layers [C]

All of these are **matched C** except the UI dialogs:

1. **libmc** (`src/core/mc/memory_card.c`, Sony 2.9-ee, exact; names from `libmc.a` by size and order): `sceMcInit` `func_001236F0`, `sceMcOpen` 1238B0, `sceMcMkdir` 1239D8, `sceMcClose` 123A10, `sceMcSeek` 123AC8, `sceMcRead` 123C30, `sceMcWrite` 123D48, `sceMcSync` 123F30, `sceMcGetInfo` 124068, `sceMcGetDir` 1241F0, `sceMcFormat` 124340, `sceMcDelete` 124410, `sceMcUnformat` 124528 (the last two names by archive order; the dead-stripped others are absent). All game call sites are inside `func_00209E68` (plus `func_00209BB8`, `sceMcInit` in `memcard_Init`). The IOP side is `mcman` + `mcserv` (loaded by `InitOnce`).
2. **Driver** `func_00209E68` (`memcard.c`, 7,064 B): non-blocking: each call either polls `sceMcSync(1,...)` (if the previous command is in flight) or issues one command according to `state`. State 0: `sceMcGetInfo(port, slot, &type, &free, &format)`; 1: store result/`request`; 2: idle, pick up queued requests (`D_0013D390+0xDC`); 3-4: `sceMcFormat`; 5-6: the second maintenance call; 7: `sceMcGetDir` of the game's folder; 8 (substates 0-5): list/validate the folder, `sceMcOpen(...,1)`, `sceMcRead` an 8-byte header (two descriptor sizes), compare them with this build's `memcard_GetDataSize`, `sceMcClose` (load path); 9 idle; 10 (substates 0-21): save path: `sceMcMkdir`, `sceMcOpen(..., 0x203)` for `icon.sys`, the icon, `save%d.bin`, `sceMcWrite` each, `sceMcClose`, compute sizes; 11-12: `sceMcGetDir` + `sceMcDelete` (delete save/folder). Results are reported in the `err` field of the state struct (`D_0013D390`): 1-0x12 and 0x2710-0x271A. The structs and 25-state naming were adapted from Lombyte; a single card (`card[1]`, port 0, slot 0 = zero-initialised bss) is polled.
3. **Card status monitor** `func_00209070` (`menu.c`): `D_0015EFB0` = card state, 25 handlers in the table `D_001A0538` (all matched, `menu.c`), whose names in the data are `CS_INIT, CS_GOOD_SAVE, CS_WARNING, CS_NOCARD, CS_WAIT_FOR_CARD, CS_UNFORMATTED, CS_PROMPT_FORMAT, CS_FORMAT_PENDING, CS_FORMATTING, CS_FORMATTED, CS_CHECK_SAVE, CS_CHECKING_SAVE, CS_NOSAVE, CS_PROMPT_CREATE_SAVE, CS_CREATE_SAVE_PENDING, CS_CREATING_SAVE, CS_NEWCARD, CS_FORMAT_FAILED, CS_CREATE_FAILED, CS_NO_ROOM, CS_LOAD_FAILED, CS_SAVE_FAILED, CS_SAVING, CS_PROMPT_BEGIN_UNFORMATTED, CS_PROMPT_BEGIN_NOSAVE` [data strings at 0x15FE78 and 0x1E83F0]. `D_0015EFB4` carries request bits (0x80 = save failed, 0x100 = load failed, 0x40, 0x200).
4. **Save API:** `memcard_Save(slot, level)` `func_0020BFC8` (C), `memcard_MakeWholeSave` `func_0020BA00`, `memcard_RestoreGame` `func_00209CE8`, `memcard_PrepData` `func_0020BBC8`, `memcard_RestoreData` `func_0020BD70`, `memcard_RestoreInfo` `func_0020BCB0`, `memcard_Checksum` `func_0020BB10` (16-bit shift-register, polynomial 0x1F45, returns 0 for blocks over 0x1800 bytes), `memcard_TestChecksum` `func_0020BB88`, `memcard_GetDataSize` `func_0020BAD8`. `memcard_Save` stamps the slot with the clock (`sceCdReadClock` then `sceScfGetLocalTimefromRTC` into `D_0015EF98`, 8 bytes).
5. **UI:** the card dialogs (mode 4, "freeze") `UpdateModeFreeze` `func_001FD3E8` (2,856 B) and draw `func_001FBE80` (5,480 B) are INCLUDE_ASM; the save/load pages are in the pause menu (`func_00227DB0` 860 B UNDONE, `func_00227C78/D20` C, `func_00226D50` UNDONE).

### 7.2 Save data layout [C][data]

- Folder: template `"/BA****-*****RATCHET"` (`D_0013D2D0`) filled from the boot info (`func_00209A60`): `B A` + region letter (E or `P`->`I`) + serial digits from the SYSTEM.CNF boot line; ReRAC gives the US one as `BASCUS-97199RATCHET`, so PAL should be `BASCES-50916RATCHET` [inferred]. File name templates in data: `/<folder>/*` (dir listing), `/<folder>/icon.sys`, `/<folder>/static.ico`, `/<folder>/save%d.bin`, and a folder-named placeholder (ReRAC: 0x3C04-byte zero-filled reservation).
- `save%d.bin` (up to 5 slots; `D_0013D390` keeps per-slot name, bolts, level and play time for the load menu): `[int sizeA][int sizeB]` then one **global block** described by table `D_001A05C0` then **20 per-level blocks** described by `D_001A08C0` (indexed by level, 19 levels + 1). Each block: `{int size; int checksum16}` then records `{int id; int size; bytes (4-aligned)}` terminated by `{-1, 0}`. A descriptor is `{pointer to the live variable, byte size, id, 0}`; the per-level descriptor adds `slot * size` to its base (e.g. `D_0013DE60` visited flags id 0xBB9). The global table covers the current level `D_0015EE84`, the bolt count `D_0015EE98` (`gBolts`), `D_0015EF20`, play time `D_0015EF24`, the 8-byte save stamp `D_0015EF98`, `D_0013D490` (0x80 B), `D_0015EEB0` (12 B), `D_0013D510` (0x20), `D_0013D530` (0x94), `D_0013D5C8` (0x25), ... (the full list is the `.word` table in `asm/data/data.data.s` at `D_001A05C0`).
- DATAMINED_REVERSE_ENGINEERING.md lists block ids attributed to `func_0020BBC8`'s callers.

### 7.3 Native replacement

The whole stack above `libmc` is host-independent C. What must be provided is the libmc surface (13 functions, 38 game call sites, all `async + sceMcSync(1, &cmd, &result)`), or a replacement of `func_00209E68`'s 13 call sites by synchronous file operations in a host directory. ReRAC implements exactly this ("the native calls complete at once", folder `<config>/rerac/memcard/BASCUS-97199RATCHET/`).

---

## 8. Other Sony library surface

Counts are call sites (`jal`/`j` instructions) in the 1,036 executable game functions ("exe") and in the distinct level functions (3,431 function files; a function shared by 19 levels counts once) ("level"). Function names for library code come from `src/core` notes, `config/names.tsv`, and a match of function sizes and order against the SDK archives in `toolchain/sn-prodg-24/local/sce/ee/lib/*.a` (symbol table, not code); ambiguous ones are marked. Calls through function pointers (125 `jalr` sites in the whole program) are not counted. Appendix B is the complete per-function list.

| library (retail address range) | entry points the game calls | exe / level sites | decompiled in `src/core`? |
|---|---:|---:|---|
| newlib libc (0x112380-0x118A40) | 13: memcpy/memset/memcmp/strlen/strcpy/strncpy/strcmp/strncmp/strchr (INCLUDE_ASM), sprintf, rand, srand, strstr (C) | 112 / 257 | partly: libc string asm not decompiled |
| libkernl: syscall stubs (0x118A40-0x118EB0), intr/thread (0x119328), sif/fileio/RPC (0x11A0A0-0x11D960) | 36: FlushCache 53+15, Add/RemoveIntcHandler, Add/RemoveDmacHandler, Enable/DisableDmac, CreateThread/DeleteThread/StartThread/TerminateThread, ChangeThreadPriority, GetThreadId, Create/Delete/Signal/WaitSema, sceSifSetDma/DmaStat, sceSifInitRpc/BindRpc/CallRpc, fileio, sceSifRebootIop/SyncIop/LoadModuleBuffer, IOP heap, DIntr/EIntr | 128 / 34 | stubs are original asm (counted finished); RPC core `sceSifCallRpc` and `sceSifInitIopHeap` not decompiled |
| libgcc (soft float, 64-bit div) | `__extendsfdf2` 6 / 56 sites, others internal | | C (exact) |
| libsn `vu.o` look-alike (0x1207B8) | `sceGsResetPath`, `sceGsSyncPath`: 4+16 exe, 0+7 level | 20 / 7 | INCLUDE_ASM (both) |
| libcdvd (0x1208E8-0x121B78) | `sceCdSync` 10+1, `sceCdInit`, `sceCdDiskReady` 5, `sceCdMmode`, `sceCdRead` 2, `sceCdGetError`, `sceCdBreak`, `sceCdReadClock` 4 | 26 / 1 | `Init`/`DiskReady`/`Read` INCLUDE_ASM, rest C |
| libgraph (0x121B78-0x123168) | `sceGsResetGraph` 4, `sceGsSetDefDispEnv`, `sceGsPutDispEnv`, `sceGsSetDefDrawEnv` 3+2, `sceGsPutDrawEnv`, **`sceGsSyncV` 24+12**, `sceGsSetDefLoadImage` 18+7, `sceGsExecLoadImage` 10+3, `sceGsSetDefStoreImage`, `sceGsExecStoreImage`, `sceGsSyncVCallback` 3+1 | 62 / 31 (+4 / 1 for SyncVCallback) | mixed: Def*Image, DefDispEnv, StoreImage INCLUDE_ASM |
| libdma (0x123168-0x1236F0) | `sceDmaGetChan`, `sceDmaReset`, `sceDmaSend` (+ internal PutEnv, Pause) | 7 / 0 | C |
| libmc (0x1236F0-0x1245F8) | 13 (section 7) | 38 / 0 | C (exact) |
| libdbc / libpad2 / libvib (0x1245F8-0x1252A0) | `sceDbcInit`, `scePad2Init/CreateSocket/Read/GetButtonProfile/GetState`, `sceVibGetProfile` (all from `init_pads` and the pad reader) | 7 / 0 | C (exact; `sceVibSetActParam` dead-stripped) |
| libvu0 (0x1252A0-0x125630) | `RotMatrixX/Y/Z`, UnitMatrix-class helpers, 2 internal entries | 16 / 34 (the level count includes two mid-function entry points with 22 and 4 level callers) | asm / INCLUDE_ASM |
| libmpeg + libipu + IPU DMA (0x125630-0x12D2A0) | 10 (`sceMpegInit`, `Create`, `Delete`, `GetPicture`, `AddCallback`, `AddStrCallback`, `Reset`, `DemuxPssRing`, ...) | 14 / 0 | C mostly; decoder core `func_00125630..` UNDONE (9 functions, 6 KB) |
| libscf (0x12D2A0-0x12D868) | `sceScfGetLanguage`, `sceScfGetLocalTimefromRTC` | 5 / 0 | C |
| 989snd (0x12DB68-0x12F308) | 42 (`snd_FlushSoundCommands` 23+7, `snd_SetMasterVolume` 16, `snd_PlayVAGStreamByLocEx_CB` 11, bank load/unload, VAG streams, movie sound, reverb, doppler) | 128 / 15 | C except `snd_StartSoundSystem`, `snd_SendIOPCommandNoWait`, `snd_SendCurrentBatch` (RPC layer, UNDONE) |
| game `wad.c`/`permcb.c` (0x12F308-) | `wad_GetSectors`, TOC and level header reads | 5 / 0 | C |

By functional area:

- **Pad:** libpad2 over the IOP `PsIIpdman`/`dbcman`/`sio2man` modules. `init_pads` (`func_00217EE8`, C) = `sceDbcInit`, `scePad2Init(0)`, `scePad2CreateSocket(...)`; the per-frame reader `func_00217F68` (C, 540 B) calls `scePad2Read`/`GetState`/`GetButtonProfile`/`sceVibGetProfile` and fills a 16 x 0x330-byte `pad2_info` table `D_0015B640`/`D_0013CA40`; `UpdatePad` `func_00218908`; `func_002181F0` (UNDONE, 1,816 B) post-processes. Vibration is computed in `actuator.c` (C). Single caller each: this is a thin, easily replaced layer, but `func_002181F0` is open.
- **Sound and IOP modules:** all sound goes through the 989 Studios library `989snd.c` (C, ~42 entry points) over SIF RPC to the IOP module `989snd_Library` + `Sound_Device_Library` (libsd). The RPC layer is `sceSifCallRpc` (UNDONE) with batching in `snd_SendCurrentBatch`. A native build should replace the **`snd_*` API** (and the `sound.c`/`music.c`/`stream.c` layer above it) with a host mixer; it is the cleanest cut. The bank file formats are the 989 `.bnk` containers (level header "sound bank", TOC 0x14E0).
- **IOP modules loaded by `InitOnce`** [data: names inside the decompressed bundle at TOC 0x12C0]: `sio2man`, `mcman`, `mcserv`, `Dbc_Manager` (dbcman), `PsIIsio2d` (sio2d), `PsIIpdman` (pdman), `IOP_stash_daemon` (the game's own "stash" daemon used by `Stash_SendData` `func_00234158`/`func_L00_00295010` to ship data EE to IOP via `sceSifSetDma`), `libsd`, `989snd`. The IOP image `IOPRP243.IMG` (rebooted at startup) supplies cdvd, sifcmd, etc.
- **Threads, semaphores, interrupts:** the game is single-threaded and polls. Threads/semaphores/Intc handlers are used only by the movie player (`movie.c` `initAll`/`termAll`: 1 CreateThread, 1 StartThread, 1 ChangeThreadPriority, 9 `SignalSema` + 9 `WaitSema` in `vibuf.c`, Add/RemoveIntcHandler for the IPU/vblank) and the VIF1 DMAC handler. The only game interrupt callbacks are `func_0012F308` (vsync), `func_00235118` (VIF1 DMAC), `func_0023C7A8` (movie vblank).
- **Timers:** T1 as the frame clock (every loop), T0 as a profiling counter (written 0 in `partupd_*`, 4 uses), T2 mode read in kernel init.
- **cdvd:** section 6. **sif/RPC:** `sceSifInitRpc` (2 sites), `sceSifBindRpc`, `sceSifCallRpc`, `sceSifSetDma` (3+1: `LoadIRXModule`, `Stash_SendData`, movie ADPCM), `sceSifDmaStat` (2). **graph, dma, mc:** above.
- **Kernel misc:** `FlushCache` is called at 68 sites (53 exe + 15 level) and must remain a no-op that keeps order; `EnableCache`; `GetMemorySize`-class stubs only inside the kernel.

---


## Appendix B. Sony / kernel / runtime entry points called from game code

(generated; names for libkernl syscall stubs come from the syscall number in each retail stub matched against the symbol list of `libkernl.a`'s `klib.o`; other names from `config/names.tsv` or by size/order match against the SDK archive symbol tables; "?" marks a guess.)

**newlib libc** (13 entry points called from game code; 112 exe sites, 257 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_001151B4 | memcmp | 1 | 0 | INCLUDE_ASM (not decompiled) |
| func_00115248 | memcpy | 8 | 2 | INCLUDE_ASM (not decompiled) |
| func_001153FC | memset | 16 | 18 | INCLUDE_ASM (not decompiled) |
| func_001160C8 | srand | 1 | 1 | C (matched) |
| func_001160D8 | rand | 9 | 158 | C (matched) |
| func_00116248 | sprintf | 51 | 71 | C (matched) |
| func_00116428 | strchr | 1 | 0 | INCLUDE_ASM (not decompiled) |
| func_001165B8 | strcmp | 3 | 0 | INCLUDE_ASM (not decompiled) |
| func_001166FC | strcpy | 6 | 1 | INCLUDE_ASM (not decompiled) |
| func_00116810 | strlen | 5 | 6 | INCLUDE_ASM (not decompiled) |
| func_00116948 | strncmp | 2 | 0 | INCLUDE_ASM (not decompiled) |
| func_00116B00 | strncpy | 8 | 0 | INCLUDE_ASM (not decompiled) |
| func_00116CC0 | strstr | 1 | 0 | C (matched) |

**libkernl (syscalls, intr, thread, tty, sif)** (36 entry points called from game code; 128 exe sites, 34 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00118A90 | AddIntcHandler (syscall 0x10) | 1 | 0 | original asm (counted finished) |
| func_00118AA0 | RemoveIntcHandler (syscall 0x11) | 1 | 0 | original asm (counted finished) |
| func_00118AB0 | AddDmacHandler (syscall 0x12) | 3 | 0 | original asm (counted finished) |
| func_00118AD0 | RemoveDmacHandler (syscall 0x13) | 3 | 0 | original asm (counted finished) |
| func_00118B50 | CreateThread (syscall 0x20) | 1 | 0 | original asm (counted finished) |
| func_00118B60 | DeleteThread (syscall 0x21) | 1 | 0 | original asm (counted finished) |
| func_00118B70 | StartThread (syscall 0x22) | 1 | 0 | original asm (counted finished) |
| func_00118B80 | TerminateThread (syscall 0x25) | 1 | 0 | original asm (counted finished) |
| func_00118BA0 | ChangeThreadPriority (syscall 0x29) | 1 | 0 | original asm (counted finished) |
| func_00118BC0 | RotateThreadReadyQueue (syscall 0x2B) | 1 | 0 | original asm (counted finished) |
| func_00118BE0 | GetThreadId (syscall 0x2F) | 1 | 0 | original asm (counted finished) |
| func_00118C70 | CreateSema (syscall 0x40) | 1 | 0 | original asm (counted finished) |
| func_00118C80 | DeleteSema (syscall 0x41) | 1 | 0 | original asm (counted finished) |
| func_00118C90 | SignalSema (syscall 0x42) | 9 | 0 | original asm (counted finished) |
| func_00118CB0 | WaitSema (syscall 0x44) | 9 | 0 | original asm (counted finished) |
| func_00118D60 | EnableCache (syscall 0x61) | 1 | 0 | original asm (counted finished) |
| func_00118D80 | FlushCache (syscall 0x64) | 53 | 15 | original asm (counted finished) |
| func_00118E10 | sceSifDmaStat (syscall 0x76) | 2 | 0 | original asm (counted finished) |
| func_00118E20 | sceSifSetDma (syscall 0x77) | 3 | 1 | original asm (counted finished) |
| func_00119328 | EnableIntc? (intr.o) | 1 | 0 | original asm (counted finished) |
| func_00119390 | DisableIntc? (intr.o) | 1 | 0 | original asm (counted finished) |
| func_001193F8 | DisableDmac | 2 | 0 | original asm (counted finished) |
| func_00119460 | EnableDmac | 2 | 0 | original asm (counted finished) |
| func_0011AE20 | sceSifInitRpc | 2 | 0 | C (matched) |
| func_0011B2F8 | sceSifBindRpc | 1 | 0 | C (matched) |
| func_0011B4C8 | sceSifCallRpc | 2 | 0 | INCLUDE_ASM (not decompiled) |
| func_0011B6B8 | sceSifCheckStatRpc (size match, not unique) | 1 | 0 | C (matched) |
| func_0011BF48 | sceFsReset (size match) | 1 | 0 | C (matched) |
| func_0011BF80 | sceOpen | 3 | 3 | C (matched) |
| func_0011C208 | sceClose | 3 | 3 | C (matched) |
| func_0011C388 | sceLseek | 6 | 6 | C (matched) |
| func_0011C5C0 | sceRead | 1 | 1 | C (matched) |
| func_0011C820 | sceWrite | 5 | 5 | C (matched) |
| func_0011CB40 | sceSifInitIopHeap | 1 | 0 | INCLUDE_ASM (not decompiled) |
| func_0011CBC8 | sceSifAllocIopHeap (inferred from LoadIRXModule) | 1 | 0 | C (matched) |
| func_0011CCB0 | sceSifFreeIopHeap (inferred) | 1 | 0 | C (matched) |

**libkernl (eeloadfile, IOP reboot, TLB, initsys)** (5 entry points called from game code; 11 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_0011D078 | sceSifLoadModuleBuffer (inferred) | 1 | 0 | C (matched) |
| func_0011D210 | sceSifSyncIop | 1 | 0 | C (matched) |
| func_0011D248 | sceSifRebootIop | 1 | 0 | C (matched) |
| func_0011D960 | DIntr | 4 | 0 | original asm (counted finished) |
| func_0011D9A8 | EIntr | 4 | 0 | original asm (counted finished) |

**VU1/DMA reset (libsn vu.o?)** (2 entry points called from game code; 20 exe sites, 7 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_001207B8 | sceGsResetPath | 4 | 0 | INCLUDE_ASM (not decompiled) |
| func_00120858 | sceGsSyncPath | 16 | 7 | INCLUDE_ASM (not decompiled) |

**libcdvd** (9 entry points called from game code; 30 exe sites, 1 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00120F30 | sceCdSync | 10 | 1 | C (matched) |
| func_001211B0 | sceCdInit | 2 | 0 | INCLUDE_ASM (not decompiled) |
| func_00121490 | sceCdDiskReady | 5 | 0 | INCLUDE_ASM (not decompiled) |
| func_00121688 | sceCdMmode | 1 | 0 | C (matched) |
| func_00121750 | sceCdRead | 2 | 0 | INCLUDE_ASM (not decompiled) |
| func_00121930 | sceCdGetError | 1 | 0 | C (matched) |
| func_001219C8 | sceCdBreak | 1 | 0 | C (matched) |
| func_00121A80 | sceCdReadClock | 4 | 0 | C (matched) |
| func_00121B78 | sceGsResetGraph | 4 | 0 | C (matched) |

**libgraph** (9 entry points called from game code; 58 exe sites, 31 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00121DC8 | sceGsSetDefDispEnv | 1 | 1 | INCLUDE_ASM (not decompiled) |
| func_00122140 | sceGsPutDispEnv | 1 | 0 | C (matched) |
| func_001222C8 | sceGsSetDefDrawEnv | 3 | 2 | C (matched) |
| func_001224B0 | sceGsPutDrawEnv | 1 | 0 | C (matched) |
| func_00122598 | sceGsSyncV | 24 | 12 | C (matched) |
| func_00122630 | sceGsSetDefLoadImage | 18 | 7 | INCLUDE_ASM (not decompiled) |
| func_00122818 | sceGsSetDefStoreImage | 0 | 3 | INCLUDE_ASM (not decompiled) |
| func_00122958 | sceGsExecLoadImage | 10 | 3 | C (matched) |
| func_00122AD8 | sceGsExecStoreImage | 0 | 3 | INCLUDE_ASM (not decompiled) |

**libgraph SyncVCallback + libdma** (4 entry points called from game code; 10 exe sites, 1 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00123168 | sceGsSyncVCallback | 3 | 1 | C (matched) |
| func_001232E0 | sceDmaGetChan | 2 | 0 | C (matched) |
| func_00123308 | sceDmaReset | 2 | 0 | C (matched) |
| func_001235C8 | sceDmaSend | 3 | 0 | C (matched) |

**libmc** (13 entry points called from game code; 38 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_001236F0 | sceMcInit | 1 | 0 | C (matched) |
| func_001238B0 | sceMcOpen | 5 | 0 | C (matched) |
| func_001239D8 | sceMcMkdir | 1 | 0 | C (matched) |
| func_00123A10 | sceMcClose | 9 | 0 | C (matched) |
| func_00123AC8 | sceMcSeek | 2 | 0 | C (matched) |
| func_00123C30 | sceMcRead | 4 | 0 | C (matched) |
| func_00123D48 | sceMcWrite | 4 | 0 | C (matched) |
| func_00123F30 | sceMcSync | 3 | 0 | C (matched) |
| func_00124068 | sceMcGetInfo | 2 | 0 | C (matched) |
| func_001241F0 | sceMcGetDir | 3 | 0 | C (matched) |
| func_00124340 | sceMcFormat (by archive order) | 1 | 0 | C (matched) |
| func_00124410 | sceMcDelete | 2 | 0 | C (matched) |
| func_00124528 | sceMcUnformat (by archive order) | 1 | 0 | C (matched) |

**libdbc** (1 entry points called from game code; 1 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00124650 | sceDbcInit | 1 | 0 | C (matched) |

**libpad2** (5 entry points called from game code; 5 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00124B88 | scePad2Init | 1 | 0 | C (matched) |
| func_00124BC8 | scePad2CreateSocket | 1 | 0 | C (matched) |
| func_00124D18 | scePad2Read | 1 | 0 | C (matched) |
| func_00124DF0 | scePad2GetButtonProfile | 1 | 0 | C (matched) |
| func_00124EE0 | scePad2GetState | 1 | 0 | C (matched) |

**libvib** (1 entry points called from game code; 1 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00125218 | sceVibGetProfile | 1 | 0 | C (matched) |

**libvu0** (6 entry points called from game code; 16 exe sites, 34 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_001252C0 | libvu0 internal entry (mid-function) | 0 | 22 | label |
| func_00125328 | libvu0 internal entry (mid-function) | 0 | 4 | label |
| func_00125358 | libvu0 helper (UnitMatrix or InterVector) | 4 | 2 | INCLUDE_ASM (not decompiled) |
| func_001253F8 | sceVu0RotMatrixZ | 4 | 2 | original asm (counted finished) |
| func_001254A0 | sceVu0RotMatrixX | 4 | 2 | original asm (counted finished) |
| func_00125548 | sceVu0RotMatrixY | 4 | 2 | original asm (counted finished) |

**libmpeg + IPU DMA** (10 entry points called from game code; 14 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_0012AD10 | sceMpegDemuxPssRing | 1 | 0 | C (matched) |
| func_0012B008 | sceMpegAddStrCallback | 1 | 0 | C (matched) |
| func_0012B870 | sceMpegInit | 1 | 0 | C (matched) |
| func_0012B918 | sceMpegCreate | 1 | 0 | C (matched) |
| func_0012BB20 | sceMpegDelete | 1 | 0 | C (matched) |
| func_0012BB30 | sceMpegGetPicture | 1 | 0 | C (matched) |
| func_0012BB88 | libmpeg (tiny, not unique) | 1 | 0 | C (matched) |
| func_0012BB98 | libmpeg (tiny, not unique) | 1 | 0 | C (matched) |
| func_0012BBA8 | sceMpegReset? | 1 | 0 | C (matched) |
| func_0012BC50 | sceMpegAddCallback | 5 | 0 | C (matched) |

**libscf** (2 entry points called from game code; 5 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_0012D380 | sceScfGetLanguage | 1 | 0 | C (matched) |
| func_0012D818 | sceScfGetLocalTimefromRTC | 4 | 0 | C (matched) |

**989snd** (42 entry points called from game code; 128 exe sites, 15 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_0012DB68 | snd_StartSoundSystem | 1 | 0 | INCLUDE_ASM (not decompiled) |
| func_0012DDC0 | snd_FlushSoundCommands | 23 | 7 | C (matched) |
| func_0012E060 | snd_BankLoadByLoc | 1 | 0 | C (matched) |
| func_0012E1C8 | snd_BankLoadFromEE_CB | 2 | 0 | C (matched) |
| func_0012E2E8 | snd_ResolveBankXREFS | 6 | 0 | C (matched) |
| func_0012E318 | snd_UnloadBank | 2 | 0 | C (matched) |
| func_0012E348 | snd_SetMasterVolume | 16 | 0 | C (matched) |
| func_0012E380 | snd_SetPlaybackMode | 3 | 0 | C (matched) |
| func_0012E3C0 | (unnamed) | 1 | 0 | C (matched) |
| func_0012E3F8 | snd_SetGroupVoiceRange | 3 | 0 | C (matched) |
| func_0012E448 | (unnamed) | 2 | 0 | C (matched) |
| func_0012E4A8 | (unnamed) | 2 | 0 | C (matched) |
| func_0012E4F8 | snd_StopAllSounds | 2 | 0 | C (matched) |
| func_0012E528 | snd_PauseAllSoundsInGroup | 2 | 2 | C (matched) |
| func_0012E558 | snd_ContinueAllSoundsInGroup | 1 | 3 | C (matched) |
| func_0012E588 | snd_SoundIsStillPlaying_CB | 3 | 0 | C (matched) |
| func_0012E600 | (unnamed) | 2 | 0 | C (matched) |
| func_0012EC30 | (unnamed) | 6 | 1 | C (matched) |
| func_0012EC40 | snd_reset_state_and_flush_commands | 8 | 1 | C (matched) |
| func_0012EC60 | snd_InitVAGStreamingEx | 1 | 0 | C (matched) |
| func_0012ED10 | snd_StopAllStreams | 1 | 0 | C (matched) |
| func_0012ED48 | snd_PlayVAGStreamByLocEx_CB | 11 | 0 | C (matched) |
| func_0012EDB0 | snd_PauseVAGStream | 1 | 0 | C (matched) |
| func_0012EDE0 | snd_ContinueVAGStream | 3 | 0 | C (matched) |
| func_0012EE10 | snd_GetVAGStreamTimeRemaining_CB | 1 | 0 | C (matched) |
| func_0012EE40 | snd_IsVAGStreamBuffered_CB | 1 | 0 | C (matched) |
| func_0012EE70 | snd_StreamSafeCheckCDIdle | 2 | 0 | C (matched) |
| func_0012EE98 | snd_StreamSafeCdRead | 1 | 0 | C (matched) |
| func_0012EF48 | snd_StreamSafeCdSync | 4 | 1 | C (matched) |
| func_0012EFE8 | snd_StreamSafeCdBreak | 1 | 0 | C (matched) |
| func_0012F030 | snd_StreamSafeCdGetError | 1 | 0 | C (matched) |
| func_0012F068 | snd_StreamSafeCdCallback | 2 | 0 | C (matched) |
| func_0012F0A8 | (unnamed) | 3 | 0 | C (matched) |
| func_0012F0E8 | snd_PreAllocReverbWorkArea | 1 | 0 | C (matched) |
| func_0012F120 | snd_AutoReverb | 1 | 0 | C (matched) |
| func_0012F1A8 | (unnamed) | 1 | 0 | C (matched) |
| func_0012F1E8 | snd_ResetMovieSound | 1 | 0 | C (matched) |
| func_0012F220 | (unnamed) | 1 | 0 | C (matched) |
| func_0012F248 | snd_StartMovieSound | 1 | 0 | C (matched) |
| func_0012F288 | snd_UpdateMovieADPCM | 1 | 0 | C (matched) |
| func_0012F2B8 | snd_GetMovieNAX | 1 | 0 | C (matched) |
| func_0012F2E0 | snd_GetDopplerPitchMod | 1 | 0 | C (matched) |

**wad (disc sector table)** (3 entry points called from game code; 5 exe sites, 0 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_0012F348 | wad_GetSectors_FiiPv | 2 | 0 | C (matched) |
| func_0012F3F8 | load_disc_sectors_into_global_buffer | 1 | 0 | C (matched) |
| func_0012F4A8 | read_file_entry_with_retry | 2 | 0 | C (matched) |

**libgcc** (1 entry points called from game code; 6 exe sites, 56 level-code sites)

| address | name | exe sites | level-code sites | in src/core as |
|---|---|---:|---:|---|
| func_00120778 | __extendsfdf2 (libgcc) | 6 | 56 | C (matched) |
