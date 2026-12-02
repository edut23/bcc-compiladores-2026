/*
 * parser.h — API do parser LL(1) + tipos + contadores de erro.
 * Implementação e codegen: parser.c (ver cabeçalho do .c).
 */
#pragma once

#include <stdio.h>

extern void program(void);
extern int expr(int inherited);
extern int smpexpr(int acctype);
extern int idlist(void);
extern void block(void);
extern int type(void);
extern void parmlist(void);
extern void stmtlist(void);
extern void stmt(void);
extern int arglist(void); /* bytes empilhados */
extern int loopcount;
extern int lexlevel;
#define MAX_LEXICAL_LEVEL 100
extern int upper_bound[];

extern FILE *targetfile;
extern FILE *objfile; // object code

extern int lookahead;
extern int has_error;
extern int syn_errors; /* erros de sintaxe */
extern int sem_errors; /* erros semanticos */
/* alias legado */
#define semantic_error_counter sem_errors

/* type convention (aula Version 3):
 * void:    1
 * boolean: 2
 * int32:   3
 * int64:   4
 * flt32:   5
 * flt64:   6
 */
enum _types_ {
	VOID = 1,
	BOOL,
	INT32,
	INT64,
	FLT32,
	FLT64,
};

/* aliases usados no código anterior */
#define TYPE_VOID    VOID
#define TYPE_BOOLEAN BOOL
#define TYPE_INT32   INT32
#define TYPE_INT64   INT64
#define TYPE_FLT32   FLT32
#define TYPE_FLT64   FLT64

int iscompat(int acctype, int newtype);
int is_op_compat(int acctype, int oper);
int isrelop(void);

void match(int required);
