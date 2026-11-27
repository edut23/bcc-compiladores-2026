// Parser descendente recursivo da sintaxe MyPas.

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <tokens.h>
#include <parser.h>
#include <lexer.h>
#include <symtab.h>
#include <keywords.h>

// lookahead is the compiler's eyes on the input stream
int lookahead;
int has_error = 0;
int syn_errors = 0;
int sem_errors = 0;
int upper_bound[MAX_LEXICAL_LEVEL];
int lexlevel = 0;

/* Label do subprograma cujo block está sendo emitido (vazio = programa) */
static char current_proc_label[MAXSTRLEN + 1];
static int float_label = 0;

static void emit_load(int type, const char *addr);
static void emit_store(int type, const char *addr);

/* Coloca em %rbx o frame pointer do nível decl_level (static link hops) */
static void emit_frame_ptr(int decl_level)
{
	int hops = lexlevel - decl_level;
	int i;

	if (hops <= 0) {
		fprintf(objfile, "\tmovq %%rbp, %%rbx\n");
		return;
	}
	fprintf(objfile, "\tmovq 16(%%rbp), %%rbx\n");
	for (i = 1; i < hops; i++)
		fprintf(objfile, "\tmovq 16(%%rbx), %%rbx\n");
}

/* Endereço efetivo do símbolo (com hops se não-local) → buffer "delta(%reg)" */
static void sym_addr(int idx, const char *fallback, char *buf, size_t n)
{
	int hops;

	if (idx < 0 || symtab[idx].offset[0] == '\0') {
		snprintf(buf, n, "%s", fallback ? fallback : "0(%rbp)");
		return;
	}
	hops = lexlevel - symtab[idx].lexlevel;
	if (hops <= 0) {
		snprintf(buf, n, "%s", symtab[idx].offset);
		return;
	}
	emit_frame_ptr(symtab[idx].lexlevel);
	snprintf(buf, n, "%d(%%rbx)", symtab[idx].offset_bytes);
}

static void emit_load_sym(int idx, int type, const char *fallback)
{
	char addr[64];

	sym_addr(idx, fallback, addr, sizeof addr);
	emit_load(type, addr);
}

static void emit_store_sym(int idx, int type, const char *fallback)
{
	char addr[64];

	sym_addr(idx, fallback, addr, sizeof addr);
	emit_store(type, addr);
}

/* Empilha o static link do callee (frame onde o subprog foi declarado) */
static void emit_push_static_link(int decl_level)
{
	int hops = lexlevel - decl_level;

	if (hops <= 0) {
		fprintf(objfile, "\tpushq %%rbp\n");
		return;
	}
	emit_frame_ptr(decl_level);
	fprintf(objfile, "\tpushq %%rbx\n");
}

static int is_float_type(int t)
{
	return t == FLT32 || t == FLT64;
}

static int is_int64_type(int t)
{
	return t == INT64;
}

/* Carrega literal FLT32 via .rodata (não existe movss $3.14, %xmm0) */
static void emit_flt32_literal(const char *lex)
{
	int id = float_label++;

	fprintf(objfile, "\t.section .rodata\n");
	fprintf(objfile, "\t.align 4\n");
	fprintf(objfile, ".LC%d:\n", id);
	fprintf(objfile, "\t.float %s\n", lex);
	fprintf(objfile, "\t.section .text\n");
	fprintf(objfile, "\tmovss .LC%d(%%rip), %%xmm0\n", id);
}

/* Converte acumulador de from → to (promoção INT/FLT na atribuição/ops) */
static void emit_convert(int from, int to)
{
	if (!from || !to || from == to)
		return;
	if ((from == INT32 || from == BOOL) && to == FLT32) {
		fprintf(objfile, "\tcvtsi2ss %%eax, %%xmm0\n");
		return;
	}
	if (from == INT64 && to == FLT32) {
		fprintf(objfile, "\tcvtsi2ssq %%rax, %%xmm0\n");
		return;
	}
	if ((from == INT32 || from == BOOL) && to == FLT64) {
		fprintf(objfile, "\tcvtsi2sd %%eax, %%xmm0\n");
		return;
	}
	if (from == INT64 && to == FLT64) {
		fprintf(objfile, "\tcvtsi2sdq %%rax, %%xmm0\n");
		return;
	}
	if (from == FLT32 && to == FLT64) {
		fprintf(objfile, "\tcvtss2sd %%xmm0, %%xmm0\n");
		return;
	}
	if (from == FLT64 && to == FLT32) {
		fprintf(objfile, "\tcvtsd2ss %%xmm0, %%xmm0\n");
		return;
	}
}

