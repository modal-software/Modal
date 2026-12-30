# Protocolo

## 1. O item que você envia

```
ITEM <id>: <título curto>
Pedido por: docs/<arquivo> §<seção>   Decisão do dono: <qual, ou «nenhuma precisa»>
Objetivo: <uma frase que se pode conferir>
Peça: faces | forward | backward | closing | holes | motor | edição | fora das peças
Base: branch <v3 ou outra>, commit <sha>. Confira com `git log -1` antes de tudo.
Arquivos: <só estes>
Fora do escopo: <inclusive os arquivos dos outros agentes desta rodada>
Reproduz: <programa e comando>
Linha de base: <testes e números, com o comando de cada um>
Passos:
  1. ...
Prova de cada passo: <comandos, com teto de memória, e ORACLE_DIR próprio>
Commit: <por passo, na branch do worktree | não commitar>
Parada: duas abordagens sem progresso, guardar o que vale e relatar.
```

## 2. O relatório que volta

```
RELATÓRIO <id>: <agente>
Estado: concluído | parcial | bloqueado
Branch e commits, ou lista de arquivos
O que mudou: <2 a 5 linhas>
Provas: <comando → resultado, e o que ficou de fora>
Medidas: <antes → depois, N, comando, máquina>
Dúvidas e riscos
Achados para outros agentes: <agente>: <achado, com programa>
Decisões tomadas sem o dono
Para a memória: <o que custou caro descobrir, uma linha cada>
```

## 3. O achado do analista

```
ACHADO <n>: a resposta está em <forward | backward | laço | closing | fora>: dono <agente>
Fato provado, com programa, comando e saída
Quantas vezes aparece: <em que conjunto de programas>
Teto do ganho: <escrito à mão em C ou Modal, medido>
Quando o fato não vale
Confiança: alta | média | baixa, e por quê
```

Agentes não conversam direto. Achado vira item só se quem comanda decidir.
