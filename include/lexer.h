/*
 * lexer.h — API do analisador léxico.
 * lexeme[] = texto do último token; line = linha atual (1-based).
 */
#pragma once

#include <stdio.h>

#define MAXSTRLEN 256

extern char lexeme[];
extern int line;

void skipspaces(FILE *tape);   /* isspace + conta '\n' em line */
void skipcomments(FILE *tape); /* { ... }; chama skipspaces */
int gettoken(FILE *src);       /* próximo token → código; texto em lexeme */
