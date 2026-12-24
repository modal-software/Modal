# Tamanho do código gerado

> **O que mudou desde esta medição.** Os números da v3 são de antes do SSA (4j) e do quadro em registradores (5a), que
> fecharam o achado 1 em 20/12: em 151 programas, a `-O2`, 355.103 B contra 361.046 da v2 (0,984), contando a tabela de
> funções. A `-Os` a v3 ainda perde: 179.028 contra 150.512 (1,19). O achado 9 (`aligned(32)`) foi medido na P2 e fica,
> por desempenho. O 2 e o 7 estão feitos na v2; o 3 e o 5 foram medidos e não compensam. O registro está em
> [v3-resultados.md](v3-resultados.md), rodadas P2 e 5a.

Medição de 2026-12-19 em `3ed259c` (branch `claude/loving-liskov-9578bd`), host x86-64 Linux,
gcc 16.2, sem mudar o compilador. Programas: `examples/run/*.modal` (131) e
`src/v3/tests/programs/*.modal` (39), 170 no total, mais a sonda `reached` (gerada com o `awk`
de `src/v2/tools/bench.sh`). Reproduzir:

```
make && make v3
ls examples/run/*.modal src/v3/tests/programs/*.modal | xargs src/v2/tools/size.sh > size.tsv
python3 -I src/v2/tools/size_fn.py ELF [MIR]     # bytes por função de um ELF nativo
python3 -I src/v2/tools/size_sites.py ELF...     # sítios de trap e o que custam
```

Convenções: «nativo» é o tamanho do arquivo ELF (`-b native --target x86_64-linux`). Ele tem um
único segmento `R E` e **nenhum cabeçalho de seção nem símbolo**; `size` e `readelf -S` não
separam .text de .rodata, e os literais ficam dentro do código (ver §4). Os números de C e v3
são `gcc -c` do `.c` emitido (seções alocáveis: text + rodata; o `data` de 4128 B é só o `.bss`
do buffer `mrt_buf` de 4096 B, que não ocupa arquivo) e **não incluem a libc nem o `_start`**;
o ELF nativo inclui tudo (runtime e entrada). Portanto a comparação nativo/C é favorável ao C.

## 1. Totais

| Caminho | Soma (170 programas) | Relativo a nativo-regs |
|---|---:|---:|
| nativo, registradores (padrão) | 520.780 B | 1,00 |
| nativo, stencils (`MODAL_REGS=0`) | 862.228 B | 1,66 |
| C v2, gcc -O1 (o que `--run` usa) | 345.298 B | 0,66 |
| C v2, gcc -O2 | 321.995 B | 0,62 |
| C v2, gcc -Os | 180.609 B | 0,35 |

Mediana por programa: stencils/regs = 1,56 (min 1,00, max 2,71 em `struct_equal`); regs/C -Os =
2,66. O nativo é maior que C -O2 em 141 dos 170 programas. Exceções: `vector_sums` (10.494 B
contra 18.492 B em C -O2), `deep_tail`, `stack_turns`, `array_methods`, `matching`; nesses o
gcc -O2 desenrola ou inline-a mais.

v3 (144 dos 170 programas; os outros 26 o `modal3` recusa, `unsupported`):

| | Soma | Relativo ao C v2 do mesmo conjunto |
|---|---:|---:|
| v2 `--backend c` fonte `.c` | 1.718.259 B | 1,00 |
| v3 `--emit-c` fonte `.c` | 4.295.173 B | 2,50 |
| v2 C -O1 / -O2 / -Os | 273.171 / 262.845 / 152.718 B | 1,00 |
| v3 C -O1 / -O2 / -Os | 299.570 / 353.471 / 216.261 B | 1,10 / 1,34 / 1,42 |

Instruções e referências à pilha no objeto -O2 (136 programas com os dois objetos): C v2 57.719
instruções e 4.987 referências `[rsp/rbp+x]`; v3 69.978 e 13.892 (2,8 vezes).

## 2. Programas maiores (bytes)

