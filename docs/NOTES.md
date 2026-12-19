# Notas de análise — Tokyo Xtreme Racer: Drift 2 (SLUS-21394, NTSC-U, v1.01)

Tudo aqui foi extraído do ELF `SLUS_213.94` e do `BUILD.TOC` com os scripts de `tools/`.
Nenhum dado do jogo é versionado (veja `.gitignore`): cada pessoa fornece a própria cópia.

## Disco

```
BUILD.DAT   ~1,7 GB   pacote de assets (lido via BUILD.TOC)
BUILD.TOC   311 KB    tabela do pacote
SLUS_213.94 2,9 MB    ELF principal
SYSTEM.CNF            BOOT2 = cdrom0:\SLUS_213.94;1, VER 1.01, VMODE NTSC
IRX\                  módulos do IOP
MOV\                  vídeos .PSS (MPEG-2): MV0, MV1, MV2
```

## ELF

| Item | Valor |
|---|---|
| Tipo | ELF32 EXEC, MIPS R5900 (flags `0x20924000`, eabi64) |
| Entrada | `0x00100008` (crt0 padrão: zera os 128 bits de todos os GPRs com `padduw`, HI/LO, FPR) |
| Segmento | 1 LOAD em `0x00100000`, filesz `0x2E4F00`, memsz `0x404E80` (BSS ≈ 1 MB) |
| Símbolos | nenhum (stripped); sem seções separando .text/.data |
| Compilador | MW MIPS C Compiler 2.4.1.01 (CodeWarrior), **C++** (há thunks de chamada virtual `jr $t9`) |
| Empacotamento | nenhum: código em claro |

### Mapa de memória (estimado)

| Faixa | Conteúdo |
|---|---|
| `0x100000–0x3891F4` | código (blocos contínuos sem opcodes inválidos) |
| `0x3891F4–0x3E4F00` | dados: rodata, tabelas de ponteiros, strings das libs do SDK, .data |
| `0x3E4F00–0x504E80` | BSS |

### Números (gerados por `tools/analyze.py`)

- 5.780 funções (3.936 por `jal`, 482 por tabelas de ponteiros, o resto por prólogo após retorno, saltos entre funções e stubs de syscall). 100% terminam em `jr ra`/`j`/`jr` + delay slot.
- ~94% das funções começam alinhadas em 16 bytes (99% das achadas por tabelas de ponteiros): útil como heurística. As achadas só por tabela de ponteiros quase nunca têm prólogo (7%): são métodos virtuais pequenos.
- 458 jump tables de `switch` (7.173 entradas); todas com alvos dentro da função do `jr`.
- 222 tabelas de ponteiros de código em dados (vtables/callbacks), 2.809 entradas.
- 168 pontos de `syscall`, 145 números distintos (stubs do SDK, `addiu $v1,$zero,N; syscall`).
- COP2 (VU0 macro) raro: ~500 instruções. MMI: ~850.

Os arquivos `config/*.toml` são **rascunhos**: revisar no Ghidra / PCSX2 e voltar como config final.

## Bibliotecas do SDK linkadas (substituir por HLE, não recompilar)

libgraph, libdma, libipu (MPEG), libcdvd, libmc, libpad2, libdbc (DualShock via SIO2/DBC), liblgdev (volante Logitech),
libsifrpc, stdio/FIO do kernel, libc/libc++ do MW.

Há strings de erro do SDK (`sceGsPutDrawEnv`, `sceCdStRead`...) úteis para identificar essas rotinas por assinatura.

## Módulos IOP carregados do disco

`IOPRP300.IMG`, `CDVDSTM`, `SIO2MAN`, `DBCMAN`, `SIO2D`, `PAD2\DS2O`, `LIBSD`, `MODHSYN`, `MODMIDI`, `USBD`,
`LGD\LGDEV`, `MCMAN`, `MCSERV`, `XVI\XVI_IOP`, `XVI\XVI_SND`.
Os dois `XVI_*` são módulos de áudio próprios do jogo: o protocolo RPC deles precisa ser descoberto
(ou o IOP emulado).

