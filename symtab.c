/*
 * Tabela de símbolos MyPas.
 * lookup: do topo para baixo (sombra de nomes internos).
 * Escopo: upper_bound[lexlevel]..nextentry; release restaura nextentry.
 * Frame: locais −N(%rbp); params 24(%rbp)+; static link em 16(%rbp).
 */

#include <string.h>
#include <lexer.h>
#include <symtab.h>
#include <parser.h>
#include <stdio.h>
#include <stdlib.h>

SYMTAB symtab[SYMTABSIZE];
int symtab_nextentry = 0;
double vmem[SYMTABSIZE];

static int local_bytes[MAX_LEXICAL_LEVEL];
static int parm_next[MAX_LEXICAL_LEVEL];

#define PARAM_BASE_OFFSET 24

static int type_size(int type)
{
	switch (type) {
		case BOOL:
		case INT32:
		case FLT32:
			return 4;
		case INT64:
		case FLT64:
			return 8;
		default:
			return 4;
	}
}

void symtab_init_frame_level(int level)
{
	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return;
	local_bytes[level] = 0;
	parm_next[level] = PARAM_BASE_OFFSET;
}

int symtab_local_frame_size(int level)
{
	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return 0;
	return local_bytes[level];
}

/* Visível: entrada mais interna com esse nome (qualquer nível ainda ativo). */
int symtab_lookup(const char *varname)
{
	int i;
	for (i = symtab_nextentry - 1; i > -1; i--) {
		if (strcmp(symtab[i].name, varname) == 0) {
			return i;
		}
	}
	return -1;
}

/* Só no nível indicado — usado para redeclaração. */
int symtab_lookup_at_level(const char *varname, int level)
{
	int i;

	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return -1;
	for (i = symtab_nextentry - 1; i >= upper_bound[level]; i--) {
		if (symtab[i].lexlevel == level &&
		    strcmp(symtab[i].name, varname) == 0)
			return i;
	}
	return -1;
}

int symtab_append(const char *varname)
{
	int found;
	if (symtab_nextentry < SYMTABSIZE) {
		found = symtab_nextentry++;
		strcpy(symtab[found].name, varname);
		symtab[found].type = 0;
		symtab[found].objtype = VARIABLE;
		symtab[found].lexlevel = lexlevel;
		symtab[found].offset_bytes = 0;
		symtab[found].param_bytes = 0;
		symtab[found].offset[0] = '\0';
	} else {
		fprintf(stderr, "Erro fatal: limite da tabela de simbolos excedido.\n");
		return -1;
	}
	return found;
}

/* Fecha escopo atual: descarta símbolos deste nível. */
void symtab_release(void)
{
	symtab_nextentry = upper_bound[lexlevel];
}

/* Lote [i1,i2): type + objtype + lexlevel + offset (locais − / params provisório). */
void symtab_update_symbols_type_batch(int i1, int i2, int type, int objtype)
{
	int i;
	int size = type_size(type);

	if (i1 < 0)
		i1 = 0;
	if (i2 > symtab_nextentry)
		i2 = symtab_nextentry;

	for (i = i1; i < i2; i++) {
		symtab[i].type = type;
		symtab[i].objtype = objtype;
		symtab[i].lexlevel = lexlevel;

		if (objtype == PARAMTYPE) {
			/* offset definitivo em symtab_finalize_param_offsets (L→R, slot 8 B) */
			(void)size;
			parm_next[lexlevel] += 8;
			symtab[i].offset_bytes = 0;
			symtab[i].offset[0] = '\0';
		} else if (objtype == VARIABLE) {
			local_bytes[lexlevel] += size;
			symtab[i].offset_bytes = -local_bytes[lexlevel];
			snprintf(symtab[i].offset, MAXSTRLEN + 1, "%d(%%rbp)",
				symtab[i].offset_bytes);
		} else {
			/* PROC/FUNC: sem offset de dado */
			symtab[i].offset_bytes = 0;
			symtab[i].offset[0] = '\0';
		}
	}
}

int symtab_finalize_param_offsets(int level)
{
	int i;
	int off;
	int total;
	int size;

	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return 0;

	off = PARAM_BASE_OFFSET;
	total = 0;

	/* push L→R ⇒ último formal em 24(%rbp); slot de 8 B por arg (pushq) */
	for (i = symtab_nextentry - 1; i >= upper_bound[level]; i--) {
		if (symtab[i].lexlevel != level || symtab[i].objtype != PARAMTYPE)
			continue;
		size = 8;
		symtab[i].offset_bytes = off;
		snprintf(symtab[i].offset, MAXSTRLEN + 1, "%d(%%rbp)", off);
		off += size;
		total += size;
	}
	parm_next[level] = off;
	return total;
}

void symtab_batch(int type)
{
	symtab_update_symbols_type_batch(upper_bound[lexlevel], symtab_nextentry,
		type, VARIABLE);
}

void store(char *name, double val)
{
	int i = symtab_lookup(name);
	if (i < 0)
		i = symtab_append(name);
	if (i < 0)
		return;
	vmem[i] = val;
}

double recall(char *name)
{
	int i = symtab_lookup(name);
	if (i < 0)
		i = symtab_append(name);
	if (i < 0)
		return 0;
	return vmem[i];
}
