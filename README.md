# TXRD2-recomp

Tokyo Xtreme Racer: Drift 2 (PS2, SLUS-21394) — static recompilation project.

**Status:** o recompilador gera C que compila e linka para todas as 5.780 funções do ELF; o runtime (kernel, GS, áudio...) ainda está no começo. O `crt0` real já executa até a primeira syscall do kernel; o jogo ainda não roda.

Você precisa da **sua própria cópia** do jogo. Este repositório não contém (e nunca deve conter) o ELF,
a ISO nem os assets.

## Ferramentas (`tools/`, Python 3, sem dependências)

| Script | Para quê |
|---|---|
| `ps2elf.py` | carrega o ELF numa imagem de memória |
| `r5900.py` | desassemblador R5900 (MIPS III, MMI, FPU, COP0, VU0 macro). `python tools/r5900.py SLUS_213.94 0x100008 40` |
| `analyze.py` | acha funções, jump tables, tabelas de ponteiros e syscalls; escreve `config/` |
| `toc.py` | lê o `BUILD.TOC` |
| `ucl.py` | descompressor UCL/NRV2B dos assets do `BUILD.DAT` |
| `recomp.py` | gera C (`generated/`, não versionado) a partir do ELF e de `config/` |

Testes (não usam dados do jogo): `python tests/test_recomp.py` (precisa de gcc) e `python tests/test_ucl.py`.

```sh
python tools/analyze.py /caminho/SLUS_213.94      # regenera config/*.toml e config/report.txt
python tools/toc.py /caminho/BUILD.TOC            # resumo
```

Detalhes e descobertas em [`docs/NOTES.md`](docs/NOTES.md).

## Compilar no Windows (experimental)

Precisa de: Python 3, CMake e Visual Studio com "Desenvolvimento para desktop com C++".
Abra o "x64 Native Tools Command Prompt for VS", entre na pasta do projeto e rode:

```
build_windows.bat "C:\caminho\para\SLUS_213.94"
build\Release\txrd2.exe "C:\caminho\para\SLUS_213.94"
```

O primeiro comando gera o C a partir do **seu** ELF (`generated/`, nunca versionado) e compila (vários minutos).
O programa ainda não abre janela nem desenha: imprime no console o que o jogo faz (use `set EE_STATS=1`
para ver contadores de GPU/DMA e `set EE_TRACE_RPC=1` / `set EE_TRACE_SYSCALLS=1` para traços).