| programa | nativo regs | nativo stencils | C -O1 | C -O2 | C -Os |
|---|---:|---:|---:|---:|---:|
| assign_place | 18.570 | 32.686 | 7.669 | 7.408 | 6.064 |
| unions | 14.222 | 23.162 | 6.912 | 6.778 | 2.285 |
| vec_moves | 13.606 | 23.314 | 5.618 | 5.948 | 4.389 |
| vector_sums | 10.494 | 16.506 | 15.310 | 18.492 | 2.158 |
| fork_failures | 10.214 | 15.502 | 5.488 | 5.063 | 4.109 |
| struct_errors | 9.954 | 14.182 | 3.893 | 3.554 | 3.139 |
| eval_order | 9.126 | 13.614 | 3.116 | 2.859 | 2.569 |
| union_results | 8.850 | 17.634 | 3.101 | 2.467 | 2.403 |
| nested_structs | 7.670 | 13.234 | 1.241 | 1.412 | 1.113 |
| bytes_equal | 6.878 | 13.042 | 4.437 | 2.096 | 2.628 |

`assign_place`, nativo regs, 137 funções (início encontrado pelos alvos de `call`): as maiores
têm 1066, 858, 836, 798, 493, 440, 347, 326, 320, 320 B (`size_fn.py`). O runtime fica no fim,
cerca de 460 B (`print` de inteiro/texto, `panic`, `exit`, `write`).

C v2 -O2 de `assign_place` (`nm --size-sort`): `p_main.isra.0` 3002 B (tudo inlinado); rodata
de textos de erro 1,7 KB. O v3 de `bytes_equal` -O2: `f0.isra.0` 2948 B, `f5` 497 B,
`m_write_str` 410 B, `m_msgs` 192 B em `.data`.

## 3. Custo fixo (hello world, `examples/run/hello.modal`)

| Caminho | Bytes |
|---|---:|
| nativo regs e stencils (iguais) | **246** (176 B de cabeçalhos ELF+phdr, 48 B de `main`, 22 B de entrada/exit) |
| C v2 `.c` emitido | 7.476 (fonte); objeto -O2: 219 B text |
| v3 `.c` emitido | 16.817 (fonte); objeto -O2: 215 B text |
| C ou v3 ligado dinâmico, strip, -O2 | 14.496 / 14.520 |
| C ou v3 ligado estático, strip | 825.640 |

O nativo só gera o que `main` alcança e não arrasta a std: nada de std «ligada e não usada» foi
encontrado (um hello não traz nem `print` de inteiro). Os 4128 B de bss do C/v3 são o buffer de
saída.

## 4. Para onde vão os bytes (nativo, caminho de registradores)

Base: os 170 ELFs, 520.780 B; desmontagem com `objdump -D -b binary` (aproximada nos literais
embutidos). Instruções por bytes: `mov` 42 % (reg,reg 77 KB; load 42 KB; store 41 KB; imm 22 KB),
`add` reg 6,6 %, `lea` 6,6 %, `call` 6,3 % (5.882 chamadas), `push` 4,2 %, `pop` 3,7 %.

