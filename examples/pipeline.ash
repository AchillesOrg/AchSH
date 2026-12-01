#!/usr/bin/env achsh
# pipeline.ash — Demonstrates POSIX pipelines, command substitution, and redirections

echo "=== AchSH POSIX Pipeline Demo ==="

# Multi-stage pipeline: echo -> sort -> uniq
RESULT=$(echo -e "banana\napple\ncherry\napple\nbanana" | sort | uniq)
echo "Unique sorted fruits:"
echo "$RESULT"

# Count lines via pipeline
COUNT=$(echo -e "alpha\nbeta\ngamma\ndelta" | wc -l | tr -d ' ')
echo "Item count: $COUNT"

# Logical chaining
true && echo "Chain check: && succeeded (status=$?)"
false || echo "Chain check: || recovered after failure"
