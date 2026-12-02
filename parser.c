/*
 * parser.c — parser LL(1) + semântica + codegen GAS x86-64 (AT&T)
 * ==============================================================
 *
 * Estrutura do arquivo (para achar rápido na defesa):
 *   1) Helpers de endereço / static link / load-store
 *   2) Panic mode (match / sync)
 *   3) Emissão tipada (float IEEE, convert, oplus/otimes)
 *   4) program / idlist / block / parmlist
 *   5) stmt / IF-WHILE-REPEAT / calls / VAR
 *   6) type / iscompat / is_op_compat
 *   7) expr / smpexpr (atributos herdado + sintetizado)
 *
 * Globais importantes:
 *   lookahead     — token atual (olhos do compilador)
 *   syn_errors    — erros de sintaxe (match / fator inválido / comentário)
 *   sem_errors    — tipos, não declarado, redeclarado, arity…
 *   lexlevel      — nível léxico atual (1 = programa)
 *   upper_bound[] — início das entradas da symtab em cada nível
 *
 * Ações semânticas: busque no arquivo por "SEM:" e por "[[0]]" / "[[1]]".
 * Ver também DICIONARIO_FUNCOES.md e FULL_DETAILED.md (guias internos).
 */

#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <tokens.h>
#include <parser.h>
#include <lexer.h>
#include <symtab.h>
#include <keywords.h>

/* --- estado global do parse ------------------------------------------- */
int lookahead;                 /* token corrente */
int has_error = 0;             /* flag legada; continuidade = panic + contadores */
int syn_errors = 0;
int sem_errors = 0;
int upper_bound[MAX_LEXICAL_LEVEL];
int lexlevel = 0;

/* Label do subprograma cujo block está sendo emitido ("" = programa → main) */
static char current_proc_label[MAXSTRLEN + 1];
static int current_func_desc = -1; /* índice FUNCTYPE no corpo atual, ou -1 */
static int float_label = 0;       /* legado; literais agora vão por bits IEEE */

/* Buffer legado de literais adiados (emit_deferred_rodata é no-op no PE) */
#define MAX_FLOAT_LIT 256
static char float_lex[MAX_FLOAT_LIT][64];
static int float_is64[MAX_FLOAT_LIT];

static void emit_load(int type, const char *addr);
static void emit_store(int type, const char *addr);
static void emit_lea_sym(int idx);
static int is_sync_token(int tok);
static void panic_sync(void);
static void emit_deferred_rodata(void);

/* ====================================================================== */
/* 1) Static link, endereços, load/store                                  */
/* ====================================================================== */

/*
 * emit_frame_ptr(decl_level)
 * --------------------------
 * Deixa em %rbx o %rbp do frame onde o símbolo foi declarado.
 * hops = lexlevel_atual - decl_level; cada hop = movq 16(%reg), %rbx
 * (16(%rbp) = static link / access link).
 */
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

/*
 * sym_addr — monta "delta(%rbp)" ou, se não-local, emite hops e
 * "delta(%rbx)". fallback só se o símbolo não tem offset (erro).
 */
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

/*
 * emit_lea_sym — endereço do L-value em %rax (para passar parâmetro VAR).
 */
static void emit_lea_sym(int idx)
{
	int hops;

	if (idx < 0)
		return;
	hops = lexlevel - symtab[idx].lexlevel;
	if (hops <= 0) {
		fprintf(objfile, "\tleaq %d(%%rbp), %%rax\n",
			symtab[idx].offset_bytes);
		return;
	}
	emit_frame_ptr(symtab[idx].lexlevel);
	fprintf(objfile, "\tleaq %d(%%rbx), %%rax\n",
		symtab[idx].offset_bytes);
}

/*
 * emit_load_sym / emit_store_sym
 * ------------------------------
 * Se o formal é VAR (is_ref): o slot em %rbp guarda um PONTEIRO →
 * movq slot, %rcx ; load/store (%rcx).
 * Senão: endereço direto (com hops se necessário).
 */