/* Se o topo da pilha foi empilhado como int e a op é float, promove in-place */
static void emit_promote_stack_to_float(int left_type, int result_type)
{
	if (is_float_type(result_type) && !is_float_type(left_type) && left_type) {
		if (result_type == FLT64) {
			if (left_type == INT64)
				fprintf(objfile, "\tcvtsi2sdq (%%rsp), %%xmm1\n");
			else
				fprintf(objfile, "\tcvtsi2sdl (%%rsp), %%xmm1\n");
			fprintf(objfile, "\tmovsd %%xmm1, (%%rsp)\n");
		} else {
			if (left_type == INT64)
				fprintf(objfile, "\tcvtsi2ssq (%%rsp), %%xmm1\n");
			else
				fprintf(objfile, "\tcvtsi2ssl (%%rsp), %%xmm1\n");
			fprintf(objfile, "\tmovss %%xmm1, (%%rsp)\n");
		}
	}
}

static void emit_load(int type, const char *addr)
{
	switch (type) {
		case INT64:
			fprintf(objfile, "\tmovq %s, %%rax\n", addr);
			break;
		case FLT32:
			fprintf(objfile, "\tmovss %s, %%xmm0\n", addr);
			break;
		case FLT64:
			fprintf(objfile, "\tmovsd %s, %%xmm0\n", addr);
			break;
		case BOOL:
		case INT32:
		default:
			fprintf(objfile, "\tmovl %s, %%eax\n", addr);
			break;
	}
}

static void emit_store(int type, const char *addr)
{
	switch (type) {
		case INT64:
			fprintf(objfile, "\tmovq %%rax, %s\n", addr);
			break;
		case FLT32:
			fprintf(objfile, "\tmovss %%xmm0, %s\n", addr);
			break;
		case FLT64:
			fprintf(objfile, "\tmovsd %%xmm0, %s\n", addr);
			break;
		case BOOL:
		case INT32:
		default:
			fprintf(objfile, "\tmovl %%eax, %s\n", addr);
			break;
	}
}

static void emit_push_acc(int type)
{
	if (type == FLT32) {
		fprintf(objfile, "\tsubq $8, %%rsp\n");
		fprintf(objfile, "\tmovss %%xmm0, (%%rsp)\n");
	} else if (type == FLT64) {
		fprintf(objfile, "\tsubq $8, %%rsp\n");
		fprintf(objfile, "\tmovsd %%xmm0, (%%rsp)\n");
	} else if (type == INT64) {
		fprintf(objfile, "\tpushq %%rax\n");
	} else {
		fprintf(objfile, "\tpushq %%rax\n");
	}
}

static void emit_neg(int type)
{
	switch (type) {
		case INT64:
			fprintf(objfile, "\tnegq %%rax\n");
			break;
		case FLT32:
			/* flip sign bit */
			fprintf(objfile, "\tmovd %%xmm0, %%eax\n");
			fprintf(objfile, "\txorl $0x80000000, %%eax\n");
			fprintf(objfile, "\tmovd %%eax, %%xmm0\n");
			break;
		case FLT64:
			fprintf(objfile, "\tmovq %%xmm0, %%rax\n");
			fprintf(objfile, "\tmovabsq $0x8000000000000000, %%rdx\n");
			fprintf(objfile, "\txorq %%rdx, %%rax\n");
			fprintf(objfile, "\tmovq %%rax, %%xmm0\n");
			break;
		default:
			fprintf(objfile, "\tnegl %%eax\n");
			break;
	}
}

static const char *token_name(int token)
{
	static char buf[16];

	if (token >= BEGIN && token <= END)
		return keywordlist[token - BEGIN];

	switch (token) {
		case ID:   return "ID";
		case UINT:  return "UINT";
		case FLT:  return "FLT";
		case ASGN: return "':='";
		case LEQ:  return "'<='";
		case NEQ:  return "'<>'";
		case GEQ:  return "'>='";
		case EOF:  return "EOF";
		default:
			if (isprint(token)) {
				buf[0] = '\'';
				buf[1] = (char)token;
				buf[2] = '\'';
				buf[3] = 0;
				return buf;
			}
			snprintf(buf, sizeof buf, "%d", token);
			return buf;
	}
}

static void describe_seen(char *buf, size_t n)
{
	if (lookahead == EOF) {
		snprintf(buf, n, "EOF");
		return;
	}
	if (lookahead >= BEGIN && lookahead <= END) {
		snprintf(buf, n, "%s", keywordlist[lookahead - BEGIN]);
		return;
	}
	if (lookahead == ASGN) {
		snprintf(buf, n, "':='");
		return;
	}
	if (lookahead == LEQ) {
		snprintf(buf, n, "'<='");
		return;
	}
	if (lookahead == NEQ) {
		snprintf(buf, n, "'<>'");
		return;
	}
	if (lookahead == GEQ) {
		snprintf(buf, n, "'>='");
		return;
	}
	if (lookahead == ID || lookahead == UINT || lookahead == FLT) {
		snprintf(buf, n, "'%s'", lexeme);
		return;
	}
	if (isprint(lookahead)) {
		snprintf(buf, n, "'%c'", lookahead);
		return;
	}
	snprintf(buf, n, "%s", token_name(lookahead));
}

