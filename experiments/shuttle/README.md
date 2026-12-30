# O shuttle: um compilador com uma tape e duas passadas

A prova de [docs/arquitetura.md](../../docs/arquitetura.md). `shuttle.c` compila uma parte pequena do Modal, do texto ao
código de máquina, sem árvore e sem segunda forma. x86-64, Linux. Nada aqui muda `src/`.

**O que ele aceita:** números, `bool`, variáveis do módulo, arrays de tamanho fixo, funções, `if`, `for`, constantes
calculadas, `print`, `map` e `fold` da std, e funções com tipos por parâmetro. **O que ele não tem:** structs, uniões, fatias, funções literais,
erros, garfos, posse, imports além do `print`, mais de um erro por corpo. Um molde que ninguém chama não é lido. E recusa,
por tabelas de tamanho fixo, programas que a v3 aceita: mais de 6 parâmetros, mais de 15 laços um dentro do outro, mais de
1.023 nomes numa função, mais de 4.096 variáveis do módulo, mais de 256 paradas ou 512 textos impressos numa função, um
texto de mais de 400 letras, mais de 16 MB de arrays numa função.

| Arquivo | O que é |
|---|---|
| `shuttle.c` | o compilador |
| `programs/` | os programas das medidas |
| `gen.py` | escreve `reached` (54 mil funções de uma linha) e `k32` (4 mil funções de 32 variáveis) |
| `bench.py` | as medidas dos programas e de compilar |
| `extra.py` | as outras: editar uma função muito usada, moldes, constantes, ler nomes, gerar só o que roda, o que cabe numa chamada |
| `tape.c` | linhas de 16 bytes contra um vetor por campo |
| `fuzz.py` | programas aleatórios comparados com a v3, em todos os modos, e com o C |
| `defects/` | programas pequenos que mostram defeitos **da v2 e da v3**, achados no caminho |
| `steps.c` | mostra a backward linha por linha: o que ela escreve e quem está em cada registrador |
| `classic.c` | sete passes clássicos sobre as mesmas tapes, para saber quanto custa só perguntar em passes separados |
| `stages.c` | **o gêmeo**: o mesmo compilador, com as mesmas otimizações, cortado em frente, meio e fundo. Não conhece `map` e `fold`. Inclui `shuttle.c` e aceita as mesmas opções. Com `-DPHASES` e `--stats`, diz onde o tempo vai |
| `floor.c` | quanto leva um programa que lê o texto, acha as palavras e escreve os bytes, sem entender nada |
| `lanes.c` | os mesmos laços com uma conta por vez, como o `gcc -O3` os faz, em lanes escritas à mão (AVX2) e em quatro núcleos: o que a máquina dá, e não o que o protótipo faz |
| `options.py`, `tune.py` | os programas com as opções novas, ao lado do gcc e do clang; e a escolha das opções medindo. O que saiu está em `rivals/results/hundred.txt`, e a leitura em [docs/vaivem-100x.md](../../docs/vaivem-100x.md) |
| `regress/` | um programa pequeno para cada conta errada que já se achou aqui; a v3 dá a resposta certa em todos, menos em `module_array`, que ela recusa |
| `structure.py` | mede os dois lado a lado. O que saiu está em `rivals/results/structure.txt` |
| `claims/` | as cinco ideias de 28/12 medidas uma a uma: `claims.c` (`text`, `region`, `divide`, `seal`, `chain`), `fuse.py` (juntar laços), `known.py` (chamadas com número conhecido), `std.py` (`map` e `fold` da std contra um laço à mão), `touched.py` (quanto uma mudança de commit toca de verdade). O que saiu está em `rivals/results/claims.txt`, e a leitura em [docs/nova-arquitetura.md](../../docs/nova-arquitetura.md) |
| `criteria.py` | **os três critérios lado a lado**: velocidade, memória e tamanho, contra a v3, a v2 e o gcc. O que saiu está em `rivals/results/criteria.txt` |
| `size/` | `size.py` compara bytes de código e de executável com o gcc e a v2 (`rivals/results/size.txt`); `deliver.sh` confere que o executável diz o mesmo que o programa rodado da memória |
| `promise.py` | programas aleatórios cheios de `map` e `fold`, contra a v3, em todos os modos e como executável |
| `known.py` | funções que escolhem por um argumento e podem parar, copiadas com números conhecidos, contra a v3. Com `V2=../../modal`, a v2 (pelo C dela) decide quando a v3 fica sozinha: é o defeito de `defects/copy.modal` |
| `rivals/` | os mesmos programas em C, Rust, Go, Zig, JavaScript, Lua e wasm, e `rivals.py`, que os mede ao lado do shuttle. Os resultados estão em [docs/vaivem.md](../../docs/vaivem.md) |

Da raiz, depois de `make v3`:

```bash
gcc -O2 -std=gnu2x -pthread experiments/shuttle/shuttle.c -o shuttle
```

```bash
./shuttle --stats experiments/shuttle/programs/nest.modal
```

```bash
python3 experiments/shuttle/bench.py ./modal3 ./shuttle 5
```