static void emit_load_sym(int idx, int type, const char *fallback)
{
	char addr[64];

	if (idx >= 0 && symtab[idx].objtype == PARAMTYPE && symtab[idx].is_ref) {
		/* VAR: slot guarda endereço */
		fprintf(objfile, "\tmovq %d(%%rbp), %%rcx\n",
			symtab[idx].offset_bytes);
		emit_load(type, "(%rcx)");
		return;
	}
	sym_addr(idx, fallback, addr, sizeof addr);
	emit_load(type, addr);
}

static void emit_store_sym(int idx, int type, const char *fallback)
{
	char addr[64];

	if (idx >= 0 && symtab[idx].objtype == PARAMTYPE && symtab[idx].is_ref) {
		fprintf(objfile, "\tmovq %d(%%rbp), %%rcx\n",
			symtab[idx].offset_bytes);
		emit_store(type, "(%rcx)");
		return;
	}
	sym_addr(idx, fallback, addr, sizeof addr);
	emit_store(type, addr);
}

/* ====================================================================== */
/* 2) Recuperação sintática (panic mode)                                  */
/* ====================================================================== */

/* Pontos seguros: delimitadores onde o parse consegue “se reancorar”. */
static int is_sync_token(int tok)
{
	switch (tok) {
		case ';':
		case END:
		case THEN:
		case ELSE:
		case DO:
		case UNTIL:
		case ')':
		case '.':
		case BEGIN:
		case EOF:
			return 1;
	}
	return 0;
}

/* Avança tokens até achar um sync (não decide se consome o sync — isso é do match). */
static void panic_sync(void)
{
	while (lookahead != EOF && !is_sync_token(lookahead))
		lookahead = gettoken(targetfile);
}

/*
 * emit_push_static_link(decl_level)
 * ---------------------------------
 * Empilha o access link que o CALLEE espera em 16(%rbp):
 *   hops==0 → filho chamado do pai → push %rbp do caller
 *   hops>0  → irmão/ancestral → caminha a cadeia e push desse frame
 */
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

/*
 * Literal float via bits IEEE no registrador (portável PE/ELF;
 * evita .rodata intercalado ou rip-relative frágil no link).
 */
static void emit_flt_literal(const char *lex, int as64)
{
	if (as64) {
		double d = atof(lex);
		unsigned long long bits = 0;
		memcpy(&bits, &d, sizeof bits);
		fprintf(objfile, "\tmovabsq $0x%llx, %%rax\n", bits);
		fprintf(objfile, "\tmovq %%rax, %%xmm0\n");
	} else {
		float f = (float)atof(lex);
		unsigned int bits = 0;
		memcpy(&bits, &f, sizeof bits);
		fprintf(objfile, "\tmovl $0x%x, %%eax\n", bits);
		fprintf(objfile, "\tmovd %%eax, %%xmm0\n");
	}
	(void)float_label;
	(void)float_lex;
	(void)float_is64;
}

static void emit_flt32_literal(const char *lex)
{
	emit_flt_literal(lex, 0);
}