/* match: se ok, consome; senão NÃO avança token e NÃO dá exit (só syn_errors). */
void match(int required)
{
	if (has_error)
		return;

	if (lookahead == required) {
		lookahead = gettoken(targetfile);
		return;
	}

	has_error = 1;
	/* SEM: syn_errors++ (sintaxe; resumo no main) */
	syn_errors++;
	if (lookahead == EOF) {
		fprintf(stderr, "EOF prematuro na linha %d (esperado %s)\n",
			line, token_name(required));
	} else {
		char seen[MAXSTRLEN+4];
		describe_seen(seen, sizeof seen);
		fprintf(stderr, "token inesperado %s na linha %d (esperado %s)\n",
			seen, line, token_name(required));
	}
}

void program(void) // checked
{
	float_label = 0;
	current_proc_label[0] = '\0';
	fprintf(objfile, "\t.text\n");
	match(PROGRAM);
	match(ID);
	/* SEM: abre nível léxico 1 (programa) + zera contadores de frame */
	lexlevel++;
	upper_bound[lexlevel] = symtab_nextentry;
	symtab_init_frame_level(lexlevel);
	match('(');
	idlist();
	match(')');
	match(';');
	block();
	/* SEM: fecha escopo do programa (release + lexlevel--) */
	symtab_release();
	lexlevel--;
	match('.');
}

/* Version 3: devolve first = índice do 1º símbolo do lote [first, nextentry) */
int idlist(void)
{
	int first = symtab_nextentry;

_IDHEAD:
	if (has_error)
		return first;
	/* SEM: redeclaração no mesmo lexlevel → sem_errors */
	if (symtab_lookup_at_level(lexeme, lexlevel) >= 0) {
		fprintf(stderr,
			"erro semantico na linha %d: identificador '%s' redeclarado\n",
			line, lexeme);
		sem_errors++;
	}
	/* SEM: append na symtab (ainda sem type/offset — batch fecha o lote) */
	symtab_append(lexeme);
	match(ID);
	if (lookahead == ',') {
		match(',');
		goto _IDHEAD;
	}
	return first;
}

void block(void)
{
	int i1, i2, t, objtype;
	char sbpname[MAXSTRLEN+1];
	char saved_label[MAXSTRLEN+1];
	int funcflg;
	int descriptor;
	int ty;
	int locals;
	int param_bytes;

	if (has_error)
		return;

	if (lookahead == VAR) {
		match(VAR);
		objtype = VARIABLE;
	_idlist_head:
		if (has_error)
			return;
		/*[[1a]]*/ i1 = idlist(); /*[[1a]]*/
		match(':');
		i2 = symtab_nextentry;
		t = type();
		/* SEM: batch type+objtype+offset do lote VAR [i1,i2) */
		symtab_update_symbols_type_batch(i1, i2, t, objtype);
		match(';');
		if (lookahead == ID) {
			goto _idlist_head;
		}
	}
	while (lookahead == PROCEDURE || lookahead == FUNCTION) {
		funcflg = (lookahead == FUNCTION);
		objtype = funcflg ? FUNCTYPE : PROCTYPE;
		ty = VOID;
		match(lookahead);
		strncpy(sbpname, lexeme, MAXSTRLEN);
		sbpname[MAXSTRLEN] = 0;
		match(ID);
		/* SEM: nome do subprog no escopo PAI (antes de lexlevel++) */
		if (symtab_lookup_at_level(sbpname, lexlevel) >= 0) {
			fprintf(stderr,
				"erro semantico na linha %d: identificador '%s' redeclarado\n",
				line, sbpname);
			sem_errors++;
		}
		descriptor = symtab_append(sbpname);
		if (descriptor >= 0) {
			symtab[descriptor].objtype = objtype;
			symtab[descriptor].type = ty;
			symtab[descriptor].lexlevel = lexlevel;
		}
		/* SEM: abre nível do corpo (params + locais) */
		lexlevel++;
		upper_bound[lexlevel] = symtab_nextentry;
		symtab_init_frame_level(lexlevel);
		parmlist();
		/* SEM: offsets de parâmetro L→R (último em 24(%rbp)); guarda param_bytes */
		param_bytes = symtab_finalize_param_offsets(lexlevel);
		if (descriptor >= 0)
			symtab[descriptor].param_bytes = param_bytes;
		if (funcflg) {
			match(':');
			ty = type();
			if (descriptor >= 0)
				symtab[descriptor].type = ty;
		}
		match(';');
		strncpy(saved_label, current_proc_label, MAXSTRLEN);
		saved_label[MAXSTRLEN] = 0;
		strncpy(current_proc_label, sbpname, MAXSTRLEN);
		current_proc_label[MAXSTRLEN] = 0;
		block();
		strncpy(current_proc_label, saved_label, MAXSTRLEN);
		current_proc_label[MAXSTRLEN] = 0;
		/* SEM: fecha nível do subprog */
		symtab_release();
		lexlevel--;
		match(';');
		if (has_error)
			return;
	}

	/* SEM: prólogo de ativação — AllocSize = bytes das locais deste nível */
	locals = symtab_local_frame_size(lexlevel);
	if (current_proc_label[0])
		fprintf(objfile, "%s:\n", current_proc_label);
	fprintf(objfile, "\tenter $%d, $0\n", locals);

	match(BEGIN);
	stmtlist();
	match(END);

	/* SEM: epílogo — leave; ret só em procedure/function (lexlevel>1) */
	fprintf(objfile, "\tleave\n");
	if (lexlevel > 1)
		fprintf(objfile, "\tret\n");
}

