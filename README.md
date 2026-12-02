# MyPas

Compilador Pascal (recorte MyPas) da disciplina de **Compiladores**. Gera assembly **x86-64 GAS (AT&T)** executável: o arquivo de saída é texto assembly (não um binário). Com `as` + `gcc` (ou link equivalente) monta e liga um programa cujo `main` devolve o valor da variável `resultado` no código de saída do processo.

**Integrantes do Grupo 6**

191151068 - Edu Teodoro Batista
191150071 - Eric Monteiro Perdigão
221153781 - Henrique Gomes de Oliveira Sanches
221153217 - Rafael Daiki Kaneko

O executável chama-se `mypas`. Cabeçalhos em `include/`.

---

## Compilar o compilador

```bash
make              # gera ./mypas
make clean        # remove .o
make mostlyclean  # remove .o, executável e a.out
```

Ambiente esperado na correção: **Linux** com `gcc` / `make` / `as`.

---

## Uso

```bash
./mypas                        # erro: argv[1] obrigatório
./mypas entrada.pas            # assembly em a.out (só se 0 erros)
./mypas entrada.pas saida.s    # assembly no 2º argumento
```

| Fluxo | Destino |
|-------|---------|
| código objeto (assembly textual) | escrito primeiro em arquivo **temporário**; só com `syn_errors+sem_errors==0` é promovido a `a.out` / `argv[2]` |
| em falha | remove **apenas** o temporário (não apaga um `saida.s` preexistente de outra rodada) |
| diagnóstico / resumo | **stderr** (sem stdin no fluxo principal) |

---

## Montar, ligar e executar

`a.out` / `saida.s` é **assembly textual**, não o binário final.

```bash
# 1) compilar Pascal → GAS
./mypas testes-eraldo/01_correto_aritmetica.pas out.s

# 2) montar
as --64 -o out.o out.s

# 3) ligar (entry = main)
gcc -o prog out.o

# 4) executar e ver o código de saída (= variável resultado)
./prog ; echo $?
```

### Suíte `testes-eraldo` (01–10)

| # | Arquivo | Esperado |
|---|---------|----------|
| 01 | `01_correto_aritmetica.pas` | exit **65** |
| 02 | `02_correto_controle.pas` | exit **20** |
| 03 | `03_correto_reais.pas` | exit **6** |
| 04 | `04_correto_subprogramas.pas` | exit **41** |
| 05 | `05_correto_escopos.pas` | exit **117** |
| 06 | `06_erro_comentario.pas` | syn≥1; sem `.s` válido |
| 07 | `07_erro_sintaxe_recuperacao.pas` | **3** syn_errors (os 3 buracos); sem travar |
| 08 | `08_erro_tipos.pas` | vários sem_errors (tipos / BOOL em IF) |
| 09 | `09_erro_simbolos_nao_declarados.pas` | 2× não declarado |
| 10 | `10_erro_escopo_redeclaracao.pas` | redeclarado + uso fora de escopo |

Nos corretos, o programa principal declara `resultado: integer` e o epílogo de `main` faz `movl resultado, %eax` + `leave` / `ret`.

---

## Decisões de implementação

| Tema | Escolha |
|------|---------|
| Acesso a não-locais | **Static link** em `16(%rbp)` (hops via `%rbx`) |
| Inteiro / real | `integer`→**INT32** (`%eax`); `real`→**FLT32** (`%xmm0`); `double`→**FLT64** |
| `/` | divisão **real** (promove a FLT32, `divss`); `div`/`mod` permanecem inteiros |
| `true` / `false` | fatores BOOL (`movl $1` / `$0`) |
| Parâmetro `VAR` | passa **endereço** (`leaq` + `pushq`); callee usa indireção |
| Função | chamada como fator; retorno em `%eax` / `%xmm0`; `nome := expr` preenche slot de retorno |
| Labels GAS de procedures | prefixo `P_` (ex.: `P_externa`) |
| Literais float | bits IEEE (`movl`/`movd` ou `movabsq`/`movq`) — portável |
| Relacionais float | `setcc` **antes** de `addq $8` (flags do `ucomi*` não podem ser clobberadas) |

