# Projeto CDOD

> Este documento é a motivação/design original da linguagem. Para a
> referência prática de sintaxe (o que o compilador realmente faz hoje,
> com exemplos), ver [`MANUAL.md`](MANUAL.md).

## Objetivo

CDOD é um transpilador de uma linguagem Data Oriented Design (DoD) estilo C (ver grammar.ebnf) para a linguagem C. A linguagem em si é a linguagem C (C23) mas com extensões que permitam a construção de programas para IA e Científicos de maneira mais fácil e simples.

## Resumo Arquitetural do CDOD

### Filosofia Central (Island Parser)

O CDOD atua como um "Parser de Ilhas", processando apenas palavras-chave e sintaxes do CDOD. O código normal em C passa direto para o C23 gerado, e o CDOD injeta somente o código necessário. Para manter o mapeamento do código fonte, injeta também as diretivas `#line` para que o GCC/Clang reporte os erros de compilação ou falhas de memória (GDB) apontando diretamente para o arquivo .cdod original.

### Tipos primitivos

Os tipos tem tamanhos específicos. Claro, como C, vai admitir int, long, float ou double, mas o uso de tipos de tamanho específicos vai permitir uma otimização maior.

| Tipo CDOD | Tipo C |
| :---: | :---: |
| `i8` | `int8_t` |
| `i16` | `int16_t` |
| `i32` | `int32_t` |
| `i64` | `int64_t` |
| `i128` | `_BitInt(128)` |

Com os respectivos `unsigned`: `ui8`, `ui16`, `ui32`, `ui64`, `ui128`.

E os tipos de ponto flutuante:

| --- | --- |
| Tipo CDOD | Tipo C |
| `f16` | `_Float16` |
| `f32` | `_Float32` |
| `f64` | `_Float64` |
| `f128` | `_Float128` |

### Lambdas

Lambdas permitidos onde uma expressão é permitida. Formato:

```C
(param_list){ function body; return value; }
```

### Sobrecarga de funções

Há sobrecarga por número (aridade) e por tipo (_Generic).

O transpilador usa `naming mangling` amigável para gerar o nome da função conforme a aridade ou tipo.

### Gerenciamento de Memória (Data-Oriented)

- Arenas Nativas: Sem GC e sem malloc soltos. Toda alocação usa `alloc(&arena, Tipo, tamanho...)` — não existem `alloc_soa`/`alloc_matrix`/`alloc_map` como funções separadas: o `Tipo` já carrega os modificadores (`soa`, `buffer(N)`, `slice(N)`, `map K, V`), então o transpilador sabe qual metadado inicializar só olhando o tipo declarado do lado esquerdo. `tamanho...` tem um argumento por dimensão do tipo (ex: `buffer(2) f32 m = alloc(&a, f32, 10, 10);` para uma matriz 10x10).

```C
arena a;
arena *pa;
init_arena(&a);
init_arena(pa);
//...
reset_arena(pa);
reset_arena(&a); //essa operação pode ser custosa, pois todos os dados devem ser zerados, incluindo (e principalmente) os ponteiros, o que evita reuso, double free etc.
```

- `defer`: Controla a vida útil dos recursos, aplicado ao escopo.
  - `defer(&arena);` atua como um atalho nativo para limpeza de memória.
  - `defer(snapshot) { ... }` pode ser função nomeada também e não somente lambda. o código é injetado no momento do retorno da função de forma que o valor dos ponteiros o será naquele momento.

- DOD Transparente: A palavra reservada `soa` inverte array de estruturas automaticamente para Struct of Arrays, sem que o programador  lide com coleções contíguas e sem esforço mental.

### Coleções e Tipos

Em vez de esconder ponteiros, o CDoD expõe metadados de forma padronizada. Os campos internos (`.len, .ptr, .stride`) são tratados como Read-Only pelo transpilador para evitar corrupção, exigindo intrínsecas para mutação.