void parmlist(void)
{
	int i1, i2, vartype;

	if (lookahead == '(') {
		match('(');
	_again:
		if (has_error)
			return;
		if (lookahead == VAR) {
			match(VAR);
		}
		i1 = idlist();
		i2 = symtab_nextentry;
		match(':');
		vartype = type();
		/* SEM: lote de parâmetros (offset definitivo no finalize após ')' ) */
		symtab_update_symbols_type_batch(i1, i2, vartype, PARAMTYPE);
		if (lookahead == ';') {
			match(';');
			goto _again;
		}
		match(')');
	}
}

void stmtlist(void)
{
_stmt_head:
	if (has_error)
		return;
	stmt();
	if (lookahead == ';') {
		match(';');
		goto _stmt_head;
	}
}

/* Avalia e empilha args L→R; devolve bytes empilhados (p/ limpar após call) */
int arglist(void)
{
	int bytes = 0;
	int t;

	if (has_error)
		return 0;
	if (lookahead != '(')
		return 0;

	match('(');
	if (lookahead == ')') {
		match(')');
		return 0;
	}
_EXPRHEAD:
	if (has_error)
		return bytes;
	t = expr(TYPE_VOID);
	emit_push_acc(t ? t : INT32);
	/* slot de 8 B na pilha (pushq / subq $8) */
	bytes += 8;
	if (lookahead == ',') {
		match(',');
		goto _EXPRHEAD;
	}
	match(')');
	return bytes;
}

int loopcount = 1;