| Item | Contagem | Bytes | % do ELF |
|---|---:|---:|---:|
| Literais embutidos no código: `lea r,[rip+2]; jmp +n` (9 B de sobrecarga) + dados | 1.455 | 13.095 + 19.568 = 32.663 | 6,3 |
|  dos quais textos repetidos (mesmos bytes) | | 12.908 | 2,5 |
|  dos quais `" "` e `"\n"` (21 B cada) | 846 | 17.766 | 3,4 |
| Prólogo e epílogo (push/pop de callee-saved, 1.563 epílogos) | | 7.902 + 7.902 ≈ 15.800 | 3,0 |
| Sítios de trap/panic (`lea; mov; push; call` + palavra + texto) | 130 | 7.928 | 1,5 |
|  dos quais «index out of range (N to N)» | 41 | 2.483 | 0,5 |
|  dos quais textos repetidos | | 228 | 0,04 |
| Cola de chamada: `mov rdi,rbx; mov rsi,r14` depois da chamada (6 B) | 651 | 3.900 | 0,7 |
| `push rax`/`pop rcx` de alinhamento ao redor de chamadas | 669 / 441 | 1.110 | 0,2 |
| Recarga da base de globais `mov rcx,[rsi+0x10]` (4 B) | 658 | 2.632 | 0,5 |
| `mov reg,reg` entre `rdi/rsi/rbx/r14` (convenção ctx/quadro, limite superior) | 14.600 | ~55.000 | ~10,6 |
| `mov` reg,reg mortos em sequência (`mov A,x; mov A,y`) | 76 | 244 | 0,05 |
| Cadeias `mov X,Y; mov Z,X` adjacentes | 205 | 615 | 0,1 |
| Funções de corpo idêntico (especializações duplicadas, por arquivo) | 6 | 210 | 0,04 |

Verificações de pilha: `panic.stack` só entra nas funções de recursão crescente (prefixo de 2
comparações); nos 170 programas nenhum sítio de `panic.stack` (tipo 5) apareceu; não pesa.
Verificação de limite: `cmp; jb` de 6 B por índice, e o texto fica no sítio (§ acima).

Estimativa de um laço pequeno (`sumto` + `tri`, `/tmp/size-w/mic.modal`): o corpo é bom (o
laço tem 6 instruções), mas há `mov r8,r9; mov rsi,r8` (cópia em cadeia), `mov r9,r10; sub
r9,r8` (duas operações onde uma bastaria), e uma global escrita e relida
(`mov [rcx],r15; mov rcx,[rsi+16]; mov r15,[rcx]`, 13 B).

### Stencils

862.228 contra 520.780 B (1,66): +341 KB. Em `reached` (54.001 funções): 5.434.314 contra
2.599.770 B, 100,6 contra 48,1 B por função, o que confirma o §8.4 do estudo (5,4 MB e 2,6 MB).
O caminho de stencils não é uma opção de tamanho: só uma fatia fria dele faz sentido (§8.4).

### `reached`

| Caminho | Bytes |
|---|---:|
| nativo regs | 2.599.770 |
| nativo stencils | 5.434.314 |
| C v2 `.c` | 12.290.590 (fonte) |
| C v2 -O1 / -O2 / -Os (`text+rodata`) | 22.283 / 374 / 498 |
| v3 `.c` | 29.381.783 (fonte); -O1/-O2/-Os 414 / 660 / 466 |

O gcc -O2 dobra tudo (as cadeias `f_i` são aritmética pura; a global `seed` nunca é escrita, o
que ele sabe). O nativo mantém 54.001 funções de 48 B. É o caso extremo, mas aponta a causa: o
nativo não propaga uma global que ninguém escreve e não inlina funções pequenas chamadas de um
único lugar.

## 5. Achados, em ordem de ganho esperado

Ganho em bytes sobre os 520.780 B dos 170 programas, salvo menção. «Hipótese» = não provado ainda;
a prova é medir de novo com `size.sh` depois da mudança. Toda mudança deve passar `make test`
sem subir FAIL e `make backends F=<prog>` com o mesmo status e hash em todos os backends.

1. **v3: o quadro de locais vive em memória (`fr[]` acessado por `(uintptr_t)fr`), e o gcc não
   o promove a registradores.** Evidência: 13.892 referências à pilha contra 4.987 no C v2, +21 %
   de instruções, +34 % de text a -O2 (353.471 contra 262.845 B), +42 % a -Os. Ganho: até ~90 KB
   (25 %) de 353 KB a -O2 só para igualar o C v2. Dono: backend-optimizer. Arquivos:
   `src/v3/mir/emit_c.c` (declaração de `fr`, `r<N>`), `src/v3/mir/lower.c`. **Depende do SSA
   (4j):** promover os slots do quadro a valores SSA elimina `fr[]`; antes disso só dá para
   emitir locais escalares que não têm endereço tomado. Prova: `src/v3/tests/run_diff.sh` e
   `make backends` iguais; recontar `[rsp+x]` e text a -O2.
