/*
 * Tabela de símbolos MyPas
 * ========================
 *
 * Modelo mental:
 *   - A tabela é um vetor linear `symtab[0 .. nextentry)`.
 *   - Escopos aninhados empilham entradas; `upper_bound[L]` marca o
 *     início do nível léxico L. Ao sair do nível, `symtab_release()`
 *     “corta” nextentry de volta a upper_bound[L] — mas a assinatura
 *     do PROC/FUNC já foi copiada para o descritor no nível PAI, então
 *     sobrevive ao release do corpo.
 *
 * Lookup:
 *   - `symtab_lookup` varre do topo (mais interno) para baixo → sombra
 *     natural de nomes (variável interna esconde a externa).
 *   - `symtab_lookup_at_level` só olha o nível pedido → redeclaração.
 *
 * Frame x86-64 (nosso ABI de compilação):
 *   - Locais VARIABLE: offsets negativos −N(%rbp), crescendo para baixo.
 *   - Static link (access link): sempre em 16(%rbp).
 *   - Parâmetros PARAMTYPE: a partir de 24(%rbp), 8 bytes cada (L→R
 *     após finalize: o 1º formal declarado fica no slot mais baixo).
 *   - VAR (por ref): o slot guarda um endereço (ponteiro 8 B); is_ref=1.
 */

#include <string.h>
#include <lexer.h>
#include <symtab.h>
#include <parser.h>
#include <stdio.h>
#include <stdlib.h>

SYMTAB symtab[SYMTABSIZE];
int symtab_nextentry = 0;

/* Memória da VM legada (store/recall) — não usada pelo codegen atual */
double vmem[SYMTABSIZE];

/*
 * Contadores por nível léxico (reiniciados em symtab_init_frame_level):
 *   local_bytes[L] — quantos bytes de locais já reservados em L
 *                    (vira AllocSize do ENTER)
 *   parm_next[L]   — próximo deslocamento livre para param (antes do
 *                    finalize; o finalize recalcula L→R de verdade)
 */
static int local_bytes[MAX_LEXICAL_LEVEL];
static int parm_next[MAX_LEXICAL_LEVEL];

/* Após saved %rbp (0) + return addr (8) + static link (16) → 1º param */
#define PARAM_BASE_OFFSET 24

/* Tamanho em bytes do valor no frame (params usam sempre 8 B no slot). */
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

/*
 * symtab_init_frame_level(level)
 * ------------------------------
 * Zera os contadores de frame do nível. Chamar sempre que o parser
 * faz lexlevel++ (entrada em program/block de subprograma), antes de
 * declarar VAR/params desse nível.
 */
void symtab_init_frame_level(int level)
{
	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return;
	local_bytes[level] = 0;
	parm_next[level] = PARAM_BASE_OFFSET;
}

/*
 * symtab_local_frame_size(level)
 * ------------------------------
 * Devolve quantos bytes de locais (VARIABLE + slot de retorno de
 * função) já foram alocados no nível. Usado no prólogo:
 *   enter $symtab_local_frame_size(lexlevel), $0
 */
int symtab_local_frame_size(int level)
{
	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return 0;
	return local_bytes[level];
}

/*
 * symtab_lookup(varname)
 * ----------------------
 * Busca do topo (nextentry-1) até 0. Primeiro match vence → variável
 * do nível interno sombreia a do pai. Retorna índice ou -1.
 * NÃO insere (diferente do MyBC antigo).
 */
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

/*
 * symtab_lookup_at_level(varname, level)
 * --------------------------------------
 * Igual ao lookup, mas só considera entradas com lexlevel == level
 * e índice >= upper_bound[level]. Serve para detectar redeclaração
 * no mesmo nível (teste 10) sem confundir com sombra legítima.
 */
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

/*
 * symtab_append(varname)
 * ----------------------
 * Empilha um símbolo novo no topo. Campos tipados/offset ficam zerados
 * até o batch (ou atribuição manual no caso de PROC/FUNC).
 * Retorna o índice inserido, ou -1 se a tabela estourou.
 */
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
		symtab[found].is_ref = 0;
		symtab[found].nparams = 0;
		symtab[found].ret_offset = 0;
		symtab[found].asm_label[0] = '\0';
		symtab[found].offset[0] = '\0';
	} else {
		fprintf(stderr, "Erro fatal: limite da tabela de simbolos excedido.\n");
		return -1;
	}
	return found;
}

/*
 * symtab_release()
 * ----------------
 * Sai do escopo atual: nextentry volta a upper_bound[lexlevel],
 * descartando locais/params do nível que está terminando.
 * O descritor PROC/FUNC (no nível pai) e sua assinatura capturada
 * NÃO são tocados — por isso a checagem de args na call ainda funciona
 * depois que o corpo do subprograma “sumiu” da tabela.
 */
