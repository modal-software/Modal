# A arquitetura: o shuttle

Status: 25/12/2026. **Proposta.** Em 28/12 ela virou a base de [nova-arquitetura.md](nova-arquitetura.md), que acrescenta o que a
gate passa a fazer e atualiza o caminho de §11; o desenho das peças continua sendo este. Substitui a de 24/12, que mantinha o corte de sempre (ler, meio, máquina) e julgava o
plano do dono item por item. Nada aqui mudou `src/`. Os números vêm de um protótipo que roda,
[experiments/shuttle](../experiments/shuttle/README.md), e se repetem com os comandos de lá. O que veio de leitura ou de
julgamento, e não de medida, está dito onde aparece. O estado da v3 e as decisões do dono estão em [v3.md](v3.md); onde os
dois disserem coisas diferentes, vale [v3.md](v3.md).

As medidas são de um Ryzen 3 3200G, 4 núcleos. `reached` é um arquivo gerado de 3,4 MB, com 54 mil funções de uma linha.
`k32` tem 4 mil funções de 32 variáveis.

## 1. Em uma página

> **Uma tape, duas passadas, um closing.** Na forward, o texto é lido uma vez e tudo que depende do **passado** se resolve
> enquanto a tape é escrita. Na backward, a mesma tape é lida de trás para a frente e tudo que depende do **futuro** se
> resolve enquanto o código de máquina é escrito, da última instrução para a primeira. O que depende do **programa
> inteiro** se resolve num closing curto, que lê só um card por função.

Não há árvore nem fila de passes. Há uma forma só entre o texto e o código, a tape, e ninguém a percorre para otimizar:
só o trecho de um laço é olhado outra vez, quando ele fecha. O compilador deixa de ser cortado pela **forma** do programa
(texto, meio, máquina) e passa a ser cortado pelo **sentido em que cada resposta está**. O nome vem do tear: é o que a
lançadeira faz.

**O que mudou de ontem para hoje.** Reli o seu plano como uma máquina só, e não como vinte itens. Ele já tinha as duas
passadas: a fase 2 dobra contas e resolve tipos ao escrever a tape, e a fase 4 emite ao contrário, com a vida dos
valores saindo da varredura. Eu tinha medido cada item dentro da v3, onde os passes já estão pagos e quase nenhum ganha
muito sozinho. Juntos, eles **tiram** os passes. Quatro vereditos meus estavam errados (§4).

**O que está provado, no protótipo de 1,6 mil linhas:**

| | v3 hoje | shuttle | |
|---|---|---|---|
| compilar e rodar `reached`, 1 operário | 401 ms | **80 ms** | checa muito menos que a v3 (§9) |
| o mesmo, 4 operários | 154 | **38** | os mesmos bytes com 1 a 8 operários |
| rodar de novo, do arquivo guardado | | **1,5 ms** | |
| edição em `reached`, até poder rodar | 0,7 ms | 1,9 ms | refazer a função é 0,014; o resto é ler 3,4 MB e achar o que mudou |
| programa com chamadas (`calls`) | 564 | **182** | `gcc -O1`: 233 |
| programa de funções curtas (`tiny`) | 2383 | **210** | `gcc -O1`: 208 |
| conta que não muda dentro de laço (`lift`) | 193 | **50** | `gcc -O1`: 41 |

**O que não está provado:** a linguagem inteira. O protótipo não tem structs, fatias, uniões, funções literais, garfos,
erros nem posse. Estudei esses casos no código da v3, com programas pequenos, tentando derrubar o desenho. A primeira
versão, só com as duas passadas, caiu. A de agora ganhou três coisas: o closing, faces respondidas só quando alguém as
pergunta, e uma leitura das palavras de cada corpo antes de escrever a tape dele. Então, na linguagem inteira, o texto
**não** é lido uma vez só. O que não cabe está em §6.4.

**O que peço ao dono** está em §12. A primeira pergunta é se o shuttle vira o caminho da v3, por um percurso em que cada
passo vale sozinho e o compilador de hoje nunca deixa de funcionar (§11).

## 2. O que custa cortar pela forma

Frente, meio e fundo existem para juntar muitas linguagens a muitas máquinas. O Modal tem uma linguagem e duas máquinas.
Ele paga o corte e não usa o que o corte dá. Se o Tear servir a outras linguagens, a fronteira é outra (§5.1).

| O que se paga | Na v3 |
|---|---|
| a mesma coisa escrita em várias formas | árvore, árvore checada, MIR, MIR com registradores, código |
| perguntar de novo o que já se soube | o rebaixamento pergunta tipos e lugares que a checagem achou: 3,4 µs por função, contra 1,6 da checagem |
| uma ordem de passes | toda otimização que falta é um passe a mais, e cada passe estraga ou esconde algo do outro |
| repetir até estabilizar | a vida dos valores em laços, no desenho clássico |
| muito código | 51 mil linhas, das quais 29 mil na checagem e 7 mil só no rebaixamento |

Os ganhos da estrutura atual que não se podem perder: funções independentes, operários sem ordem, edição que refaz uma
função, fatos com nome, a mesma saída sempre. O shuttle guarda todos (§8).

**Medido em 28/12:** o mesmo compilador, com as mesmas otimizações, escrito com frente, meio e fundo leva de 1,37 a 1,49 vez
o tempo de compilar, e o programa pronto sai com a mesma velocidade ([vaivem.md](vaivem.md) §4.3).

## 3. A ideia

### 3.1 Cada resposta está de um lado

Quem lê para a frente sabe o passado inteiro, de graça. Quem lê para trás sabe o futuro inteiro, de graça. Quase toda
otimização pergunta a um só dos lados:

| Olha para trás: resolvida na **forward** | Olha para a frente: resolvida na **backward** |
|---|---|
| nome, tipo, sobrecarga, especialização | último uso: é o primeiro que se encontra |
| conta entre constantes | conta morta: ninguém pediu, não se escreve (num laço, ver abaixo) |
| cópia (`a = b` é o mesmo valor, nenhuma linha) | registradores: o valor nasce onde quem o usa quer |
| conta repetida, leitura repetida | junção: quem morre aqui dá o registrador ao resultado |
| índice já provado dentro do array | instruções que se fundem (comparar e desviar, somar e endereçar) |
| copiar uma função curta para dentro da outra | chamada de cauda; salvar só os registradores usados |

É por isso que uma tape e duas passadas bastam: quase nenhuma resposta de um lado depende de uma do outro. Achei três
lugares em que isso não é exato:

- **O fim da função é escrito primeiro**, antes de se saber quantos registradores ela vai salvar. O protótipo supõe, e
  quando erra escreve a função de novo. Aconteceu numa função em 3 dos 9 programas pequenos, e em nenhuma das 58 mil de
  `reached` e `k32`.
- **Uma variável de laço que só alimenta a si mesma** continua sendo calculada, embora ninguém a use depois. Uma leitura
  só não vê isso.