void stmt(void)
{
	if (has_error)
		return;

	int lbl1, lbl2;
	char name[MAXSTRLEN+1];

	switch (lookahead) {
		case ID: {
			int lhs_type = TYPE_VOID;
			int idx;

			strncpy(name, lexeme, MAXSTRLEN);
			name[MAXSTRLEN] = 0;
			match(ID);
			/* SEM: lookup; sem_errors se não declarado */
			idx = symtab_lookup(name);
			if (idx >= 0)
				lhs_type = symtab[idx].type;
			else {
				fprintf(stderr,
					"erro semantico na linha %d: identificador '%s' nao declarado\n",
					line, name);
				sem_errors++;
				lhs_type = 0;
			}
			if (lookahead == ASGN) {
				int rhs_type;
				int merged;

				match(ASGN);
				rhs_type = expr(TYPE_VOID);
				/* SEM: compatibilidade := — lub deve permanecer o tipo do LHS */
				merged = iscompat(lhs_type, rhs_type);
				if (lhs_type && merged && merged != lhs_type) {
					fprintf(stderr,
						"erro semantico na linha %d: incompatibilidade de tipos em atribuicao\n",
						line);
					sem_errors++;
				}
				if (lhs_type)
					emit_convert(rhs_type, lhs_type);
				/* SEM: store tipado (+ hops de static link se não-local) */
				emit_store_sym(idx, lhs_type ? lhs_type : INT32, name);
			} else {
				/* SEM: chamada — args + static link + call + limpa pilha */
				int arg_bytes = arglist();
				int cleanup;

				if (idx >= 0 &&
				    (symtab[idx].objtype == PROCTYPE ||
				     symtab[idx].objtype == FUNCTYPE)) {
					emit_push_static_link(symtab[idx].lexlevel);
					fprintf(objfile, "\tcall %s\n", name);
					cleanup = arg_bytes + 8; /* args + static link */
					if (cleanup)
						fprintf(objfile, "\taddq $%d, %%rsp\n",
							cleanup);
				}
			}
			break;
		}
		case BEGIN:
			match(BEGIN);
			stmtlist();
			match(END);
			break;
		case IF: {
			int cond_type;

			match(IF);
			/* SEM: condição herdada BOOL (relop → BOOL; senão iscompat) */
			cond_type = expr(BOOL);
			if (cond_type && cond_type != BOOL) {
				fprintf(stderr,
					"erro semantico na linha %d: expressao do IF deve ser boolean\n",
					line);
				sem_errors++;
			}
			/*1 false → após then/else */ fprintf(objfile, "\tjz .L%d\n", lbl1 = lbl2 = loopcount++);
			match(THEN);
			stmt();
			if (lookahead == ELSE) {
				/*2 then feito → fim; lbl1 = início do else */
				fprintf(objfile, "\tjmp .L%d\n", lbl2 = loopcount++);
				fprintf(objfile, ".L%d:\n", lbl1);
				match(ELSE);
				stmt();
			}
			/*3 fim do if */ fprintf(objfile, ".L%d:\n", lbl2);
			break;
		}
		case REPEAT: {
			int cond_type;

			match(REPEAT);
			/*1 topo do laço */ fprintf(objfile, ".L%d:\n", lbl1 = loopcount++);
			stmtlist();
			match(UNTIL);
			cond_type = expr(BOOL);
			if (cond_type && cond_type != BOOL) {
				fprintf(stderr,
					"erro semantico na linha %d: expressao do UNTIL deve ser boolean\n",
					line);
				sem_errors++;
			}
			/*2 enquanto falso, repete */ fprintf(objfile, "\tjz .L%d\n", lbl1);
			break;
		}
		case WHILE: {
			int cond_type;

			match(WHILE);
			/*1 teste */ fprintf(objfile, ".L%d:\n", lbl1 = loopcount++);
			cond_type = expr(BOOL);
			if (cond_type && cond_type != BOOL) {
				fprintf(stderr,
					"erro semantico na linha %d: expressao do WHILE deve ser boolean\n",
					line);
				sem_errors++;
			}
			/*2 falso → saída */ fprintf(objfile, "\tjz .L%d\n", lbl2 = loopcount++);
			match(DO);
			stmt();
			/*3 volta ao teste */ fprintf(objfile, "\tjmp .L%d\n", lbl1);
			/*4 saída */ fprintf(objfile, ".L%d:\n", lbl2);
			break;
		}
		default:
			; // empty statement
	}
}

int type(void)
{
	int return_type;

	switch (lookahead) {
		case INTEGER:
			match(INTEGER);
			return_type = INT32; /* literal UINT / integer → INT32 (aula) */
			break;
		case REAL:
			match(REAL);
			return_type = FLT32;
			break;
		case DOUBLE:
			match(DOUBLE);
			return_type = FLT64;
			break;
		default:
			match(BOOLEAN);
			return_type = BOOL;
			break;
	}
	return return_type;
}

int iscompat(int acctype, int newtype)
{
	int a, b;

	if (acctype == 0 || acctype == VOID)
		return newtype;
	if (newtype == 0 || newtype == VOID)
		return acctype;
	if (acctype == newtype)
		return acctype;

	a = acctype;
	b = newtype;
	if (a > b) {
		int tmp = a;
		a = b;
		b = tmp;
	}

	/* INT32/INT64 promote to INT64 */
	if (a == INT32 && b == INT64)
		return INT64;
	/* FLT32/FLT64 promote to FLT64 */
	if (a == FLT32 && b == FLT64)
		return FLT64;
	/* any INT* with FLT* → the float */
	if ((a == INT32 || a == INT64) && (b == FLT32 || b == FLT64))
		return b;
	/* SEM: BOOL só com BOOL — demais pares incompatíveis → sem_errors */
	fprintf(stderr,
		"erro semantico na linha %d: incompatibilidade de tipos (%d vs %d)\n",
		line, acctype, newtype);
	sem_errors++;
	return 0;
}

/* SEM: operador × tipo acumulado; 0 = inválido (+ sem_errors) */
int is_op_compat(int acctype, int oper)
{
	switch (acctype) {
		case VOID:
			if (oper == '+' || oper == '-')
				return INT32;
			if (oper == NOT)
				return BOOL;
			break;
		case BOOL:
			if (oper == OR || oper == AND)
				return BOOL;
			break;
		case INT32:
		case INT64:
			if (oper == '+' || oper == '-' || oper == '*' || oper == '/' ||
			    oper == DIV || oper == MOD)
				return acctype;
			break;
		case FLT32:
		case FLT64:
			if (oper == '+' || oper == '-' || oper == '*' || oper == '/')
				return acctype;
			break;
	}
	fprintf(stderr,
		"erro semantico na linha %d: operador incompativel com o tipo %d\n",
		line, acctype);
	sem_errors++;
	return 0;
}

