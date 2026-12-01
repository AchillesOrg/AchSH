#!/usr/bin/env achsh
# structured.ash — Showcases AchSH's structured data pipelines alongside bash/zsh syntax

echo "=== AchSH Structured Data Showcase ==="

echo ""
echo "1) Top 5 largest source files in src/:"
ls-data src | where type == file | sort-by size --desc | select name size ext | first 5

CPP_COUNT=$(ls-data src | where ext == cpp | count)
echo "Total .cpp files in src/: $CPP_COUNT"

echo ""
echo "2) CSV -> typed filter (size > 100) -> sort -> JSON:"
echo -e "name,kind,size\nREADME.md,doc,2400\nnotes.txt,doc,85\nmain.cpp,src,5400\ntiny.sh,script,42\nstructured.cpp,src,18200" | from-csv | where size > 100 | sort-by size --desc | select name size | to-json

echo ""
echo "3) JSON -> filter (contains) -> aligned table:"
echo '[{"service":"api","latency":42,"ok":true},{"service":"auth-api","latency":118,"ok":true},{"service":"worker","latency":15,"ok":false}]' | from-json | where service contains api | sort-by latency

echo ""
echo "4) Mixed structured -> POSIX grep:"
ls-data src | where type == file | select name | grep structured
