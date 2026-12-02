/*
 * main.c — driver / CLI do MyPas
 * ================================
 *
 * Responsabilidade única: abrir arquivos, chamar o parser e decidir
 * o que fazer com o assembly gerado.
 *
 *   argv[1] = fonte .pas     — OBRIGATÓRIO (sem stdin; enunciado final)
 *   argv[2] = objeto .s      — default "a.out" (texto GAS, NÃO binário)
 *
 * Política de saída (entrega):
 *   1. Sempre escrever em "<destino>.tmp"
 *   2. Só se syn_errors + sem_errors == 0 → rename para o destino
 *   3. Em falha → remove SÓ o temporário (não apaga um .s antigo alheio
 *      que já existia e não foi criado nesta rodada com sucesso)
 *
 * Diagnósticos e o resumo final vão para stderr.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tokens.h>
#include <lexer.h>
#include <parser.h>
#include <main.h>

/* Fonte Pascal e arquivo de assembly em geração (usados pelo parser/lexer) */
FILE *targetfile, *objfile;

int main(int argc, char const *argv[])
{
	const char *inputfname = NULL;
	const char *outputfname = "a.out";
	char tmpfname[512];
	int status = 0;

	/* --- CLI: argv[1] obrigatório --------------------------------------- */
	if (argc < 2) {
		fprintf(stderr, "uso: %s <entrada.pas> [saida.s]\n", argv[0]);
		return 1;
	}

	inputfname = argv[1];
	targetfile = fopen(inputfname, "r");
	if (!targetfile) {
		fprintf(stderr, "arquivo '%s' nao encontrado\n", inputfname);
		return 1;
	}

	/* Só lê argv[2] se existir (evita UB) */
	if (argc > 2)
		outputfname = argv[2];

	/*
	 * Temporário no mesmo “prefixo” do destino — nunca truncamos o
	 * arquivo final cedo com fopen(..., "w") direto no destino.
	 */
	snprintf(tmpfname, sizeof tmpfname, "%s.tmp", outputfname);
	objfile = fopen(tmpfname, "w");
	if (!objfile) {
		fprintf(stderr, "nao foi possivel criar temporario '%s'\n", tmpfname);
		fclose(targetfile);
		return 1;
	}

	/* Olhos do compilador + descida recursiva a partir de program() */
	lookahead = gettoken(targetfile);
	program();

	fclose(objfile);
	objfile = NULL;
	fclose(targetfile);
	targetfile = NULL;

	/* --- Pós-parse: promover ou descartar o .s -------------------------- */
	if (syn_errors + sem_errors > 0) {
		remove(tmpfname);
		fprintf(stderr,
			"compilacao falhou: %d erro(s) sintatico(s), %d erro(s) semantico(s)\n",
			syn_errors, sem_errors);
		return 1;
	}

	/* Sucesso: substitui o destino (pode sobrescrever a.out antigo nosso) */
	remove(outputfname); /* ignore erro se não existia */
	if (rename(tmpfname, outputfname) != 0) {
		fprintf(stderr, "nao foi possivel gravar '%s'\n", outputfname);
		remove(tmpfname);
		return 1;
	}

	return status;
}
