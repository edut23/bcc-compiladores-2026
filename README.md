# MyPas

Compilador Pascal da disciplina de **Compiladores**. Nesta etapa o foco é a análise léxica, o parser LL(1) da sintaxe (diagramas de Grogono), o **início da geração de código** x86 (AT&T) para expressões, atribuição e controle (`IF` / `WHILE` / `REPEAT`), e a **verificação de tipos** em expressões (`expr` / `smpexpr`) com atributos herdados e sintetizados.

O executável chama-se `mypas`. Os cabeçalhos ficam em `include/`.

---

## Compilar e executar

```bash
make              # gera ./mypas
make clean        # remove .o
make mostlyclean  # remove .o, executável e a.out
make test-iskeyword
```

### Uso

```bash
./mypas                        # erro: argv[1] obrigatório
./mypas entrada.pas            # objeto em a.out (se 0 erros)
./mypas entrada.pas saida.s    # objeto no 2º argumento
```

| Fluxo | Destino |
|-------|---------|
| código objeto (assembly) | `a.out` ou `argv[2]` — **apagado** se houver erros |
| diagnóstico / resumo | **stderr** apenas (sem stdin/stdout no fluxo principal) |

`match()` **não** chama `exit`: incrementa `syn_errors`, liga `has_error` e retorna. Erros semânticos incrementam `sem_errors`. No fim: se `syn_errors+sem_errors>0` → remove a saída e imprime o resumo; `main` retorna ≠ 0.

Ações semânticas no parser estão marcadas com `/* SEM: … */` (e `[[0]]`/`[[1]]` da aula) — úteis na apresentação.

---

## Arquitetura

```
argv[1] (obrigatório)             → targetfile
    → gettoken()                  lexer.c
    → lookahead / match()         parser.c
    → program()                   parser.c
         ├─ type() / symtab_batch → tipo na tabela (códigos 1–6)
         ├─ expr(inherited) / smpexpr(acctype) + iscompat
         ├─ labels IF/WHILE/REPEAT
         └─ codegen GAS           → objfile (a.out ou argv[2])
    → stderr (erros + resumo) ou silêncio se ok
```

| Arquivo | Papel |
|---------|--------|
| `main.c` | CLI (`argv[1]`/`argv[2]`), `program()`, resumo/remove saída se erros |
| `lexer.c` / `include/lexer.h` | Tokens, `lexeme[]`, comentários `{...}`, contador `line`, `isNUM` |
| `parser.c` / `include/parser.h` | Parser LL(1) MyPas + codegen + verificação de tipos (`iscompat`) |
| `keywords.c` / `include/keywords.h` | Palavras-reservadas e `iskeyword()` |
| `symtab.c` / `include/symtab.h` | Symtab: `lookup` / `append` / `update_symbols_type_batch` / `release`; campos `type`, `objtype`, `lexlevel`, `offset` |
| `vmachine.c` / `include/vmachine.h` | Acumulador e pilha (ainda não linkados no Makefile) |
| `include/tokens.h` | `ID`, `UINT`, `FLT`, `ASGN`, `LEQ`, `NEQ`, `GEQ` |

---

## Linguagem reconhecida

```
program  → PROGRAM ID ( idlist ) ; block .
idlist   → ID { , ID }
block    → [ VAR idlist : type ; { idlist : type ; } ]
           { (PROCEDURE | FUNCTION) ID parmlist [ : type ] ; block ; }
           BEGIN stmtlist END
parmlist → [ ( [VAR] idlist : type { ; [VAR] idlist : type } ) ]
stmtlist → stmt { ; stmt }
stmt     → ID [ := expr | arglist ]
         | BEGIN stmtlist END
         | IF expr THEN stmt [ ELSE stmt ]
         | REPEAT stmtlist UNTIL expr
         | WHILE expr DO stmt
         | ε
type     → INTEGER | REAL | DOUBLE | BOOLEAN
expr     → smpexpr [ relop smpexpr ]
smpexpr  → [ + | - ] factor { ( * | / | DIV | MOD | AND ) factor } { ( + | - ) term }
relop    → < | <= | <> | > | >= | =
```

- Palavras-reservadas são reconhecidas no léxico (`iskeyword`); `begin` não é `ID`.
- `*` `/` `div` `mod` `and` têm precedência sobre `+` `-`.
- Sinal unário opcional no início da expressão simples (`-a+b`).
- Atribuição `:=` é associativa à direita (`x := y := 1` dentro de expressão).
- Newline é espaço em branco (Pascal), não delimitador de sentença.
- Comentários `{ ... }`. Dentro do comentário, `\{` e `\}` são literais.
- `expr(inherited)` / `smpexpr(acctype)` devolvem o **tipo** da expressão; `iscompat` promove ou rejeita pares incompatíveis.

### Convenção de tipos (`include/parser.h`)

