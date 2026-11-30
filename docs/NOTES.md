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

- 4.686 funções; 99,8% terminam em `jr ra`/`j`/`jr` + delay slot.
- 93,5% das funções (4.382 de 4.686) começam alinhadas em 16 bytes: útil como heurística para achar funções sem `jal` direto.
- 458 jump tables de `switch` (7.173 entradas); todas com alvos dentro da função do `jr`.
- 77 tabelas de ponteiros de código em dados (vtables/callbacks), 505 entradas.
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

## BUILD.TOC

Ver `tools/toc.py`. Resumo: cabeçalho de 16 bytes (contagem = 19.869 + 3 palavras desconhecidas), depois
entradas de 16 bytes `(setor_inicial, tamanho, aux, flags)`. Setor = 2048 bytes. A última entrada termina
exatamente no tamanho do `BUILD.DAT`. O jogo acessa arquivos por **índice**, não por nome.

Em aberto:

- `aux` > `size` em 99% das entradas: provavelmente tamanho descomprimido (confirmar no código que lê o pacote).
- `flags`: significado desconhecido.
- Entradas 3027–3098 (72) quebram a contiguidade. A 3027 tem 1.102.381.056 bytes (≈ área dos vídeos);
  as 71 seguintes têm "tamanhos" terminando em `…004` e soma que não bate. Layout diferente, a decodificar.

## Próximos passos

1. Identificar as funções do SDK por assinatura (strings + padrões de código) e marcá-las como HLE.
2. Gerador de C a partir de `functions.toml` (primeiro as funções "folha", sem chamadas).
3. Runtime mínimo: memória do EE (32 MB, mesmos endereços), registradores 128-bit, syscalls do kernel.
4. Camada de disco: ler `BUILD.DAT` por setor/índice; descobrir compressão.
5. Backend do GS (Vulkan/D3D12/OpenGL), VU1, áudio (XVI), vídeo (PSS).