- **O que sai de um laço** é decidido na forward com uma conta aproximada de quantos registradores a backward vai ter.

### 3.2 A exceção é o laço

No laço, o futuro volta para o passado. Fora o fim da função, que se supõe e às vezes se refaz, é a única coisa do núcleo
que pede os dois lados, e resolve-se quando o laço fecha, uma vez. A linguagem inteira traz mais três casos (§6.2).

- **O que o laço precisa manter.** Ao fechar o laço, a forward escreve na tape uma linha `KEEP x` para cada valor de fora que
  ele usou, o mais usado primeiro. Como a backward lê ao contrário, essas linhas são **a primeira coisa** que ela vê do
  laço, e ela entrega os registradores nessa ordem, antes de escrever qualquer instrução dele. É o item 1 do plano, sem
  repetir até estabilizar.
- **O que não muda dentro dele.** As linhas do laço são as últimas da tape. No mesmo momento, a forward as olha outra vez, e
  o que dá sempre o mesmo passa para antes da entrada. São umas 40 linhas de C.

### 3.3 Um exemplo inteiro

```
sum(n: u64): u64 {            0 PARAM  n                  xor  ecx, ecx
    u64 s = 0                 1 SET    s = 0              xor  esi, esi
    for i: 0..n {             2 SET    i = 0              cmp  rsi, rdi
        s = s + i * i + 1     3 CMP    i n                ja   fim
    }                         4 JF     fim            L:  mov  r8, rsi
    return s                  5 HEAD                      imul r8, rsi
}                             7 MUL    i i                add  rcx, r8
                              8 ADD    s 7                add  rcx, 1
                              9 ADD    8 #1               cmp  rsi, rdi
                             10 SET    s = 9              lea  rsi, [rsi+1]
                             11 NEXT   i n                jne  L
                             12 KEEP   s, n, i       fim: mov  rax, rcx
                             15 BACK   5                  ret
                             17 RET    s
```

À esquerda o texto, no meio a tape, à direita o código, que a backward escreve de baixo para cima. São as três coisas que
existem, e a do meio é um vetor de linhas de 16 bytes. A tape está resumida: as três linhas `KEEP` aparecem numa, e
faltam as marcas `TOP` e `LABEL`. `--tape` mostra a tape inteira de qualquer programa, e `--code ARQ` grava o código, que
se lê com o `objdump`.

### 3.4 Cinco peças

É aqui que mora o «fazer muito com pouco». Cada peça entra uma vez e responde por muita coisa:

| Peça | O que é | O que sai dela |
|---|---|---|
| **a tape** | um vetor de linhas de 16 bytes por função | a forma única; o molde para copiar uma função em outra; a entrada do C e, na v3, do interpretador; o que se guarda para a entrega |
| **a linha da operação** | cada conta definida uma vez, numa tabela | a dobra na forward, a prova do codificador, a saída em C. A arm64 usa a mesma |
| **a linha `KEEP`** | o que o laço mantém | vida dos valores, registradores presos, o que vai para a memória, conta que sai do laço |
| **o hole** | um lugar no código cuja resposta é de outro | chamada a função ainda não feita, trabalho em paralelo, edição, constante que chama uma função, programa guardado, peça de outra linguagem |
| **o card** | o que os outros precisam saber de um corpo | erros, efeitos, posse, garfos, constantes; e quem refazer numa edição |

## 4. O plano, lido como uma máquina

### 4.1 O princípio

Lidos juntos, os quatro itens e as seis fases repetem a mesma jogada: **a máquina ou o momento já fazem isto; tire a
estrutura que o fazia.**

| Do plano | A estrutura que ele tira | Quem passa a fazer |
|---|---|---|
| vida dos valores na varredura inversa | o grafo de interferência e a repetição | a ordem da leitura |
| dobrar ao ler a tape | o passe de constantes, o avaliador da árvore | o momento em que a linha é escrita |
| assinatura de 64 bits | os tipos como objetos na memória | um número |
| chamada que se remenda | contador, segundo compilador, tabela de funções | o endereço de retorno |
| arquivo mapeado | ligador e carregador | o `mmap` |
| páginas proibidas | o teste escrito no código | o processador |

### 4.2 Item 1: vida com laços e registradores

**Ontem escrevi «já existe». Errei o peso.** A v3 dá mais valor ao uso em laço, mas nenhum valor passa por uma chamada
num registrador. Com as duas coisas certas, medi o que elas valem desligando só a parte que prende valores:

| ms | prendendo os valores do laço | sem prender |
|---|---|---|
| `nest` | 52 | 216 |
| `calls` | 182 | 766 |
| `tiny` | 210 | 940 |
| `array` | 9,1 | 45 |
| `lift` | 50 | 236 |

É de 4 a 5 vezes nesses cinco. Nos outros três, `fib`, `coll` e `tail`, não muda nada: o tempo deles está em chamadas a
si mesmos, e não num `for`. O gerador rápido da Cranelift, que também anda para trás, não prende nada, e o código dele
sai de 1,06 a 7,5 vezes mais lento.

Como ficou, comparado ao que você escreveu:

- **Seis registradores atravessam a chamada**, os do plano (`rbx`, `r12` a `r15`) e o `rbp`. No arm64 seriam `x19` a
  `x28`; não fiz.
- **A junção é como no plano**, com duas metades. A forward resolve `a = b` sem escrever nada quando os dois são valores. Na
  volta, quem morre na instrução dá o registrador ao resultado.
- **«Zero derramamento» não se promete.** Com mais valores vivos que registradores, um vai para a memória. O que se
  promete é que não é o do laço de dentro.

### 4.3 Item 2: a chamada que se remenda

**Ontem escrevi «fora». Errei.** O protótipo faz o que está no plano: a chamada sai como `CALL` para um caminho lento; na
primeira vez, ele acha quem chamou pelo endereço de retorno, e escreve por cima da chamada o destino certo ou, se a
função for curta, **o corpo dela**.

| `tiny`, ms | |
|---|---|
| sem embutir | 932 |
| **o corpo escrito por cima da chamada** | **250** |
| embutida pela forward, na tape | 210 |

Duas coisas que ele resolve de uma vez, e que eu não tinha visto:

1. **Embutir e editar ao mesmo tempo.** A regra da v3 é que uma função só conhece a face das outras, e quem embute na
   tape a quebra. Escrevendo o corpo por cima da chamada, quem chama continua sem saber de nada, e a edição só troca
   aquele lugar.
2. **As contas em tempo de compilação** (item 3). A constante chama uma função que ainda não foi feita, o caminho lento
   a faz e escreve o destino. É a mesma jogada, com o compilador chamando.

**Uma terceira coisa não rendeu: gerar só o que roda.** A linguagem pede que todo corpo seja checado, mesmo o que ninguém
chama. Então a forward acontece de qualquer jeito, e só a backward pode ser adiada:

| `reached`, 1 operário, ms | tudo antes | só quando chamada |
|---|---|---|
| as 54 mil funções são chamadas | **78** | 115 |
| nenhuma é chamada | 78 | **63** |

