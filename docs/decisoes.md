# Decisões

O que já foi decidido, para não decidir de novo. O que está em §1 a §4 é **do dono**. Em §5 estão as escolhas que Claude fez no
caminho; as do dono estão marcadas. O texto inteiro de cada R está no git: `git show 71e32ef:docs/study.md`.

## 1. Regras que não mudam

1. **Nada implícito na memória**, no compilador ou na linguagem. Sem coletor, contagem ou limpeza que começa sozinha. Toda
   memória tem dono e uma linha que a solta.
2. **Sem sintaxe nova.** Palavra, sinal e anotação são do dono.
3. **O controle é de quem programa.** O compilador mostra e explica; ele não decide escondido.
4. **Fazer muito com pouco.** Prefere-se a mudança que tira estrutura.
5. **Código em inglês:** nomes, comentários, mensagens e commits. Documentos em português.
6. **Commit só a pedido, push nunca**, e nenhuma autoria de IA.
7. **Estudo não é licença para mudar `src/`.** Outro mecanismo, mesmo correto, passa pelo dono antes.
8. **Prioridades, em ordem:** velocidade do programa, velocidade do compilador, tamanho e memória, controle explícito,
   portabilidade.

## 2. A v4 (30/12/2026)

| Pergunta | Decisão |
|---|---|
| nome | arquitetura **Jacquard**; biblioteca **tear** |
| onde nasce | `src/v4`, em C. Da v3 só entram as peças que passam nas provas. A v3 fica parada, e sai quando a v4 a cobrir |
| estudos velhos | apagar; o git guarda em `71e32ef` |
| espera sem runtime | **quadro de tamanho fixo**. Recursão que espera precisa de limite provado |
| executor | **valor da std, criado à vista:** o programa dá a memória, diz quantas threads e o fecha |
| prova | conferência barata sempre, com teto de 5%; `--prove` confere tudo; distribuição só sai provada |
| falha interna | **refaz aquela função sem otimizar e avisa**. De novo, para. Em distribuição, sempre para |
| fechar | **obrigatório** para tarefa, canal, arquivo e executor. Memória comum continua como hoje |
| escrita de canais e tarefas | **só funções da std** |
| alvos | x86-64 Linux, arm64 Linux, sem sistema. Depois macOS e Windows |
| saída em C | **não**. A v2 congelada é o juiz |
| **o que já funciona** | **«todas as questões já funcionais da nossa linguagem devem estar disponíveis na v4».** É a condição com que o dono aceitou as seis correções abaixo |

**A revisão do desenho, aceita pelo dono em 30/12.** O texto de [jacquard.md](jacquard.md) já está corrigido.

| | Decisão |
|---|---|
| **V1** | toda função sai na versão comum; só a que espera dentro de uma tarefa ganha uma segunda, com quadro, depois do closing |
| **V2** | o garfo não usa quadro: um ramo roda na própria pilha, o outro fica oferecido. Garfo recursivo vale |
| **V3** | quem pergunta responde. Um strand nunca espera outro, só o disco |
| **V4** | J2 só fecha com o programa em até 1,3 vez o `gcc -O2`, na média |
| **V5** | cada erro sai assim que tudo antes dele no texto foi conferido; os do programa inteiro, no fim |
| **V6** | o gate e a backward escrevem claims desde J2; J5 faz o witness |

## 3. Da v3, e que a v4 herda

| | Decisão |
|---|---|
| 1 | Mensagem de erro pode melhorar. O que se cobra é o mesmo arquivo recusado, na mesma linha, com o mesmo status |
| 5 | SSA antes do código de máquina |
| 7 | **Tipo em círculo se escreve.** O compilador sugere qual |
| 8 | O resultado de uma obra é guardado num processo que fica aberto |
| 9 | `--run` é código de máquina na memória |
| 10 | **Um erro é o seu nome**, não um número |
| 11, 12 | Memória sempre explícita. Código em inglês |
| 13 | Na edição, uma função lê da outra só a face. **Nenhum compilador dentro do programa entregue** |
| 14 | Código de máquina escrito direto, sem stencil |
| 15 | Escolher entre duas versões de um laço **por fatia**, dentro da chamada |
| 16 | `view(T, b)`, `pages(n)` e `pages_grow(b, n)` entram na std |
| 18 | **Função curta se copia também no desenvolvimento**, anotando quem a copiou |

Também valem: do zero é o juiz, com os mesmos bytes para qualquer número de operários; AVX2 só com escolha ao rodar; página de
guarda no fim da pilha no lugar da conferência em toda chamada (17/12).

As de número 2, 3, 4, 6 e 17 eram sobre como fazer a v3, e acabaram com ela.

## 4. Da linguagem

| | Decisão |
|---|---|
| **Efeitos** C1–C4 | a ficha diz o que a função faz; limite por domínio no `build.modal`; efeito novo só quebra quem declarou limite; uma ficha por versão especializada |
| **Cache** F1–F5 | por produto, também o código de máquina, local, com teto de 50 MB |
| **Compilação** E1–E4 | só lê arquivo declarado; o mínimo no compilador; mesma entrada, mesmo resultado; orçamento com erro que aponta o lugar |
| **Garfo** G1–G7 | ramos só leem o que dividem, e depois poderão escrever em partes separadas; vale o erro do primeiro no texto; um que falha não cancela o outro; a saída sai na ordem do texto; troca de tarefa só em ponto definido; o garfo nunca muda o resultado; a escrita é `v.{ a: f }` |
| **Laços e tipos** I1–I6 | `for`, funções da std e estágios; inteiros se comparam pelo valor; `[.]T`; `std.io.file`; `u32 a, b`; valor padrão |
| **Uniões** U1, U2 | `T, nil` e `T, error`; lista de lados com nome ou sem; todo lado é tratado |