```bash
python3 experiments/shuttle/extra.py ./modal3 ./shuttle
```

```bash
gcc -O2 -std=gnu2x experiments/shuttle/tape.c -o tape && ./tape
```

```bash
CC=1 python3 experiments/shuttle/fuzz.py ./modal3 ./shuttle 300
```

| Opção | O que faz |
|---|---|
| `--tape`, `--code ARQ`, `--c` | mostra a tape, grava o código, imprime a tape em C |
| `--check` | só a forward |
| `--jobs=N` | operários |
| `--out ARQ` | grava um executável ELF estático, sem ligador e sem libc: só o que `main` alcança. Se há recursão, ou quadros que somam mais de 4 MB, ele pede 64 MB de pilha e diz quando ela enche. Com `--stats`, diz quantos bytes vão para cada parte |
| `--no-fuse` | cada `map` escreve o seu array |
| `--no-lanes` | nenhum laço de quatro em quatro |
| `--keep ARQ`, `--kept ARQ` | guarda o programa pronto; roda o guardado |
| `--lazy` | cada função é feita quando alguém a chama. Sem chamada de cauda: `programs/tail.modal` estoura a pilha |
| `--edit NOVO VELHO` | compila o velho, refaz o que mudou e roda |
| `--patch [--pad=N]` | escreve o corpo de uma função curta por cima da chamada, com N bytes de reserva |
| `--no-inline`, `--no-pin`, `--no-lift` | desliga a cópia de funções curtas, os registradores presos em laços, a saída do que não muda no laço |
| `--again` | `return f(...)` dentro da própria `f`: os parâmetros mudam e o corpo recomeça, sem nova entrada |
| `--select` | `if c { x = v }` curto vira uma escolha sem desvio. Ganha quando o processador erra o desvio, e perde quando acerta |
| `--edits=N [--write ARQ]` | N edições num programa aberto, cada uma dizendo qual função mudou; grava o texto que ficou |
| `--turns=N` | voltas que uma constante pode dar antes de ser recusada |
| `--prove` | confere o codificador contra a tabela de operações |
| `--scan` | só os tokens |

## Medidas

Ryzen 3 3200G, 4 núcleos, Linux 7.3.7, gcc 16.2.1, em 25/12/2026, contra a v3 em `53c9f4f`. O menor de 5 rodadas
intercaladas. **O protótipo checa muito menos que a v3**, então os tempos de compilação não são do mesmo trabalho. As
colunas do `gcc` compilam a tape impressa em C.

```
tail, gcc -O1: not measured, it ends with status -11 and v3 with 0

the program, whole process, ms of processor
                      v3     shuttle no inlining     patched  no pinning  no lifting     gcc -O1     gcc -O2
  fib             220.00      173.87      173.80      173.98      173.97      173.95      203.85       61.57
  nest            163.57       52.15       78.62       78.78      216.21       51.87       53.98       54.78
  calls           563.66      181.93      208.39      207.58      765.58      181.73      233.26      233.49
  tiny           2383.13      210.30      932.08      249.91      940.33      210.08      207.86      208.01
  coll             83.92       94.90       95.14       95.09       94.33       94.94      180.65       30.41
  array            16.48        9.06        8.95        8.88       44.78        9.03       10.86       10.48
  tail             78.21       52.42       52.54       52.38       52.37       52.33                    0.49
  lift            192.67       49.97       49.87       49.74      235.69     1007.95       40.97       31.99

compile and run, one worker, ms of processor
                v3 check      v3 run       check         run        lazy        kept
  hello             0.46        0.44        0.47        0.46        0.45        0.34
  reached         156.35      393.04       63.70       78.59      115.05        1.09
  k32             139.62      329.70       49.40       63.03      109.22        0.74

compile and run, ms on the wall
                   v3, 4       v3, 1      run, 4      run, 1        lazy        kept
  hello             0.95        0.78        0.84        0.76        0.77        0.63
  reached         153.56      401.48       37.95       79.78      117.26        1.54
  k32             120.76      333.18       24.00       64.20      111.15        1.28

where the time goes, one worker, ms on the wall
  reached    read 1.15  faces 10.15  constants 1.73  forward 49.76  backward 12.54  holes 0.95  all 77.54
  k32        read 1.66  faces 1.81  constants 0.16  forward 46.21  backward 13.00  holes 0.53  all 63.58

an edit of one function of `reached`, ms on the wall
  read 1.239  found 0.531  made 0.014  calls answered 0.041  all 1.867

reading the words alone
  reached    1354893 tokens, 3446307 bytes, 15.53 ms, 4.51 ns a byte
  k32        1508073 tokens, 3878247 bytes, 15.29 ms, 3.94 ns a byte
```

`tail` com `gcc -O1` não tem número porque estoura a pilha: a chamada de cauda vira chamada de verdade.

`extra.py`, no mesmo dia:

```
a short function that 20,000 others use, edited: ms to make again what changed and to answer the calls
  copied on the tape   made 9.123  answered 0.004
  over the call        made 0.011  answered 0.101
20,000 functions that use a template with 64 signatures, and with the 64 written by hand: ms, everything
  --no-inline  template 16.9  by hand 15.4
  copying      template 22.8  by hand 21.7
a number worked out while compiling
  fib(24): 0.34 ms, gives 46368; v3: refused, it takes more steps than comptime_steps
  fib(32): 13.52 ms, gives 2178309; v3: refused, it takes more steps than comptime_steps
names read sixteen bytes at a time, and one: ms for the .modal files of examples/ and std/, forty times over
  sixteen  2565360 tokens, 10518400 bytes, 41.22 ms, 3.92 ns a byte
  one      2565360 tokens, 10518400 bytes, 42.53 ms, 4.04 ns a byte
functions made only when called, one worker: ms, everything, when all of the 54,000 are called and when none is
  reached.modal  all before 78.0  when called 115.2
  none.modal     all before 77.9  when called 63.4
how much of examples/run fits in the place of the call: leaf functions, code of gcc -O1 without the ret
  128 programs, 1060 functions, 1929 calls
    5 bytes:   9.1% of the functions,   7.3% of the calls
    8 bytes:  13.7% of the functions,  11.0% of the calls
   16 bytes:  21.6% of the functions,  18.3% of the calls
   32 bytes:  28.9% of the functions,  24.6% of the calls
   64 bytes:  35.5% of the functions,  34.0% of the calls
```

`tape.c`: com um vetor por campo, as duas leituras da tape ficam de 1 a 4% mais lentas, de 8 a 1.000 linhas por função.

## Conferências

- `--prove`: 469.056 contas, em todo tipo e forma de operando. Nenhuma errada.
- `fuzz.py`: mais de 30 mil programas e mais de 90 mil edições ao todo, em várias versões. Os defeitos achados foram
  corrigidos. A versão final passou por 3.394 programas e 20.238 edições sem nenhuma diferença; em mais 6, a v3 passou do
  tempo e não houve comparação.
- Em cada programa, o arquivo guardado é o mesmo com 1 e com 3 operários.
- **Defeito conhecido:** o programa guardado perde as mensagens de erro. Um índice fora do limite ou uma divisão por zero
  derruba o processo sem texto; direto, sem guardar, o erro sai com arquivo e linha.

- Em 28/12 o teste achou mais um erro, este de conta errada: uma divisão antes da entrada da função, com três ou mais
  parâmetros, estragava o terceiro. Corrigido. Depois: 2.263 programas e 13.520 edições sem diferença; o gêmeo, 946 e 5.642.
- `fuzz.py` guardava na memória tudo o que um programa imprimia, e um deles imprime sem parar: isso encheu a memória da
  máquina. Agora a saída tem teto. Mesmo assim, rode-o com um limite: `systemd-run --user --scope -p MemoryMax=1G -p
  MemorySwapMax=0 python3 fuzz.py ...`

- Com `MORE=1`, `fuzz.py` testa `--again` e `--select` em todos os modos, com funções que chamam a si mesmas no fim, e 40
  edições num programa aberto. Mesmo assim, duas revisões acharam onze erros em formas que ele nunca escrevia. Corrigidos: há
  um programa para cada um em `regress/`, e a lista em [docs/vaivem-100x.md](../../docs/vaivem-100x.md) §6.1. O teste agora escreve
  essas formas. Depois: 699 programas, 4.170 edições e 468 textos editados, iguais à v3; o gêmeo, 198 e 1.172.

- **A segunda versão de 28/12** (promise, lanes, cópia com argumento conhecido, `--out`) teve dois turnos de revisão independente. Eles
  acharam contas erradas que os geradores não viam: o contador do laço nas lanes, o primeiro valor de um `fold`, conversões perdidas na
  cópia, `u32(u64(a + b))` de números pequenos, a divisão por 1. Cada uma tem um programa em `regress/`. Os geradores escrevem agora
  parte dessas formas. Depois dos consertos: `known.py`, 3.350 programas; `promise.py`, 535; `fuzz.py`, 75 programas e 446 edições; sem diferença
  que fosse do protótipo. Os executáveis de 32 programas dizem o mesmo que rodando da memória.

## O que se aprendeu consertando

- **Uma linha sai do laço se nada nele escreve o que ela lê.** Isso inclui escrever num array com índice desconhecido:
  a primeira versão não olhava, e a leitura de `xs[0]` saía de um laço que escreve `xs[i]`. Para a linguagem inteira, cada
  linha da tape tem de dizer que memória escreve, numa tabela só.
- **O que uma linha que saiu do laço lê passa a ser lido pelo laço de fora**, que tem de mantê-lo. Faltou isso em dois
  laços aninhados, e o valor se perdia. Quem achou foi o teste aleatório.
- **Um limite fixo que recusa programa é defeito.** A lista do que o laço mantém tinha 64 lugares.
- **Dividir por potência de dois com sinal** sem usar o divisor levou um programa de 9,1 para 0,8 s.
- **O caminho lento acha quem chamou pelo endereço de retorno, e uma chamada de cauda não deixa um.** Com `--lazy`, e nas
  funções que uma constante chama, ela vira chamada comum. O teste aleatório não viu, porque não gera recursão funda.