int isrelop(void)
{
	switch (lookahead) {
		case '<':
		case LEQ:
		case NEQ:
		case '>':
		case GEQ:
		case '=':
			return lookahead;
	}
	return 0;
}

int isotimes(void)
{
	if (lookahead == '*' || lookahead == '/' || lookahead == DIV ||
	    lookahead == MOD || lookahead == AND)
		return lookahead;
	return 0;
}

static void apply_otimes(int op, int type, int left_type)
{
	emit_promote_stack_to_float(left_type, type);
	if (type == FLT32) {
		switch (op) {
			case '*':
				fprintf(objfile, "\tmulss (%%rsp), %%xmm0\n");
				break;
			case '/':
				fprintf(objfile, "\tmovss %%xmm0, %%xmm1\n");
				fprintf(objfile, "\tmovss (%%rsp), %%xmm0\n");
				fprintf(objfile, "\tdivss %%xmm1, %%xmm0\n");
				break;
			default:
				break;
		}
		fprintf(objfile, "\taddq $8, %%rsp\n");
		return;
	}
	if (type == FLT64) {
		switch (op) {
			case '*':
				fprintf(objfile, "\tmulsd (%%rsp), %%xmm0\n");
				break;
			case '/':
				fprintf(objfile, "\tmovsd %%xmm0, %%xmm1\n");
				fprintf(objfile, "\tmovsd (%%rsp), %%xmm0\n");
				fprintf(objfile, "\tdivsd %%xmm1, %%xmm0\n");
				break;
			default:
				break;
		}
		fprintf(objfile, "\taddq $8, %%rsp\n");
		return;
	}
	if (type == INT64) {
		switch (op) {
			case '*':
				fprintf(objfile, "\timulq (%%rsp), %%rax\n");
				fprintf(objfile, "\taddq $8, %%rsp\n");
				break;
			case '/':
			case DIV:
				fprintf(objfile, "\tmovq %%rax, %%rbx\n");
				fprintf(objfile, "\tpopq %%rax\n");
				fprintf(objfile, "\tcqto\n");
				fprintf(objfile, "\tidivq %%rbx\n");
				break;
			case MOD:
				fprintf(objfile, "\tmovq %%rax, %%rbx\n");
				fprintf(objfile, "\tpopq %%rax\n");
				fprintf(objfile, "\tcqto\n");
				fprintf(objfile, "\tidivq %%rbx\n");
				fprintf(objfile, "\tmovq %%rdx, %%rax\n");
				break;
			default:
				break;
		}
		return;
	}
	/* INT32 / BOOL */
	switch (op) {
		case '*':
			fprintf(objfile, "\timull (%%rsp), %%eax\n");
			fprintf(objfile, "\taddq $8, %%rsp\n");
			break;
		case '/':
		case DIV:
			fprintf(objfile, "\tmovl %%eax, %%ebx\n");
			fprintf(objfile, "\tpopq %%rax\n");
			fprintf(objfile, "\tcltd\n");
			fprintf(objfile, "\tidivl %%ebx\n");
			break;
		case MOD:
			fprintf(objfile, "\tmovl %%eax, %%ebx\n");
			fprintf(objfile, "\tpopq %%rax\n");
			fprintf(objfile, "\tcltd\n");
			fprintf(objfile, "\tidivl %%ebx\n");
			fprintf(objfile, "\tmovl %%edx, %%eax\n");
			break;
		case AND:
			fprintf(objfile, "\tandl (%%rsp), %%eax\n");
			fprintf(objfile, "\taddq $8, %%rsp\n");
			break;
	}
}

