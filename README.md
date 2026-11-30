# TXRD2-recomp

Tokyo Xtreme Racer: Drift 2 (PS2, SLUS-21394) — static recompilation project.

**Status:** análise inicial. Ainda não há recompilador nem runtime.

Você precisa da **sua própria cópia** do jogo. Este repositório não contém (e nunca deve conter) o ELF,
a ISO nem os assets.

## Ferramentas (`tools/`, Python 3, sem dependências)

| Script | Para quê |
|---|---|
| `ps2elf.py` | carrega o ELF numa imagem de memória |
| `r5900.py` | desassemblador R5900 (MIPS III, MMI, FPU, COP0, VU0 macro). `python tools/r5900.py SLUS_213.94 0x100008 40` |
| `analyze.py` | acha funções, jump tables, tabelas de ponteiros e syscalls; escreve `config/` |
| `toc.py` | lê o `BUILD.TOC` |

```sh
python tools/analyze.py /caminho/SLUS_213.94      # regenera config/*.toml e config/report.txt
python tools/toc.py /caminho/BUILD.TOC            # resumo
```

Detalhes e descobertas em [`docs/NOTES.md`](docs/NOTES.md).