void symtab_release(void)
{
	symtab_nextentry = upper_bound[lexlevel];
}

/*
 * symtab_update_symbols_type_batch(i1, i2, type, objtype)
 * ------------------------------------------------------
 * Fecha o lote de nomes declarados em [i1, i2): grava type, objtype,
 * lexlevel e calcula offset.
 *
 *   VARIABLE  → cresce local_bytes; offset = -local_bytes (string "-N(%rbp)")
 *   PARAMTYPE → só marca espécie; offset definitivo vem em
 *               symtab_finalize_param_offsets (ordem L→R)
 *   PROC/FUNC → sem offset de dado (rótulo em asm_label)
 *
 * Chamado por idlist+type em VAR, e por parmlist para formais.
 */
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
			/* Slot preliminar: finalize recoloca L→R em 8 B */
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
			/* FUNCTYPE / PROCTYPE: sem célula de dado no frame */
			symtab[i].offset_bytes = 0;
			symtab[i].offset[0] = '\0';
		}
	}
}

/*
 * symtab_mark_params_ref(i1, i2, is_ref)
 * -------------------------------------
 * Marca o lote de formais [i1,i2) como VAR (por referência) ou valor.
 * parmlist() chama com is_ref=1 quando viu a keyword VAR antes do idlist.
 */
void symtab_mark_params_ref(int i1, int i2, int is_ref)
{
	int i;

	if (i1 < 0)
		i1 = 0;
	if (i2 > symtab_nextentry)
		i2 = symtab_nextentry;
	for (i = i1; i < i2; i++) {
		if (symtab[i].objtype == PARAMTYPE)
			symtab[i].is_ref = is_ref;
	}
}

/*
 * symtab_finalize_param_offsets(level)
 * ------------------------------------
 * Percorre os PARAMTYPE do nível de trás pra frente e atribui offsets
 * a partir de 24(%rbp), 8 bytes por formal.
 *
 * Por que de trás pra frente? Na chamada empilhamos args na ordem de
 * declaração e depois o static link; o 1º formal declarado fica no
 * endereço mais baixo (24). Percorrer o vetor do último para o primeiro
 * e ir incrementando `off` casa com essa convenção (último append =
 * último formal = slot mais alto antes do finalize inverter a lógica
 * via varredura reversa — ver implementação).
 *
 * Retorna o total de bytes de parâmetros (sem contar o static link).
 */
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

/*
 * symtab_capture_signature(descriptor, level)
 * -------------------------------------------
 * Copia tipo + is_ref de cada formal do `level` (corpo do subprog)
 * para symtab[descriptor].params[] / nparams.
 *
 * O descritor vive no nível PAI; depois do release do corpo os formais
 * somem da tabela, mas a assinatura permanece no descritor — essencial
 * para validar quantidade/tipos/VAR na call (teste 04).
 */
void symtab_capture_signature(int descriptor, int level)
{
	int i;
	int n = 0;

	if (descriptor < 0 || descriptor >= symtab_nextentry)
		return;

	/* Ordem de declaração = ordem ascendente na tabela */
	for (i = upper_bound[level]; i < symtab_nextentry && n < MAX_PARAMS; i++) {
		if (symtab[i].lexlevel != level || symtab[i].objtype != PARAMTYPE)
			continue;
		symtab[descriptor].params[n].type = symtab[i].type;
		symtab[descriptor].params[n].is_ref = symtab[i].is_ref;
		n++;
	}
	symtab[descriptor].nparams = n;
}

/*
 * symtab_alloc_return_slot(level, type)
 * ------------------------------------
 * Reserva um local oculto no frame para o valor de retorno de FUNCTION
 * (ex.: `dobro := expr` grava aqui; o epílogo carrega para %eax/%xmm0).
 * Devolve o offset negativo (ex.: -4), como VARIABLE.
 */
int symtab_alloc_return_slot(int level, int type)
{
	int size = type_size(type);

	if (level < 0 || level >= MAX_LEXICAL_LEVEL)
		return 0;
	local_bytes[level] += size;
	return -local_bytes[level];
}

/*
 * symtab_batch(type)
 * ------------------
 * Atalho legado: aplica type+VARIABLE a tudo desde upper_bound[lexlevel]
 * até nextentry. Preferir update_…_batch com i1/i2 explícitos (Version 3).
 */
void symtab_batch(int type)
{
	symtab_update_symbols_type_batch(upper_bound[lexlevel], symtab_nextentry,
		type, VARIABLE);
}

/*
 * store / recall — API da VM antiga (interpretador).
 * Mantidos por compatibilidade; o compilador não os usa no caminho
 * de codegen (valores vivem em slots %rbp / registradores).
 */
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