static void apply_oplus(int op, int type, int left_type)
{
	emit_promote_stack_to_float(left_type, type);
	if (type == FLT32) {
		if (op == '+')
			fprintf(objfile, "\taddss (%%rsp), %%xmm0\n");
		else {
			fprintf(objfile, "\tmovss %%xmm0, %%xmm1\n");
			fprintf(objfile, "\tmovss (%%rsp), %%xmm0\n");
			fprintf(objfile, "\tsubss %%xmm1, %%xmm0\n");
		}
		fprintf(objfile, "\taddq $8, %%rsp\n");
		return;
	}
	if (type == FLT64) {
		if (op == '+')
			fprintf(objfile, "\taddsd (%%rsp), %%xmm0\n");
		else {
			fprintf(objfile, "\tmovsd %%xmm0, %%xmm1\n");
			fprintf(objfile, "\tmovsd (%%rsp), %%xmm0\n");
			fprintf(objfile, "\tsubsd %%xmm1, %%xmm0\n");
		}
		fprintf(objfile, "\taddq $8, %%rsp\n");
		return;
	}
	if (type == INT64) {
		if (op == '+') {
			fprintf(objfile, "\taddq (%%rsp), %%rax\n");
			fprintf(objfile, "\taddq $8, %%rsp\n");
		} else {
			fprintf(objfile, "\tmovq %%rax, %%rbx\n");
			fprintf(objfile, "\tpopq %%rax\n");
			fprintf(objfile, "\tsubq %%rbx, %%rax\n");
		}
		return;
	}
	if (op == '+') {
		fprintf(objfile, "\taddl (%%rsp), %%eax\n");
		fprintf(objfile, "\taddq $8, %%rsp\n");
	} else {
		fprintf(objfile, "\tmovl %%eax, %%ebx\n");
		fprintf(objfile, "\tpopq %%rax\n");
		fprintf(objfile, "\tsubl %%ebx, %%eax\n");
	}
}

/*
 * expr(inherited): smpexpr com VOID (não herda BOOL cedo — senão quebra "if a<b");
 * relop → BOOL; senão iscompat(inherited, left).
 */
int expr(int inherited)
{
	int rel;
	int left_type;
	int right_type;

	if (has_error)
		return 0;
	left_type = smpexpr(VOID);
	if ((rel = isrelop())) {
		emit_push_acc(left_type);
		match(lookahead);
		right_type = smpexpr(left_type ? left_type : VOID);
		/* SEM: operandos do relop compatíveis; resultado BOOL p/ jz */
		if (!iscompat(left_type, right_type))
			return 0;
		/* left na pilha; right no acumulador → 0/1 em %eax */
		if (is_float_type(left_type)) {
			if (left_type == FLT64) {
				fprintf(objfile, "\tmovsd %%xmm0, %%xmm1\n");
				fprintf(objfile, "\tmovsd (%%rsp), %%xmm0\n");
				fprintf(objfile, "\tucomisd %%xmm1, %%xmm0\n");
			} else {
				fprintf(objfile, "\tmovss %%xmm0, %%xmm1\n");
				fprintf(objfile, "\tmovss (%%rsp), %%xmm0\n");
				fprintf(objfile, "\tucomiss %%xmm1, %%xmm0\n");
			}
			fprintf(objfile, "\taddq $8, %%rsp\n");
			fprintf(objfile, "\tmovl $0, %%eax\n");
			switch (rel) {
				case '=':  fprintf(objfile, "\tsete %%al\n"); break;
				case NEQ:  fprintf(objfile, "\tsetne %%al\n"); break;
				case '<':  fprintf(objfile, "\tsetb %%al\n"); break;
				case LEQ:  fprintf(objfile, "\tsetbe %%al\n"); break;
				case '>':  fprintf(objfile, "\tseta %%al\n"); break;
				case GEQ:  fprintf(objfile, "\tsetae %%al\n"); break;
			}
		} else if (is_int64_type(left_type)) {
			fprintf(objfile, "\tpopq %%rbx\n");
			fprintf(objfile, "\tcmpq %%rax, %%rbx\n");
			fprintf(objfile, "\tmovl $0, %%eax\n");
			switch (rel) {
				case '=':  fprintf(objfile, "\tsete %%al\n"); break;
				case NEQ:  fprintf(objfile, "\tsetne %%al\n"); break;
				case '<':  fprintf(objfile, "\tsetl %%al\n"); break;
				case LEQ:  fprintf(objfile, "\tsetle %%al\n"); break;
				case '>':  fprintf(objfile, "\tsetg %%al\n"); break;
				case GEQ:  fprintf(objfile, "\tsetge %%al\n"); break;
			}
		} else {
			fprintf(objfile, "\tpopq %%rbx\n");
			fprintf(objfile, "\tcmpl %%eax, %%ebx\n");
			fprintf(objfile, "\tmovl $0, %%eax\n");
			switch (rel) {
				case '=':  fprintf(objfile, "\tsete %%al\n"); break;
				case NEQ:  fprintf(objfile, "\tsetne %%al\n"); break;
				case '<':  fprintf(objfile, "\tsetl %%al\n"); break;
				case LEQ:  fprintf(objfile, "\tsetle %%al\n"); break;
				case '>':  fprintf(objfile, "\tsetg %%al\n"); break;
				case GEQ:  fprintf(objfile, "\tsetge %%al\n"); break;
			}
		}
		return BOOL;
	}
	/* SEM: cruza atributo herdado (ex. BOOL do IF) com o sintetizado */
	return iscompat(inherited, left_type);
}