static void emit_deferred_rodata(void)
{
	/* literais já emitidos como immediates */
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

/* emit_load / emit_store / emit_push_acc / emit_neg — acumulador tipado */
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

/* ====================================================================== */
/* 4) Núcleo LL(1): match / program / idlist / block / parmlist           */
/* ====================================================================== */

/*
 * match(required)
 * ---------------
 * Caso feliz: lookahead == required → gettoken (consome).
 * Caso erro: syn_errors++, mensagem, SEM exit(-2) da aula.
 * Política de sync (teste 07):
 *   - se lookahead já é sync e ≠ required → NÃO consome (caller usa ;)
 *   - senão consome 1 token + panic até sync; se sync==required, consome
 */
void match(int required)
{
	if (lookahead == required) {
		lookahead = gettoken(targetfile);
		return;
	}

	/* SEM: syn_errors++ */
	syn_errors++;
	if (lookahead == EOF) {
		fprintf(stderr, "EOF prematuro na linha %d (esperado %s)\n",
			line, token_name(required));
		return;
	}
	{
		char seen[MAXSTRLEN+4];
		describe_seen(seen, sizeof seen);
		fprintf(stderr, "token inesperado %s na linha %d (esperado %s)\n",
			seen, line, token_name(required));
	}
	/*
	 * Panic mode: se o lookahead já é sync (; END THEN …), NÃO consome —
	 * deixa o caller (stmtlist etc.) usar o delimitador. Evita engolir o
	 * próximo statement (ex.: buraco em ')' seguido de 'if' sem THEN).
	 */
	if (is_sync_token(lookahead) && lookahead != required)
		return;
	lookahead = gettoken(targetfile);
	panic_sync();
	if (lookahead == required)
		lookahead = gettoken(targetfile);
}

/*
 * program — PROGRAM ID ( idlist ) ; block .
 * Abre nível léxico 1, emite .text; o body do block vira label main.
 */
void program(void)
{
	float_label = 0;
	current_proc_label[0] = '\0';
	current_func_desc = -1;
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
	emit_deferred_rodata();
}

/*
 * idlist — ID { , ID }; devolve first = nextentry ANTES dos appends.
 * O lote fechado é [first, symtab_nextentry). Checa redeclaração no nível.
 */
int idlist(void)
{
	int first = symtab_nextentry;

_IDHEAD:
	if (lookahead != ID)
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

/*
 * block — [VAR …] { PROCEDURE|FUNCTION … ; } BEGIN stmtlist END
 *
 * Ordem de emissão: subprogramas (P_nome) ANTES do corpo. O programa
 * emite .globl main / main: + enter; no END carrega `resultado`→%eax
 * e leave/ret. Funções: epílogo ainda move ret_offset → %eax/%xmm0.
 */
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
	int saved_func_desc;
	int is_program_body;

	if (lookahead == VAR) {
		match(VAR);
		objtype = VARIABLE;
	_idlist_head:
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
			snprintf(symtab[descriptor].asm_label, MAXSTRLEN + 1,
				"P_%s", sbpname);
		}
		/* SEM: abre nível do corpo (params + locais) */
		lexlevel++;
		upper_bound[lexlevel] = symtab_nextentry;
		symtab_init_frame_level(lexlevel);
		parmlist();
		param_bytes = symtab_finalize_param_offsets(lexlevel);
		if (descriptor >= 0) {
			symtab[descriptor].param_bytes = param_bytes;
			symtab_capture_signature(descriptor, lexlevel);
		}
		if (funcflg) {
			match(':');
			ty = type();
			if (descriptor >= 0) {
				symtab[descriptor].type = ty;
				/* SEM: slot de retorno no frame da função */
				symtab[descriptor].ret_offset =
					symtab_alloc_return_slot(lexlevel, ty);
			}
		}
		match(';');
		strncpy(saved_label, current_proc_label, MAXSTRLEN);
		saved_label[MAXSTRLEN] = 0;
		saved_func_desc = current_func_desc;
		if (descriptor >= 0)
			strncpy(current_proc_label, symtab[descriptor].asm_label,
				MAXSTRLEN);
		else
			strncpy(current_proc_label, sbpname, MAXSTRLEN);
		current_proc_label[MAXSTRLEN] = 0;
		current_func_desc = funcflg ? descriptor : -1;
		block();
		strncpy(current_proc_label, saved_label, MAXSTRLEN);
		current_proc_label[MAXSTRLEN] = 0;
		current_func_desc = saved_func_desc;
		/* SEM: fecha nível do subprog (assinatura já capturada no descritor) */
		symtab_release();
		lexlevel--;
		match(';');
	}

	/* SEM: prólogo — main no programa; P_nome nos subprogs */
	locals = symtab_local_frame_size(lexlevel);
	is_program_body = (lexlevel == 1 && current_proc_label[0] == '\0');
	if (is_program_body) {
		fprintf(objfile, "\t.globl main\n");
		fprintf(objfile, "main:\n");
	} else if (current_proc_label[0]) {
		fprintf(objfile, "%s:\n", current_proc_label);
	}
	fprintf(objfile, "\tenter $%d, $0\n", locals);

	match(BEGIN);
	stmtlist();
	match(END);

	/* SEM: epílogo */
	if (is_program_body) {
		int ridx = symtab_lookup_at_level("resultado", 1);
		if (ridx >= 0)
			emit_load_sym(ridx, symtab[ridx].type, "resultado");
		else
			fprintf(objfile, "\tmovl $0, %%eax\n");
		fprintf(objfile, "\tleave\n");
		fprintf(objfile, "\tret\n");
	} else {
		if (current_func_desc >= 0) {
			int ro = symtab[current_func_desc].ret_offset;
			int rt = symtab[current_func_desc].type;
			char addr[32];
			snprintf(addr, sizeof addr, "%d(%%rbp)", ro);
			emit_load(rt, addr);
		}
		fprintf(objfile, "\tleave\n");
		fprintf(objfile, "\tret\n");
	}
}