2. **Nativo: literais num pool deduplicado no fim do arquivo.** Cada literal custa `lea`
   (7 B) + `jmp` (2 B ou 5 B) + dados no meio do código; 846 dos 1.455 são `" "` e `"\n"` de 12 B.
   Com um pool de dados `lea r,[rip+disp32]` por sítio e cópias únicas: 1.455 × 7 + 6.660 dados
   distintos = 16.845 contra 32.663 B. Ganho: ≈15,8 KB (3,0 %). Bônus: código sem dados no meio
   (decodificação limpa, `jmp` a menos). Dono: backend-optimizer. Arquivos:
   `src/v2/compiler/backend/native/emit.c`, `arch_x86_64.c`, `arch_arm64.c`. Prova: a saída dos
   programas com texto é o mesmo (`make test`, `backends.sh`); `size_sites.py` mostra os mesmos
   textos de trap.
   **Medido** (20/12, x86-64 Linux, `size.sh` só nas colunas `n_regs`/`n_sten`, 172 programas de
   `examples/run` e `src/v3/tests/programs`, antes → depois): regs 525.044 → 503.368 B (-21.676,
   -4,1 %), stencils 867.432 → 832.360 B (-35.072, -4,0 %); arm64 (sem host, só desmontagem com
   `llvm-objdump` e a soma dos ELFs, regs + stencils juntos) 1.501.856 → 1.448.024 B (-3,6 %).
   Os sítios de trap ficaram byte a byte iguais (`size_sites.py`: 20/82/7/10/8 sítios, 981/5.672/
   238/600/248 B, antes e depois). Tempo de execução (melhor de 100, `bestof`): hello 0,091 →
   0,093 ms, structs 0,097 → 0,098, closures 42,00 → 42,12 (ruído); compilação (melhor de 40):
   hello 0,43 → 0,41 ms, structs 0,79 → 0,73, closures 0,69 → 0,81 (ruído; arranque domina).
   Mecanismo: x86-64 tem um pool só, no fim da imagem (depois do runtime), `lea r,[rip+disp32]`
   por sítio e cada texto uma vez (a tabela de dedup tem o texto e o `u64` do comprimento/número
   de trap); a cópia do cache de funções (`FragmentLit`) leva o texto do que a função usa, e o
   `fold_identical` compara os literais. arm64: `adr` alcança 1 MB, então cada função tem o seu
   pool depois da última instrução (dedup por função; funções de mais de 12.000 instruções MIR
   guardam o texto no corpo, como antes). O texto do trap (`trap_text`, `regs_trap`) segue no
   sítio. `examples/budget/build.modal` passou a `max_code := 1100` (o `deep.modal` caiu de 1.202
   para 1.114 B e deixou de passar de 1.200).