`soa`, `buffer(N)`, `slice(N)` e `[N]` são **modificadores de tipo**: não criam um tipo novo, dizem ao transpilador como tratar a memória do tipo base que vem logo depois. São compostos, com ordem fixa:

- `buffer(N) T` / `slice(N) T`: `buffer` é dono da memória (`ptr`, `len`, `cap`); `slice` é uma visão (`ptr`, `len`, e `dimensionais`/`strides` se for matriz), obtida por fatiamento (`[inicio:fim]`) em O(1), sem alocar. `(N)` é opcional e indica o **número de dimensões** do container — ex: `buffer(2) f32` é uma matriz, mas os dados continuam armazenados sequencialmente; `(2)` só liga metadados extras (`width`, `height`, `stride`). Não confundir esse `(N)` — dimensões — com o `[N]` do array de tamanho fixo abaixo.

- `soa T`: inverte Array of Structs → Struct of Arrays. O transpilador gera os arrays paralelos, mas o programador continua acessando por iteração normal. Combina de duas formas: sozinho, antes de um tipo com tamanho fixo em compile-time (`soa Particle historico[100];` — mesma ordem de um declarator C, `soa` como prefixo), ou depois de `buffer`/`slice` (`buffer soa Particle particles = alloc(&a, Particle, n);`). Em qualquer combinação, o `foreach` sobre a coleção usa só o tipo do elemento (`foreach (Particle *p : particles)`) — o `soa` não se repete no binding, já foi capturado na declaração da coleção.

- `T[N]`: array de tamanho fixo, sem arena (compile-time). Aqui `[N]` é a **quantidade de elementos**, não dimensões.

- Strings: Não têm tipo mágico complexo. `string` é apenas um alias nativo para `slice char` — o primeiro exemplo desse padrão de alias sobre os modificadores; outros no mesmo espírito (ex: `StringBuffer` para `buffer char`) podem seguir a mesma receita quando fizerem falta. Para construir ou concatenar, usa-se explicitamente a `&arena`.

- Tuplas: `(f32, f32)` são retornadas diretamente nos registradores da CPU, diminuindo ou abolindo o uso de ponteiros out.

- Mapas (Flat Maps): Dicionários `map K, V` são projetados para cache L1, sem listas ligadas. Sem `<>` (não é generics estilo C++) — `map` é só mais um modificador de tipo, igual `buffer`/`slice`/`soa`; `K` e `V` são `CDoDType` soltos, separados por vírgula (a vírgula é só ajuda de leitura — cada `CDoDType` já se autodelimita, então `map string, optional f32 scores;` não é ambíguo).

### Controle de Fluxo e Concorrência

- Laços: `foreach` (que sabe desempacotar tuplas) e `apply` iteram nativamente sobre os dados.

- Paralelismo Invisível: O prefixo `parallel` converte iterações em `#pragma omp parallel for` do OpenMP, suportando reduções e desvios de forma lock-free.

### Tratamento de Erros e Variantes

- Tagged Unions Integradas: `error` e `optional` modificam os tipos de retorno sem o peso de exceções (try/catch).

- Desempacotamento Ternário `(? :)`: O compilador intercepta o `?` para decidir se extrai o valor de sucesso ou se injeta a lógica de erro. Se acionado dentro de um laço `parallel`, o CDOD usa variáveis atômicas (stdatomic.h) para propagar o erro sem quebrar a região do OpenMP.

### Módulos e C-FFI

- A declaração `import` achata as chamadas usando um Name Mangling amigável (sem `.h` manuais).

```C
import matlab as mat

mat.filter(matrix, coef);   //não é OO: transpiler gera a chamada correta de filter matlab_filter(...);
```

- A diretiva `import_c` inclui bibliotecas nativas, e o bloco `extern { }` ensina ao transpilador as assinaturas originais para que ele evite modificar os nomes de funções legadas (ex: OpenGL/Raylib).
