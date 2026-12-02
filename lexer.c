/*
 * lexer.c — analisador léxico do MyPas
 * ====================================
 *
 * Transforma o arquivo-fonte em uma sequência de tokens para o parser.
 * Globais exportadas:
 *   lexeme[]  — texto do último token (sempre útil em mensagens/codegen)
 *   line      — linha atual (newline conta em skipspaces)
 *
 * Ordem em gettoken (FIRST léxico):
 *   1. skipcomments (+ skipspaces)
 *   2. isID   → keyword ou ID
 *   3. isNUM  → FLT ou UINT (lexema textual preservado p/ float)
 *   4. isUINT → fallback quase morto
 *   5. isASGN → :=
 *   6. isRELOP → < <= <> > >= =
 *   7. um caractere ASCII ('; ; . ( ) + - * / …) ou EOF
 *
 * Detalhe Pascal: '\n' NÃO é token — só incrementa `line`.
 */

#include <stdio.h>
#include <ctype.h>
#include <string.h>
#include <tokens.h>
#include <lexer.h>
#include <parser.h>
#include <keywords.h>

int line = 1;
char lexeme[MAXSTRLEN+1];

/*
 * skipspaces(tape)
 * ----------------
 * Consome todo isspace, inclusive '\n'. Cada newline incrementa `line`
 * (mensagens de erro usam esse contador).
 */
void skipspaces(FILE *tape)
{
	int head;

	while (isspace(head = getc(tape))) {
		if (head == '\n')
			line++;
	}

	ungetc(head, tape);
}

/*
 * skipcomments(tape)
 * ------------------
 * Comentários Pascal `{ ... }`. Dentro do comentário, `\{` e `\}` são
 * literais (não abrem/fecham). Pode haver vários comentários seguidos.
 * EOF no meio → stderr + syn_errors++ (teste 06).
 * Sempre chama skipspaces antes de procurar '{'.
 */
void skipcomments(FILE *tape)
{
	int head;
	int startline;

	while (1) {
		skipspaces(tape);
		if ((head = getc(tape)) != '{') {
			if (head != EOF)
				ungetc(head, tape);
			break;
		}

		startline = line;
		while ((head = getc(tape)) != '}') {
			if (head == '\\') {
				/* \{ e \} são literais; não fecham o comentário */
				head = getc(tape);
			}

			if (head == '\n')
				line++;

			if (head == EOF) { /* { sem } */
				fprintf(stderr, "comentario nao fechado na linha %d\n", startline);
				has_error = 1;
				syn_errors++;
				return;
			}
		}
	}
}

/*
 * isID(tape)
 * ----------
 * [A-Za-z][A-Za-z0-9_]*
 * Se iskeyword(lexeme) ≠ 0 → devolve o enum da keyword (BEGIN, IF, …).
 * Senão → ID.
 *
 * Por isso BEGIN começa em 0x10000: se o enum fosse 0, iskeyword
 * retornaria 0 e este `if (token = iskeyword(...))` trataria "begin"
 * como identificador comum.
 */
int isID(FILE *tape)
{
	if (isalpha((lexeme[0] = getc(tape)))) {
		int i = 1;
		while (isalnum(lexeme[i] = getc(tape)) || lexeme[i] == '_') {
			if (i < MAXSTRLEN)
				i++;
		}
		ungetc(lexeme[i], tape);
		lexeme[i] = 0;
		int token;
		if ((token = iskeyword(lexeme))) {
			return token;
		}
		return ID;
	}

	ungetc(lexeme[0], tape);
	lexeme[0] = 0;
	return 0;
}

/*
 * isUINT(tape) — fallback só-dígitos (0 | [1-9][0-9]*).
 * Na prática quase tudo numérico cai em isNUM antes.
 */
int isUINT(FILE *tape)
{
	lexeme[0] = getc(tape);

	if (isdigit((unsigned char)lexeme[0])) {
		if (lexeme[0] == '0') {
			lexeme[1] = 0;
			return UINT;
		}
		int i = 1;
		while (isdigit((unsigned char)(lexeme[i] = getc(tape)))) i++;
		ungetc(lexeme[i], tape);
		lexeme[i] = 0;
		return UINT;
	}

	ungetc(lexeme[0], tape);
	lexeme[0] = 0;
	return 0;
}

