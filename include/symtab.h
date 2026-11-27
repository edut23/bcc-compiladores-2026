// Tabela de símbolos: nomes, tipos, objeto e deslocamentos.
#pragma once

#include <lexer.h>

#define SYMTABSIZE 1024

/* Espécie do símbolo (Version 3 / aula) */
enum _objtype_ {
	VARIABLE = 0, /* variável local */
	FUNCTYPE = 1,
	PROCTYPE = 2,
	PARAMTYPE = 3, /* parâmetro — offset positivo distinto */
};

typedef struct _symtab_ {
	char name[MAXSTRLEN+1];
	int type;       /* VOID..FLT64 */
	int objtype;    /* VARIABLE / FUNCTYPE / PROCTYPE / PARAMTYPE */
	int lexlevel;   /* nível léxico da declaração */
	int offset_bytes; /* delta numérico p/ hops de static link */
	int param_bytes;  /* PROCTYPE/FUNCTYPE: bytes de args (sem static link) */
	char offset[MAXSTRLEN+1]; /* ex.: "-8(%rbp)" / "24(%rbp)" */
} SYMTAB;

extern SYMTAB symtab[];
extern int symtab_nextentry;

extern int symtab_lookup(const char *varname);
/* Lookup só no nível léxico indicado (redeclaração) */
extern int symtab_lookup_at_level(const char *varname, int level);
extern int symtab_append(const char *varname);
extern void symtab_release(void);
/* Reinicia contadores de frame do nível (chamar ao fazer lexlevel++) */
extern void symtab_init_frame_level(int level);
/* Lote [i1, i2): type + objtype + lexlevel + offset */
extern void symtab_update_symbols_type_batch(int i1, int i2, int type, int objtype);
extern void symtab_batch(int type);
/* Bytes de locais já reservados no nível (para ENTER/AllocSize depois) */
extern int symtab_local_frame_size(int level);
/* Após parmlist: offsets L→R (último formal em 24(%rbp)) + total em bytes */
extern int symtab_finalize_param_offsets(int level);

extern void store(char *name, double val);
extern double recall(char *name);

extern int lexlevel;
#define MAX_LEXICAL_LEVEL 100
extern int upper_bound[];