No melhor caso poupa menos de 20%; no pior, custa metade a mais, e ainda perde a chamada de cauda (abaixo). Com 4
operários, fazer tudo antes leva 38 ms. Eu não faria.

**Os limites, medidos em 128 programas de `examples`** (1.060 funções, 1.929 chamadas): em 5 bytes, o tamanho da
chamada, só cabem 9% das funções. Com espaço reservado até 16 bytes cabem 22%, que recebem 18% das chamadas; até 32, 29%
e 25%. E o que se cola não se simplifica com o que está em volta.

**Há um segundo jeito, e também roda:** copiar pela tape e **anotar quem copiou**. Ao editar a função curta, refaz-se ela
e quem a copiou, e só se o que ela oferece mudou. É o que o Tear já faz com «o que cada obra leu». O pior caso é editar uma
função curta que 20 mil outras usam:

| | funções refeitas | refazer e responder | o programa (`tiny`) |
|---|---|---|---|
| por cima da chamada | 1 | **0,1 ms** | 250 ms |
| pela tape, anotando | 20.001 | de 9 a 11 ms | **210 ms** |

Os dois cabem numa edição. **O dono escolheu o segundo, a cópia pela tape, em 25/12.** Ele muda a regra «só a face»: quem
copia passa a ler também o corpo do outro, e fica anotado. O caminho lento serve às constantes e a trocar o destino de uma
chamada na edição.

**No programa entregue nada se remenda.** Ele sai pronto, sem compilador dentro, e com o código só de leitura (é a
decisão 13 de [v3.md](v3.md) §5).

**«Sem contadores», pela PMU.** O estudo de ontem mostrou que dá: em [outside.c](../experiments/arch/outside.c), outro
processo tira amostras e troca o destino de uma chamada, que é o mesmo hole com outro autor. Mas ele troca entre **duas
versões prontas de uma função**. Ninguém ainda escolheu o que recompilar, e falta uma versão melhor para pôr no lugar.
Por isso não tem passo em §11.

**Dois cuidados que o plano não citava.** O endereço de retorno só existe numa chamada comum. Uma **chamada de cauda** é
um pulo, e o caminho lento não sabe de onde ele veio. No modo sob demanda, e nas funções que uma constante chama, o
protótipo a faz como chamada comum. Por isso `tail` roda no modo normal e, com `--lazy`, estoura a pilha. Para as
constantes, o conserto é fazer o destino antes de pular para ele. O segundo cuidado: processadores com pilha de retorno
protegida (CET) não aceitam que se mude o endereço de volta. O protótipo o muda depois de escrever o corpo. Nesses, o
caminho lento tem de voltar para a chamada e rodá-la de novo.

### 4.4 Item 3: dobrar ao ler, e a assinatura

**Ontem escrevi «fora: só 4,2% das contas do repositório têm só números». A medida estava certa e a pergunta, errada.**
Quase ninguém escreve `2 * 4`. As constantes aparecem **depois**: ao copiar uma função para dentro de outra, ao fixar
`T.size` numa especialização, ao comparar um índice com o tamanho do array. Se a dobra mora no gate por onde toda linha
entra na tape, essas três passam por ela sem código novo. Copiar uma função é ler a tape dela outra vez pelo mesmo gate.

- **A assinatura de 64 bits funciona, e custa pouco.** Uma função com tipos por parâmetro é feita uma vez por
  assinatura, e o molde é o próprio texto, relido com os tipos no lugar. Vinte mil funções que chamam um molde com 64
  assinaturas compilam em 16,9 ms sem copiar funções, e em 22,8 copiando; com as 64 escritas à mão, 15,4 e 21,7. O
  número acha; para a linguagem inteira, a chave completa confere, porque 64 bits não guardam nomes de structs, tamanhos
  de arrays e funções literais.
- **Contas na compilação rodam como código de máquina.** `fib(24)` numa constante passa do limite de passos da v3; no
  protótipo leva 0,34 ms, e `fib(32)`, 13,5. O interpretador deixa de ser necessário, e fica como segunda opinião nos
  testes. O que falta para valer está em §6.3.

### 4.5 Item 4: o programa guardado

**Aqui você tinha razão, e eu, não.** Propus lugar fixo no lugar da sua tabela de relocações. Com distâncias relativas o
arquivo roda em qualquer endereço, e a tabela compacta resolve um segundo problema que eu nem tinha ligado a ela: **é
ela que deixa o código igual com qualquer número de operários**. Cada operário escreve suas peças onde quiser e anota as
distâncias que saem delas. No fim, as peças vão para a ordem do texto e as distâncias se acertam: 0,95 ms em `reached`.
O arquivo sai pronto, e já não precisa dela.

`reached` guardado roda em 1,5 ms, contra 80 compilando. «0,0 ms» não há: criar um processo custa de 0,17 a 0,21.
E a regra do dono vale: o arquivo só nasce de um pedido (`--keep`), nunca ao lado do fonte sem ninguém mandar.

### 4.6 As seis fases