/*
 * isASGN(tape) — reconhece ":=" → ASGN.
 * Se só viu ':' sem '=', devolve o ':' com ungetc (para o parser).
 */
int isASGN(FILE *tape)
{
	int head;

	if ((head = getc(tape)) == ':') {
		if ((head = getc(tape)) == '=') {
			lexeme[0] = ':';
			lexeme[1] = '=';
			lexeme[2] = 0;
			return ASGN;
		}
		ungetc(head, tape);
		head = ':';
	}
	ungetc(head, tape);
	return 0;
}

/*
 * isRELOP(tape) — <  <=  <>  >  >=  =
 * Tokens compostos (LEQ/NEQ/GEQ) vivem em tokens.h (≥ 1024).
 * Ops de um char devolvem o próprio ASCII.
 */
int isRELOP(FILE *tape)
{
	lexeme[0] = getc(tape);
	lexeme[1] = getc(tape);
	lexeme[2] = 0;

	switch (lexeme[0]) {
		case '<':
			switch (lexeme[1]) {
				case '=':
					return LEQ;
				case '>':
					return NEQ;
				default:
					ungetc(lexeme[1], tape);
					lexeme[1] = 0;
					return '<';
			}
		case '>':
			switch (lexeme[1]) {
				case '=':
					return GEQ;
				default:
					ungetc(lexeme[1], tape);
					lexeme[1] = 0;
					return '>';
			}
		case '=':
			ungetc(lexeme[1], tape);
			lexeme[1] = 0;
			return '=';
	}

	ungetc(lexeme[1], tape);
	ungetc(lexeme[0], tape);
	lexeme[1] = 0;
	return lexeme[0] = 0;
}

/*
 * isNUM(tape)
 * -----------
 * Lê um literal numérico e CONSERVA o texto em lexeme (ex.: "2.0", "1e3").
 * Tem '.' ou expoente → FLT; senão → UINT.
 *
 * Importante p/ codegen: não colapsar float via "%lg" + reprint, senão
 * "2.0" vira "2" e o parser pensa que é inteiro.
 */
int isNUM(FILE *tape)
{
	int c;
	int i = 0;
	int is_flt = 0;

	c = getc(tape);
	if (!isdigit((unsigned char)c)) {
		ungetc(c, tape);
		lexeme[0] = 0;
		return 0;
	}

	lexeme[i++] = c;
	while (isdigit((unsigned char)(c = getc(tape))) && i < MAXSTRLEN)
		lexeme[i++] = c;

	if (c == '.' && i < MAXSTRLEN) {
		is_flt = 1;
		lexeme[i++] = c;
		c = getc(tape);
		while (isdigit((unsigned char)c) && i < MAXSTRLEN) {
			lexeme[i++] = c;
			c = getc(tape);
		}
	}

	if ((c == 'e' || c == 'E') && i < MAXSTRLEN) {
		is_flt = 1;
		lexeme[i++] = c;
		c = getc(tape);
		if ((c == '+' || c == '-') && i < MAXSTRLEN) {
			lexeme[i++] = c;
			c = getc(tape);
		}
		while (isdigit((unsigned char)c) && i < MAXSTRLEN) {
			lexeme[i++] = c;
			c = getc(tape);
		}
	}

	ungetc(c, tape);
	lexeme[i] = 0;
	return is_flt ? FLT : UINT;
}

/*
 * gettoken(src) — ponto único de entrada do léxico para o parser.
 * Devolve o código do token e deixa o texto em lexeme[].
 */
int gettoken(FILE *src)
{
	int token;

	skipcomments(src); /* já ignora espaços e comentários em sequência */

	if ((token = isID(src))) return token;
	if ((token = isNUM(src))) return token;
	if ((token = isUINT(src))) return token; /* fallback (números já caem em isNUM) */
	if ((token = isASGN(src))) return token;
	if ((token = isRELOP(src))) return token;

	token = getc(src);
	if (token == EOF) {
		lexeme[0] = 0;
	} else {
		lexeme[0] = token;
		lexeme[1] = 0;
	}
	return token;
}
