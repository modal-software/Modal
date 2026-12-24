# Tear: protótipo da compilação sem fases

Medido em 22/12/2026 num Ryzen 3 3200G (4 núcleos, sem SMT), Linux 7.3.7, gcc 16.2.1, `-O2`.
Programa sintético, não o compilador do Modal: serve para testar o mecanismo.

```
gcc -O2 -std=gnu17 -pthread fio.c -o fio && ./fio
gcc -O2 -std=gnu17 -pthread tear.c -lm -o tear
./tear fio 4 54000 40 15 1        # modo, operários, funções, tamanho médio, repetições, semente
./tear lock 4 54000 40 15 1       # fila única com travas
./tear bsp 4 54000 40 15 1        # rodadas com barreira
./tear phases 4 54000 40 1 1      # passes separados, 4 rodadas
python3 -I race.py                # corrida de estratégias, com o gcc
```

| Medida | Resultado |
|---|---|
| Mensagem pelo fio, ida | 88 ns (trava com condição 2.204, pipe 2.183, sinal de tempo real 2.689; medianas) |
| Mensagem em fluxo, publicada a cada 32 | 7,6 ns (trava com condição 157, pipe 239) |
| Fios, 1 a 4 operários, 54.000 funções de 39 instruções | 117,9 / 63,3 / 44,0 / 35,0 ms (3,4x) |
| Fila única com travas, mesma carga | 129,1 / 76,5 / 59,0 / 53,1 ms (2,4x) |
| Saída com ordem sorteada, 2 a 16 operários | 3.000 execuções, 0 diferentes |
| ThreadSanitizer, ASan, UBSan | nenhuma corrida; um `memcpy` de tamanho 0 com ponteiro nulo no modo `lock` |
| Passes separados contra solução simultânea | 5,76 MB contra 2,98 MB; mais rodadas não ajudam (programa feito para mostrar isso) |

Tentado e descartado:

- **Emprestar funções grandes** a um operário ocioso: 143 contra 141 ms em 2.000 funções de 3.430 instruções. Sem ganho.
- **Chamadores primeiro** (fila por distância ao `main`): de 1,0 a 15 vezes mais lento. A fila por ordem de chegada é a melhor.
- **Corrida de estratégias** em dez núcleos de C: 0,5% sobre a melhor estratégia fixa portátil.

Em funções enormes (média de 3.430 instruções) a fila com travas ganha: 134 contra 141 ms.

# Estudo aprofundado: T1, T2, T4 e a checagem em paralelo, na v3 real

22/12/2026, mesma máquina, v3 no commit `0f459c8`. O corpus são os 169 programas de `examples` e
`src/v3/tests/programs` que a máquina virtual da v3 roda.

```
git archive 0f459c8 | tar -x -C DIR && cd DIR
patch -p1 < v3-correcoes.patch      # quatro correções de tempo, mesma saída
patch -p1 < v3-estudo.patch         # contadores e experimentos (só para medir)
gcc -O2 -g -std=gnu17 -I src $(ls src/v3/*.c src/v3/*/*.c | grep -v 'tools/\|tests/\|stencils_v3.c') -o modal3
TEAR=1 ./modal3 --vm X.modal        # A alcance de hoje, B grafo, P e O passes separados, J junto
TEAR_APPLY=J ./modal3 --vm X.modal  # reescreve o programa com os fatos e roda
TEAR_FORK=1 ./modal3 --check X.modal; TEAR_SPLIT=0/4 ./modal3 --check X.modal
bash t4.sh                          # fio, lock e steal (espera o protótipo compilado em ./tear)
```

`corpus.sh`, `split.sh` e `agg.py` rodam o corpus; os dois primeiros esperam `modal3-base` (a v3 sem
mudança) ao lado de `modal3`. `circle.modal` é o controle: ali só o modo J acha a função morta.

| Experimento | Resultado |
|---|---|
| T1, demanda | a v3 já rebaixa só o que `main` alcança: `big` tem 301 funções, não 54.001. Nenhuma função a mais sai no corpus |
| T2, perguntas juntas | 0 de 169 programas ganham sobre passes separados; 30 de 169 (18%) ganham 1% ou mais de instruções da MIR sobre a v3 de hoje, com qualquer dos três modos |
| T4, roubo de trabalho | 36,2 contra 36,5 ms dos fios (pequenas), 189 contra 174 (médias), 175 contra 154 (enormes), 4 operários, mediana de 3 rodadas |
| Corpos checados em 4 processos | mesmas mensagens em 355 de 356 programas; `map_fold` depende de outro corpo |
| Checar em 1, 2 e 4 processos (`reached`) | 247, 138 e 123 ms; em CPU, 203 ms contra cerca de 62 por processo |
| Resolver todos os fatos (`reached`, 54.002 funções) | 44 ms em um núcleo |
| Achar o que mudou num arquivo (`o-que-mudou.c`, `reached`, 54.003 declarações) | 1,40 ms com 1 operário, 0,50 com 4 |

# A travessia: `weave.patch`

24/12/2026. Cada corpo é checado, rebaixado e virado código de máquina de uma vez, pelo mesmo operário; o que só o
programa inteiro sabe fica como lacuna. O desenho, as medidas e o que falta decidir estão em
[docs/v3.md](../../docs/v3.md) §16. O patch aplica sobre `0520e1c`. A travessia vem desligada; duas partes dele valem
sempre: o pedido de páginas grandes, e a variável de cada nome, que a checagem entrega ao rebaixamento.

```
git archive 0520e1c | tar -x -C DIR && cd DIR && patch -p1 < weave.patch && make v3
MODAL3_WEAVE=1 ./modal3 --run X.modal         # a travessia
MODAL3_WEAVE=stages ./modal3 --run X.modal    # as mesmas peças, etapa por etapa
bash src/v3/tests/weave_diff.sh               # os mesmos bytes, com 1, 2 e 4 operários e ordem sorteada
```

`weave_diff.sh` nos 397 programas que o repositório tinha: 228 com código, 0 diferentes.
