program subprogramas(input, output);
var resultado: integer;

function dobro(x: integer): integer;
begin
    dobro := x * 2
end;

procedure acrescenta(var destino: integer; parcela: integer);
begin
    destino := destino + parcela
end;

begin
    resultado := 1;
    acrescenta(resultado, dobro(20))
end.
