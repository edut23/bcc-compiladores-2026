// Reconhece identificadores, literais, :=, relacionais e ignora espaços/comentários.

#include <stdio.h>
#include <ctype.h>
#include <string.h>
#include <tokens.h>
#include <lexer.h>
#include <parser.h>
#include <keywords.h>

int line = 1;
char lexeme[MAXSTRLEN+1];

/* Espaços, inclusive quebra de linha (em Pascal newline não é token). */
void skipspaces(FILE *tape)
{
	int head;

	while (isspace(head = getc(tape))) {
		if (head == '\n')
			line++;
	}

	ungetc(head, tape);
}

/* Comentários Pascal `{ ... }`. `\{` e `\}` são literais. */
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

// ID = [A-Za-z][A-Za-z0-9]*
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

// UINT = 0 | [1-9][0-9]*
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

// ASGN = ":="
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

/* NUM: conserva o lexema cru; FLT se houver '.' ou expoente. */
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