### Limitações honestas

- Sem biblioteca Pascal `read` / `write` (I/O); verificação via exit code de `resultado`.
- Sem `OR`/`NOT` como operadores de expressão (BOOL via `true`/`false`/relacionais cobre a suíte).
- Sem arrays, records, `for`/`case`/`goto`, `const`/`type`/`label`.
- `VAR` por referência no subconjunto exercitado pelos testes (formais escalares).

---

## Arquitetura

```
argv[1] (obrigatório)             → targetfile
    → gettoken()                  lexer.c
    → lookahead / match()         parser.c  (panic sync; syn_errors)
    → program()                   parser.c
         ├─ type() / symtab_batch → INT32/FLT32/… + assinatura PROC/FUNC
         ├─ expr / smpexpr + iscompat / is_op_compat
         ├─ IF/WHILE/REPEAT (condição BOOL)
         └─ codegen GAS (.globl main, P_*, frames, static link)
    → stderr (erros + resumo) ou silêncio se ok
```

| Arquivo | Papel |
|---------|--------|
| `main.c` | CLI; saída via temporário + rename; resumo se erros |
| `lexer.c` | Tokens, comentários `{...}`, `line` |
| `parser.c` | LL(1) + codegen + tipos + recovery |
| `keywords.c` | Palavras-reservadas |
| `symtab.c` | Symtab, offsets, assinatura (`nparams`, `is_ref`, tipos) |

---

## Linguagem reconhecida (recorte)

```
program  → PROGRAM ID ( idlist ) ; block .
block    → [ VAR idlist : type ; { idlist : type ; } ]
           { (PROCEDURE | FUNCTION) ID parmlist [ : type ] ; block ; }
           BEGIN stmtlist END
parmlist → [ ( [VAR] idlist : type { ; [VAR] idlist : type } ) ]
stmt     → ID [ := expr | arglist ] | BEGIN … | IF … | WHILE … | REPEAT … | ε
type     → INTEGER | REAL | DOUBLE | BOOLEAN
expr     → smpexpr [ relop smpexpr ]
```

- `*` `/` `div` `mod` `and` precedem `+` `-`.
- Comentários `{ ... }` (`\{` / `\}` literais dentro).
- Ações semânticas no parser: `/* SEM: … */` e `[[0]]` / `[[1]]`.

### Tipos (`include/parser.h`)

| Código | Enum | Origem |
|-------:|------|--------|
| 1 | `VOID` | sem expectativa |
| 2 | `BOOL` | `boolean`; resultado de relacional; `true`/`false` |
| 3 | `INT32` | `integer`; literal `UINT` |
| 4 | `INT64` | inteiro 64-bit |
| 5 | `FLT32` | `real`; literal `FLT`; resultado de `/` |
| 6 | `FLT64` | `double` |

**Offsets:** locais `-N(%rbp)`; parâmetros a partir de `24(%rbp)` (`16(%rbp)` = static link).

---

## Erros

Todas as mensagens em **stderr**, com número de linha. `match()` **não** chama `exit`: incrementa `syn_errors`, sincroniza em `;` `END` `THEN` `ELSE` `DO` `UNTIL` `)` `.` `BEGIN` EOF, e segue (vários diagnósticos no mesmo arquivo).

| Situação | Comportamento |
|----------|----------------|
| sem `argv[1]` | `uso: mypas <entrada.pas> [saida.s]` |
| token errado / EOF | `syn_errors++` + mensagem |
| `{` sem `}` | comentário não fechado |
| não declarado / redeclarado / tipos | `sem_errors++` |
| fim com erros | remove só o temporário; resumo; exit ≠ 0 |
