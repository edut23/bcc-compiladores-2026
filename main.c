/*
 * CLI MyPas (versão final):
 *   argv[1] = fonte (.pas)  — obrigatório (sem stdin)
 *   argv[2] = objeto (.s)   — default "a.out"
 * Diagnósticos e resumo → stderr. Se syn_errors+sem_errors>0 → remove saída.
 */

#include <stdio.h>
#include <stdlib.h>
#include <tokens.h>
#include <lexer.h>
#include <parser.h>
#include <main.h>

FILE *targetfile, *objfile;

int main(int argc, char const *argv[])
{
	const char *inputfname = NULL;
	const char *outputfname = "a.out";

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

	if (argc > 2)
		outputfname = argv[2];

	objfile = fopen(outputfname, "w");
	if (!objfile) {
		fprintf(stderr, "nao foi possivel criar '%s'\n", outputfname);
		fclose(targetfile);
		return 1;
	}

	lookahead = gettoken(targetfile);
	program();

	fclose(objfile);
	fclose(targetfile);

	/* SEM: resumo final — não entregar objeto se houver erros */
	if (syn_errors + sem_errors > 0) {
		remove(outputfname);
		fprintf(stderr,
			"compilacao falhou: %d erro(s) sintatico(s), %d erro(s) semantico(s)\n",
			syn_errors, sem_errors);
		return 1;
	}

	return 0;
}
