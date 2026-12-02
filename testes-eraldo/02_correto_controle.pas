program controle(input, output);
var i, soma, resultado: integer;
    terminou: boolean;
begin
    i := 1;
    soma := 0;
    while i <= 5 do
    begin
        soma := soma + i;
        i := i + 1
    end;
    repeat
        soma := soma - 1
    until soma = 10;
    terminou := soma = 10;
    if terminou then
        resultado := soma * 2
    else
        resultado := -1
end.