3. **Nativo: funções chamadas de um só lugar (e corpos de laço fora de linha) inline-adas.**
   2.076 callees na área de usuário, 1.112 chamados uma vez; cada um paga prólogo, epílogo,
   `call` e cola, cerca de 20 B. Limite superior ≈22 KB (4 %) (hipótese: parte são trap
   helpers e funções do runtime, e o `for` com chamada no corpo mostra um callee por laço, ver
   `assign_place` `0x40024c`). Dono: backend-optimizer (ou frontend-optimizer, se o inline
   for do MIR). Arquivos: `src/v2/compiler/mir/opt.c`, `backend/native/emit.c`. Prova: MIR
   dump antes e depois; saída e `panic.stack` iguais (§8.4 cita o fuzz diferencial).
   **Medido** (20/12, x86-64, `--mir`, 127 programas de `examples/run` e `v3/tests/programs` que
   compilam): os 1.112 «callees» de `size_fn.py` não são funções; a ferramenta toma como início
   todo alvo de `call`/`jmp rel32`, e isso conta o salto por cima de cada literal, os de `if` e
   de laço e os helpers do runtime. No MIR há 932 `call` em todo o conjunto; funções do usuário
   chamadas de um só lugar (fora do tempo de compilação, não recursivas): 154 (158 com as de nome repetido), com cerca de 3.500
   instruções. Por que não foram inline-adas: 63 só passam do limite de 16 instruções fora de
   laço (`INLINE_MAX`); 66 têm `call`, `addr`, `zero` ou `loadn` (`keep_if_small` as
   recusa); 25 têm mais de 32 (21 delas também com essas operações). Teto com oráculo (a lista exata de chamadas únicas dada ao
   `lower.c` por variável de ambiente, limite 32 só para elas; o resto como está): regs 520.960
   → 517.776 B (-0,61 %), stencils 859.544 → 858.992 (-0,06 %). Subir `INLINE_MAX` para 32 para
   todos piora: regs +5,8 KB, stencils +18,9 KB. **Não implementado:** o `lower.c` baixa o
   callee antes do chamador, quando ainda não há contagem de sítios, então «chamado de um só
   lugar» exige um passe depois da baixa (união de quadros, janelas aninhadas, `ADDR` de slots
   da janela) para um teto de cerca de 3 a 5 KB (0,6 a 1 %), não 22 KB.
4. **C v2: `--run` com `-O1`; `-Os` dá 47 % menos.** Soma de text+rodata dos objetos: -O1
   345.298, -O2 321.995, -Os 180.609 B. Ganho: 164 KB (48 %) do que o `--run` produz, a custo
   de velocidade a medir (`bench.sh`). Dono: embedded-optimizer (modo de tamanho) ou o driver.
   Arquivo: `src/v2/main.c:172-178`. Prova: `make test` com `CC='cc -Os'`; tempos de
   execução melhor-de-N dos exemplos para dizer quanto custa.
   **Medido** (19/12, gcc, 4 núcleos, `bestof.c`, melhor-de-N intercalado, `-O1`/`-O2`/`-Os`
   sobre o C que `-b c` emite): três núcleos de cálculo, `loop` (200 M iterações com `/`), `fib(38)`
   e `arr` (4096 u32 reescritos e somados, 40 000 vezes). Execução em ms (melhor de 15): loop
   202 / 207 / **1407**, fib 162 / 59 / 167, arr 124 / 106 / 154. Compilação do cc em ms
   (melhor de 5): loop 38 / 48 / 45, fib 47 / 63 / 59, arr 46 / 54 / 50. `size` (text do
   executável): loop 2092 / 2118 / 1971, fib 3071 / 3163 / 2783, arr 2648 / 2270 / 2081. Nos
   131 programas de `examples/run` (melhor de 3 para compilar, de 5 para rodar; a máquina
   estava ocupada por outro trabalho, então são ordem de grandeza): text somado 548.894 /
   523.571 / 395.393 B (`-Os` 28 % menos, não 48 %: o `size` do executável inclui o que o libc
   põe), cc somado 12,7 / 16,6 / 12,5 s. **Decisão:** `-Os` roda até 7 vezes mais devagar no
   laço (o gcc não vetoriza nem desenrola em `-Os`) e compila mais devagar que `-O1` nos
   núcleos; pela ordem (velocidade do gerado > velocidade do compilador > tamanho) o padrão
   fica `-O1`. Acrescentado o `--size` (só com `--run`): constrói com `-Os`; `$CC` continua
   mandando. Nome da bandeira: decidido por Claude, à espera do dono.
