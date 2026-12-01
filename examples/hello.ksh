#!/usr/bin/env kilnsh
# hello.ksh — KilnSH basics: variables, functions, conditionals, and loops

NAME=${1:-Kiln}
export GREETING="Hello"

greet() {
    echo "$GREETING, $1! (from KilnSH)"
}

greet "$NAME"

if [ "$#" -gt 0 ]; then
    echo "Received $# positional argument(s)."
else
    echo "Tip: pass your name as an argument: kilnsh examples/hello.ksh Ada"
fi

echo "Counting to 3:"
for n in 1 2 3; do
    echo "  step $n -> square is $((n * n))"
done
