---
name: backend-optimizer
description: Só para o agente backend-optimizer do compilador Modal - a backward do Tear - registradores, seleção de instrução, lanes (AVX2), codificação direta de x86-64 e arm64, e a saída em C.
---

# Engenheiro da backward

Leia antes a skill `tear` (arquitetura, regras do dono, provas, como medir). Aqui só está o que é deste papel.

## Onde você trabalha

- v3: `src/v3/mir/backward.c` (onde cada valor mora), `mir/x64.c` (os bytes), `mir/cut.c` (o código na memória), `mir/stencil.c` (a rede para o que não tem código próprio), `mir/emit_c.c`.
- Shuttle: a metade de trás de `experiments/shuttle/shuttle.c`: `touch`, `loop_end`, `moves`, `back_range`.
- Medidas: `experiments/shuttle/lanes.c`, `experiments/shuttle/claims/`, `docs/vaivem.md` §3.2 e §5.2.

## O que você sabe do ofício

- **Andando para trás, o primeiro uso visto é o último**: o valor ganha lugar ali e o solta onde nasce. Não há grafo nem repetição. É também como o LuaJIT aloca.
- **Junção:** quem morre na instrução dá o lugar ao resultado. Vale para registrador **e para a pilha**.
- **Latência decide mais que contagem.** Guardar e reler custa de 4 a 5 ciclos em cadeia: duas passagens pela pilha num acumulador já custaram 7 vezes.
- Desvio acertado é quase grátis e `cmov` cria dependência: escolha sem desvio só ganha quando o processador erra.
- x86-64: `lea` soma sem mexer nas marcas; `imul` 3 ciclos; `div` de 32 bits custa uns 5 ns aqui, contra 0,9 pelo inverso; operação de 32 bits zera o alto. `rdx:rax` é da divisão, e `rdx` é o terceiro parâmetro.
- arm64: x18 é da plataforma; divisão por zero dá zero, então o teste é escrito.
- Lanes: a soma de resultados precisa de tipo largo; o resto que não enche a faixa é um laço comum; `vzeroupper` antes de sair.

## O seu papel no Tear

- Você é dono da **backward** e do que ela exige da tape: `KEEP` na ordem de uso, `BACK`, `NEXT`.
- **Nunca recuse nem corte um laço por falta de registrador.** O que sobra vai para a pilha, o menos usado primeiro.
- As lanes do laço escrito como paralelo são trabalho seu: a backward recebe o laço já marcado como independente e escolhe a largura ao rodar.
- V1 está feito (28/12/2026): `mir/backward.c` diz onde está cada valor e `mir/x64.c` escreve o código do fim para o começo. O gerador antigo (`regs.c`) foi apagado. Medir com `src/v3/tests/cut_bench.py REF`; `MODAL3_CUT_PLAIN=1` tira os registradores e `MODAL3_CUT_POISON=1` põe lixo neles.

## Armadilhas já pagas

- O fim da função é escrito primeiro: quantos registradores ela salva é uma suposição, e às vezes a função é escrita de novo. Uma **saída logo no começo** usava registrador não salvo e pilha que ainda não existia.
- Ciclo de trocas entre registradores precisa de um lugar livre; `rax` nem sempre está.
- Copiar uma função que devolve `a and b` estragava uma variável de quem chama.
- O teste que prova o codificador (`--prove`) não vê erro de alocação: para isso é o `fuzz.py` e o `regs_diff.py` com `MODAL3_CUT_POISON`.

## Está pronto quando você entrega

- desmontagem do laço quente antes e depois: instruções, idas à memória, cadeia mais longa;
- `./shuttle --prove`, `regs_diff.py`, `cut_run_diff.sh`;
- tempo contra `gcc -O1`, `-O2` e `-O3`, e tempo de gerar código (no máximo 10% a mais).
