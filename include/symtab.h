/*
 * Tabela de símbolos: nomes, tipos, espécie do objeto e deslocamentos.
 * Ver comentários em symtab.c e DICIONARIO_FUNCOES.md (guia interno).
 */
#pragma once

#include <lexer.h>

#define SYMTABSIZE 1024
#define MAX_PARAMS 32

/* Espécie do símbolo (Version 3 / aula) */
enum _objtype_ {
	VARIABLE = 0, /* variável local — offset negativo */
	FUNCTYPE = 1, /* função — assinatura + ret_offset + asm_label */
	PROCTYPE = 2, /* procedure — assinatura + asm_label */
	PARAMTYPE = 3, /* formal — offset >= 24(%rbp); is_ref se VAR */
};

typedef struct _param_desc_ {
	int type;
	int is_ref; /* 1 = VAR (por referência) */
} PARAM_DESC;

typedef struct _symtab_ {
	char name[MAXSTRLEN+1];
	int type;       /* VOID..FLT64 */
	int objtype;    /* VARIABLE / FUNCTYPE / PROCTYPE / PARAMTYPE */
	int lexlevel;   /* nível léxico da declaração */
	int offset_bytes; /* delta numérico p/ hops de static link */
	int param_bytes;  /* PROCTYPE/FUNCTYPE: bytes de args (sem static link) */
	int is_ref;       /* PARAMTYPE: 1 se VAR */
	int nparams;      /* PROC/FUNC: cópia da assinatura */
	PARAM_DESC params[MAX_PARAMS];
	int ret_offset;   /* FUNCTYPE: offset local do valor de retorno (negativo) */
	char asm_label[MAXSTRLEN+1]; /* label GAS (ex.: P_dobro) */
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
/* Copia formais do nível atual para o descritor PROC/FUNC (sobrevive ao release) */
extern void symtab_capture_signature(int descriptor, int level);
/* Marca lote de params como VAR (is_ref) */
extern void symtab_mark_params_ref(int i1, int i2, int is_ref);
/* Reserva slot de retorno no frame do nível (funções); devolve offset negativo */
extern int symtab_alloc_return_slot(int level, int type);

extern void store(char *name, double val);
extern double recall(char *name);

extern int lexlevel;
#define MAX_LEXICAL_LEVEL 100
extern int upper_bound[];
