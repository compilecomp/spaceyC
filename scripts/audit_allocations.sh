#!/bin/sh
# Allocation audit (plan.md gate table; design section 15).
# Verifies that compiler code uses no forbidden allocators or stdio.
set -e

status=0
found() {
    printf '%s: %s:%s\n' "$1" "$2" "$3"
    status=1
}

# Forbidden in all compiler implementation code.
for f in scstd/*.c scstd/*.h src/*.c src/*.h; do
    [ -e "$f" ] || continue
    # malloc family, alloca, VLAs (VLA detection: [size] arrays with non-constant
    # size are out of scope for a grep audit; reviewers cover them).
    if grep -nE '\b(malloc|calloc|realloc|free|alloca)\s*\(' "$f" | grep -vE '^\s*[0-9]+:\s*\*'; then
        found "forbidden allocator call" "$f" "$(grep -nE '\b(malloc|calloc|realloc|free|alloca)\s*\(' "$f" | head -1 | cut -d: -f1)"
    fi
done

# stdio: buffered routines are prohibited in the compiler core.
# Exception: diagnostic.c default sink uses write(2), not stdio.
for f in scstd/*.c src/*.c; do
    [ -e "$f" ] || continue
    if grep -nE '#include\s*<stdio\.h>' "$f"; then
        found "stdio include" "$f" "$(grep -nE '#include\s*<stdio\.h>' "$f" | head -1 | cut -d: -f1)"
    fi
    if grep -nE '\b(fopen|fclose|fprintf|printf|puts|fwrite|fread|getline|snprintf|vsnprintf|sprintf|fputs|fgets|fputc|fgetc|putchar|getchar|dprintf|fdopen|fflush|setvbuf|ungetc|fseek|ftell|rewind|feof|ferror|perror|strdup)\s*\(' "$f"; then
        found "stdio call" "$f" "$(grep -nE '\b(fopen|fclose|fprintf|printf|puts|fwrite|fread|getline|snprintf|vsnprintf|sprintf)\s*\(' "$f" | head -1 | cut -d: -f1)"
    fi
done

# Hidden-allocation library routines (design section 0 constraint 12).
for f in scstd/*.c src/*.c; do
    [ -e "$f" ] || continue
    if grep -nE '\b(strtod|strtof|strtoul|strtoull|strtol|qsort|bsearch|asprintf)\s*\(' "$f"; then
        found "hidden-allocation libc routine" "$f" "$(grep -nE '\b(strtod|strtof|strtoul|strtoull|strtol|qsort|bsearch|asprintf)\s*\(' "$f" | head -1 | cut -d: -f1)"
    fi
done

if [ "$status" -ne 0 ]; then
    printf '\nallocation audit: FAILED\n'
    exit 1
fi
printf 'allocation audit: clean\n'
exit 0