| Fase | No shuttle | Medido | Veredito |
|---|---|---|---|
| **1. Arenas e arquivo** | memória de cada operário, usada de novo a cada função; o código escrito com uma vista e rodado com outra (`memfd`) | roda no protótipo | **entra** |
| 1. 64 bytes por função; guarda de 4 GB | | 8 a 25% a mais de código; índices são de 64 bits | fora |
| **2. Leitura 8 bytes por vez** | nomes 16 bytes por vez; pular comentários e corpos | nos nomes, ler fica 3% mais rápido em texto do Modal, onde o nome médio tem 3 letras | feito no protótipo; na v3, só quando ler pesar |
| 2. Dobra, vida com laços, tape plana | é o desenho | §4.2 e §4.4 | **entra**: é o centro |
| 2. Um vetor por campo | | separados, de 1 a 4% mais lento ([tape.c](../experiments/shuttle/tape.c)). Outros mediram [ganho de 3 a 7 vezes](https://arxiv.org/abs/2605.01140) em passes que leem poucos campos, e perda nos que reescrevem sem mais nada; as nossas duas passadas leem quase todos | linhas de 16 bytes, juntas |
| **3. Stencils extraídos do objeto** | uma função de C, Rust ou Zig é uma peça com holes | [foreign.c](../experiments/arch/foreign.c): as quatro linguagens, menos de 0,1 ms, sem ligador | **entra como peça estrangeira**. O gerador escreve o código direto, sem stencil, como você decidiu em 24/12 |
| 3. Convenções de chamada | uma coluna por sistema | só System V feita | entra, aos poucos |
| 3. Objetos do macOS e do Windows; Objective-C | outra leitura para a mesma tabela de holes; Objective-C pede ainda as chamadas ao runtime dela | nada feito: só ELF de x86-64 | depois |
| **4. Emissor sem derramar** | a backward | §4.2 | **entra**, sem a promise |
| 4. `@reg`: o programa escolhe o registrador de um valor | | o que sobra para ele são chamadas ao sistema e escrita em dispositivos | espera o dono: contradiz «sem anotação nova» |
| **5. Chamadas que se remendam** | o hole e o caminho lento | §4.3 | **entra** na edição e nas constantes; gerar só o que roda, não |
| 5. Mensagem pelo endereço de retorno | parar é uma instrução que o processador recusa; uma tabela ordenada por endereço diz a linha | nenhum número de mensagem no código | **entra** |
| **6. O processador vigia** | divisão por zero e pilha cheia não têm teste escrito: o processador para, e o tratador diz a linha | roda no protótipo | **entra** |
| 6. `PROT_NONE` = manual | o endereço solto fica morto | cerca de 1 µs por região ([arch](../experiments/arch/README.md)) | **entra**, por região |
| 6. `region_id` = empréstimo: a vista sabe de que região veio | seria da checagem, sem custo ao rodar | a regra ainda não existe na linguagem | espera uma regra sua |
| 6. `PROT_READ` = coleta | | uma marca escrita custa 0,5 ns; a página, 460 a 4.400 | fora a página; a coleta espera o dono |
| 6. Diretivas para a plataforma (GEP) | nenhuma palavra nova: ela usa a região (§5.4), os destinos (§5.2) e a peça estrangeira | | sem trabalho próprio |

No arm64 a divisão por zero não para o processador: dá zero. Lá o teste é uma instrução escrita.

**ZISS** é o nome que o desenho recebeu em outro estudo do dono, feito fora daqui com a mesma intenção. O plano acima é o
que saiu dele.

## 5. As partes, uma a uma

```
 texto ─► FACES ─►  FORWARD  ──► tape ──► BACKWARD ──► piece ──► FINISH ──► memória, arquivo, executável, C
          sob         │                 ▲      + holes   │
          demanda     └─ card ─► CLOSING ┘                 └─ lugares e distâncias, na ordem do texto
```

| Parte | O que faz | No protótipo |
|---|---|---|
| **faces** | anda pelo texto uma vez, pula os corpos, e anota nome, parâmetros e onde cada corpo começa | 10,2 ms em `reached` |
| **forward** | lê um corpo e escreve a tape; toda linha passa pelo mesmo gate (dobra, repetição, prova) | 576 linhas; 50 ms |
| **backward** | lê a tape ao contrário e escreve a peça | 403 linhas; 12,5 ms |
| **finish** | põe as peças na ordem do texto e acerta as distâncias | dentro das 424 do resto do programa |
| **closing** | responde o que depende do programa inteiro, lendo só cards | não existe ainda (§6.2) |

### 5.1 O que é Tear e o que é Modal

O dono quer o Tear como a nossa biblioteca de montar compiladores. No shuttle a fronteira é **o gate da tape**: quem lê
uma linguagem chama funções como estas, e quem as responde é o Tear.

```c
Val  op2(w, ADD, type, a, b);        // a sum: folded, found again, or written
Val  load(w, type, place);           // a read: the one of before, or a new one
void store(w, type, place, value);
void loop_open(w); loop_close(w);    // KEEP, and what leaves the loop
void jump_false(w, condition, label);
Val  call(w, function, args, n);     // copied, or a hole
```

| | Tear, para qualquer linguagem | Modal, o hóspede |
|---|---|---|
| forward | o gate: dobra, repetição, prova, cópia, laços | ler o texto, nomes, tipos, regras |
| backward | toda ela | nada |
| closing | juntar cards até estabilizar, em qualquer ordem | o que cada fato quer dizer |
| finish | lugares, distâncias, destinos, edição | as ajudas ao rodar (imprimir, guardar um erro) |

Quem usa o LLVM constrói a forma e depois paga os passes. Aqui **construir já é otimizar**: a linguagem que chama o gate
recebe a dobra, os registradores e a edição sem escrever nada. O estudo de ontem mostrou que a metade de máquina da v3 já
serve a outra linguagem ([lang.c](../experiments/arch/lang.c), 113 linhas); o gate é o que falta para servir bem. No
protótipo as duas metades ainda estão num arquivo só.

### 5.2 Como trabalha

**Quem trabalha.** Cada corpo é um trabalho, da forward à backward, por qualquer operário. Dois que precisam da mesma
especialização chegam ao mesmo número, e só um a faz. O programa guardado sai com os mesmos bytes com 1, 2, 3, 4 e 8
operários; o teste aleatório confere 1 contra 3 em cada programa.

**A edição.** Relê o texto, acha o corpo que mudou, refaz a peça e responde de novo quem a chama. Em `reached`: ler
1,2 ms, achar 0,53, **refazer 0,014**, responder 0,04. **Aqui a v3 é mais rápida**: 0,7 ms no mesmo arquivo,
com o processo aberto. O protótipo relê e compara o arquivo inteiro.

**Os destinos** continuam os do estudo de ontem, e ficaram mais simples:

| | O que muda |
|---|---|
| rodar | as peças na memória |
| guardar | o mesmo, num arquivo que se mapeia |
| entregar | o mesmo com um cabeçalho ELF e as ajudas dentro; a forward pode embutir pela tape, e o closing vem antes da backward |
| C | a tape impressa: umas 80 linhas. O C que sai dela deu o mesmo resultado nos programas comparados, com uma ressalva: a chamada de cauda depende do compilador C. `tail` com `gcc -O1` estoura a pilha |
| arm64 | outra backward, com a mesma tape e a mesma tabela de operações |

### 5.3 As leis

| | Lei | Como se cobra |
|---|---|---|
| 1 | Cada pergunta se faz uma vez, na passada que já sabe a resposta | contar perguntas por função |
| 2 | A demanda escolhe os corpos; o texto escolhe a ordem | os mesmos bytes com qualquer número de operários |
| 3 | Lugar só existe no finish | nenhuma linha da tape tem endereço de código |
| 4 | Nenhum limite fixo recusa um programa certo; quando algo não cabe, vai para a memória | programas gerados grandes. **O protótipo ainda não cumpre** (§9) |
| 5 | O programa entregue não escreve código. Em desenvolvimento, só com a opção pedida | a página do entregue é só de leitura e execução |
| 6 | O que melhora nunca é necessário: a primeira versão é completa e certa | desligar cada melhora: a mesma saída |
| 7 | Nada aparece sozinho: arquivo, limpeza e coleta têm uma opção ou uma linha escrita | comparar a pasta e a memória |

O teste aleatório cobra hoje uma parte da lei 6: cada programa roda sem a cópia de funções, sem prender valores e sem
tirar contas do laço. A dobra, a repetição e a prova de índice não têm como desligar.

### 5.4 A memória

**No compilador**, cada operário tem a sua, usada de novo a cada função, e devolvida numa linha no fim. Não há coleta nem
limpeza que comece sozinha.

**No programa**, vale o estudo de ontem ([ESTUDO.md](../experiments/arch/ESTUDO.md) §6), que o shuttle não muda: a linha
escrita solta a região, e a página dela fica proibida. Usar depois de soltar vira parada, e não leitura de dado alheio.
Três limites:

- custa cerca de 1 µs a mais por região solta, medido até 256 KB;
- endereço acaba. Por isso o programa escreve depois de quanta memória um lugar solto volta a servir. Até lá a parada é
  certa; daí em diante, não;
- a mensagem diz a região e a função. Para dizer a **linha**, a tabela que a backward já escreve para divisão e índice teria
  de ganhar uma entrada por acesso à memória. Não fiz nem medi.

A **região coletada** seria uma região declarada como tal, em que o coletador só anda quando o programa escreve a linha
`collect()`. Nada começa sozinho: quando ela enche, a alocação falha, e o programa decide. O preço é uma marca a cada
escrita nela. O desenho está em [ESTUDO.md](../experiments/arch/ESTUDO.md) §6.2.

## 6. A linguagem inteira

O protótipo prova o núcleo. Para o resto, li o que cada parte difícil do Modal precisa saber e quando, com a v3 como
referência, e depois tentei derrubar cada resposta com programas pequenos. Foram 61 respostas, julgadas por agentes
lendo o código e rodando a v3, e não por um teste que se repita: 12 passaram inteiras, 36 em parte, e 13 caíram.
**A primeira versão do desenho, só com as duas passadas, não ficou de pé.** O que segue já é a corrigida, e o que o
protótipo não faz é desenho, não prova.

### 6.1 Cabe na forward ou na backward

| | Como |
|---|---|
| structs, uniões, arrays por valor | campos são valores na tape; só vai para a memória quem tem o endereço tomado |
| braços de um `if` sobre união | cada braço escreve no mesmo lugar, e a backward o vê primeiro |
| limites de índice em laço | o próprio `for i: a..n` prova; fora dele, a comparação que já passou |
| sobrecarga, cláusulas, padrões | os argumentos já têm tipo quando a chamada é escrita |
| leitura de memória repetida | cada linha da tape diz, numa tabela, que tipo de memória escreve; escrita de destino desconhecido esquece todas |
| somas com AVX2 | o trecho do laço é relido ao fechar, como em §3.2 |

### 6.2 Precisa de um dos três mecanismos a mais

**a) Faces sob demanda.** No Modal a face de uma função pode depender de um corpo: resultado não escrito, tamanho `[.]T`,
constante calculada, e até **quais parâmetros são de compilação**, o que a v2 descobre seguindo os corpos. Então as faces
não são uma fase: são perguntas que se respondem quando alguém as faz, com a volta em círculo detectada e a ordem sempre
a mesma. É o que a v3 já faz para resultados; no shuttle passa a ser assim para tudo.