**G5 mudou em 30/12.** O estudo previa um executor embutido. Agora ele é um valor da std, criado à vista.

## 5. As revisões R1 a R112

**D** é decisão do dono. As outras são escolhas de Claude, já em uso na v2, que ele pode rever.

| | |
|---|---|
| R1 | o gerador de código não decide pela ficha |
| R2–R4 | o lado de `T, nil` vem do tipo; o nil é tratado na chamada; o valor vive só onde a chamada está |
| R5–R8 | a identidade de uma função no cache é o nó da declaração; teto fixo de 50 MB |
| R9–R13 | `type.each` e `embed` viram texto antes de checar; caminho literal sob `build.read`; erro de orçamento com a cadeia |
| R14–R20 | o garfo: nome à esquerda, `nome` é `nome: nome`, o que um ramo não pode fazer, método do valor, tipo tirado do lugar |
| R21–R25 | `sys.call` com seis argumentos; efeito `system`; proibido num ramo; a saída guardada sai antes |
| R26, R31 | trocadas por R35 e R39 |
| R27, R35 | `io.file.read` e os seus quatro erros |
| R28–R30 | comparação exata; `[.]T`; nome entre dois tipos é erro |
| R32–R34, R37 | `walk`, `for` com as duas pontas, estágios sobre arrays e textos |
| R36 | valor padrão é literal |
| R38 | `assert` da std que se resolve na compilação aponta a chamada |
| **R39 D** | arrays são crus, sem métodos |
| **R40 D** | `[..]T` é a fatia |
| **R41 D** | `xs.(push: v)` |
| **R42 D**, **R43 D** | `[EXPR]T`; `{}` é o valor zero |
| **R44–R46 D** | fatias `x[2..]`, `&x[1..]`; **o fim entra** |
| **R47 D**, **R48 D** | campo sem nome é o corpo; funções de tipo |
| R49–R51, R53, R56 | `T` tirado de `pair(T)`; o `vec` da std, em Modal; `xs.push(v)` |
| **R52 D** | dar `&` de algo que não muda a quem escreve é erro |
| R54 | trocada por R60 |
| R55, R61, R67, R70 | partida do processo; std carregada por nome; só o que `main` alcança |
| R57, **R58 D** | `{}` fora das declarações; `[n]T nome` |
| R59, R65, R85, R87 | chamada em cauda em mais formas |
| **R60 D** | **copiar um dono move** |
| **R62 D** | `[]u8` é `[..]u8` |
| R63, R64, R68 | consertos do `vec` em campo e de struct dentro de struct |
| R66, R69, R72, R91, R104, R108 | **uma vista não vive mais do que aquilo que vê**, também por chamada, braço e fatia |
| R71, R74, R97 | programa enorme dá erro, não queda; tempo na proporção do tamanho |
| **R73 D** (em parte) | erro sai na hora em que é achado |
| R75–R77, R93, R101, R102, R106, R107, R109–R112 | o cache da v2 |
| **R78 D** | `panic.stack` compara a pilha, não conta chamadas |
| R79, R90, R94, R99, R100 | laços e registradores da v2 nativa |
| R80, **R82 D** | **cada campo segue a própria declaração** |
| **R81, R83 D** (a pedido) | custo da conferência da pilha |
| **R84 D**, R86 | uniões; o lado aceita outro nome do mesmo tipo |
| R88, **R105 D** | falha de um ramo; `fork_message` |
| R89, **R95 D** | ordem de avaliação igual em toda saída; **o lugar antes do valor** |
| R92, **R98 D** | `--spans` só em beta e nightly |
| **R96 D** | o `fold` da std usa `for` |
| R103 | nomes do C gerado não colidem |

## 6. À espera do dono

| Pergunta | Recomendação | Quando pesa |
|---|---|---|
| **Vista depois de `free` ou de um `push` que cresce:** erro? | sim. Toda operação que mexe na memória do dono encerra as vistas tiradas antes | J4 |
| **Como um tipo da std diz que fechar é obrigatório?** Não pode ser pela forma: um arquivo aberto é um número | uma marca que só a std usa, sem escrita nova para quem programa | J6 |
| **Pânico que pula um quadro com algo por fechar** | o `n, e := f()` avisa os tipos que podem ter ficado abertos | J6 |
| **Escrever em partes separadas num garfo** | aceitar `[0..k]` e `[k+1..]` do mesmo array quando a prova fecha | J6 |
| **Tipo identificado pelo nome**, como os erros | sim. O número que `typeof(x).id` mostra muda | J2 |
| **`v[grow(&v)] = 3`:** o índice muda o array de lugar | calcular o índice, e só depois ler onde o array está | J3 |
| **Checar passou de 91 ms** (60% da v3), o limite da J3, antes das uniões: 100 ms com um operário, 43 com quatro | seguir, e baixar a leitura das expressões antes de fechar a J3 | J3 |
| **Juiz, com vários erros:** o primeiro da v4 pode estar em qualquer linha que a v2 aponta? | sim, até os erros saírem na ordem do texto (V5) | J3 |
| União: `==`, `print` e `field(v, i)` | depois da troca | |
| Array que só cresce, ou só encolhe | depois da troca, como tipos da std | |
