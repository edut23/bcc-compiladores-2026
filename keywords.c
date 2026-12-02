/*
 * keywords.c — palavras-reservadas do MyPas
 * =========================================
 *
 * keywordlist[] e o enum _KEYWORD_TOKENS (keywords.h) DEVEM estar na
 * MESMA ordem. iskeyword() faz:
 *   índice no array = valor_do_enum - BEGIN
 *
 * Retorno:
 *   ≠ 0  → código da keyword (BEGIN, IF, DIV, …)
 *   0    → não é palavra-reservada (isID tratará como ID)
 *
 * BEGIN = 0x10000 de propósito: longe de ASCII (0–127) e dos tokens
 * compostos de tokens.h (1024+). Se BEGIN fosse 0, isID faria
 *   if ((token = iskeyword("begin")))  → falso
 * e "begin" viraria identificador.
 */

#include <string.h>
#include <keywords.h>

char *keywordlist[] =
{
	"begin",
	"if",
	"then",
	"else",
	"while",
	"do",
	"repeat",
	"until",
	"not",
	"or",
	"div",
	"mod",
	"and",
	"true",
	"false",
	"program",
	"procedure",
	"function",
	"var",
	"integer",
	"real",
	"double",
	"boolean",
	"end",
};

int keylistLen = (int)(sizeof(keywordlist) / sizeof(keywordlist[0]));

/*
 * iskeyword(identifier)
 * ---------------------
 * Varre o enum BEGIN..END comparando com keywordlist[i - BEGIN].
 * Case-sensitive (fonte em minúsculas como nos testes).
 */
long unsigned iskeyword(const char *identifier)
{
	for (int i = BEGIN; i <= END; i++) {
		if (strcmp(keywordlist[i - BEGIN], identifier) == 0) {
			return i;
		}
	}
	return 0;
}