**b) Marcas do que vem depois no texto.** Três coisas mudam o sentido de uma linha já escrita: o que um laço vai
escrever, de quem se vai tomar o endereço, e que nome vai ser chamado como função. Para saber, é preciso **ler as
palavras do corpo antes** de escrever a tape dele, o que o protótipo não faz: a primeira passagem dele pelo texto pula
os corpos, e na entrada de um laço ele esquece o que sabia da memória. O custo tem teto conhecido: ler todas as palavras
de `reached` leva 15,5 ms com um operário, contra 80 do total, e cada operário faz isso para os corpos dele. Se as
palavras lidas forem guardadas, a forward não as lê de novo. Há um caso que o texto não mostra: um método que devolve a
referência do próprio objeto. Esse vem da face do método. E o literal que só ganha tipo na primeira chamada é relido
ali.

**c) O closing.** Cerca de 6 mil linhas da v3 respondem coisas do programa inteiro: que erros uma função devolve, o que ela
escreve por referência, que vista ela guarda, se o garfo pode rodar os ramos. No shuttle, cada corpo deixa um **card**
com o que faz e o que pergunta, e o closing resolve os cards até estabilizar, sem reler corpo nenhum.

A posição do closing decide o que se pode fazer com a resposta:

| | Onde o closing fica | O que ganha | O que custa |
|---|---|---|---|
| rodar e editar | depois da backward | cada corpo sai na hora, e o código não depende do corpo dos outros | o que o código não sabe vira hole, ou a forma que serve a todos |
| entregar | **entre a forward e a backward** | a backward sabe o que cada função escreve e estraga | as tapes de todos ficam na memória: 16 bytes por linha |

### 6.3 O que o closing e as contas na compilação precisam levar

A tentativa de derrubar achou o que falta, e são trabalhos com tamanho conhecido:

- **Especialização:** o nome é a chave inteira (função, tipos, tamanhos, literal pela posição no texto), e não 64 bits.
  Uma especialização dentro de outra tem limite de profundidade, com mensagem.
- **Contas na compilação:** parar sem derrubar o compilador, memória conferida, chamada de cauda que não gaste pilha
  (§4.3), limite de profundidade que não a conte, e recusa pelo **caminho que rodou**, não por um aviso no card: a v3
  aceita uma função que só mexe no programa num ramo que a constante não toma.
- **Constante para outra máquina:** o código da conta é feito para a máquina que compila, com os tamanhos e o `target`
  da máquina de destino.
- **Parada que se recupera:** depois de um pânico recuperado, o programa vê a memória. Então toda linha que pode parar
  conta como leitura de tudo, e nenhuma escrita passa por cima dela.
- **Mensagens:** mais de uma por corpo, e a de uma especialização sempre no primeiro lugar do texto que a pede, não no
  primeiro operário que chegou.
- **Molde que ninguém chama** ainda precisa ser lido, para achar erro de escrita.

### 6.4 O que não cabe

| | O que se faz |
|---|---|
| embutir em vários níveis, dobrar chamada com argumento constante, variável que ninguém escreve | só na entrega: contradiz «a edição refaz uma função» |
| campo de struct que ninguém lê e some (a v2 faz, a v3 ainda não) | o lugar dos campos vira resposta do closing. Só na entrega, ou não se faz |
| provar índices que dependem de muitas voltas do laço | a parada escrita continua; é o que a v3 faz |
| código máximo, com vetorização geral e reordenação de instruções | **não é substituto do LLVM para isso.** O destino C continua existindo |

## 7. As outras estruturas

Procurei na literatura e em compiladores que rodam o que substitui frente, meio e fundo. Sete famílias:

| | A ideia | Quem | Por que não é a base | O que ficou dela |
|---|---|---|---|---|
| **perguntas e fatos** | tudo é uma resposta guardada | rustc, Salsa, a v3 | guardar cada expressão não se paga: uma função inteira se refaz em 1 a 6 µs | a unidade é a função, e as faces são sob demanda |
| **um grafo só** | valores soltos, regras até estabilizar | Click, Graal, Cranelift | [a V8 deixou o dela e cortou o tempo de compilar pela metade](https://v8.dev/blog/leaving-the-sea-of-nodes); guardar várias versões de um valor rende [cerca de 0,1%](https://cfallin.org/blog/2026/04/09/aegraph/) | aplicar as regras **ao criar** o valor: Click acha ali mais de 95% das constantes e repetições |
| **avaliação parcial** | escreve-se o interpretador, e o compilador sai dele | Truffle, Deegen, [Mazeppa](https://github.com/mazeppa-dev/mazeppa) | imprevisível: um detalhe do texto muda muito o resultado | copiar uma função é relê-la pelo mesmo gate |
| **guiada pela execução** | roda frio, melhora o que esquenta | Julia, LuaJIT, HotSpot | pede compilador dentro do programa (decisão 13) | o caminho lento e o remendo, só em desenvolvimento |
| **imagem viva** | o programa é um arquivo que se mapeia | SBCL, Emacs, Forth | sozinha não compila | o programa guardado |
| **dados em paralelo** | cada passe é uma conta sobre vetores | Co-dfns, BQN, Pareas | feita para GPU; as medidas que achei em CPU são ruins | a tape como vetor; nada além |
| **muitos passes pequenos** | cinquenta passes de uma linha | [Nanopass](https://www.cs.tufts.edu/~nr/cs257/archive/icfp13.pdf) | é o contrário do nosso ditado em tempo, embora não em clareza | cada regra numa linha de tabela |

**A comparação, feita por outros.** Dei sete candidatos a três agentes: o shuttle; perguntas até a expressão; um grafo só;
avaliação parcial; guiada pela execução, com imagem; dados em paralelo; e manter o corte da v3 com os passes que faltam.
Cada um julgou de um ângulo, com o aviso de que o texto era meu e de que desconfiassem dele. É opinião, não medida. As
notas vão de 0 a 10, e em cada par a primeira é do shuttle e a segunda, da v3 com mais passes:

| | A linguagem inteira | O custo para uma pessoa | A velocidade |
|---|---|---|---|
| escolheu | **a v3 com mais passes** | shuttle, por etapas | shuttle |
| muito com pouco | 8 e 5 | 8 e 4 | 8 e 4 |
| exclusivo | 6 e 2 | 6 e 1 | 5 e 1 |
| robusto | 4 e 8 | 5 e 8 | 5 e 8 |
| guarda o que há hoje | 4 e 10 | 6 e 10 | 6 e 10 |
| risco (10 é o maior) | 8 e 2 | 7 e 2 | 6 e 2 |

Os outros cinco não passaram de 6 em «muito com pouco». O segundo disse que, se você não pedisse outra estrutura, ficaria
com a v3. **Os três concordam em duas coisas**, e as duas mandam no caminho de §11: a backward é o que se leva primeiro para a
v3, porque está medida e não mexe na checagem; e a forward está por provar, porque a linguagem difícil não está no protótipo.

Eles, e a tentativa de derrubar de §6, também acharam erros no protótipo. Corrigi três: edição e cópia não funcionavam
juntas; um laço com mais de 64 valores de fora era recusado; e uma leitura saía de um laço que escrevia no mesmo array.
Os limites que ficaram estão em §9.

**Quem faz partes do shuttle.** Não achei quem junte tudo, o que não prova que não exista:

| | O que tem igual | O que tem diferente |
|---|---|---|
| [LuaJIT](https://raw.githubusercontent.com/LuaJIT/LuaJIT/v2.1/src/lj_asm.c) | um vetor de linhas, dobra ao escrever, código de trás para a frente | só um caminho do programa por vez, depois de rodar; e passes no meio |
| [Zig, arm64](https://raw.githubusercontent.com/ziglang/zig/0.15.1/src/codegen/aarch64/Select.zig) | gera de trás para a frente | duas formas antes (ZIR e AIR) |
| [TPDE](https://arxiv.org/pdf/2505.22610) | duas passadas (uma analisa, outra gera), valores de laço presos | começa de uma forma pronta, em SSA, e gera para a frente |
| [Umbra, Flying Start](https://db.in.tum.de/~kersten/Tidy%20Tuples%20and%20Flying%20Start%20Fast%20Compilation%20and%20Fast%20Execution%20of%20Relational%20Queries%20in%20Umbra.pdf) | uma forward que gera, uma passada que emite | achar a vida dos valores somava 45% ao tempo de compilar dele; aqui não há essa etapa |
| [AxCut](https://pl.cs.uni-tuebingen.de/publications/schuster25compiling.pdf) | a ordem do que vive decide os registradores | parte de uma linguagem feita para isso |
| Oberon | uma passada do texto à máquina | sem otimizar: falta a backward |

O que é nosso: **uma forma só, do texto ao código, com cada otimização posta no sentido em que a resposta está; a linha
`KEEP`, que leva o futuro do laço para a backward; e o caminho lento como a mesma peça para rodar, editar e calcular na
compilação.**

## 8. O que fica da v2 e da v3

| Hoje | No shuttle |
|---|---|
| uma obra por função, em qualquer ordem, por qualquer operário (`src/tear`) | igual. O motor continua |
| a mesma saída do zero e da edição | o programa editado faz o mesmo que o compilado do zero (20.238 edições). Os **bytes** são os mesmos com 1 a 8 operários em `reached`, e com 1 e 3 em cada programa aleatório; na edição, falta comparar |
| faces: quem usa só conhece a face | igual, com uma exceção à espera do dono: anotar quem copiou o corpo (§4.3) |
| `mir.def`: uma linha por instrução | a mesma ideia, e a linha passa a servir também à dobra e à prova |
| as regras da checagem (posse, vistas, garfos, erros) | as mesmas **respostas**; muda onde se perguntam. É a parte maior do trabalho |
| C e interpretador | leem a tape |
| os testes e a comparação com a v2 | são o juiz de cada passo |

## 9. As medidas

Tempo de processador, processo inteiro, o menor de 5 rodadas intercaladas. O `gcc` compila a **tape impressa em
C**, então a comparação é só do que cada um faz com ela.

**O programa rodando**, ms:

|  | v3 | shuttle | sem copiar funções | corpo por cima da chamada | sem prender valores | sem tirar do laço | `gcc -O1` | `gcc -O2` |
|---|---|---|---|---|---|---|---|---|
| `fib`: recursão | 220 | **174** | 174 | 174 | 174 | 174 | 204 | 62 |
| `nest`: funções curtas em laço | 164 | **52** | 79 | 79 | 216 | 52 | 54 | 55 |
| `calls`: chamadas em laço | 564 | **182** | 208 | 208 | 766 | 182 | 233 | 233 |
| `tiny`: funções de uma conta | 2383 | **210** | 932 | 250 | 940 | 210 | 208 | 208 |
| `coll`: Collatz | **84** | 95 | 95 | 95 | 94 | 95 | 181 | 30 |
| `array`: somar um array | 16,5 | **9,1** | 8,9 | 8,9 | 45 | 9,0 | 10,9 | 10,5 |
| `tail`: chamada de cauda | 78 | **52** | 53 | 52 | 52 | 52 | a pilha estoura | 0,49 |
| `lift`: conta que não muda no laço | 193 | **50** | 50 | 50 | 236 | 1008 | 41 | 32 |

**Compilar e rodar**, ms de processador, 1 operário:

|  | v3, checar | v3, rodar | shuttle, checar | shuttle, rodar | sob demanda | guardado |
|---|---|---|---|---|---|---|
| `hello` | 0,46 | 0,44 | 0,47 | 0,46 | 0,45 | 0,34 |
| `reached` | 156 | 393 | 64 | 79 | 115 | 1,1 |
| `k32` | 140 | 330 | 49 | 63 | 109 | 0,74 |

O mesmo, ms no relógio:

|  | v3, 4 operários | v3, 1 | shuttle, 4 | shuttle, 1 | sob demanda | guardado |
|---|---|---|---|---|---|---|
| `hello` | 0,95 | 0,78 | 0,84 | 0,76 | 0,77 | 0,63 |
| `reached` | 154 | 401 | 38 | 80 | 117 | 1,5 |
| `k32` | 121 | 333 | 24 | 64 | 111 | 1,3 |

**Como ler.** O protótipo **checa muito menos** que a v3: não vê efeitos, garfos, vistas, posse, uniões nem structs. A
diferença de 5 vezes em `reached` não é o que se ganharia trocando a v3 por ele. O que ela mostra é o custo do
núcleo: ler, ligar nomes, dar tipo a contas e gerar código sai por 1,4 µs por função, onde a v3 gasta 0,9 lendo, 1,6
checando, 3,4 rebaixando e 0,6 no código. A parte que o shuttle tira é principalmente a terceira.

**Onde perde.**

- **Em `coll`, para a v3 de hoje:** 95 ms contra 84. A função chama a si mesma no fim, o que é um laço. A v3 a transforma em
  laço; a forward do protótipo, ainda não. Então a backward tira e põe os registradores salvos na pilha a cada volta.
- Em `coll`, o `gcc -O2` é 3 vezes mais rápido, porque troca desvios por movimentos condicionais. Em `fib`, a mesma
  distância: ele abre a recursão em vários níveis. Em `tail`, ele descobre a fórmula do laço.
- Numa edição, para a v3 com o processo aberto: 1,9 ms contra 0,7.
- Em programas mínimos, empata: `hello` leva meio milissegundo nos dois.

**O que ele ainda recusa sem razão.** Mais de 6 parâmetros, mais de 15 laços um dentro do outro, mais de 1.023 nomes
numa função, mais de 4.096 variáveis do módulo, mais de 256 paradas ou 512 textos impressos numa função, um texto de
mais de 400 letras. São tabelas de tamanho fixo do protótipo, contra a lei 4, e a v3 aceita todos. E dois limites deixam
otimização na mesa: a conta repetida só é procurada nas 12 linhas anteriores, e só se copia função que não chama
ninguém.

**A prova de que está certo:**

- o codificador: 469.056 contas, em todo tipo e forma de operando, contra a linha que define cada operação. Nenhuma
  errada;
- mais de 30 mil programas aleatórios comparados com a v3 e, em parte, com o C, em doze modos, e mais de 90 mil edições
  comparadas com compilar do zero. Os erros achados no caminho foram corrigidos, o último hoje; na versão final,
  3.394 programas e 20.238 edições sem nenhuma diferença. **Em 28/12 apareceu mais um**, que esses programas não tinham
  mostrado: uma divisão antes da entrada estragava o terceiro parâmetro. Corrigido; depois dele, 2.263 programas e 13.520
  edições iguais ([vaivem.md](vaivem.md) §3.7). O que não se comparou: 6 em que a própria v3 passou
  do tempo;
- o programa guardado, idêntico com 1 e com 3 operários em cada um deles.

## 10. O que pode dar errado

| Risco | O que sei | Como se descobre cedo |
|---|---|---|
| **a forward virar um monstro** | é onde a checagem inteira vai morar. A do Zig, que tem forma parecida, tinha 38.658 linhas num arquivo só, [na versão 0.13](https://raw.githubusercontent.com/ziglang/zig/0.13.0/src/Sema.zig) | tamanho por construção da linguagem portada, medido a cada passo |
| **não dar sem árvore** | a linguagem [Mass](https://mass.handmade.network/blog/p/7712-compilation_without_ast) tentou e voltou atrás: a sobrecarga pedia o tipo antes de escrever o código. Aqui a tape não é o código, e pode ser relida; o protótipo relê condições e moldes | portar primeiro o literal que ganha tipo na primeira chamada, que é o pior caso achado |
| **o closing crescer** | a v3 tem 6 mil linhas para isso | um só mecanismo de card, com uma linha por fato |
| **copiar os furos da v3** | a tentativa de derrubar achou programas errados que v2 e v3 aceitam (§13) | os testes viram casos antes de portar |
| **a medida mudar com a linguagem inteira** | provável. A meta é ficar abaixo da metade da v3 | critério de parada em §11 |
| **um processador só** | tudo foi medido num Ryzen, em Linux | arm64 e Intel antes de decidir a entrega |

## 11. O caminho

Não proponho reescrever. O caminho entra na v3 **por trás**, onde a peça nova é menor e tem o melhor teste, e cada passo
vale mesmo que o seguinte não venha.

| | Passo | O que ganha sozinho | Fecha quando | Para se |
|---|---|---|---|---|
| **V0**, feito em 28/12 | corrigir a cópia de um parâmetro que muda depois (§13) | um programa certo | v3 = v2 nesse caso | |
| **V1**, feito em 28/12 | **a backward**, lendo a MIR de hoje no lugar de `regs.c` e `x64.c`. A MIR não tem laços, só desvios; uma passada para a frente os acha e escreve os `KEEP`, no lugar da que `regs.c` já faz | valores que atravessam chamadas em registrador, laços presos; divisão por zero, pilha cheia e a linha do erro pelo endereço. A chamada de cauda e a recursão que vira laço, que `x64.c` já faz, têm de continuar | `calls` até 270 ms (hoje 564); `coll` não pior que hoje (84); nenhum programa de teste diferente; gerar no máximo 10% mais lento | precisar de uma terceira passada |
| **V2**, feito em 28/12 | **o gate**: dobra, repetição, prova de índice e cópia de função curta ao escrever cada linha da MIR; e a saída do laço | as otimizações do passo 2 da fila de [v3.md](v3.md) §11, sem passes | `tiny` (hoje 2383 ms) até 400. Rebaixar não fica mais lento | |
| **V3**, feito em 30/12 | **o finish**: distâncias relativas, ordem do texto, programa guardado, e daí o executável | rodar de novo sem compilar; entrega | `reached` guardado em até 2 ms; mesmos bytes com 1 a 8 operários | |
| **V4** | **o card e o closing**, reunindo efeitos, posse, vistas e garfos num mecanismo | menos código, e fecha os furos de §13 | os mesmos erros nos testes, mais os novos | o total de linhas não cair |
| **V5** | **a forward**: a checagem escreve a tape, e a árvore checada e o rebaixamento somem. Uma construção por vez, com o caminho antigo ao lado | o tempo do rebaixamento | `reached` com 1 operário até 190 ms, a metade de hoje; os 133 programas de `examples/run` com a mesma saída e as mesmas mensagens | depois de structs, uniões, fatias e literais, o tempo passar de 60% do de hoje, ou a forward passar de 15 mil linhas |
| **V6** | arm64: outra backward | a segunda máquina | os testes do x86-64, iguais | |

**V0 a V4 cabem nas regras de hoje.** V2 dependia de copiar funções pela tape, que o dono aceitou em 25/12.
V5 é a **travessia**, que é checar, rebaixar e gerar cada função num fôlego só; você respondeu em 24/12 que ela ainda não
entra. Por isso ela é o quinto passo e tem um critério para parar: se não valer, ficamos em V4, com tudo o que os outros
deram.

**O que do plano não está nessa fila**, e quando entraria:

| Do plano | Quando | Fecha quando |
|---|---|---|
| fase 3: peças de C, C++, Rust e Zig | depois de V3, que leva para a v3 o hole e as distâncias | as quatro de [experiments/arch](../experiments/arch/README.md) rodam pelo `--run` e no executável, sem ligador |
| fase 3: arm64; Windows e macOS | arm64 é V6; os outros, sem data | |
| fase 6: endereço solto fica morto | a qualquer momento, depois da pergunta 8. Não depende da fila | [stale.modal](../experiments/arch/stale.modal), que hoje imprime 702 no lugar de 2, para com mensagem |
| fase 2: ler 16 bytes por vez | quando ler pesar. Hoje renderia 3% do tempo de ler | |
| fase 5: gerar só o que roda | não proponho: §4.3 | |
| item 2: trocar versões por amostras | não proponho ainda: falta uma versão melhor para pôr no lugar | |
| fases 4 e 6: `@reg`, `region_id`, região coletada | esperam uma regra sua | |

## 12. À espera do dono

| | Pergunta | O que proponho |
|---|---|---|
| 1 | **O shuttle vira o caminho da v3?** | sim, começando por V0, V1 e V2 (feitos em 28/12/2026) |
| 2 | **V5, a forward**, reabre a travessia (checar, rebaixar e gerar num fôlego só), adiada em 24/12 | decidir só depois de V4, com os números |
| 3 | **Copiar funções curtas em desenvolvimento.** **Respondida em 25/12: (c), pela tape.** Eram três saídas: (a) só na entrega, como está proposto em [v3.md](v3.md) §16.3; (b) por cima da chamada, que respeita «só a face»; (c) pela tape, anotando quem copiou, que muda a decisão 13: quem chama passa a ler o corpo | (c). Em `tiny`: (a) 932 ms, (b) 250, (c) 210. O preço de (c) é o pior caso de edição, de 9 a 11 ms |
| 4 | **Função feita só quando chamada** (fase 5) | não: poupa menos de 20% e pode custar metade a mais (§4.3) |
| 5 | **Programa guardado:** só a pedido (`--keep`) | sim |
| 6 | **Campo que ninguém lê some**, como na v2 | só na entrega |
| 7 | **`@reg`**, a anotação com que o programa escolhe o registrador de um valor. Contradiz «sem anotação nova» (17/12) | não. No lugar, uma opção que mostre em que registrador cada valor ficou, ainda por fazer |
| 8 | **Endereço solto fica morto** depois do `free` | sim: cerca de 1 µs por região solta, sem instrução no código. A parada é certa até o lugar voltar a servir; você escolhe depois de quanta memória (§5.4) |
| 9 | **Região coletada**, em que o coletador só anda na linha `collect()` (§5.4) | não agora |
| 10 | **O que é ZISS?** **Respondida em 25/12:** o nome do desenho num estudo do dono feito fora daqui | |

## 13. Defeitos achados no caminho

São de hoje, em `53c9f4f`. Nenhum foi corrigido. Cada um tem um programa pequeno em
[experiments/shuttle/defects](../experiments/shuttle/defects), e os rodei de novo antes de escrever aqui.

| | Quem erra | O que acontece |
|---|---|---|
| `copy.modal` | **v3** | `old: u64 = x`, com `x` um parâmetro que muda depois: `old` muda junto. Com `f(8)` e `x = x + 1`, a v2 imprime `8 9` e a v3, `9 9`. **É conta errada sem aviso**, no código de máquina e no interpretador. Acontece também com `i64 v = p`, em que a própria `v` pode mudar. Com cópia de outra variável local não acontece |
| `view_in_loop.modal` | v2 e v3 | uma vista de memória local escapa em duas voltas de um laço, e lê a memória de outra função |
| `view_in_literal.modal` | v2 e v3 | o mesmo, por uma função literal que capturou a vista antes de ela mudar |
| `moved_in_literal.modal` | v2 e v3 | um literal continua lendo um `vec` já entregue e solto |
| `fork_write.modal` | v2 e v3 | um ramo do garfo escreve numa variável do módulo por uma referência devolvida, e o outro ramo a lê |
| `union_side.modal` | v2 e v3 | dentro do braço de um lado da união, uma chamada troca o lado, e o braço lê o que não existe mais |
| `paren.modal` | v2 e v3 | `if a >= (a - 1) {` é recusado: o parêntese é lido como o começo de uma função literal |

## 14. Onde está cada estudo

| Assunto | Documento |
|---|---|
| estado, decisões, fila | [v3.md](v3.md) |
| a nova arquitetura: o gate, as cinco ideias de 28/12, o caminho atualizado | [nova-arquitetura.md](nova-arquitetura.md) |
| como o shuttle funciona por dentro, linha por linha, e a comparação medida com JIT, com AOT e com o corte comum | [vaivem.md](vaivem.md) |
| onde ainda há fatores grandes, e se a arquitetura muda o mercado | [vaivem-100x.md](vaivem-100x.md) |
| o protótipo, os comandos e as medidas | [experiments/shuttle](../experiments/shuttle/README.md) |
| o estudo de 24/12, que este substitui. Seguem valendo os detalhes de lá sobre quando um programa guardado ainda serve (§4.2), melhora de outro processo (§4.4), peça estrangeira (§5.3) e regiões (§6) | [ESTUDO.md](../experiments/arch/ESTUDO.md), e as medidas em [experiments/arch](../experiments/arch/README.md) |
| o motor | [tear.md](tear.md), [tear-study.md](tear-study.md) |
| fatos, obras, processo aberto | [tear-arquitetura.md](tear-arquitetura.md) |
| posse, empréstimo, linearidade | [study.md](study.md) §2.6 |
| o desenho da urdidura, da trama e do arremate | [Urdidura, trama e arremate](https://claude.ai/artifact/T8W1vLVogZ5Gj71Adu7rmn) |
