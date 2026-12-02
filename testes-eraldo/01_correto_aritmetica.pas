program aritmetica(input, output);
var a, b, resultado: integer;
begin
    { Precedencia, parenteses, divisao inteira e resto. }
    a := 17;
    b := 5;
    resultado := (a + b) * 3 - a div b;
    resultado := resultado + a mod b
end.