/*
 * parmlist — [ ( [VAR] idlist : type { ; [VAR] idlist : type } ) ]
 * Marca is_ref se viu VAR; batch PARAMTYPE; offsets vêm no finalize do block.
 */
void parmlist(void)
{
	int i1, i2, vartype;
	int is_var;

	if (lookahead == '(') {
		match('(');
	_again:
		is_var = 0;
		if (lookahead == VAR) {
			match(VAR);
			is_var = 1;
		}
		i1 = idlist();
		i2 = symtab_nextentry;
		match(':');
		vartype = type();
		/* SEM: lote de parâmetros; VAR → is_ref */
		symtab_update_symbols_type_batch(i1, i2, vartype, PARAMTYPE);
		if (is_var)
			symtab_mark_params_ref(i1, i2, 1);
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
	stmt();
	if (lookahead == ';') {
		match(';');
		goto _stmt_head;
	}
}

/*
 * Empilha argumentos L→R conforme assinatura do descritor (desc>=0).
 * VAR → endereço (leaq); value → valor. Devolve bytes empilhados.
 */
static int emit_arglist_for(int desc)
{
	int bytes = 0;
	int n = 0;
	int expected = (desc >= 0) ? symtab[desc].nparams : -1;

	if (lookahead != '(') {
		if (expected > 0) {
			fprintf(stderr,
				"erro semantico na linha %d: faltam argumentos na chamada\n",
				line);
			sem_errors++;
		}
		return 0;
	}

	match('(');
	if (lookahead == ')') {
		match(')');
		if (expected > 0) {
			fprintf(stderr,
				"erro semantico na linha %d: faltam argumentos na chamada\n",
				line);
			sem_errors++;
		}
		return 0;
	}

_ARG:
	{
		int is_ref = 0;
		int fty = 0;

		if (desc >= 0 && n < symtab[desc].nparams) {
			is_ref = symtab[desc].params[n].is_ref;
			fty = symtab[desc].params[n].type;
		}
		if (is_ref) {
			char aname[MAXSTRLEN+1];
			int aidx;

			if (lookahead != ID) {
				fprintf(stderr,
					"erro semantico na linha %d: parametro VAR exige variavel\n",
					line);
				sem_errors++;
				expr(TYPE_VOID);
			} else {
				strncpy(aname, lexeme, MAXSTRLEN);
				aname[MAXSTRLEN] = 0;
				match(ID);
				aidx = symtab_lookup(aname);
				if (aidx < 0) {
					fprintf(stderr,
						"erro semantico na linha %d: identificador '%s' nao declarado\n",
						line, aname);
					sem_errors++;
				} else if (symtab[aidx].objtype != VARIABLE &&
					   symtab[aidx].objtype != PARAMTYPE) {
					fprintf(stderr,
						"erro semantico na linha %d: parametro VAR exige variavel\n",
						line);
					sem_errors++;
				} else {
					if (fty && !iscompat(fty, symtab[aidx].type))
						;
					emit_lea_sym(aidx);
					fprintf(objfile, "\tpushq %%rax\n");
				}
			}
		} else {
			int t = expr(TYPE_VOID);
			if (fty && t && !iscompat(fty, t))
				;
			emit_push_acc(t ? t : INT32);
		}
		bytes += 8;
		n++;
	}
	if (lookahead == ',') {
		match(',');
		goto _ARG;
	}
	match(')');

	if (expected >= 0 && n != expected) {
		fprintf(stderr,
			"erro semantico na linha %d: quantidade de argumentos incorreta (%d vs %d)\n",
			line, n, expected);
		sem_errors++;
	}
	return bytes;
}

int arglist(void)
{
	return emit_arglist_for(-1);
}

static void emit_call_subprog(int desc, const char *name)
{
	int arg_bytes;
	int cleanup;
	const char *lab;

	arg_bytes = emit_arglist_for(desc);
	emit_push_static_link(symtab[desc].lexlevel);
	lab = symtab[desc].asm_label[0] ? symtab[desc].asm_label : name;
	fprintf(objfile, "\tcall %s\n", lab);
	cleanup = arg_bytes + 8;
	if (cleanup)
		fprintf(objfile, "\taddq $%d, %%rsp\n", cleanup);
}

int loopcount = 1;

/* ====================================================================== */
/* 5) Statements: atribuição, call, IF / WHILE / REPEAT                   */
/* ====================================================================== */

/*
 * stmt — ID (:= | call) | BEGIN | IF | REPEAT | WHILE | ε
 * IF/WHILE/UNTIL: expr(BOOL) + testl %eax + jz (rótulos 1..4 da aula no código).
 */
void stmt(void)
{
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
				/* SEM: atribuição ao nome da função = valor de retorno */
				if (idx >= 0 && symtab[idx].objtype == FUNCTYPE) {
					char addr[32];
					if (lhs_type)
						emit_convert(rhs_type, lhs_type);
					snprintf(addr, sizeof addr, "%d(%%rbp)",
						symtab[idx].ret_offset);
					emit_store(lhs_type ? lhs_type : INT32, addr);
				} else {
					merged = iscompat(lhs_type, rhs_type);
					if (lhs_type && merged && merged != lhs_type) {
						fprintf(stderr,
							"erro semantico na linha %d: incompatibilidade de tipos em atribuicao\n",
							line);
						sem_errors++;
					}
					if (lhs_type)
						emit_convert(rhs_type, lhs_type);
					emit_store_sym(idx, lhs_type ? lhs_type : INT32, name);
				}
			} else if (idx >= 0 &&
				   (symtab[idx].objtype == PROCTYPE ||
				    symtab[idx].objtype == FUNCTYPE)) {
				/* SEM: chamada de procedimento/função como stmt */
				emit_call_subprog(idx, name);
			} else if (lookahead == '(') {
				fprintf(stderr,
					"erro semantico na linha %d: '%s' nao e subprograma\n",
					line, name);
				sem_errors++;
				emit_arglist_for(-1);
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
			/* testar o 0/1 em %eax (não as flags do cmpl) */
			fprintf(objfile, "\ttestl %%eax, %%eax\n");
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
			fprintf(objfile, "\ttestl %%eax, %%eax\n");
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
			fprintf(objfile, "\ttestl %%eax, %%eax\n");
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

/* ====================================================================== */
/* 6) Tipos: type() / iscompat / is_op_compat                             */
/* ====================================================================== */

/*
 * type — keyword de declaração → enum VOID..FLT64 (NÃO é o token cru).
 * integer→INT32, real→FLT32, double→FLT64, boolean→BOOL.
 */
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

/*
 * iscompat(acctype, newtype) — grade ESTRITA (decisão D2).
 * Compatível → tipo resultante; senão stderr + sem_errors + 0.
 * VOID/0 absorve. INT≔FLT na atribuição é barrado no stmt (LHS fixo).
 */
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
/*
 * is_op_compat(acctype, oper)
 * ---------------------------
 * '/' → promove caminho float (resultado FLT32 mesmo com INT/INT).
 * DIV/MOD → só inteiros. AND → BOOL. Demais ops seguem iscompat depois.
 */
int is_op_compat(int acctype, int oper)
{
	switch (acctype) {
		case VOID:
			if (oper == '+' || oper == '-')
				return INT32;
			if (oper == '/')
				return FLT32;
			if (oper == NOT)
				return BOOL;
			break;
		case BOOL:
			if (oper == OR || oper == AND)
				return BOOL;
			break;
		case INT32:
		case INT64:
			/* `/` é divisão real (texto do professor) → FLT32 */
			if (oper == '/')
				return FLT32;
			if (oper == '+' || oper == '-' || oper == '*' ||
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

/*
 * apply_otimes — codegen de * / div mod and.
 * Esquerdo está na pilha; direito no acumulador. '/' usa divss (real).
 */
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
	/* INT32 / BOOL — `/` promovido a FLT antes; aqui só DIV inteiro */
	switch (op) {
		case '*':
			fprintf(objfile, "\timull (%%rsp), %%eax\n");
			fprintf(objfile, "\taddq $8, %%rsp\n");
			break;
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

/* apply_oplus — codegen de + e - tipados (pilha + acumulador). */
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

/* ====================================================================== */
/* 7) Expressões: atributos herdado (param) + sintetizado (return)        */
/* ====================================================================== */

/*
 * expr(inherited)
 * ---------------
 * smpexpr começa com VOID (não herdar BOOL cedo — senão "if a<b" quebra:
 * o 'a' sozinho não é BOOL). Se vier relop → compara, setcc, retorna BOOL.
 * Senão → iscompat(inherited, left)  // aqui o BOOL do IF/WHILE entra.
 *
 * Float: setcc ANTES de addq $8 (flags do ucomi* não podem ser clobberadas).
 */
int expr(int inherited)
{
	int rel;
	int left_type;
	int right_type;
	int merged;

	left_type = smpexpr(VOID);
	if ((rel = isrelop())) {
		emit_push_acc(left_type);
		match(lookahead);
		right_type = smpexpr(left_type ? left_type : VOID);
		merged = iscompat(left_type, right_type);
		if (!merged)
			return 0;
		/* SEM: usa tipo fundido para escolher cmpl vs ucomiss */
		if (is_float_type(merged)) {
			if (right_type && right_type != merged)
				emit_convert(right_type, merged);
			emit_promote_stack_to_float(left_type, merged);
			if (merged == FLT64) {
				fprintf(objfile, "\tmovsd %%xmm0, %%xmm1\n");
				fprintf(objfile, "\tmovsd (%%rsp), %%xmm0\n");
				fprintf(objfile, "\tucomisd %%xmm1, %%xmm0\n");
			} else {
				fprintf(objfile, "\tmovss %%xmm0, %%xmm1\n");
				fprintf(objfile, "\tmovss (%%rsp), %%xmm0\n");
				fprintf(objfile, "\tucomiss %%xmm1, %%xmm0\n");
			}
			/* sete/setcc ANTES do addq — addq clobbera flags do ucomi* */
			fprintf(objfile, "\tmovl $0, %%eax\n");
			switch (rel) {
				case '=':  fprintf(objfile, "\tsete %%al\n"); break;
				case NEQ:  fprintf(objfile, "\tsetne %%al\n"); break;
				case '<':  fprintf(objfile, "\tsetb %%al\n"); break;
				case LEQ:  fprintf(objfile, "\tsetbe %%al\n"); break;
				case '>':  fprintf(objfile, "\tseta %%al\n"); break;
				case GEQ:  fprintf(objfile, "\tsetae %%al\n"); break;
			}
			fprintf(objfile, "\taddq $8, %%rsp\n");
		} else if (is_int64_type(merged)) {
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
/*
 * smpexpr(acctype) — termo/fator LL(1) com otimes (* / div mod and) e oplus (+ -).
 * acctype = atributo herdado/acumulado; retorno = tipo sintetizado.
 * Fatores: ID (var / := / call de função), UINT, FLT, (expr), TRUE, FALSE.
 * Marcas [[0]] (normaliza acumulador) e [[1]] (lookup do ID).
 */
int smpexpr(int acctype)
{
	/*[[0]]*/ /* SEM: inicia acumulador de tipo (VOID se nada herdado) */
	int otimesflg = 0, oplusflg = 0;
	int otimes_left = 0, oplus_left = 0;
	int unary = 0;
	char name[MAXSTRLEN+1];
	int newtype = TYPE_VOID;
	int op_t;

	if (acctype == 0)
		acctype = TYPE_VOID;
	/*[[0]]*/

	if (lookahead == '+' || lookahead == '-') {
		unary = lookahead;
		op_t = is_op_compat(acctype == 0 ? VOID : acctype, unary);
		if (op_t)
			acctype = op_t;
		match(lookahead);
	}

_T:
_F:
	newtype = VOID;
	switch (lookahead) {
		case ID: {
			int idx;
			int lhs_type;

			/*[[1]]*/ /* SEM: fator ID — lookup / call / load / store */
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
				if (lookahead == '(')
					emit_arglist_for(-1);
			} else if (symtab[idx].objtype == FUNCTYPE) {
				lhs_type = symtab[idx].type;
				newtype = lhs_type;
				if (lookahead == ASGN) {
					int rhs_type;
					char addr[32];
					match(ASGN);
					rhs_type = expr(TYPE_VOID);
					if (lhs_type)
						emit_convert(rhs_type, lhs_type);
					snprintf(addr, sizeof addr, "%d(%%rbp)",
						symtab[idx].ret_offset);
					emit_store(lhs_type ? lhs_type : INT32, addr);
				} else {
					emit_call_subprog(idx, name);
				}
			} else if (symtab[idx].objtype == PROCTYPE) {
				fprintf(stderr,
					"erro semantico na linha %d: procedure '%s' nao e valor\n",
					line, name);
				sem_errors++;
				newtype = 0;
				if (lookahead == '(' || lookahead == ASGN)
					;
				else
					;
				if (lookahead == '(')
					emit_arglist_for(idx);
			} else {
				lhs_type = symtab[idx].type;
				newtype = lhs_type;
				if (lookahead == ASGN) {
					int rhs_type;
					int merged;

					match(ASGN);
					rhs_type = expr(TYPE_VOID);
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
			}
			acctype = iscompat(acctype, newtype);
			/*[[1]]*/
			break;
		}
		case TRUE:
			fprintf(objfile, "\tmovl $1, %%eax\n");
			match(TRUE);
			newtype = BOOL;
			acctype = iscompat(acctype, newtype);
			break;
		case FALSE:
			fprintf(objfile, "\tmovl $0, %%eax\n");
			match(FALSE);
			newtype = BOOL;
			acctype = iscompat(acctype, newtype);
			break;
		case FLT:
			/* se o acumulador já é FLT64, emite .double direto */
			if (acctype == FLT64) {
				emit_flt_literal(lexeme, 1);
				newtype = FLT64;
			} else {
				emit_flt_literal(lexeme, 0);
				newtype = FLT32;
			}
			match(FLT);
			acctype = iscompat(acctype, newtype);
			break;
		case UINT:
			fprintf(objfile, "\tmovl $%s, %%eax\n", lexeme);
			match(UINT);
			newtype = INT32;
			acctype = iscompat(acctype, newtype);
			break;
		case '(':
			match('(');
			newtype = expr(acctype);
			match(')');
			acctype = iscompat(acctype, newtype);
			break;
		default:
			/* fator inválido — recupera sem cascata infinita */
			fprintf(stderr,
				"token inesperado %s na linha %d (esperado fator)\n",
				lexeme[0] ? lexeme : token_name(lookahead), line);
			syn_errors++;
			if (lookahead != EOF && !is_sync_token(lookahead))
				lookahead = gettoken(targetfile);
			newtype = 0;
			break;
	}

	/* promove o valor do fator ao tipo acumulado (INT→FLT ou FLT32→FLT64) */
	if (acctype && newtype && newtype != acctype)
		emit_convert(newtype, acctype);

	if (unary == '-') {
		emit_neg(acctype ? acctype : INT32);
		unary = 0;
	} else if (unary == '+') {
		unary = 0;
	}

	if (otimesflg) {
		apply_otimes(otimesflg, acctype ? acctype : INT32, otimes_left);
		otimesflg = 0;
	}

	if (isotimes()) {
		op_t = is_op_compat(acctype, lookahead);
		if (op_t) {
			if (is_float_type(op_t) && !is_float_type(acctype) && acctype)
				emit_convert(acctype, op_t);
			acctype = op_t;
		}
		emit_push_acc(acctype ? acctype : INT32);
		otimes_left = acctype ? acctype : INT32;
		otimesflg = lookahead;
		match(lookahead);
		goto _F;
	}

	if (oplusflg) {
		apply_oplus(oplusflg, acctype ? acctype : INT32, oplus_left);
		oplusflg = 0;
	}

	if (lookahead == '+' || lookahead == '-') {
		op_t = is_op_compat(acctype, lookahead);
		if (op_t)
			acctype = op_t;
		emit_push_acc(acctype ? acctype : INT32);
		oplus_left = acctype ? acctype : INT32;
		oplusflg = lookahead;
		match(lookahead);
		goto _T;
	}

	return acctype;
}
