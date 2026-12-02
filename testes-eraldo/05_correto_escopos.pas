program escopos(input, output);
var x, resultado: integer;

procedure externa;
var x: integer;

    procedure interna;
    begin
        x := x + 5
    end;

begin
    x := 10;
    interna;
    resultado := x
end;

procedure irma;
var x: integer;
begin
    x := 2;
    resultado := resultado + x
end;

begin
    x := 100;
    resultado := 0;
    externa;
    irma;
    resultado := resultado + x
end.