## BUILD.TOC e compressão dos assets

Ver `tools/toc.py` e `tools/ucl.py`. Cabeçalho de 16 bytes (contagem = 19.869 + 3 palavras desconhecidas), depois
entradas de 16 bytes `(setor_inicial, tamanho, aux, flags)`. Setor = 2048 bytes. A última entrada termina
exatamente no tamanho do `BUILD.DAT`. O jogo acessa arquivos por **índice**, não por nome.

**Confirmado com 4 amostras reais** (entradas 0, 1, 2 e 10000):

- `aux` = **tamanho descomprimido**. Em todas as amostras ele é igual ao `block_size` do fluxo UCL.
- Cada entrada comprimida é um contêiner **UCL** (`00 e9 'UCL' ff 01 1a`), método `0x2B` = NRV2B, nível 7, com um bloco
  (campos big endian: flags, método, nível, block_size; depois `out_len`, `in_len`, dados, terminador 0).
- O fluxo de bits é a variante **NRV2B LE32** (`ucl_nrv2b_decompress_le32`): bits de controle vêm de palavras
  de 32 bits little endian, MSB primeiro. O decodificador "8 bits" do `uclpack` **não** funciona nesses dados.
- Validação: os 4 decodificam para exatamente `aux` bytes, consumindo todo o fluxo. As entradas 1 e 2 viram
  texturas **TIM2** (320x448, 8 bpp, paleta de 256 cores) cujo cabeçalho fecha com o tamanho do arquivo
  (`16 + total == tamanho`, `cabeçalho + paleta + imagem == total`).
- `tests/test_ucl.py` testa o decodificador com um codificador escrito no próprio teste (10 casos; sem dados do jogo).

Conteúdo das amostras: entrada 0 = 27.806 bytes de dados binários (aparece o float 1.0 no início); 1 e 2 = TIM2;
10000 = 13.312 bytes de dados binários.

Em aberto:

- `flags`: 0 nas entradas 0–2 e 11 na 10000; significado desconhecido (tipo de recurso?).
- ~270 entradas têm `aux` = 0: provavelmente guardadas sem compressão (a verificar com amostras).
- Entradas 3027–3098 (72) quebram a contiguidade. A 3027 tem 1.102.381.056 bytes (≈ área dos vídeos);
  as 71 seguintes têm "tamanhos" terminando em `…004` e soma que não bate. Layout diferente, a decodificar.
- Formato dos dados não-TIM2 (modelos, pistas, áudio) e se há mais de um bloco UCL em entradas maiores.

## Recompilador (`tools/recomp.py`) — estado

- Gera C para as 5.780 funções (~657 mil instruções MIPS, ~36 MB de C em 49 arquivos) em ~2 s.
- **Todo o C compila** (gcc) e **linka** em um executável de ~19 MB junto com `runtime/`. 0 destinos de salto/chamada não resolvidos, 0 mnemônicos não implementados.
- `tests/test_recomp.py` compila e executa código MIPS sintético e confere o resultado: condição do branch avaliada antes do delay slot, slot em branch tomado, branch-likely, recursão com pilha, `switch` por jump table, `lwl/lwr/swl/swr`, `div`, extensão de sinal, laços, tail call e `jalr`. 30 verificações passam.
- Semântica de FPU é IEEE simples (o EE real não tem NaN/Inf e arredonda para zero): a revisitar por jogo.
- MMI implementado em `runtime/src/mmi.c` (30 testes unitários, valores esperados calculados à mão da especificação).
  Não implementadas (o jogo não usa): PMULT*/PMADD*/PMSUB*/PHMADH/PHMSBH/PDIV*, PMTHL e a maioria das variantes de PMFHL.
