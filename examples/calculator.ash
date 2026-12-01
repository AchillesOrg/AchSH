#!/usr/bin/env achsh
# calculator.ash — Arithmetic calculator supporting +, -, *, /
# Usage:
#   achsh examples/calculator.ash <num1> <op> <num2>
#   achsh examples/calculator.ash        (runs built-in demo)

calc() {
    A=$1
    OP=$2
    B=$3

    if [ "$OP" = "+" ]; then
        echo "$A + $B = $((A + B))"
    elif [ "$OP" = "-" ]; then
        echo "$A - $B = $((A - B))"
    elif [ "$OP" = "*" ] || [ "$OP" = "x" ]; then
        echo "$A * $B = $((A * B))"
    elif [ "$OP" = "/" ]; then
        if [ "$B" -eq 0 ]; then
            echo "Error: division by zero"
            return 1
        fi
        echo "$A / $B = $((A / B))"
    else
        echo "Error: unsupported operator '$OP' (use +, -, *, /)"
        return 1
    fi
}

if [ "$#" -eq 3 ]; then
    calc "$1" "$2" "$3"
else
    echo "AchSH Calculator Demo (or pass: achsh examples/calculator.ash 12 + 30)"
    calc 12 + 30
    calc 50 - 8
    calc 6 "*" 7
    calc 84 / 2
fi