5. **Nativo: convenção de quadro/ctx.** Cerca de 55 KB (10,6 %) são `mov` entre `rdi`, `rsi`,
   `rbx`, `r14`: `mov rbx,rdi; mov r14,rsi` em cada função (6 B), `mov rdi,r14` antes e `mov
   rdi,rbx; mov rsi,r14` depois de cada chamada de runtime (os helpers recebem ctx em `rdi`, as
   funções do usuário recebem o quadro em `rdi`). Hipótese de ganho: 10 a 20 KB (2 a 4 %) se
   os helpers do runtime usarem a mesma ordem de argumentos que as funções (ctx em `rsi`) e
   preservarem `rdi/rsi`. O número de 55 KB é limite superior: parte é valor de usuário. Dono:
   backend-optimizer. Arquivos: `backend/native/regalloc.c`, `emit.c` (runtime em
   `arch_x86_64.c`). Prova: recontar `mov rdi,r14` e `mov rdi,rbx; mov rsi,r14`
   (`size_sites.py` ou o histograma deste doc).
   **Medido** (20/12, x86-64 Linux, depois do achado 2; contadores temporários no emissor, 172
   programas de `examples/run` e `src/v3/tests/programs`, já tirados): o número de 55 KB é
   limite superior frouxo, porque a desmontagem de 0xb0 em diante inclui o runtime copiado em
   cada ELF (stencils: `mov rbx,rsi`, `mov rdi,rsi` etc.), que não muda com a convenção do
   código gerado. A cola real do código gerado: 808 chamadas de runtime que voltam (cada uma com
   `mov rdi,r14` 3 B, `mov rdi,rbx; mov rsi,r14` 6 B e o par `push rax`/`pop rcx`), 251 que não
   voltam (traps, `mov rdi,r14`) e 329 funções que guardam `f`/`c` em `rbx`/`r14` (prólogo de
   6 B). Se os helpers recebessem `f`, `c` em `rdi`, `rsi` e os preservassem, o ganho bruto é
   de 808 × 9 + 251 × 3 + 329 × 6 ≈ 10 KB (1,9 %); o alinhamento (`push rax`) fica. O custo: clang
   só dá essa convenção com `__attribute__((preserve_most))` nos helpers (medido com
   `RUNTIME` marcada assim: `rt_write_str` +10 B, `rt_write_uint` +14, `rt_write_bool` +14,
   `rt_trap` +12, `rt_trap_part` +19, `rt_flush` +22, `rt_put` -10, `rt_write_int` -5), uns 30
   a 60 B por programa, 5 a 10 KB nos 172; o líquido fica entre 0 e 5 KB. **Desistido** pela
   regra do passo (menos de 5 KB na soma do `size.sh`); nada foi mudado. Caminho mais barato e
   que também não chega a 5 KB: restauração preguiçosa de `rdi`/`rsi` depois de uma chamada de
   runtime (a próxima instrução de runtime não os lê se o quadro for lido por `rbx` e os globais
   por `r14`): 112 chamadas vêm logo depois de outra e 251 depois de um `str`/`const`, no
   máximo 363 × 6 B ≈ 2,2 KB (0,4 %).
6. **Nativo: prólogo/epílogo.** 15,8 KB (3 %). A distribuição de callee-saved salvos por
   epílogo é 91×1, 580×2, 345×3, 262×4, 148×5, 66×6, 1×8; a regra «contagem par» força um
   registrador a mais. Hipótese: 4 a 6 KB (≈1 %) usando caller-saved primeiro em folhas e sem o
   par forçado (alinhamento por `sub rsp,8`). Dono: backend-optimizer, `regalloc.c`. Prova:
   `panic.stack` e `--run` iguais; recontar epílogos.
