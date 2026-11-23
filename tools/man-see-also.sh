#!/bin/bash
set -e

# Print a roff "SEE ALSO" section for one generated man page.
#
# Usage: tools/man-see-also.sh SOURCE.md PAGE
#
#   SOURCE.md  the Markdown the page was made from
#   PAGE       the page's name: "mmemu" for mmemu(1), "mmemu-c64" for mmemu-c64(7)
#
# mmemu(1) lists every section 7 page. A section 7 page lists mmemu(1) and each
# page whose Markdown it links to (README-SID.md -> mmemu-sid(7)). Run from the
# top of the tree; "make man" appends the output to the page pandoc wrote.

src=$1
self=$2
docdir=doc

# Markdown file name -> man page name, or nothing if no page is made from it.
page_for() {
    case $1 in
        README-*.md)
            [ -f "$docdir/$1" ] || return 0
            base=${1#README-}
            base=${base%.md}
            echo "mmemu-$(echo "$base" | tr '[:upper:]' '[:lower:]')"
            ;;
        iec.md)
            echo mmemu-iec-protocol
            ;;
    esac
}

if [ "$self" = mmemu ]; then
    files=$(cd "$docdir" && ls README-*.md iec.md)
else
    files=$(grep -o -E 'README-[A-Za-z0-9_-]+\.md|iec\.md' "$src" || true)
fi

pages=$(for f in $files; do page_for "$f"; done | grep -v -x -F "$self" | sort -u)

refs=()
[ "$self" = mmemu ] || refs+=("mmemu 1")
for p in $pages; do
    refs+=("$p 7")
done

[ ${#refs[@]} -gt 0 ] || exit 0

echo ".SH SEE ALSO"
# No hyphenation or justification: names must not split as "mmemu-co-co(7)".
echo ".nh"
echo ".ad l"
last=$((${#refs[@]} - 1))
for i in "${!refs[@]}"; do
    set -- ${refs[$i]}
    if [ "$i" -lt "$last" ]; then
        echo ".BR \\%$1 ($2),"
    else
        echo ".BR \\%$1 ($2)"
    fi
done
