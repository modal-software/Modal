# Medidas da arquitetura Jacquard

Três programas pequenos em C, de 30/12/2026, feitos para decidir três coisas de [docs/jacquard.md](../../docs/jacquard.md).
São protótipos: não compilam Modal e não entram em `src/`.

| Programa | A pergunta | A resposta |
|---|---|---|
| `signals.c` | o que depende do programa inteiro deve ser fechado por sinais, uma função avisando a outra? | **não**: uma leitura só, por um operário, leva de 0,7 a 1,0 ms em 54 mil funções; com sinais, de 1,0 a 1,9, e com 4 operários no melhor caso empata |
| `frames.c` | uma tarefa que espera deve ter quadro de tamanho fixo ou pilha própria? | **quadro**: de 1,6 a 4 ns por vez que acorda e 32 bytes, contra 24 a 112 ns e 4 KB da pilha |
| `joins.c` | um garfo recursivo precisa de um quadro por ramo? | **não**: com a junção na própria pilha custa de 5 a 8 ns por garfo, não pede memória, e o resultado foi igual ao da conta em série nas 600 rodadas de conferência. Vale para ramo que não espera o sistema |

Para repetir, desta pasta:

```bash
gcc -O2 -pthread signals.c -o /tmp/signals && /tmp/signals 54000 3 tree 4 0
```

```bash
gcc -O2 -pthread frames.c -o /tmp/frames && /tmp/frames frame 100000 100 && /tmp/frames stack 100000 100
```

```bash
gcc -O2 -pthread joins.c -o /tmp/joins && /tmp/joins 1 26 0 && /tmp/joins 4 26 8 && /tmp/joins 4 40 8 skew
```