7. **Frontend: global que ninguém escreve vira constante; propagação entre funções.** Em
   `reached` o gcc -O2 reduz 54.001 funções a 374 B, e o nativo gasta 2.599.770 B; o caso é
   extremo e feito para isso (§8.4). Nos exemplos o ganho não foi medido; `--audit` já lista
   o que cada função escreve. Dono: frontend-optimizer. Arquivos: `src/v2/compiler/sema/audit.c`,
   `mir/opt.c`. Prova: `--audit` antes e depois; saída igual com a global trocada por const.
   **Medido** (branch `worktree-agent-ae78e2bc0d968d29f`, x86-64 Linux, `size.sh`, 170 programas
   de `examples/run` e `src/v3/tests/programs`): `reached` nativo regs 2.599.770 → 242 B e
   stencils 5.434.314 → 242 B, mesma saída (`all 458994`); o C v2 não muda (o gcc já dobrava).
   Nos exemplos o ganho é pequeno: 6 dos 170 programas mudam (`for_inline`, `loop_args`,
   `loop_constants`, `stack_arms`, `stack_full`, `vector_sums`); regs 520.812 → 518.136 (-0,5 %),
   stencils 862.280 → 854.628 (-0,9 %), o maior caso `loop_args` -26 % regs / -41 % stencils.
   Tempo de execução do programa: dentro do ruído (melhor de 30, ≈150 µs, dominado pelo
   arranque). Tempo de compilação: hello 0,8 → 0,7 ms, `reached` 318 → 512 ms (a VM do
   compilador agora roda 540 cadeias de 100 chamadas que antes ficavam no programa; melhor de 3).
   Mecanismo: `module_global_unwritten` (`sema/module.c`) prova pelo texto de todos os arquivos
   carregados que ninguém escreve a global; `lower.c` troca o load pela constante e `main` não a
   grava. Fora: com `--cache` (a chave do produto não leva a prova), globais com inicializador
   que o compilador calculou, structs e `[]u8`, e quando algum arquivo tem `import` em corpo.
8. **Nativo: sítios de trap.** 130 sítios, 7,9 KB (1,5 %). Textos repetidos são só 228 B, então
   deduplicar não vale; montar a mensagem de `index out of range (N to N)` (41 sítios, 2.483 B)
   a partir de uma palavra e dos limites poupa ≈1,5 KB. Prioridade baixa. Dono:
   backend-optimizer, `emit.c`. Prova: o texto do trap tem de ser byte a byte o mesmo
   (`array_bounds.expected`).
9. **v3: `aligned(32)` nas funções recursivas.** Tirar o atributo reduz o text a -O2 em 891 B
   em 26 programas (0,8 %); o atributo existe por desempenho (não medido aqui): medir `perf_fib`
   antes de mexer. Dono: backend-optimizer, `src/v3/mir/emit_c.c:739`. Prova: `bestof` com e
   sem, melhor de N.
10. **Linker: sem ganho.** ICF acharia 6 funções idênticas, 210 B (0,04 %); não há relocações
    (executável estático) nem seções; o cabeçalho fixo é 176 B. Dono: linker-engineer. Só um pedido: o
    ELF não tem símbolos, e medir tamanho por função exige reconstruir fronteiras. Uma opção
    `--map` que escreva função, endereço e tamanho evitaria isso (`size_fn.py` serve até lá).

Não são achados (medidos e descartados): especializações duplicadas (0,04 %), `mov` mortos em
sequência (0,05 %), cadeias de cópia adjacentes (0,1 %), std ligada e não usada (hello tem 246 B),
verificação de pilha (nenhum sítio nos exemplos).

## 6. Dependências do SSA da v3 (4j)

- O achado 1 depende dele. Qualquer outro número da v3 aqui (text 1,34 vez o C v2) deve ser
  remedido depois do 4j: `size.sh` com os mesmos 144 programas, comparando a coluna `v3_O2`.
- O tamanho do `.c` emitido (2,5 vezes o do C v2; 16.817 B no hello) é o prelúdio de ~500 linhas
  mais uma função `static inline` por operação; é custo de compilação do `cc`, não do binário
  (hello compila a 215 B de text). Muda com o 4j, mas não é meta de tamanho.

## 7. Limites desta medição

- O nativo não separa text de rodata; os literais embutidos (§4) são uma estimativa por padrão
  de bytes, e a desmontagem perto deles é aproximada.
- C e v3 são objetos `-c`; sem libc, sem `_start`, sem `.eh_frame`.
- `reached` é um programa feito para ser grande; nenhuma conclusão sobre programas reais.
- O ganho de cada item é uma estimativa; só o 2, o 4 e o 9 têm conta direta. Os outros são
  hipóteses a medir depois.
