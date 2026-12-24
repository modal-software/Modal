# Código de máquina na memória: protótipos

Medido em 24/12/2026 num Ryzen 3 3200G (4 núcleos), Linux 7.3.7, gcc 16.2.1, clang 23.1.5, com outros programas abertos.
Sobre a v3 em `8f13228`. O estudo está em [docs/v3-codegen.md](../../docs/v3-codegen.md) e, para `slice`, em
[docs/v3.md](../../docs/v3.md) §9. Os dois `.patch` são só para medir: ligam por variável de ambiente.

| Arquivo | O que faz |
|---|---|
| `wx.c` | o custo de cada modo de ter código que não é gravável e executável; e o de criar o processo |
| `seal.c`, `mdwe.c` | o mapa duplo selado, e um lançador que liga `PR_SET_MDWE` |
| `tail.c` | cinco modos de rodar a mesma MIR |
| `open.py` | o tempo de uma edição inteira no processo aberto. Olhe o status: um programa que morre é rápido |
| `dual-map.patch` | `X_DUAL=1` põe o código num `memfd`; `X_DONTFORK=1` tira do filho a memória do compilador |
| `stencil-net.patch` | `X_STENCIL=mul` faz essa instrução pelo seu stencil |
| `slice.modal.in`, `slice.py` | EXP-13 por fatia: cada versão faz uma linha da matriz e a melhor faz o resto |

Da raiz, depois de `make v3`:

```
gcc -O2 -o wx experiments/codegen/wx.c && ./wx
gcc -O2 -o mdwe experiments/codegen/mdwe.c && gcc -O2 -o seal experiments/codegen/seal.c && ./mdwe ./seal
M="cut emit_c fold interp mir regs ssa stencil vm x64"; B="region vec out ptime blocks"
gcc -O2 -w -std=gnu17 -D_GNU_SOURCE -I src experiments/codegen/tail.c $(printf 'src/v3/mir/%s.c ' $M) \
    $(printf 'src/v3/base/%s.c ' $B) src/tear/tear.c src/tear/grow.c src/tear/green.c -o tail && ./tail
patch -p1 < experiments/codegen/dual-map.patch && make v3
X_DUAL=1 X_DONTFORK=1 python3 experiments/codegen/open.py ./modal3 reached.modal
X_DUAL=1 X_DONTFORK=1 python3 src/v3/tests/edit_diff.py -m run --made 12
X_STENCIL=mul python3 src/v3/tests/regs_diff.py 100 21
```

`reached.modal` sai de `gen reached`, em `src/v2/tools/bench.sh`.

**A escolha por fatia.** `sed 's/MODE_/0/;s/ROWS_/1/;s/TURNS_/2/' slice.modal.in` faz o seletor com 1 linha e 2 voltas;
`MODE_` 1 e 2 são as ordens fixas. `slice.py NOME` lê `NOME_{ijk,ikj,s2x1,s2x2,s1x2}.runs`, com o número da rodada na
frente de cada linha. A v3 não cobre `[nn]u64` com `nn` de execução: nela, os três arrays são locais de `main` com 589.824
elementos, e as funções recebem `*[589824]u64`. Tempo de CPU, soma dos 14 tamanhos, melhor de 4 rodadas, em ms:

| | nativo da v2 | `--run` da v3 |
|---|---|---|
| sempre `ijk` | 3.828 | 3.410 |
| sempre `ikj` | 2.717 | 2.295 |
| a melhor das duas em cada tamanho | 2.593 | 2.236 |
| fatia: 2 linhas, 1 volta | 2.607 (+0,5%), provas 0,9% | 2.297 (+2,7%), 0,9% |
| fatia: 2 linhas, 2 voltas | 2.603 (+0,4%), 1,8% | 2.240 (+0,2%), 1,8% |
| **fatia: 1 linha, 2 voltas** | **2.589 (−0,2%), 0,9%** | **2.241 (+0,2%), 0,9%** |
