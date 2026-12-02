program reais(input, output);
var a, b: real;
    total: double;
    aprovado: boolean;
    resultado: integer;
begin
    { Valores exatamente representaveis em ponto flutuante binario. }
    a := 1.5;
    b := 2.25;
    total := a + b * 2.0;
    aprovado := total = 6.0;
    if aprovado then
        resultado := 6
    else
        resultado := -1
end.