- Ainda **não implementado no runtime** (o código gerado chama estas funções):
  - VU0 macro: 35 mnemônicos (vnop, vadd, vmulax, vsub, vclipw, vmul, vmaddw, ...), ~400 sítios.
  - Kernel (syscalls, threads, semáforos, interrupções), DMA, SIF/RPC, GS.
- Smoke test: o `crt0` real executa nativamente (zera registradores, limpa o BSS) e chega na syscall 60 (`SetupThread`).
  Esse teste achou um bug no analisador (stubs de syscall cortavam funções com syscall inline): corrigido.
- O gerador agora trata explicitamente funções que podem "cair" no fim (3 hoje, todas terminando em `jal` para
  função que provavelmente não retorna) e as reporta em `generated/stats.txt`.

## Próximos passos

1. Identificar as funções do SDK por assinatura (strings + padrões de código) e marcá-las como HLE.
2. Gerador de C a partir de `functions.toml` (primeiro as funções "folha", sem chamadas).
3. Runtime mínimo: memória do EE (32 MB, mesmos endereços), registradores 128-bit, syscalls do kernel.
4. Camada de disco: ler `BUILD.DAT` por setor/índice e descomprimir UCL (decodificador em Python pronto; falta a versão em C para o runtime).
5. Backend do GS (Vulkan/D3D12/OpenGL), VU1, áudio (XVI), vídeo (PSS).

## Boot trace (kernel HLE v0) — `runtime/host/main.c`

Host driver loads the ELF, `ee_kernel_init`, calls the entry. Findings so far:
- crt0 → libkernel init `0x11df18`. `0x11de08` scans kernel memory with syscall 0x83 (a0=0x80000000,
  a1=0x80080000) looking for kernel structures; stubbed (`hle_kernel_probe`, config/hle.toml).
- Syscalls seen and still unimplemented: 0x74, 0x5a, 0x5b, 0x4a, 0x4b, 0x78, 0x12, 0x7a, 0x83.
- Hardware touched: 0x10001010/0x10001810 (timer), 0x1000e010 (D_STAT), 0x1000c000 (SIF0 DMA).
- C++ static constructors (23 stubs, 0x3E0C00–0x3E1AB8, table at 0x3E1AC0) sit after the data; added as
  `EXTRA_RANGES` in tools/analyze.py (5804 functions now). `main()` (0x131dd0) is reached and ctors run.
- Next wall: SIF/RPC init (waits for the IOP) — needs SIF HLE.

## Boot trace, round 2 (SIF/CD/GS)
SDK routines replaced by HLE (config/hle.toml → runtime/src/hle.c, sif.c):
`0x11de08` kernel probe, `0x117160` sceSifInitRpc, `0x117908` sceSifBindRpc, `0x117ae8` sceSifCallRpc,
`0x11d2d0` sceSifRebootIop (image "cdrom0:\IRX\IOPRP300.IMG;1"), `0x11d280` sceSifSyncIop, `0x11cda0` sceSifLoadModule.
RPC servers are registered with `ee_sif_register(id, handler)`; calls complete synchronously.
RPC ids seen: 0x80000592 (sceCdInit, unhandled → recv zeroed), 0x80000003 (bind only).
Kernel additions: SIF syscalls 0x76–0x7A (SMFLAG reports IOP booted), Add/RemoveDmacHandler, EI/DI via cop0 Status.EIE.
`runtime/src/hw.c`: INTC (STAT/MASK), GS CSR with 59.94 Hz vblank from the host clock, other regs stored + logged once.
Seen next: GS PMODE/SMODE2/DISPFB.. writes, DMA ch 9/10/… (0x1000A000, 0x10009000, 0x10003C00), syscall 0x7c,
then **first VU0 macro instruction (cfc2 vi29)** — VU0 runtime is the next wall.
Unknown RPC/IRX services needed: cdvd, (sound/pad/mc not yet reached).

