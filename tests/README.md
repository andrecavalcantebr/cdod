# Suite de testes CDOD

> Ver também [`docs/MANUAL.md`](../docs/MANUAL.md) — cada seção da
> referência da linguagem aponta pros casos aqui que a exercitam.

Cada arquivo em (cases/) exercita um subconjunto da gramática
(docs/grammar.ebnf), em ordem crescente de complexidade. Uso pensado
enquanto o compilador está sendo construído:

```bash
cdod -o out.txt -T tests/cases/01_hello_c.cdod   # só tokens
cdod -o out.txt -A tests/cases/04_variant.cdod    # só AST
cdod -o out.c   -S tests/cases/10_full_program.cdod  # só C gerado
cdod tests/cases/12_xor_neural_net.cdod -o /tmp/xornn && /tmp/xornn  # build completo, roda de verdade
```

Comece pelo `-T` em `01_hello_c.cdod` (deve produzir só tokens de C cru,
nenhuma keyword CDOD) e vá subindo a lista — cada arquivo novo deveria
falhar exatamente numa regra nova até você implementar o `parse_X()`
correspondente.

## Matriz de cobertura (regra da EBNF → arquivo de teste)

| Regra | Arquivo(s) |
| --- | --- |
| `Program` / `TopLevelItem` | todos |
| `ImportDecl` | 02 |
| `ImportCDecl` | 02, 10 |
| `ExternBlock` / `ExternItem` | 02 |
| `CDoDType` / `TypeModifier` (error, optional — combinações e ordens) | 03, 08, 10 |
| `TypeModifier` / `ElementType` / `DimSpec` (buffer, slice, map, tupla) | 03, 06, 07, 10 |
| `TypeModifier` com `soa` (buffer soa, slice soa, em qualquer ordem) | 10, 11 |
| `SoaArrayDecl` / `FixedArraySpec` (`soa T nome[N];`, fora de CDoDType, sem arena) | 11 |
| `TupleType` | 03 |
| `VariantDecl` / `VariantCase` / `FieldList` | 04, 10 |
| `ParallelMod` / `Operator` | 06, 10 |
| `ForeachStmt` / `ForeachBinding` (classico e tupla) | 06, 10 |
| `TupleDestructure` / `TupleBinding` | 03 |
| `VarDecl` (declaração solta, com/sem inicializador) | 03, 06, 07, 10, 11 |
| `ApplyStmt` (reusa `LambdaExpr`, 1 e 2 parâmetros) | 06 |
| `DeferStmt` / `DeferBody` (atalho, statement, bloco+snapshot) | 05 |
| `SpawnStmt` | 05 |
| `AllocExpr` (`alloc` único — o tipo já carrega soa/buffer/slice/map) | 05, 06, 07, 10, 11 |
| `SliceOrIndexExpr` (2D e range `:`) | 07 |
| `TaggedTernaryExpr` (com e sem ramo `:`) | 08 |
| Lambda como expressão | 09 |
| Sobrecarga de função (aridade/tipo) | 09 |
| `C_TopLevel` / `C_Statement` / `C_Expression` puros | 01 |

## Sobre 10_full_program.cdod

É o teste de regressão "ponta a ponta": junta `import_c`, `soa`,
`variant`, `arena`/`defer`, `parallel foreach` com `reduce` e o
desempacotamento `?:` no mesmo arquivo. Se ele parsear e gerar C válido,
o pipeline está circular e coerente. Detalhes semânticos (como o layout
exato de `StepResult` em C, ou a checagem de tipos do `reduce`) ficam
para quando a etapa de análise semântica existir — por ora o objetivo é
só sintático.

## Sobre 11_soa.cdod

Isola `soa` do resto do teste 10, nas duas formas da EBNF: como
`TypeModifier` dentro de `CDoDType` (`buffer soa Particle`, dono, alocado via `alloc(&a,
Particle, 100)`, e `slice soa Particle`, visão obtida por fatiamento
`[0:50]` da buffer) e via `SoaArrayDecl`, fora de `CDoDType`, sobre array
de tamanho fixo (`soa Particle historico[100];` — mesma ordem de um
declarator C, `soa` só como prefixo, compile-time, sem arena). Note que
`soa` não se repete no binding do `foreach` (`Particle *p`, sem `soa`)
em nenhuma das formas: a inversão AoS→SoA é propriedade da coleção/array
declarado, não do elemento iterado.

No fim, mostra que `TypeModifier` é mesmo um conjunto sem ordem fixa:
`soa buffer Particle` (ordem invertida de `buffer soa Particle`, mesmo
tipo) e combinações com `error`/`optional` em qualquer posição
(`error buffer soa Particle`, `optional soa buffer Particle`) — todos
esses são `VarDecl` sem inicializador, já que o objetivo aqui é só
validar que o parser aceita a combinação/ordem, não rodar o programa.

## Sobre 00_hello.cdod

Também fora da matriz de cobertura — é o exemplo copiado pra
`dist/src/main.cdod` pelo alvo `make dist` (ver `README.md` na raiz),
pensado pra quem acabou de instalar o `cdod` ter algo mínimo pra compilar
e rodar na hora, tocando tanto C puro passando direto (`import_c`/
`printf`) quanto um tipo CDOD sendo transpilado de verdade (`i32`).

## Sobre 12_xor_neural_net.cdod

Não faz parte da matriz de cobertura acima (não exercita nenhuma regra
nova da EBNF) — é uma demo de integração "real": uma RNA (MLP 2-2-1,
sigmoid) resolvendo XOR, treinada com gradiente descendente manual,
misturando C puro de verdade (laço de épocas, função `sigmoid` auxiliar,
relatório via `printf`) com CDOD (`arena`/`defer`, `buffer`/matriz 2D
`w1[i, j]` como lvalue, `variant TrainResult` com construtor chamado de
fato, `error`/ternário pra desempacotar o resultado do treino, `parallel
foreach` com `reduce` pra somar o erro por época, `apply` pra arredondar
as predições finais). Primeiro arquivo desta pasta efetivamente
**compilado por um backend C (`cc`) e rodado** — `cdod
tests/cases/12_xor_neural_net.cdod -o /tmp/xornn && /tmp/xornn` treina de
verdade e imprime as 4 predições XOR corretas no final.

## Observação

Os 11 primeiros arquivos servem pra validar lexer/parser/codegen
isoladamente (`-T`/`-A`/`-S`), sem exigir que o C gerado rode (embora a
maioria já tenha sido compilada e executada manualmente durante o
desenvolvimento do codegen — ver `docs/codegen_design.md`). `driver.c`
já existe e sabe compilar/linkar de fato (`-c`/build completo, sem flag
de estágio) — `12_xor_neural_net.cdod` é o primeiro caso pensado
especificamente pra esse caminho.
