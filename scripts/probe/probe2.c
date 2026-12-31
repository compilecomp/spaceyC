#include "manifest.h"
#include "platform.h"
#include <stdio.h>

int ct_ini_split_line(const char *line, size_t length,
                      const char **key_out, size_t *key_len_out,
                      const char **value_out, size_t *value_len_out);

int main(void)
{
    char *data = NULL;
    size_t size = 0u;
    size_t pos = 0u;

    if (!platform_read_file("/tmp/mtprobe/full/basic.ctest", &data, &size)) {
        printf("read failed\n");
        return 1;
    }
    printf("read %zu bytes\n", size);
    while (pos < size) {
        const char *line = data + pos;
        size_t line_len = 0u;
        const char *key = NULL, *value = NULL;
        size_t key_len = 0u, value_len = 0u;
        int split;

        while (pos + line_len < size && data[pos + line_len] != '\n') {
            ++line_len;
        }
        split = ct_ini_split_line(line, line_len, &key, &key_len,
                                  &value, &value_len);
        printf("line[%zu] len=%zu split=%d", pos, line_len, split);
        if (split == 1) {
            printf(" key=[%.*s] value=[%.*s]", (int)key_len, key,
                   (int)value_len, value);
        }
        printf("\n");
        pos += line_len;
        if (pos < size) {
            ++pos; /* the newline */
        }
    }
    return 0;
}