| Código | Enum | Origem típica no MyPas |
|-------:|------|------------------------|
| 1 | `VOID` | início / sem expectativa |
| 2 | `BOOL` | palavra `boolean`; resultado de relacional |
| 3 | `INT32` | `integer`; literal `UINT` |
| 4 | `INT64` | inteiro 64-bit (codegen `movq`) |
| 5 | `FLT32` | `real`; literal `FLT` |
| 6 | `FLT64` | `double` |

`type()` mapeia keywords → esses códigos. Declarações usam `idlist()` (devolve o 1º índice do lote) + `symtab_update_symbols_type_batch(i1,i2,t,objtype)`. `objtype`: `VARIABLE` / `FUNCTYPE` / `PROCTYPE` / `PARAMTYPE`.

**Offsets (GAS / `%rbp`):** locais negativos (`-4(%rbp)`, …); parâmetros a partir de `24(%rbp)` (slot `16(%rbp)` = static link). Codegen de `ID` usa offset; se `lexlevel` do símbolo &lt; atual, emite hops `movq 16(%rbp), %rbx` (repetidos) e acessa `delta(%rbx)`.

**Subprogramas:** rótulo + `enter $locais, $0` / `leave` / `ret`; chamada = empilhar args + `push` do static link + `call` + limpar pilha.

Ainda **não** entram (constam nos diagramas, mas a aula ainda não chegou): `const`/`type`/`label`, `for`/`case`/`goto`/`with`, `not`/`or`/`true`/`false` como fator, arrays, records, etc.

### Tokens

| Token | Forma | Exemplo |
|--------|--------|---------|
| ID | `[A-Za-z][A-Za-z0-9_]*` (se não for palavra-reservada) | `x`, `soma1` |
| palavra-reservada | ver `keywords.c` | `program`, `begin`, `div` |
| UINT | literal numérico sem `.` / `E` (`isNUM`) | `42` |
| FLT | literal com `.` ou expoente | `3.14`, `1e3` |
| ASGN | `:=` | `b := a` |
| LEQ / NEQ / GEQ | `<=` `<>` `>=` | `a <= b` |
| operadores | `+ - * / ( ) < > =` | — |
| delimitadores | `,` `:` `;` `.` | — |

### Geração de código (etapa atual)

- **INT32 / BOOL:** acumulador `%eax`; `movl` / `pushq` / `addl` / `imull` / …
- **INT64:** acumulador `%rax`; `movq` / `addq` / `imulq` / …
- **FLT32 / FLT64:** acumulador `%xmm0`; `movss`/`movsd`; ops `addss`/`mulss`/…; literais via `.section .rodata` + `.float` + `movss .LCn(%rip), %xmm0` (**nunca** `movss $3.14`)
- Relacionais: `cmpl`/`cmpq`/`ucomiss` + `setcc` → `0`/`1` em `%eax` (para `jz` de `IF`/`WHILE`/`REPEAT`)
- Atribuição tipada + `cvtsi2ss` quando INT promove a FLT; checa LHS/RHS via `iscompat`
- Controle: rótulos `.Ln` e saltos `jz` / `jmp` (`loopcount`)

O `.s` ainda **não** é um programa linkável completo (faltam `_start`/`main` e runtime), mas procedures já têm frame + static link coerentes.

---

## Erros na linha de comando

Todas as mensagens vão para **stderr**, com o número da linha. O token visto é o lexema (ou a palavra-reservada), não o código interno (`1024`, `0x10000`, …).

| Situação | Mensagem (stderr) |
|----------|-------------------|
| sem `argv[1]` | `uso: mypas <entrada.pas> [saida.s]` |
| arquivo de entrada inexistente | `arquivo '...' nao encontrado` |
| token errado | `token inesperado ... na linha N (esperado ...)` (+ `syn_errors`) |
| fim de arquivo no meio | `EOF prematuro na linha N (esperado ...)` |
| `{` sem `}` | `comentario nao fechado na linha N` |
| não declarado / redeclarado | `erro semantico ... nao declarado` / `redeclarado` (`sem_errors`) |
| tipos em `:=` / ops / IF | mensagens semânticas já existentes (`sem_errors`) |
| qualquer erro ao final | `compilacao falhou: N erro(s) sintatico(s), M erro(s) semantico(s)` |

```bash
./mypas ok.pas out.s          # exit 0; out.s permanece
./mypas bad.pas out.s         # exit 1; out.s removido + resumo
```

---

## Continuidade após erro

1. `match()` imprime o diagnóstico, `syn_errors++`, liga `has_error` e **não** consome o token.
2. Rotinas com `goto` retornam se `has_error` (evita laço infinito).
3. Semânticos continuam o parse e acumulam `sem_errors`.
4. Sem `exit` no `match`; `main` decide o status no fim.