## Boot trace, round 3 (VU0, Logitech, sound)
- `runtime/src/vu0.c`: VU0 macro mode (all arithmetic families, ACC ops, itof/ftoi, abs, clipw, div/sqrt/rsqrt,
  opmula/opmsub, VI integer ops, cfc2/ctc2). IEEE round-to-nearest, flags per manual, unverified vs hardware.
- Analyzer: a function can end with an unconditional `b`; prologue after it now starts a function (5811 funcs).
- 0x114168 (DECI2 open) → returns -1; otherwise the game spins on the debugger link.
- IOP services (runtime/src/iop_services.c): Logitech lgDev (id 0x046D046D, cmd 12 init → reply word[1] = 0x010B2400).
- RPC ids still unhandled (zero reply): 0x80000592 (cd init), 0x80000593, 0x80000595, 0x80000003, 0x80000006,
  0x80000400, 0x80001300, 0x00099900 (the game's own sound driver: cmds 256..271, 512).
- Current stop: the game's sound library (0x31e430 / 0x31e710) polls SIF SREGs written by its IOP sound
  module (needs its protocol reverse-engineered) → plan: HLE the sound API at game-function level first (silent),
  real audio later. Trace syscalls with `EE_TRACE_SYSCALLS=1`.

## Boot trace, round 4 (threads, timers, DMA/GIF, main loop reached)
- cop0 Status starts with IE=1 (the SDK's InIntrContext = !IE; with IE=0 every StartThread failed).
- ReferThreadStatus reports PS2 THS_* codes (DORMANT=0x10 ...), the SDK checks it.
- Hardware: timers T0-T3 (count/compare, EQUF, INTC 9-12), INTC mask via EnableIntc, virtual time jumps to the next
  event when every guest thread is blocked (ee_hw_idle).  DMA controller (dma.c): GIF/VIF1 chain+normal, SPR copy,
  SIF/IPU complete instantly, D_STAT.  GIF parser (gif.c) → gs_write_reg (gs.c, counters only; no renderer yet).
- Analyzer: addresses built with lui+addiu that land on a function boundary seed functions (5862 total).
- SIF cmd 0x80000001 (sound driver handshake) is answered by setting SREG 31.
- **Current state**: the game reaches its main loop (func 0x1ac1f0 → 0x1abc10, a streaming/command state machine) and
  spins issuing sound-driver RPC (id 0x00099900) command #260 (≈860k calls / 5 s) because the IOP side never
  completes it.  Protocol facts: the game's sound lib sends via 0x31f940 (cmd id = 256+n, args copied to 0x502e40,
  reply buffer 0x502e80); completions come back as SIF user-cmd handler 0x31e930(code 0x400..0x405, packet) which
  looks up a slot (table pointer at 0x502dd0, stride 0x154) and calls slot+0x68 callback(slot, &slot[0x44], slot+0x64).
  Next: emulate that completion path (or HLE the sound library) so the loop proceeds; then CDVD RPCs.
- Windows: CMakeLists.txt + build_windows.bat added (untested on MSVC here).  Time source has a QPC branch.

## Round 5 (sound completion, CDVD)
- Sound driver RPC (0x99900) now completes at once; if the caller armed the callback globals (0x4C5978/0x4C597C) it is
  invoked as callback(0, recv, ctx) → the main loop proceeds, GS regs 0x12000070.. get written.
- `cdvd.c`: libcdvd RPC servers (init 0x80000592, scmd 0x80000593, ncmd 0x80000595 [1=read, 14=sync],
  search 0x80000597, diskready 0x8000059a) on top of a host directory (`--disc DIR`, env TXRD2_DISC; default = ELF folder).
  Files get synthetic LSNs on first search.  Layout of the search packet is a guess; check with EE_TRACE_CD=1.
- Worker 0x186740 sums TOC entry sizes (table at 0x40B070) and loops forever while the TOC is not loaded.
- After that the game polls scmd #3 ~20k times then every thread blocks (virtual time jumps to 157k frames):
  something it waits for is never signalled (candidate: CD status via scmd #3, or an IOP→EE SIF cmd).
- Syscalls still unimplemented: 0x02 SetGsCrt, 0x71 GsPutIMR, 0x4a/0x4b.

## Round 6 – CD boot path

* Busy-wait loops never yielded (cooperative scheduler): recomp.py now emits `EE_TICK(c)` on backward
  branches (`ee_preempt`: polls devices/timers and reschedules every 4096 back-edges).
* CDVD protocol facts (verified from the game's libcdvd wrappers):
  * scmd #3 = sceCdGetDiskType (0x14 = PS2 DVD; the game skips BUILD.TOC loading unless it sees 0x14).
  * ncmd #6 = sceCdSync-style poll, result 0 = idle.  ncmd #14 = status, 0 = not busy.
  * RPC 0x80000597 (search): name at send+0x24; the IOP writes the sceCdlFILE (lsn,size) back into the
    SEND buffer; the recv word is the found flag.
* Result: BUILD.TOC is loaded into the guest (table at [0x3FB070], flag [0x3FB060]=1), the game searches all
  `\MOV\*.PSS` files and starts streaming BUILD.DAT.  With a zero-filled BUILD.DAT the script interpreter at
  0x2089d0 runs off into garbage, so further progress needs the real BUILD.DAT.
* `EE_WATCH=1` prints the TOC table state from the preempt hook.

## Round 7 – jump table analysis fix

First run with the real BUILD.DAT died with `unimplemented ... call target 0033e880`: the `jr` at 0x33e878
had been given the table of the neighbouring switch (0x3dfb50) because the analyzer preferred the *oldest*
`lui/addiu` pair in its search window.  Now the nearest `lui` wins and a candidate whose length equals the
`sltiu` bound is preferred.  Regenerated config/jumptables.toml + ptrtables.toml (two tables changed).

## Round 8 – vsync wake-up

Main thread slept forever in the game's vsync wait (0x153b48).  Its vblank INTC handler (0x152aa0) wakes it
through a wrapper (0x114a68) that first calls GetThreadId from interrupt context and, if the id equals the
target, takes a different path that does not wake anybody.  Our GetThreadId returned the stale "current"
thread (main) even while all threads were blocked.  Now it returns a non-thread id (0xFF) in that case.

## Round 9 (diag.zip analysis)
- Frame loop runs (6000 frames), vsync OK. State machine at func 0x1a0aa0 (state byte [0x3b31f0]) is in "run" state of mode 1;
  the two mode-1 root nodes (0x501490/0x5014c0, list at 0x397810) have no children -> nothing renders. Mode 0 (loading) finished.
- Task-type table at 0x3968d8 (stride 24, first fn 0x13a4d0 = render task) is referenced by no code/data we can see; creators never run.
- The game searched ~70 movie files (\MOV\MV0..MV2\*.PSS): ALL "NOT FOUND" because cdvd.c only looked at the top-level of --disc using the
  last path component. Fixed: full relative path (MOV/MV0/00_OP.PSS) + case variants + flat fallback; MAX_FILES 512.
  Hypothesis: movie table / opening-movie mode needs the PSS entries found. run_diag.bat now also writes diag\arquivos.txt (file names only).
- Round 9b: with MOV found the behaviour is identical => movie hypothesis rejected (movie functions still 0 calls; PSS never read).
  Earlier "empty task tree" claim was WRONG (nodes live in heap > 0x520000, not in the dump). Real tree (printed by EE_DUMP now):
  mode 1 has two tasks: fn 0x20b2e0 (UI/menu state machine on object [0x501498], sub-state at +0x18 values 0x31..0x36, pad masks 0x80/0x80000/0x100000)
  and fn 0x219e40 (calls 0x2123b0, 0x209900); both run every frame. Reads from BUILD.DAT are UCL-compressed (magic 00 E9 'UCL' FF 01 1A) and decoded by game code.
  Next: dump now includes heap 0x520000-0x1000000 + TREE/UIOBJ prints.
- Round 9c (diag with heap dump): mode 1 task tree has 2 tasks (0x20b2e0 UI state machine, 0x219e40) running every frame; UI object at [0x501498]
  = 0xde3ef0, current scene [+0x18]=1, next scene [+0x1c]=1 (idle, waiting for a transition request; input/pad driven via [0x14b8] button masks).
  Display flip (0x1538f0) only writes GS privileged regs when [0x3f3ec0] != 0; [0x3f3ec0] is latched from scratchpad [0x70000038] in func 0x1a9400
  and stays 0 => no frame is ever posted. DMA writers 0x153130 (only via 0x18bac0) and 0x152b30 never run.
  Static table 0x3968d8 (stride 24: fn,0,2,0,0,-1; fns 0x13a830,0x13a4d0,...) is ELF data, consumer not found yet.
  Local experiment tool: EE_POKE="frame:addr:value" (addr may be "ui+0x1c"). Poking next-scene did not start rendering.
- Round 9d: debug tools EE_WATCHW=lo[-hi] (prints guest ra of writes), gs priv regs printout. Findings: no DMA/GIF kick other than boot ones; draw packets ARE built
  each frame (0x19a0f0 -> A+D regs). Vsync callback 0x14da50 walks a request queue (list head [0x3f3bf4], node+8 = request, node+0xc = type, jump table at 0x3d5430,
  handlers call 0x125xxx wrappers = CD/IOP/sound commands). In the user's dump one request (node 0x655210, req 0x152dc80, type 1) is polled forever
  (0x14d640 called 735x) and never completes -> probable blocker (some IOP/CD/sound op our HLE never finishes). diag now prints QLIST/node/req words.
  Pad: padman never bound; scene 1 idle. [0x3b3524]=6 (ELF initial) boot var; 0x5014b0=1.
- Round 9e: stuck queue request (req 0x152dc80, flags=8, type 1 -> func 0x125be8 = async sceSifCallRpc wrapper). Cause (hypothesis): our hle_sif_call_rpc ran the end-callback
  INSIDE the call; the game sets its busy flag [0x395750]=1 after the call returns and the callback (0x125b90) clears it -> flag stuck, queue never drains.
  Fix: callbacks queued and run at the next hw tick (ee_sif_run_pending). Needs user test.
- Round 9f: the stuck request is a MEMORY CARD op: client data 0x3ed800 has id 0x80000400 (mcserv) but [cd+0x24]=0 (game cleared the handle after sceMcInit (cmd 254) got a zeroed reply),
  so 0x125be8 returns -100 forever and the queue head never completes. The end-callback fix (round 9e) was unrelated (callback never ran since no RPC was issued).
  Added mcserv HLE (iop_services.c): cmd 254 -> result 0 + versions 0x20a, others -> -1 (no card). Needs user test.
- Round 9g: libmc init (0x125078) rejects mcserv version < 522 and mcman version < 526 (clears cd+0x24 -> every card op fails with -100). mcserv HLE now reports 0x20e/0x20e.

### Round 9h
- diag with the fresh 9g build: sceMcInit (cmd 254) now succeeds, the first card request no longer fails with -100.
- New behaviour: the game polls mcserv cmd 1 (GetInfo) forever; we answered -1 ("card changed"). Changed to -10 (no card).
- Still no GS/DMA activity at frame 900 (task tree identical, scene 1). If it persists, next: padman HLE, RPC 0x80001300, loadfile RPCs.

### Round 9i
- diag 9h: card request queue now drains (QLIST heads 0). Data loading finishes (last CD read before the first GetInfo), still 0 GS/DMA, scene 1 idle.
- Found: RPC 0x80000003 cmd 1 (sceSifAllocIopHeap, size at send[0], address in recv[0]) was answered with 0 = failure, twice, right before lgdev init (0x046D046D) and the 0x80001300 call. Added `iopheap` bump allocator (0x180000..0x200000) and a `loadfile` (0x80000006) stub.
- Hot loop func_001448d0 is a bit-stream decompressor (UCL), i.e. normal loading work, not a stall.
- Next if still idle: 0x80001300 (cmd 0x80001323, 144 bytes), padman/dbc, syscalls 0x4a/0x4b/0x71.

### Round 9j
- diag 9i (after iopheap): identical stall. The flip function 0x1538f0 runs every frame (891x) but func 0x152b30 (sends the GS draw buffer; struct args from [0x3f3c50..0x3f3c84]) never runs: gated by [0x3f3c74] != 0, which no code ever sets non-zero with a literal address (only zero writes in the flip itself). So it is set through a pointer/struct write elsewhere.
- run_diag.bat now sets EE_WATCHW=3f3c50-3f3c90 to log every writer of that struct (watchw lines in saida.txt).

### Round 9k
- The 9j diag had EE_WATCHW parsed as decimal/auto-base ("3f3c50" -> 3), so it watched address 3: no output. Fixed: EE_WATCHW is always hex now.
- func 0x153f70 (graphics init, runs once from 0x1aa0c0) zeroes [0x3f3c74..0x3f3c84]; nothing else is known to set [0x3f3c74] != 0.

### Round 9l  -- ROOT CAUSE of "the game never draws"
- The per-frame kick (func 0x1a9400 -> 0x1532e0, chain heads from scratchpad [0x70000014]/[0x70000020]) always ran with valid chains, but our DMAC ignored every CHCR.STR write because D_CTRL.DMAE was 0: the game never writes D_CTRL (the BIOS leaves DMAE set on a real PS2). Fix: d_ctrl starts at 1.
- Local run (real ELF + fake disc), 300 frames: DMA ch1 (VIF1) 291 transfers, ch2 (GIF) 293, gs 108743 register writes. First time GS traffic appears.
- Dead ends of rounds 9i/9j (iopheap, mcserv -10) were harmless but not the cause. EE_WATCHW is hex-only now (it parsed "3f3c50" as decimal in 9j).
- New dump lines: SPAD (scratchpad 0x00..0x5c) and FLAGS.
- Next: the GS model must really rasterize (Vulkan): decode GIF packets (PRIM, XYZ2, RGBAQ, ST/UV, TEX0, CLAMP, ALPHA, TEST, ZBUF, FRAME), texture upload via IMAGE (TRXDIR), CLUT, then present DISPFB.

### Round 10a  -- software GS reference
- runtime/src/gs.c is now a real (slow) software Graphics Synthesizer: 4 MB local memory with the true page/block/column swizzle (CT32/24/16/16S, T8, T4, T8H, T4HL/HH, Z*), host->local and local->local transfers, CSM1 CLUT, textured Gouraud triangles/sprites/lines/points, alpha test, destination alpha test, Z test, alpha blend, scissor, PNG dump of the display buffer (EE_PNG=f1,f2,.. -> frame_<n>.png).
- tests/test_gs.c: synthetic check (CT32 texture, T8+CLUT, Gouraud+blend): `cc -Iruntime/include tests/test_gs.c runtime/src/gs.c runtime/src/gif.c -lm`. Addressing self-test confirms all four layouts are bijections.
- Local runs with the zero-filled fake BUILD.DAT draw garbage, so real validation needs the user's run: run_diag.bat now collects frame_*.png.
- Known gaps: mip-mapping, fog, dithering, PABE, FBA, PRMODECONT, texture wrap-mode corner cases, interlace/field handling, 16-bit CLUT CSM2, local->host.