/*
 * smpexpr(acctype): termo/fator LL(1).
 * _F = fator (* / div mod and); _T = termo (+ -).
 * acctype = atributo herdado/acumulado; retorno = tipo sintetizado.
 */
int smpexpr(int acctype)
{
	/*[[0]]*/ /* SEM: inicia acumulador de tipo (VOID se nada herdado) */
	int otimesflg = 0, oplusflg = 0;
	int otimes_left = 0, oplus_left = 0;
	int unary = 0;
	char name[MAXSTRLEN+1];
	int newtype = TYPE_VOID;

	if (acctype == 0)
		acctype = TYPE_VOID;
	/*[[0]]*/

	if (has_error)
		return 0;

	if (lookahead == '+' || lookahead == '-') {
		unary = lookahead;
		/* SEM: unário só em numérico */
		if (!is_op_compat(acctype == 0 ? VOID : acctype, unary))
			;
		match(lookahead);
	}

_T: /* início de termo (após +|- binário) */
	if (has_error)
		return 0;
_F: /* início/continuação de fator (após *|/|…) */
	if (has_error)
		return 0;

	newtype = VOID;
	switch (lookahead) {
		case ID: {
			int idx;
			int lhs_type;

			/*[[1]]*/ /* SEM: fator ID — lookup + load/store tipado */
			strncpy(name, lexeme, MAXSTRLEN);
			name[MAXSTRLEN] = 0;
			match(ID);
			idx = symtab_lookup(name);
			if (idx < 0) {
				fprintf(stderr,
					"erro semantico na linha %d: identificador '%s' nao declarado\n",
					line, name);
				sem_errors++;
				lhs_type = 0;
				newtype = 0;
			} else {
				lhs_type = symtab[idx].type;
				newtype = lhs_type;
			}
			if (lookahead == ASGN) {
				int rhs_type;
				int merged;

				match(ASGN);
				rhs_type = expr(TYPE_VOID);
				/* SEM: := — compatibilidade LHS/RHS */
				merged = iscompat(lhs_type, rhs_type);
				if (lhs_type && merged && merged != lhs_type) {
					fprintf(stderr,
						"erro semantico na linha %d: incompatibilidade de tipos em atribuicao\n",
						line);
					sem_errors++;
					newtype = 0;
				} else {
					newtype = lhs_type ? lhs_type : rhs_type;
				}
				if (lhs_type)
					emit_convert(rhs_type, lhs_type);
				emit_store_sym(idx, lhs_type ? lhs_type : INT32, name);
			} else if (lhs_type) {
				emit_load_sym(idx, lhs_type, name);
			}
			/* SEM: funde tipo do fator no acumulador */
			acctype = iscompat(acctype, newtype);
			/*[[1]]*/
			break;
		}
		case FLT:
			/* SEM: literal FLT → .rodata + movss (nunca movss $3.14) */
			emit_flt32_literal(lexeme);
			match(FLT);
			newtype = FLT32;
			acctype = iscompat(acctype, newtype);
			break;
		case UINT:
			fprintf(objfile, "\tmovl $%s, %%eax\n", lexeme);
			match(UINT);
			newtype = INT32;
			acctype = iscompat(acctype, newtype);
			break;
		default:
			match('(');
			newtype = expr(acctype);
			match(')');
			acctype = iscompat(acctype, newtype);
			break;
	}

	/* SEM: promoção INT→FLT no acumulador após o fator */
	if (is_float_type(acctype) && newtype && !is_float_type(newtype))
		emit_convert(newtype, acctype);

	if (unary == '-') {
		emit_neg(acctype ? acctype : INT32);
		unary = 0;
	} else if (unary == '+') {
		unary = 0;
	}

	if (otimesflg) {
		/* SEM: aplica *|/|div|mod|and tipado (esquerda já na pilha) */
		apply_otimes(otimesflg, acctype ? acctype : INT32, otimes_left);
		otimesflg = 0;
	}

	if (isotimes()) {
		/* SEM: is_op_compat; empurra esquerda e lê próximo fator */
		if (!is_op_compat(acctype, lookahead))
			;
		emit_push_acc(acctype ? acctype : INT32);
		otimes_left = acctype ? acctype : INT32;
		otimesflg = lookahead;
		match(lookahead);
		goto _F;
	}

	if (oplusflg) {
		/* SEM: aplica +|- tipado */
		apply_oplus(oplusflg, acctype ? acctype : INT32, oplus_left);
		oplusflg = 0;
	}

	if (lookahead == '+' || lookahead == '-') {
		if (!is_op_compat(acctype, lookahead))
			;
		emit_push_acc(acctype ? acctype : INT32);
		oplus_left = acctype ? acctype : INT32;
		oplusflg = lookahead;
		match(lookahead);
		goto _T;
	}

	return acctype;
}
