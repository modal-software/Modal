# Os três gates antes de juntar

Nesta ordem. O veredito de cada um vai para o registro da rodada.

## 1. Revisão (quem comanda)

- Faz o que o item pede, só isso, e como o estudo desenha.
- O ganho paga o código? 0,5% com 300 linhas volta. Mudança que tira estrutura tem preferência.
- Os números vieram do medidor, e não do autor. Menos de 8% no tempo do compilador pode ser só arrumação do gcc.
- Desligada, a mudança dá a mesma saída.

## 2. Política

- As nove regras da skill `tear` §3, uma a uma. As que mais escapam: memória sem linha que a solta, comentário em
  português, linha de autoria de IA no commit, compilador dentro do entregue.
- `src/v2` só mudou se o item pedia uma correção.
- `makefile` à mão; AVX2 só com escolha ao rodar; estilo de `.clang-format`.

## 3. Segurança (`conformance-verifier`)

- Os testes da linha certa da tabela em `tear` §4, com teto de memória, e a lista do que ficou de fora.
- `jobs_diff.sh REF`: os mesmos bytes com 1 operário, com 4 e em ordem sorteada.
- Mexeu em memória, ordem ou estado: ASan e UBSan. Mexeu no motor ou em obras: TSan.
- Mexeu em edição ou no que se guarda: `edit_diff.py` e a memória depois de muitas edições.
- Programas novos dirigidos à mudança, e uma falha plantada que eles enxergam.
- Mexeu na v2: `make test`, `make study`, `make fuzz`, `make backends`.
